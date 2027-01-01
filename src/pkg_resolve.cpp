// SPDX-License-Identifier: 0BSD
// src/pkg_resolve.cpp — Target parsing, platform detection, installed discovery, `list`, and `avail`.

#include "pkg_internal.hpp"
#include "artifact_fetcher.hpp"

#include <keel/algo.h>
#include <keel/dynlib.h>
#include <keel/number.h>
#include <keel/small_array.h>
#include <keel/tuple.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>

namespace numkit::pkg {

namespace {

struct SemVerTag {
    keel::i32 major = 0;
    keel::i32 minor = 0;
    keel::i32 patch = 0;
    keel::String raw;

    bool operator<(const SemVerTag &o) const noexcept
    {
        return keel::tie(major, minor, patch) < keel::tie(o.major, o.minor, o.patch);
    }
};

[[maybe_unused]] bool parseSemVerTag(keel::StringRef tag, SemVerTag &out)
{
    if (tag.size() < 2u || (tag[0u] != 'v' && tag[0u] != 'V')) {
        return false;
    }
    if (tag.contains('-') || tag.contains('+')) {
        return false;
    }
    keel::StringRef rem = tag.substr(1u);
    keel::SmallArray<keel::i32, 4> nums;
    for (;;) {
        const keel::usize dot = rem.find('.');
        const keel::StringRef part = (dot == keel::kInvalidIndex) ? rem : rem.substr(0u, dot);
        if (part.empty()) return false;
        for (keel::usize i = 0u; i < part.size(); ++i) {
            if (!keel::is_ascii_digit(keel::as<keel::u8>(part[i]))) return false;
        }
        auto parsed = keel::parse_i64(part);
        if (!parsed.is_ok()) return false;
        nums.push_back(keel::as<keel::i32>(*parsed));
        if (dot == keel::kInvalidIndex) break;
        rem = rem.substr(dot + 1u);
        if (nums.size() > 3u) return false;
    }
    if (nums.size() < 2u || nums.size() > 3u) return false;
    out.major = nums[0u];
    out.minor = nums[1u];
    out.patch = (nums.size() == 3u) ? nums[2u] : 0;
    out.raw = keel::String::from(tag);
    return true;
}

keel::String stripArchiveFilenameToName(keel::StringRef filename)
{
    keel::StringRef stem = keel::path_stem(filename);
    if (stem.starts_with("numkit-") && stem.size() > 7u) {
        stem = stem.substr(7u);
    }
    const keel::usize dash = stem.find('-');
    if (dash != keel::kInvalidIndex && dash > 0u) {
        return keel::String::from(stem.substr(0u, dash));
    }
    return keel::String::from(stem);
}

bool engineHasPathDir(const Engine *engine, keel::StringRef dir)
{
    if (engine == nullptr || dir.empty()) return false;
    const keel::String norm = keel::path_normalize(dir);
    const auto &paths = engine->path();
    for (keel::usize i = 0u; i < paths.size(); ++i) {
        if (keel::path_normalize(paths[i].as_ref()) == norm) {
            return true;
        }
    }
    return false;
}

} // namespace

keel::StringRef PackageManager::currentPlatformTag() noexcept
{
    return detail::hostPlatformTag();
}

bool PackageManager::isCompatiblePlatform(keel::StringRef pkgPlatform,
                                          keel::StringRef hostPlatform) noexcept
{
    return pkgPlatform == "any" || pkgPlatform == hostPlatform;
}

keel::u64 PackageManager::mutationGeneration() noexcept
{
    return detail::currentPkgMutationGeneration();
}

const keel::Array<OfficialPackageInfo> &PackageManager::officialCatalog()
{
    static const keel::Array<OfficialPackageInfo> kCatalog = []() {
        keel::Array<OfficialPackageInfo> cat;
        cat.reserve(8u);
        auto add = [&](keel::StringRef name, keel::StringRef desc) {
            OfficialPackageInfo info;
            info.name = keel::String::from(name);
            info.description = keel::String::from(desc);
            cat.push_back(keel::move(info));
        };
        add("signal",  "Signal Processing Toolbox (filters, spectral analysis, waveforms, multirate)");
        add("wavelet", "Wavelet Toolbox (DWT, CWT, MODWT, wavelet packets, denoising)");
        add("stats",   "Statistics and Machine Learning Toolbox (distributions, tests, PCA, clustering)");
        add("control", "Control System Toolbox (LTI models, state-space, PID, Bode/Nyquist, LQR)");
        add("audio",   "Audio Toolbox (Mel/Bark/ERB scales, MFCC, pitch & spectral descriptors, I/O)");
        add("comm",    "Communications Toolbox (QAM/PSK/OFDM, AWGN/fading channels, error coding)");
        add("image",   "Image Processing Toolbox (morphology, filtering, Canny/Hough, color spaces)");
        add("cas",     "Symbolic Math Toolbox (exact symbolic algebra, calculus, ODE/PDE & transforms)");
        return cat;
    }();
    return kCatalog;
}

bool PackageManager::isOfficialPackageName(keel::StringRef name)
{
    for (keel::usize i = 0u; i < officialCatalog().size(); ++i) {
        if (officialCatalog()[i].name == name) return true;
    }
    return false;
}

PackageManager::PackageManager(keel::StringRef modulesDir)
{
    const keel::String prefix = detail::getNumkitPrefix();
    if (!modulesDir.empty()) {
        modulesDir_ = keel::path_normalize(modulesDir);
    } else if constexpr (detail::hostIsWebAssembly()) {
        keel::String custom = sys::envGet("NUMKIT_MODULES_PATH");
        modulesDir_ = !custom.empty()
            ? keel::path_normalize(custom)
            : keel::path_join(prefix, "modules");
    } else {
        keel::String custom = sys::envGet("NUMKIT_MODULES_PATH");
        if (!custom.empty()) {
            modulesDir_ = keel::path_normalize(custom);
        } else if (!sys::envGet("NUMKIT_PREFIX").empty() || detail::hasInstalledSdkConfig(prefix)) {
            modulesDir_ = keel::path_join(prefix, "modules");
        } else if (auto exeDir = keel::fs_exe_dir();
                   exeDir.is_ok() && !exeDir->empty() &&
                   keel::fs_is_dir(keel::path_join(*exeDir, "modules"))) {
            modulesDir_ = keel::path_normalize(keel::path_join(*exeDir, "modules"));
        } else if (keel::fs_is_dir("modules")) {
            auto absMods = keel::fs_absolute("modules");
            modulesDir_ = absMods.is_ok() ? keel::move(absMods.value()) : keel::String::from("modules");
        } else {
            modulesDir_ = keel::path_join(prefix, "modules");
        }
    }

    if constexpr (detail::hostIsWebAssembly()) {
        cacheDir_ = keel::String::from("/tmp/numkit_pkg_cache");
    } else {
        cacheDir_ = keel::path_join(prefix, "cache");
    }

    registryUrl_ = detail::discoverDefaultRegistryLocation(prefix.as_ref());

    keel::discard(keel::fs_create_dirs(modulesDir_));
    keel::discard(keel::fs_create_dirs(cacheDir_));
}

void PackageManager::setRegistryUrl(keel::StringRef urlOrPath)
{
    registryUrl_ = keel::String::from(urlOrPath.trim());
}

keel::String PackageManager::readCoreVersionRef() const
{
    const keel::String verFile = keel::path_join(detail::getNumkitPrefix(), "VERSION");
    auto res = keel::fs_read_text(verFile);
    if (res.is_ok()) {
        const keel::StringRef txt = res.value().as_ref();
        const keel::usize nl = txt.find('\n');
        const keel::StringRef line = detail::trimRef((nl == keel::kInvalidIndex) ? txt : txt.substr(0u, nl));
        if (!line.empty()) return keel::String::from(line);
    }
    return {};
}

PackageTarget PackageManager::resolveTarget(keel::StringRef input)
{
    PackageTarget target;
    target.raw = keel::String::from(input);
    const keel::StringRef trimmed = detail::trimRef(input);

    // 0. Check `.nkpkg` archive URL or local `.nkpkg` file path first (before splitting '@'/'#').
    if (detail::hasArchiveExtension(trimmed)) {
        target.isArchive = true;
        if (detail::isRemoteHttpUrl(trimmed)) {
            target.isUrl = true;
            target.gitUrl = keel::String::from(trimmed);
            target.name = stripArchiveFilenameToName(keel::path_basename(trimmed));
        } else {
            target.isLocal = true;
            if constexpr (detail::hostIsWebAssembly()) {
                if (keel::fs_is_file(trimmed)) {
                    target.localPath = keel::path_normalize(trimmed);
                } else {
                    target.isLocal = false;
                    target.isUrl = true;
                    target.gitUrl = keel::String::from(trimmed);
                }
            } else {
                auto absRes = keel::fs_absolute(trimmed);
                target.localPath = absRes.is_ok() ? keel::move(absRes.value()) : keel::path_normalize(trimmed);
            }
            target.name = stripArchiveFilenameToName(keel::path_basename(trimmed));
        }
        target.isOfficial = isOfficialPackageName(target.name);
        return target;
    }

    keel::usize tagPos = keel::kInvalidIndex;
    if (trimmed.starts_with("git@")) {
        tagPos = trimmed.find('#');
    } else {
        tagPos = detail::findFirstOf(trimmed, "@#");
    }

    keel::StringRef baseTarget = trimmed;
    if (tagPos != keel::kInvalidIndex) {
        target.tagOrBranch = keel::String::from(trimmed.substr(tagPos + 1u));
        baseTarget = trimmed.substr(0u, tagPos);
    }

    // 1. Explicit local directory path.
    if (baseTarget == "." || baseTarget == ".." ||
        baseTarget.starts_with("./") || baseTarget.starts_with(".\\") ||
        baseTarget.starts_with("../") || baseTarget.starts_with("..\\") ||
        baseTarget.starts_with("/") || baseTarget.starts_with("\\") ||
        (baseTarget.size() >= 2u && baseTarget[1u] == ':'))
    {
        target.isLocal = true;
        auto absRes = keel::fs_absolute(baseTarget);
        keel::String p = absRes.is_ok() ? keel::move(absRes.value()) : keel::path_normalize(baseTarget);
        keel::String resolvedName;
        const keel::String localManifest = keel::path_join(p, "manifest.json");
        if (auto mfText = keel::fs_read_text(localManifest); mfText.is_ok()) {
            if (auto mf = detail::parsePackageManifest(mfText.value().as_ref()); mf.is_ok()) {
                resolvedName = mf.value().name.clone();
            }
        }
        if (resolvedName.empty()) {
            resolvedName = detail::normalizePackageName(keel::path_basename(p));
        }
        target.name = keel::move(resolvedName);
        target.isOfficial = isOfficialPackageName(target.name);
        target.localPath = keel::move(p);
        return target;
    }

    // 2. Official prefix: numkit-<name>
    if (baseTarget.starts_with("numkit-") && !baseTarget.contains('/')) {
        target.name = keel::String::from(baseTarget.substr(7u));
        target.gitUrl = keel::format("https://github.com/numkit/{}.git", target.name);
        target.isOfficial = true;
        return target;
    }

    // 3. Full Git URL
    if (baseTarget.starts_with("https://") || baseTarget.starts_with("http://") ||
        baseTarget.starts_with("git@"))
    {
        target.gitUrl = keel::String::from(baseTarget);
        keel::StringRef n = baseTarget;
        if (n.size() > 4u && n.ends_with(".git")) {
            n = n.substr(0u, n.size() - 4u);
        }
        const keel::usize slash = detail::findLastOf(n, "/\\:");
        const keel::StringRef leaf = (slash != keel::kInvalidIndex) ? n.substr(slash + 1u) : n;
        target.name = detail::normalizePackageName(leaf);
        if (baseTarget.contains("github.com/numkit/") || baseTarget.contains("github.com:numkit/")) {
            target.isOfficial = true;
        }
        return target;
    }

    // 4. GitHub shorthand: owner/repo
    if (baseTarget.contains('/')) {
        target.gitUrl = keel::format("https://github.com/{}.git", baseTarget);
        const keel::usize slash = baseTarget.rfind('/');
        const keel::StringRef owner = baseTarget.substr(0u, slash);
        keel::StringRef leaf = baseTarget.substr(slash + 1u);
        if (leaf.size() > 4u && leaf.ends_with(".git")) {
            leaf = leaf.substr(0u, leaf.size() - 4u);
        }
        target.name = detail::normalizePackageName(leaf);
        target.isOfficial = (owner == "numkit");
        return target;
    }

    // 5. Bare package name (resolved via registry.json first, then official Git repo fallback).
    target.name = detail::normalizePackageName(baseTarget);
    target.gitUrl = keel::format("https://github.com/numkit/{}.git", target.name);
    target.isOfficial = isOfficialPackageName(target.name);
    return target;
}

keel::String PackageManager::locateSharedLibrary(keel::StringRef buildDir, keel::StringRef name) const
{
    const keel::StringRef ext = keel::dynlib_extension();
    const keel::StringRef pfx = keel::dynlib_prefix();
    const keel::String expected1 = keel::format("numkit_{}{}", name, ext);
    const keel::String expected2 = keel::format("{}{}", name, ext);
    const keel::String expected3 = pfx.empty() ? keel::String{} : keel::format("{}numkit_{}{}", pfx, name, ext);
    const keel::String expected4 = pfx.empty() ? keel::String{} : keel::format("{}{}{}", pfx, name, ext);

    keel::String found;
    keel::discard(keel::fs_walk_dir(buildDir, [&](const keel::DirEntry &entry) {
        if (entry.is_file &&
            (entry.name == expected1 || entry.name == expected2 ||
             (!expected3.empty() && entry.name == expected3) ||
             (!expected4.empty() && entry.name == expected4))) {
            found = keel::String::from(entry.full_path);
            return false;
        }
        return true;
    }));
    return found;
}

keel::Array<InstalledPackage> PackageManager::scanInstalled(const Engine *engine,
                                                            bool includeResources) const
{
    keel::Array<InstalledPackage> pkgs;
    if (!keel::fs_exists(modulesDir_)) {
        return pkgs;
    }

    keel::discard(keel::fs_read_dir(modulesDir_, [&](const keel::DirEntry &entry) {
        if (!entry.is_dir || entry.name.empty() || entry.name[0u] == '.') {
            return true;
        }
        const keel::String pkgRoot = keel::String::from(entry.full_path);
        const keel::String mfPath = keel::path_join(pkgRoot, "manifest.json");
        keel::String libPath = locateSharedLibrary(pkgRoot, entry.name);

        detail::PackageManifest mf;
        bool hasValidMf = false;
        if (auto mfText = keel::fs_read_text(mfPath); mfText.is_ok()) {
            if (auto parsed = detail::parsePackageManifest(mfText.value().as_ref()); parsed.is_ok()) {
                mf = keel::move(parsed.value());
                hasValidMf = true;
            }
        }

        if (libPath.empty() && !hasValidMf) {
            return true;
        }
        if (!includeResources && hasValidMf && mf.kind == PackageKind::Resource) {
            return true;
        }

        InstalledPackage p;
        p.name = hasValidMf ? mf.name.clone() : keel::String::from(entry.name);
        p.rootDir = pkgRoot.clone();
        p.libraryPath = keel::move(libPath);
        p.kind = hasValidMf ? mf.kind : PackageKind::Package;
        p.description = mf.description.clone();
        p.platform = mf.platform.empty() ? keel::String::from("any") : mf.platform.clone();
        p.version = !mf.resolvedVersion.empty() ? mf.resolvedVersion.clone() : mf.version.clone();
        p.ref = mf.ref.clone();
        p.commit = mf.commit.clone();
        p.gitUrl = mf.gitUrl.clone();

        const keel::String srcDir = keel::path_join(pkgRoot, "src");
        p.hasScripts = keel::fs_is_dir(srcDir);
        if (!p.hasScripts && hasValidMf) {
            for (keel::usize i = 0u; i < mf.paths.size(); ++i) {
                if (keel::fs_is_dir(keel::path_join(pkgRoot, mf.paths[i].as_ref()))) {
                    p.hasScripts = true;
                    break;
                }
            }
        }
        p.hasExamples = keel::fs_is_dir(keel::path_join(pkgRoot, "examples"));
        p.hasDocs = keel::fs_is_dir(keel::path_join(pkgRoot, "docs"));

        if (engine != nullptr) {
            if (!p.libraryPath.empty() && engine->pluginLoader().isLoaded(p.libraryPath)) {
                p.isLoaded = true;
            } else {
                const keel::String staticKey = keel::format("numkit_{}", p.name);
                if (engine->pluginLoader().isLoaded(staticKey) ||
                    engine->pluginLoader().isLoaded(p.name.as_ref())) {
                    p.isLoaded = true;
                }
            }
            if (!p.isLoaded && p.hasScripts) {
                if (mf.paths.empty()) {
                    p.isLoaded = engineHasPathDir(engine, srcDir.as_ref());
                } else {
                    for (keel::usize i = 0u; i < mf.paths.size(); ++i) {
                        if (engineHasPathDir(engine, keel::path_join(pkgRoot, mf.paths[i].as_ref()))) {
                            p.isLoaded = true;
                            break;
                        }
                    }
                }
            }
        }

        pkgs.push_back(keel::move(p));
        return true;
    }));

    keel::sort(pkgs.begin(), pkgs.end(), [](const InstalledPackage &a, const InstalledPackage &b) {
        return a.name < b.name;
    });
    return pkgs;
}

keel::i32 PackageManager::list(keel::String &out, bool includeResources) const
{
    const auto pkgs = scanInstalled(nullptr, includeResources);
    keel::format_into(out, "Installed NumKit packages ({}):\n", modulesDir_);
    if (pkgs.empty()) {
        out.append("  (no packages installed — run 'numkit pkg avail' to see available packages)\n");
        return 0;
    }

    keel::format_into(out, "  {:<18}{:<14}{:<14}{:<12}LOCATION\n",
                      "PACKAGE", "VERSION", "PLATFORM", "STATUS");
    out.append("  ----------------  ------------  ------------  ----------  -----------------------------------\n");

    for (keel::usize i = 0u; i < pkgs.size(); ++i) {
        const InstalledPackage &p = pkgs[i];
        const keel::StringRef ver = p.version.empty() ? keel::StringRef("-") : p.version.as_ref();
        const keel::StringRef plat = p.platform.empty() ? keel::StringRef("any") : p.platform.as_ref();
        const keel::StringRef loc = !p.libraryPath.empty() ? p.libraryPath.as_ref() : p.rootDir.as_ref();
        keel::format_into(out, "  {:<18}{:<14}{:<14}{:<12}{}\n",
                          p.name,
                          ver,
                          plat,
                          p.isLoaded ? "Loaded" : "Installed",
                          loc);
    }
    return 0;
}

keel::i32 PackageManager::list(bool includeResources) const
{
    keel::String buf;
    const keel::i32 rc = list(buf, includeResources);
    if (!buf.empty()) {
        keel::print(buf);
    }
    return rc;
}

keel::i32 PackageManager::avail(keel::String &out, const Engine *engine) const
{
    const auto catalog = queryCatalog(engine, /*includeResources=*/false);
    keel::format_into(out, "Available NumKit Packages (platform: {}):\n", currentPlatformTag());
    keel::format_into(out, "  {:<18}{:<14}{:<22}DESCRIPTION\n", "PACKAGE", "PLATFORM", "STATUS");
    out.append("  ----------------  ------------  --------------------  ------------------------------------------------\n");

    for (keel::usize i = 0u; i < catalog.size(); ++i) {
        const CatalogPackageInfo &c = catalog[i];
        keel::String status;
        if (c.isLoaded) {
            status = keel::String::from("Loaded");
        } else if (c.isInstalled || c.isStaticBuiltin) {
            const keel::StringRef v = !c.installedVersion.empty() ? c.installedVersion.as_ref() : c.version.as_ref();
            status = v.empty() ? keel::String::from("Installed") : keel::format("Installed ({})", v);
        } else if (!c.version.empty()) {
            status = keel::format("Available ({})", c.version);
        } else {
            status = keel::String::from("Available");
        }
        const keel::StringRef plat = c.platform.empty() ? currentPlatformTag() : c.platform.as_ref();
        keel::format_into(out, "  {:<18}{:<14}{:<22}{}\n",
                          c.name, plat, status, c.description);
    }
    out.append("\nInstall a package:  pkg install <name>   (or local .nkpkg / URL)\n"
               "Load into session:  pkg load <name>\n");
    return 0;
}

keel::i32 PackageManager::avail(const Engine *engine) const
{
    keel::String buf;
    const keel::i32 rc = avail(buf, engine);
    if (!buf.empty()) {
        keel::print(buf);
    }
    return rc;
}

} // namespace numkit::pkg
