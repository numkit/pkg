// src/pkg_ops.cpp
//
// Package lifecycle operations: install, update, build, remove, load, list, avail.

#include "pkg_internal.hpp"

#include <keel/exception.h>
#include <keel/small_array.h>
#include <keel/array.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>

namespace numkit::pkg {

namespace {

keel::String queryRemoteRefCommit(keel::StringRef gitPath, keel::StringRef gitUrl,
                                  keel::StringRef ref)
{
    if (gitUrl.empty() || gitUrl[0] == '-' || ref.empty() || ref[0] == '-'
        || detail::hasControlChars(gitUrl) || detail::hasControlChars(ref)
        || detail::hasControlChars(gitPath))
        return {};
    const keel::StringRef argv[] = {gitPath, "ls-remote", "--", gitUrl, ref};
    auto res = detail::runArgv(argv);
    if (!res.ok() || res.output.empty()) return {};
    keel::StringRef s = detail::trimRef(res.output.as_ref());
    keel::usize end = 0;
    while (end < s.size() && !keel::is_ascii_space(s[end]))
        ++end;
    if (end >= 7) {
        return keel::String::from(s.substr(0, 7));
    }
    return {};
}

} // namespace

keel::i32 PackageManager::install(keel::StringRef targetInput, bool verbose, bool forceHead)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    auto cmakeTool = sys::findCMake();
    if (!cmakeTool.found) {
        keel::eprint("Error: CMake not found in PATH or standard installation directories.\n");
        return 1;
    }

    PackageTarget target = resolveTarget(targetInput);
    if (!detail::isValidPackageName(target.name)) {
        keel::eprint("Error: Invalid package name '{}'.\n", target.name);
        return 1;
    }
    if (detail::hasControlChars(target.gitUrl) || detail::hasControlChars(target.tagOrBranch)
        || detail::hasControlChars(target.localPath)) {
        keel::eprint("Error: Package target contains invalid control characters.\n");
        return 1;
    }

    if (!target.isLocal) {
        if (target.gitUrl.empty() || target.gitUrl[0] == '-') {
            keel::eprint("Error: Invalid git URL '{}'.\n", target.gitUrl);
            return 1;
        }
        auto gitTool = sys::findGit();
        if (!gitTool.found) {
            keel::eprint("Error: 'git' command is not available in PATH.\n");
            return 1;
        }
    }

    keel::String sourceDir;
    keel::String resolvedRef = keel::String::from("local");
    keel::String shortSha = keel::String::from("local");
    keel::String versionLabel = keel::String::from("local");

    if (target.isLocal) {
        sourceDir = target.localPath.clone();
        if (verbose) {
            keel::print("Installing package '{}' from local directory: {}\n", target.name, sourceDir);
        }
    } else {
        auto gitTool = sys::findGit();
        resolvedRef = resolveRemoteRef(target, forceHead);
        if (resolvedRef.empty() || resolvedRef[0] == '-' || detail::hasControlChars(resolvedRef)) {
            keel::eprint("Error: Invalid git ref '{}'.\n", resolvedRef);
            return 1;
        }
        if (verbose) {
            keel::print("Installing package '{}' (ref: {})...\n", target.name, resolvedRef);
        }

        sourceDir = keel::path_join(cacheDir_, target.name);
        if (keel::fs_exists(sourceDir)) {
            if (verbose) {
                keel::print("Fetching {} from {}...\n", resolvedRef, target.gitUrl);
            }
            const keel::StringRef fetchArgv[] = {
                gitTool.path.as_ref(), "-C", sourceDir.as_ref(),
                "fetch", "--depth", "1", "origin", "--", resolvedRef.as_ref()
            };
            auto fetchRes = detail::runArgv(fetchArgv);
            bool switched = false;
            if (fetchRes.ok()) {
                const keel::StringRef coArgv[] = {
                    gitTool.path.as_ref(), "-C", sourceDir.as_ref(),
                    "checkout", "--force", "FETCH_HEAD"
                };
                switched = detail::runArgv(coArgv).ok();
            }
            if (!switched) {
                if (verbose) {
                    keel::print("Cache switch failed, cloning fresh...\n");
                }
                if (keel::fs_is_strict_subpath(cacheDir_, sourceDir))
                    keel::discard(keel::fs_remove_all(sourceDir));
            }
        }

        if (!keel::fs_exists(sourceDir)) {
            keel::SmallArray<keel::StringRef, 12> cloneArgv;
            cloneArgv.push_back(gitTool.path.as_ref());
            cloneArgv.push_back("clone");
            cloneArgv.push_back("--depth");
            cloneArgv.push_back("1");
            if (!resolvedRef.empty() && resolvedRef != "HEAD") {
                cloneArgv.push_back("--branch");
                cloneArgv.push_back(resolvedRef.as_ref());
            }
            cloneArgv.push_back("--");
            cloneArgv.push_back(target.gitUrl.as_ref());
            cloneArgv.push_back(sourceDir.as_ref());

            if (verbose) {
                keel::print("Cloning {} ({})...\n", target.gitUrl, resolvedRef);
            }
            auto cloneRes = detail::runArgv(cloneArgv.as_ref());
            if (!cloneRes.ok()) {
                keel::eprint("Error cloning repository from {}:\n{}\n", target.gitUrl, cloneRes.output);
                return 1;
            }
        }

        const keel::StringRef revArgv[] = {
            gitTool.path.as_ref(), "-C", sourceDir.as_ref(), "rev-parse", "--short", "HEAD"
        };
        auto revRes = detail::runArgv(revArgv);
        if (revRes.ok()) {
            shortSha = keel::String::from(detail::trimRef(revRes.output.as_ref()));
        }
        if (!resolvedRef.empty() && (resolvedRef[0] == 'v' || resolvedRef[0] == 'V')) {
            versionLabel = resolvedRef.clone();
        } else if (!shortSha.empty() && shortSha != "local") {
            versionLabel = keel::format("{}@{}", resolvedRef, shortSha);
        } else {
            versionLabel = resolvedRef.clone();
        }
    }

