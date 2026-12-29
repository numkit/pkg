// SPDX-License-Identifier: 0BSD
// src/pkg_archive_ops.cpp — `.nkpkg` installation, loading, removal, and autoload state.

#include "pkg_internal.hpp"
#include "archive_codec.hpp"
#include "artifact_fetcher.hpp"

#include <keel/algo.h>
#include <keel/json.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>

namespace numkit::pkg {

namespace {

bool containsString(keel::ArrayRef<keel::String> list, keel::StringRef item) noexcept
{
    for (keel::usize i = 0u; i < list.size(); ++i) {
        if (list[i].as_ref() == item) return true;
    }
    return false;
}

bool versionsMatchTarget(keel::StringRef candidateVer, keel::StringRef requestedTag) noexcept
{
    if (requestedTag.empty()) return true;
    keel::StringRef a = candidateVer.trim();
    keel::StringRef b = requestedTag.trim();
    if (!a.empty() && (a[0u] == 'v' || a[0u] == 'V')) a = a.substr(1u);
    if (!b.empty() && (b[0u] == 'v' || b[0u] == 'V')) b = b.substr(1u);
    return a == b;
}

} // namespace

namespace detail {

keel::Array<keel::String> readAutoloadPackages(keel::StringRef modulesDir)
{
    keel::Array<keel::String> out;
    const keel::String path = keel::path_join(modulesDir, "autoload.json");
    auto txt = keel::fs_read_text(path.as_ref());
    if (txt.is_err()) return out;
    auto doc = keel::json::parse(txt.value().as_ref());
    if (doc.is_err()) return out;
    const keel::json::ValueView root = doc.value().root();
    const keel::json::ValueView arrVal = root.is_object() ? root.object_or_empty()["packages"] : root;
    if (!arrVal.is_array()) return out;
    const keel::json::ArrayView arr = arrVal.array_or_empty();
    for (keel::usize i = 0u; i < arr.size(); ++i) {
        const keel::StringRef s = arr[i].str_or();
        if (isSafePackageIdentifier(s) && !containsString(out.as_ref(), s)) {
            out.push_back(keel::String::from(s));
        }
    }
    return out;
}

static void writeAutoloadPackages(keel::StringRef modulesDir, keel::ArrayRef<keel::String> names)
{
    keel::String json;
    keel::json::WriteOptions opts{};
    opts.pretty = true;
    opts.indent_spaces = 2u;
    keel::json::Writer w(json, opts);
    w.begin_object();
    w.key("packages");
    w.begin_array();
    for (keel::usize i = 0u; i < names.size(); ++i) {
        w.string_value(names[i].as_ref());
    }
    w.end_array();
    w.end_object();
    w.finish();
    json.push_back('\n');
    keel::discard(keel::fs_create_dirs(modulesDir));
    keel::discard(keel::fs_write_text(keel::path_join(modulesDir, "autoload.json"), json.as_ref()));
    bumpPkgMutationGeneration();
}

void recordAutoloadPackage(keel::StringRef modulesDir, keel::StringRef pkgName)
{
    if (!isSafePackageIdentifier(pkgName)) return;
    keel::Array<keel::String> list = readAutoloadPackages(modulesDir);
    if (containsString(list.as_ref(), pkgName)) return;
    list.push_back(keel::String::from(pkgName));
    keel::sort(list.begin(), list.end());
    writeAutoloadPackages(modulesDir, list.as_ref());
}

void removeAutoloadPackage(keel::StringRef modulesDir, keel::StringRef pkgName)
{
    keel::Array<keel::String> list = readAutoloadPackages(modulesDir);
    keel::Array<keel::String> filtered;
    bool removed = false;
    for (keel::usize i = 0u; i < list.size(); ++i) {
        if (list[i].as_ref() == pkgName) {
            removed = true;
        } else {
            filtered.push_back(keel::move(list[i]));
        }
    }
    if (removed) {
        writeAutoloadPackages(modulesDir, filtered.as_ref());
    }
}

} // namespace detail

keel::i32 PackageManager::install(keel::StringRef targetInput, bool verbose, bool forceHead)
{
    keel::Array<keel::String> visiting;
    return installWithVisited(targetInput, verbose, forceHead, /*forceSource=*/false, visiting);
}

keel::i32 PackageManager::installWithVisited(
    keel::StringRef targetInput,
    bool verbose,
    bool forceHead,
    bool forceSource,
    keel::Array<keel::String> &visiting
)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    const PackageTarget target = resolveTarget(targetInput);
    if (detail::hasControlChars(target.raw)) {
        keel::eprint("Error: Package target contains invalid control characters.\n");
        return 1;
    }

    auto installArchivePayload = [&](keel::ByteRef bytes,
                                     keel::StringRef expectedSha256,
                                     keel::StringRef sourceLabel) -> keel::i32 {
        if (!expectedSha256.empty() && !detail::verifySha256Hex(bytes, expectedSha256)) {
            keel::eprint("Error: SHA-256 verification failed for '{}'.\n", sourceLabel);
            return 1;
        }
        auto mfJsonRes = detail::readArchiveManifestJson(bytes);
        if (mfJsonRes.is_err()) {
            keel::eprint("Error: Invalid or corrupted .nkpkg archive '{}' ({}).\n",
                         sourceLabel, keel::error_message(mfJsonRes.error()));
            return 1;
        }
        auto mfRes = detail::parsePackageManifest(mfJsonRes.value().as_ref());
        if (mfRes.is_err()) {
            keel::eprint("Error: Malformed manifest.json inside '{}'.\n", sourceLabel);
            return 1;
        }
        const detail::PackageManifest &mf = mfRes.value();
        if (!isCompatiblePlatform(mf.platform.as_ref())) {
            keel::eprint("Error: Package '{}' targets platform '{}', incompatible with '{}'.\n",
                         mf.name, mf.platform, currentPlatformTag());
            return 1;
        }
        if (containsString(visiting.as_ref(), mf.name.as_ref())) {
            return 0;
        }
        visiting.push_back(mf.name.clone());

        for (keel::usize i = 0u; i < mf.dependencies.size(); ++i) {
            const keel::String depName = detail::normalizePackageName(mf.dependencies[i].as_ref());
            if (!keel::fs_is_dir(keel::path_join(modulesDir_, depName)) &&
                !isOfficialPackageName(depName)) {
                if (installWithVisited(depName.as_ref(), verbose, false, false, visiting) != 0) {
                    keel::eprint("Error: Failed to install dependency '{}' required by '{}'.\n",
                                 depName, mf.name);
                    return 1;
                }
            }
        }

        const keel::String destDir = keel::path_join(modulesDir_, mf.name.as_ref());
        const keel::Error extErr = detail::extractArchiveAtomically(bytes, expectedSha256, destDir.as_ref());
        if (extErr.is_err()) {
            keel::eprint("Error extracting '{}' to {}: {}\n",
                         sourceLabel, destDir, keel::error_message(extErr));
            return 1;
        }
        detail::bumpPkgMutationGeneration();
        if (verbose) {
            keel::print("Package '{}' ({}, {}) installed to:\n  {}\n",
                        mf.name, mf.version, mf.platform, destDir);
        }
        return 0;
    };

    if (target.isArchive) {
        const keel::StringRef loc = target.isUrl ? target.gitUrl.as_ref() : target.localPath.as_ref();
        keel::String expectedSha;
        if (target.isLocal) {
            const keel::String sidecar = keel::format("{}.sha256", loc);
            if (auto scText = keel::fs_read_text(sidecar.as_ref()); scText.is_ok()) {
                expectedSha = detail::parseSha256SidecarText(scText.value().as_ref());
            }
        }
        auto bytesRes = detail::fetchArtifactBytes(loc);
        if (bytesRes.is_err()) {
            keel::eprint("Error: Failed to read package archive '{}': {}\n",
                         loc, keel::error_message(bytesRes.error()));
            return 1;
        }
        return installArchivePayload(bytesRes.value().as_ref(), expectedSha.as_ref(), loc);
    }

    if (forceSource) {
        return installFromSource(targetInput, verbose, forceHead);
    }