    // Configure CMake build.
    keel::String buildDir = keel::path_join(sourceDir, "build");
    keel::Array<keel::String> cfgArgs;
    cfgArgs.push_back(cmakeTool.path.clone());
    cfgArgs.push_back(keel::String::from("-B"));
    cfgArgs.push_back(buildDir.clone());
    cfgArgs.push_back(keel::String::from("-S"));
    cfgArgs.push_back(sourceDir.clone());
    cfgArgs.push_back(keel::String::from("-DCMAKE_BUILD_TYPE=Release"));
    detail::appendCmakeToolchainArgs(buildDir, cfgArgs);
    if (verbose) {
        keel::print("Configuring CMake project...\n");
    }
    auto cfgRes = detail::runArgvOwned(cfgArgs.as_ref());
    if (!cfgRes.ok()) {
        keel::eprint("CMake configuration failed:\n{}\n", cfgRes.output);
        return 1;
    }

    // Build project.
    const keel::StringRef buildArgv[] = {
        cmakeTool.path.as_ref(), "--build", buildDir.as_ref(), "--config", "Release", "--parallel"
    };
    if (verbose) {
        keel::print("Building shared module...\n");
    }
    auto buildRes = detail::runArgv(buildArgv);
    if (!buildRes.ok()) {
        keel::eprint("CMake build failed:\n{}\n", buildRes.output);
        return 1;
    }

    // Locate built shared library.
    keel::String libPath = locateSharedLibrary(buildDir, target.name);
    if (libPath.empty()) {
        keel::eprint("Error: Could not locate built module library in {}\n", buildDir);
        return 1;
    }

    // Copy to modules directory.
    keel::String destDir = keel::path_join(modulesDir_, target.name);
    keel::discard(keel::fs_create_dirs(destDir));

    keel::String libFilename = keel::String::from(keel::path_basename(libPath));
    keel::String destLib = keel::path_join(destDir, libFilename);
    keel::Error copyErr = keel::fs_copy_file(libPath, destLib);
    if (copyErr.is_err()) {
        keel::eprint("Error copying module library to {}\n", destLib);
        return 1;
    }

    // Write manifest.json with version/ref/commit metadata while preserving exports.
    keel::String srcManifest = keel::path_join(sourceDir, "manifest.json");
    keel::String manifestPath = keel::path_join(destDir, "manifest.json");
    detail::writeManifestWithMetadata(srcManifest, manifestPath, target.name,
                                      libFilename,
                                      versionLabel, resolvedRef, shortSha, target.gitUrl);

    keel::print("Package 'numkit-{}' ({}) successfully installed to:\n  {}\n",
                target.name, versionLabel, destDir);
    return 0;
}

keel::i32 PackageManager::installMany(keel::ArrayRef<keel::String> targets, bool installAll,
                                      bool verbose, bool forceHead)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    keel::Array<keel::String> listToInstall;
    if (installAll) {
        listToInstall.reserve(officialCatalog().size());
        for (const auto &info : officialCatalog()) {
            listToInstall.push_back(info.name.clone());
        }
    } else {
        listToInstall.reserve(targets.size());
        for (const auto &t : targets) {
            listToInstall.push_back(t.clone());
        }
    }
    if (listToInstall.empty()) {
        keel::eprint("Error: 'pkg install' requires at least one package name or '--all'.\n");
        return 1;
    }

    keel::i32 failures = 0;
    for (keel::usize i = 0; i < listToInstall.size(); ++i) {
        if (listToInstall.size() > 1 && verbose) {
            keel::print("\n[{}/{}] ", i + 1, listToInstall.size());
        }
        if (install(listToInstall[i], verbose, forceHead) != 0) {
            ++failures;
        }
    }

    if (listToInstall.size() > 1) {
        keel::print("\nSummary: {}/{} package(s) installed successfully.\n",
                    listToInstall.size() - keel::as<keel::usize>(failures),
                    listToInstall.size());
    }
    return failures == 0 ? 0 : 1;
}

keel::i32 PackageManager::update(keel::ArrayRef<keel::String> names, bool verbose, bool forceHead)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    auto installed = scanInstalled();
    if (installed.empty()) {
        keel::print("No NumKit packages are currently installed.\n");
        return 0;
    }

    keel::Array<InstalledPackage> toCheck;
    if (names.empty()) {
        toCheck = keel::move(installed);
    } else {
        for (const auto &rawName : names) {
            keel::StringRef clean = rawName.as_ref();
            if (clean.starts_with("numkit-")) clean = clean.substr(7);
            bool found = false;
            for (const auto &inst : installed) {
                if (inst.name == clean) {
                    toCheck.push_back(detail::cloneInstalledPackage(inst));
                    found = true;
                    break;
                }
            }
            if (!found) {
                keel::eprint("Package '{}' is not installed.\n", rawName);
                return 1;
            }
        }
    }

    auto gitTool = sys::findGit();
    keel::i32 failures = 0;
    keel::i32 updatedCount = 0;

    for (const auto &pkg : toCheck) {
        keel::StringRef targetSpec = pkg.gitUrl.empty() ? pkg.name.as_ref() : pkg.gitUrl.as_ref();
        PackageTarget target = resolveTarget(targetSpec);
        keel::String desiredRef = resolveRemoteRef(target, forceHead);

        if (gitTool.found && !pkg.commit.empty() && pkg.commit != "local") {
            keel::String remoteSha = queryRemoteRefCommit(gitTool.path, target.gitUrl, desiredRef);
            if (!remoteSha.empty() && remoteSha == pkg.commit && desiredRef == pkg.ref) {
                keel::print("Package 'numkit-{}' is already up to date ({}).\n",
                            pkg.name,
                            pkg.version.empty() ? desiredRef.as_ref() : pkg.version.as_ref());
                continue;
            }
        }

        if (install(targetSpec, verbose, forceHead) == 0) {
            ++updatedCount;
        } else {
            ++failures;
        }
    }

    if (updatedCount == 0 && failures == 0) {
        keel::print("All checked packages are up to date.\n");
    }
    return failures == 0 ? 0 : 1;
}

keel::i32 PackageManager::list(keel::String &out) const
{
    auto pkgs = scanInstalled();
    keel::format_into(out, "Installed NumKit packages ({}):\n", modulesDir_);
    if (pkgs.empty()) {
        out.append("  (no packages installed — run 'numkit pkg avail' to see official toolboxes)\n");
        return 0;
    }

    keel::format_into(out, "  {:<18}{:<18}{:<12}PATH\n", "PACKAGE", "VERSION", "STATUS");
    out.append("  ----------------  ----------------  ----------  -----------------------------------\n");

    for (const auto &p : pkgs) {
        keel::StringRef ver = p.version.empty() ? keel::StringRef("-") : p.version.as_ref();
        keel::String fullPkg = keel::format("numkit-{}", p.name);
        keel::format_into(out, "  {:<18}{:<18}{:<12}{}\n",
                          fullPkg,
                          ver,
                          p.isLoaded ? "Loaded" : "Installed",
                          p.libraryPath);
    }
    return 0;
}

keel::i32 PackageManager::list() const
{
    keel::String buf;
    keel::i32 rc = list(buf);
    if (!buf.empty())
        keel::print(buf);
    return rc;
}

keel::i32 PackageManager::avail(keel::String &out, const Engine *engine) const
{
    auto installed = scanInstalled(engine);
    out.append("Official NumKit Toolboxes:\n");
    keel::format_into(out, "  {:<18}{:<26}DESCRIPTION\n", "PACKAGE", "STATUS");
    out.append("  ----------------  ------------------------  ----------------------------------------------------\n");

    for (const auto &info : officialCatalog()) {
        keel::String status = keel::String::from("Available");
        for (const auto &inst : installed) {
            if (inst.name == info.name) {
                if (!inst.version.empty()) {
                    status = keel::format("Installed ({})", inst.version);
                } else {
                    status.assign("Installed");
                }
                break;
            }
        }
        keel::String fullPkg = keel::format("numkit-{}", info.name);
        keel::format_into(out, "  {:<18}{:<26}{}\n", fullPkg, status, info.description);
    }
    out.append("\nInstall a toolbox with:  numkit pkg install <name>\n"
               "Install all toolboxes:   numkit pkg install --all\n");
    return 0;
}