    const bool eligibleForRegistry = !target.isLocal &&
                                     (target.raw == target.name ||
                                      target.raw.starts_with("numkit-") ||
                                      target.raw.contains('@'));
    if (eligibleForRegistry && !registryUrl_.empty()) {
        if (auto regText = detail::fetchArtifactText(registryUrl_.as_ref()); regText.is_ok()) {
            if (auto regRes = detail::parsePackageRegistry(regText.value().as_ref()); regRes.is_ok()) {
                const detail::PackageRegistry &reg = regRes.value();
                for (keel::usize i = 0u; i < reg.packages.size(); ++i) {
                    const detail::RegistryPackageEntry &entry = reg.packages[i];
                    if (entry.name != target.name) continue;
                    if (!versionsMatchTarget(entry.version.as_ref(), target.tagOrBranch.as_ref())) {
                        continue;
                    }
                    const detail::RegistryArtifact *art = detail::selectBestArtifact(entry, currentPlatformTag());
                    if (art == nullptr) {
                        keel::eprint("Error: Package '{}' has no compatible artifact for platform '{}'.\n",
                                     entry.name, currentPlatformTag());
                        return 1;
                    }
                    const keel::String resolvedLoc = detail::resolveArtifactLocation(
                        registryUrl_.as_ref(), art->url.as_ref()
                    );
                    if (verbose) {
                        keel::print("Downloading '{}' ({}, {})...\n",
                                    entry.name, entry.version, art->platform);
                    }
                    auto bytesRes = detail::fetchArtifactBytes(resolvedLoc.as_ref());
                    if (bytesRes.is_err()) {
                        keel::eprint("Error downloading '{}': {}\n",
                                     resolvedLoc, keel::error_message(bytesRes.error()));
                        return 1;
                    }
                    return installArchivePayload(bytesRes.value().as_ref(), art->sha256.as_ref(), resolvedLoc.as_ref());
                }
            }
        }
    }

    if constexpr (!detail::hostSupportsToolchainProcesses()) {
        keel::eprint("Error: Package '{}' was not found in the registry ('{}').\n",
                     target.name, registryUrl_);
        return 1;
    } else {
        return installFromSource(targetInput, verbose, forceHead);
    }
}

keel::i32 PackageManager::installMany(
    keel::ArrayRef<keel::String> targets,
    bool installAll,
    bool verbose,
    bool forceHead,
    bool forceSource
)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    keel::Array<keel::String> listToInstall;
    if (installAll) {
        listToInstall.reserve(officialCatalog().size());
        for (keel::usize i = 0u; i < officialCatalog().size(); ++i) {
            listToInstall.push_back(officialCatalog()[i].name.clone());
        }
    } else {
        listToInstall.reserve(targets.size());
        for (keel::usize i = 0u; i < targets.size(); ++i) {
            listToInstall.push_back(targets[i].clone());
        }
    }
    if (listToInstall.empty()) {
        keel::eprint("Error: 'pkg install' requires at least one package target or '--all'.\n");
        return 1;
    }

    keel::i32 failures = 0;
    for (keel::usize i = 0u; i < listToInstall.size(); ++i) {
        if (listToInstall.size() > 1u && verbose) {
            keel::print("\n[{}/{}] ", i + 1u, listToInstall.size());
        }
        keel::Array<keel::String> visiting;
        if (installWithVisited(listToInstall[i].as_ref(), verbose, forceHead, forceSource, visiting) != 0) {
            ++failures;
        }
    }

    if (listToInstall.size() > 1u && verbose) {
        keel::print("\nSummary: {}/{} package(s) installed successfully.\n",
                    listToInstall.size() - keel::as<keel::usize>(failures),
                    listToInstall.size());
    }
    return failures == 0 ? 0 : 1;
}

keel::i32 PackageManager::remove(keel::StringRef nameInput, Engine *engine)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    const keel::String name = detail::normalizePackageName(nameInput);
    if (!detail::isValidPackageName(name.as_ref())) {
        keel::eprint("Error: Invalid package name '{}'.\n", nameInput);
        return 1;
    }

    const keel::String targetDir = keel::path_join(modulesDir_, name.as_ref());
    if (!keel::fs_is_strict_subpath(modulesDir_, targetDir)) {
        keel::eprint("Error: Refusing to remove path outside modules directory.\n");
        return 1;
    }
    if (!keel::fs_exists(targetDir)) {
        keel::eprint("Error: Package '{}' is not installed in {}\n", nameInput, modulesDir_);
        return 1;
    }

    if (engine != nullptr) {
        const keel::String normPkgDir = keel::path_normalize(targetDir);
        keel::Array<keel::String> toRemove;
        const auto &curPaths = engine->path();
        for (keel::usize i = 0u; i < curPaths.size(); ++i) {
            const keel::String normEntry = keel::path_normalize(curPaths[i].as_ref());
            if (normEntry == normPkgDir || keel::fs_is_strict_subpath(normPkgDir, normEntry)) {
                toRemove.push_back(curPaths[i].clone());
            }
        }
        for (keel::usize i = 0u; i < toRemove.size(); ++i) {
            engine->rmPath(toRemove[i].as_ref());
        }
    }

    if (keel::fs_remove_all(targetDir).is_err()) {
        keel::eprint("Error removing package directory {}\n", targetDir);
        return 1;
    }
    detail::removeAutoloadPackage(modulesDir_, name.as_ref());
    detail::bumpPkgMutationGeneration();
    keel::print("Package '{}' removed.\n", name);
    return 0;
}

keel::i32 PackageManager::load(keel::StringRef nameInput, Engine &engine, keel::StringRef targetNamespace)
{
    const keel::String name = detail::normalizePackageName(nameInput);
    if (!detail::isValidPackageName(name.as_ref())) {
        keel::eprint("Error: Invalid package name '{}'.\n", nameInput);
        return 1;
    }

    const keel::String targetDir = keel::path_join(modulesDir_, name.as_ref());
    detail::PackageManifest mf;
    bool hasMf = false;
    if (auto mfTxt = keel::fs_read_text(keel::path_join(targetDir, "manifest.json")); mfTxt.is_ok()) {
        if (auto parsed = detail::parsePackageManifest(mfTxt.value().as_ref()); parsed.is_ok()) {
            mf = keel::move(parsed.value());
            hasMf = true;
        }
    }

    if (hasMf) {
        for (keel::usize i = 0u; i < mf.dependencies.size(); ++i) {
            const keel::String dep = detail::normalizePackageName(mf.dependencies[i].as_ref());
            if (!dep.empty() && dep != name) {
                keel::discard(load(dep.as_ref(), engine));
            }
        }
    }

    bool loadedAnyComponent = false;

    if (keel::fs_is_dir(targetDir)) {
        if (hasMf && !mf.paths.empty()) {
            for (keel::usize i = 0u; i < mf.paths.size(); ++i) {
                const keel::String p = keel::path_normalize(keel::path_join(targetDir, mf.paths[i].as_ref()));
                if (keel::fs_is_dir(p.as_ref())) {
                    engine.addPath(p.as_ref());
                    loadedAnyComponent = true;
                }
            }
        } else {
            const keel::String defaultSrc = keel::path_normalize(keel::path_join(targetDir, "src"));
            if (keel::fs_is_dir(defaultSrc.as_ref())) {
                engine.addPath(defaultSrc.as_ref());
                loadedAnyComponent = true;
            }
        }
        if (hasMf) {
            detail::registerInstalledPackageDocs(targetDir.as_ref(), mf, engine);
            if (keel::fs_is_dir(keel::path_join(targetDir, "docs")) || mf.kind == PackageKind::Resource) {
                loadedAnyComponent = true;
            }
        }
    }

    keel::String libPath = locateSharedLibrary(targetDir, name.as_ref());
    if (libPath.empty()) {
        libPath = engine.pluginLoader().findPackageLibrary(name.as_ref());
    }
    if (!libPath.empty()) {
        try {
            engine.pluginLoader().loadModule(libPath, targetNamespace);
            loadedAnyComponent = true;
        } catch (const keel::Exception &e) {
            keel::eprint("Error loading module '{}': {}\n", name, e.what());
            return 1;
        } catch (...) {
            keel::eprint("Error loading module '{}': unknown error\n", name);
            return 1;
        }
    }

    if (!loadedAnyComponent) {
        keel::eprint("Error: Package '{}' is not installed in {}\n", nameInput, modulesDir_);
        return 1;
    }

    if (targetNamespace.empty() && (!hasMf || mf.kind == PackageKind::Package)) {
        detail::recordAutoloadPackage(modulesDir_, name.as_ref());
    }
    return 0;
}

void PackageManager::restoreAutoloadPackages(Engine &engine) const
{
    const auto names = detail::readAutoloadPackages(modulesDir_);
    if (names.empty()) return;
    PackageManager mutableSelf(modulesDir_.as_ref());
    mutableSelf.setRegistryUrl(registryUrl_.as_ref());
    for (keel::usize i = 0u; i < names.size(); ++i) {
        const keel::String pkgDir = keel::path_join(modulesDir_, names[i].as_ref());
        if (keel::fs_is_dir(pkgDir.as_ref()) ||
            !engine.pluginLoader().findPackageLibrary(names[i].as_ref()).empty()) {
            keel::discard(mutableSelf.load(names[i].as_ref(), engine));
        }
    }
}

} // namespace numkit::pkg