keel::i32 PackageManager::avail(const Engine *engine) const
{
    keel::String buf;
    keel::i32 rc = avail(buf, engine);
    if (!buf.empty())
        keel::print(buf);
    return rc;
}

keel::i32 PackageManager::build(keel::StringRef dir, bool verbose)
{
    auto cmakeTool = sys::findCMake();
    if (!cmakeTool.found) {
        keel::eprint("Error: CMake not found in PATH or standard installation directories.\n");
        return 1;
    }

    if (detail::hasControlChars(dir)) {
        keel::eprint("Error: Directory path contains invalid control characters.\n");
        return 1;
    }

    keel::String buildDir = keel::path_join(dir, "build");
    if (verbose) {
        keel::print("Building module in {}...\n", dir);
    }

    keel::Array<keel::String> cfgArgs;
    cfgArgs.push_back(cmakeTool.path.clone());
    cfgArgs.push_back(keel::String::from("-B"));
    cfgArgs.push_back(buildDir.clone());
    cfgArgs.push_back(keel::String::from("-S"));
    cfgArgs.push_back(keel::String::from(dir));
    cfgArgs.push_back(keel::String::from("-DCMAKE_BUILD_TYPE=Release"));
    detail::appendCmakeToolchainArgs(buildDir, cfgArgs);
    auto cfgRes = detail::runArgvOwned(cfgArgs.as_ref());
    if (!cfgRes.ok()) {
        keel::eprint("CMake configuration failed:\n{}\n", cfgRes.output);
        return 1;
    }

    const keel::StringRef buildArgv[] = {
        cmakeTool.path.as_ref(), "--build", buildDir.as_ref(), "--config", "Release", "--parallel"
    };
    auto buildRes = detail::runArgv(buildArgv);
    if (!buildRes.ok()) {
        keel::eprint("CMake build failed:\n{}\n", buildRes.output);
        return 1;
    }

    if (verbose) {
        keel::print("Build finished successfully.\n");
    }
    return 0;
}

keel::i32 PackageManager::remove(keel::StringRef nameInput)
{
    detail::PkgLockGuard pkgLock(modulesDir_);
    if (!pkgLock.ok()) return 1;

    keel::StringRef name = nameInput;
    if (name.starts_with("numkit-")) {
        name = name.substr(7);
    }
    if (!detail::isValidPackageName(name)) {
        keel::eprint("Error: Invalid package name '{}'.\n", nameInput);
        return 1;
    }

    keel::String targetDir = keel::path_join(modulesDir_, name);
    if (!keel::fs_is_strict_subpath(modulesDir_, targetDir)) {
        keel::eprint("Error: Refusing to remove path outside modules directory.\n");
        return 1;
    }
    if (!keel::fs_exists(targetDir)) {
        keel::eprint("Error: Package '{}' is not installed in {}\n", nameInput, modulesDir_);
        return 1;
    }

    keel::Error remErr = keel::fs_remove_all(targetDir);
    if (remErr.is_err()) {
        keel::eprint("Error removing package directory {}\n", targetDir);
        return 1;
    }

    keel::print("Package 'numkit-{}' removed.\n", name);
    return 0;
}

keel::i32 PackageManager::load(keel::StringRef nameInput, Engine &engine, keel::StringRef targetNamespace)
{
    keel::StringRef name = nameInput;
    if (name.starts_with("numkit-")) {
        name = name.substr(7);
    }
    if (!detail::isValidPackageName(name)) {
        keel::eprint("Error: Invalid package name '{}'.\n", nameInput);
        return 1;
    }

    keel::String targetDir = keel::path_join(modulesDir_, name);
    keel::String libPath = locateSharedLibrary(targetDir, name);
    if (libPath.empty()) {
        libPath = engine.pluginLoader().findPackageLibrary(name);
    }
    if (libPath.empty()) {
        keel::eprint("Error: Module library for package '{}' not found in {}\n", nameInput, targetDir);
        return 1;
    }

    try {
        engine.pluginLoader().loadModule(libPath, targetNamespace);
        if (!targetNamespace.empty()) {
            keel::print("Package 'numkit-{}' loaded into namespace '{}'.\n", name, targetNamespace);
        } else {
            keel::print("Package 'numkit-{}' loaded successfully.\n", name);
        }
        return 0;
    } catch (const keel::Exception &e) {
        keel::eprint("Error loading module '{}': {}\n", name, e.what());
        return 1;
    } catch (...) {
        keel::eprint("Error loading module '{}': unknown error\n", name);
        return 1;
    }
}

} // namespace numkit::pkg
