// SPDX-License-Identifier: 0BSD
// src/pkg_source_ops.cpp — Desktop-only Git + CMake `--from-source` build & update pipeline.

#include "pkg_internal.hpp"

#include <keel/algo.h>
#include <keel/number.h>
#include <keel/small_array.h>
#include <keel/tuple.h>

namespace numkit::pkg {

namespace {

sys::ProcessResult runProcessArgv(keel::ArrayRef<keel::StringRef> argv)
{
    sys::ProcessResult out;
    if constexpr (!detail::hostSupportsToolchainProcesses()) {
        out.exitCode = -1;
        out.output = keel::String::from("OS process spawning is not supported on this platform.");
        return out;
    } else {
        keel::ProcessOptions opts;
        opts.capture_stdout = true;
        opts.capture_stderr = true;
        opts.merge_stderr = true;
        auto res = keel::process_run(argv, opts);
        if (res.is_ok()) {
            out.exitCode = res->exit_code;
            out.output = keel::move(res->stdout_text);
        } else {
            out.exitCode = -1;
            out.output = keel::String::from(keel::error_message(res.error()));
        }
        return out;
    }
}

[[maybe_unused]] sys::ProcessResult runProcessArgvOwned(keel::ArrayRef<keel::String> ownedArgs)
{
    keel::Array<keel::StringRef> refs;
    refs.reserve(ownedArgs.size());
    for (keel::usize i = 0u; i < ownedArgs.size(); ++i) {
        refs.push_back(ownedArgs[i].as_ref());
    }
    return runProcessArgv(refs.as_ref());
}

[[maybe_unused]] void appendToolchainArgs(keel::StringRef buildDir, keel::Array<keel::String> &args)
{
    const keel::String prefix = detail::getNumkitPrefix();
    const bool hasInstalledSdk = detail::hasInstalledSdkConfig(prefix);

    auto appendCommonFlags = [&]() {
        if (hasInstalledSdk) {
            args.push_back(keel::format("-DCMAKE_PREFIX_PATH={}", prefix));
        }
        args.push_back(keel::String::from("-DNUMKIT_BUILD_TESTS=OFF"));
        args.push_back(keel::String::from("-DNKCAS_BUILD_TESTS=OFF"));
    };

    if (keel::fs_exists(keel::path_join(buildDir, "CMakeCache.txt"))) {
        appendCommonFlags();
        return;
    }

    const auto compilers = sys::findAllCxxCompilers();
    bool hasNativeCompiler = false;
    for (keel::usize i = 0u; i < compilers.size(); ++i) {
        if (compilers[i].name != "zig c++") {
            hasNativeCompiler = true;
            break;
        }
    }

    const bool forceZig = (sys::envGet("NUMKIT_USE_ZIG") == "1");
    if (!hasNativeCompiler || forceZig) {
        const auto zig = sys::findZig();
        const auto ninja = sys::findNinja();
        if (zig.found && ninja.found) {
            args.push_back(keel::String::from("-G"));
            args.push_back(keel::String::from("Ninja"));
            args.push_back(keel::format("-DCMAKE_MAKE_PROGRAM={}", ninja.path));
            args.push_back(keel::format("-DCMAKE_CXX_COMPILER={}", zig.path));
            args.push_back(keel::String::from("-DCMAKE_CXX_COMPILER_ARG1=c++"));
            args.push_back(keel::format("-DCMAKE_C_COMPILER={}", zig.path));
            args.push_back(keel::String::from("-DCMAKE_C_COMPILER_ARG1=cc"));
            appendCommonFlags();
            return;
        }
    }

    appendCommonFlags();
}

struct SourceSemVer {
    keel::i32 major = 0;
    keel::i32 minor = 0;
    keel::i32 patch = 0;
    keel::String raw;

    bool operator<(const SourceSemVer &o) const noexcept
    {
        return keel::tie(major, minor, patch) < keel::tie(o.major, o.minor, o.patch);
    }
};

bool parseSourceSemVer(keel::StringRef tag, SourceSemVer &out)
{
    if (tag.size() < 2u || (tag[0u] != 'v' && tag[0u] != 'V')) return false;
    if (tag.contains('-') || tag.contains('+')) return false;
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

[[maybe_unused]] keel::Array<SourceSemVer> fetchRemoteTags(keel::StringRef gitPath, keel::StringRef gitUrl)
{
    keel::Array<SourceSemVer> tags;
    if (gitUrl.empty() || gitUrl[0u] == '-' || detail::hasControlChars(gitUrl) || detail::hasControlChars(gitPath)) {
        return tags;
    }
    const keel::StringRef argv[] = {gitPath, "ls-remote", "--tags", "--refs", "--", gitUrl};
    const auto res = runProcessArgv(argv);
    if (!res.ok()) return tags;

    const keel::StringRef prefix = "refs/tags/";
    keel::StringRef rem = res.output.as_ref();
    while (!rem.empty()) {
        const keel::usize nl = rem.find('\n');
        const keel::StringRef line = (nl == keel::kInvalidIndex) ? rem : rem.substr(0u, nl);
        rem = (nl == keel::kInvalidIndex) ? keel::StringRef{} : rem.substr(nl + 1u);
        const keel::usize pos = line.find(prefix);
        if (pos == keel::kInvalidIndex) continue;
        const keel::StringRef tag = detail::trimRef(line.substr(pos + prefix.size()));
        SourceSemVer sv;
        if (parseSourceSemVer(tag, sv)) {
            tags.push_back(keel::move(sv));
        }
    }
    keel::sort(tags.begin(), tags.end());
    return tags;
}

[[maybe_unused]] keel::String queryRemoteRefCommit(keel::StringRef gitPath, keel::StringRef gitUrl, keel::StringRef ref)
{
    if (gitUrl.empty() || gitUrl[0u] == '-' || ref.empty() || ref[0u] == '-' ||
        detail::hasControlChars(gitUrl) || detail::hasControlChars(ref) || detail::hasControlChars(gitPath)) {
        return {};
    }
    const keel::StringRef argv[] = {gitPath, "ls-remote", "--", gitUrl, ref};
    const auto res = runProcessArgv(argv);
    if (!res.ok() || res.output.empty()) return {};
    const keel::StringRef s = detail::trimRef(res.output.as_ref());
    keel::usize end = 0u;
    while (end < s.size() && !keel::is_ascii_space(keel::as<keel::u8>(s[end]))) {
        ++end;
    }
    return (end >= 7u) ? keel::String::from(s.substr(0u, 7u)) : keel::String{};
}

} // namespace

keel::String PackageManager::resolveRemoteRef(const PackageTarget &target, bool forceHead) const
{
    if (forceHead || sys::envGet("NUMKIT_HEAD") == "1") {
        return keel::String::from("main");
    }
    if (!target.tagOrBranch.empty()) {
        return target.tagOrBranch.clone();
    }
    if constexpr (!detail::hostSupportsToolchainProcesses()) {
        return keel::String::from("main");
    } else {
        const auto gitTool = sys::findGit();
        if (!gitTool.found) {
            return keel::String::from("main");
        }
        const auto remoteTags = fetchRemoteTags(gitTool.path, target.gitUrl);
        if (remoteTags.empty()) {
            return keel::String::from("main");
        }
        if (target.isOfficial) {
            const keel::String coreRef = readCoreVersionRef();
            if (coreRef == "main") {
                return keel::String::from("main");
            }
            SourceSemVer coreVer;
            if (parseSourceSemVer(coreRef, coreVer)) {
                for (keel::usize i = 0u; i < remoteTags.size(); ++i) {
                    if (remoteTags[i].raw == coreRef) return remoteTags[i].raw.clone();
                }
                for (keel::usize i = remoteTags.size(); i > 0u; --i) {
                    const auto &t = remoteTags[i - 1u];
                    if (t.major == coreVer.major && t.minor == coreVer.minor) {
                        return t.raw.clone();
                    }
                }
            }
        }
        return remoteTags.back().raw.clone();
    }
}

keel::i32 PackageManager::installFromSource(keel::StringRef targetInput, bool verbose, bool forceHead)
{
    if constexpr (!detail::hostSupportsToolchainProcesses()) {
        keel::eprint("Error: Source builds require CMake/Git and are not supported on platform '{}'.\n",
                     currentPlatformTag());
        return 1;
    } else {
        detail::PkgLockGuard pkgLock(modulesDir_);
        if (!pkgLock.ok()) return 1;

        const PackageTarget target = resolveTarget(targetInput);
        if (!detail::isValidPackageName(target.name)) {
            keel::eprint("Error: Invalid package name '{}'.\n", target.name);
            return 1;
        }
        if (detail::hasControlChars(target.gitUrl) || detail::hasControlChars(target.tagOrBranch) ||
            detail::hasControlChars(target.localPath)) {
            keel::eprint("Error: Package target contains invalid control characters.\n");
            return 1;
        }

        const auto cmakeTool = sys::findCMake();
        if (!cmakeTool.found) {
            keel::eprint("Error: CMake not found in PATH (needed for --from-source build of '{}').\n",
                         target.name);
            return 1;
        }

        if (!target.isLocal) {
            if (target.gitUrl.empty() || target.gitUrl[0u] == '-') {
                keel::eprint("Error: Invalid git URL '{}'.\n", target.gitUrl);
                return 1;
            }
            if (!sys::findGit().found) {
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
                keel::print("Building package '{}' from local directory: {}\n", target.name, sourceDir);
            }
        } else {
            const auto gitTool = sys::findGit();
            resolvedRef = resolveRemoteRef(target, forceHead);
            if (resolvedRef.empty() || resolvedRef[0u] == '-' || detail::hasControlChars(resolvedRef)) {
                keel::eprint("Error: Invalid git ref '{}'.\n", resolvedRef);
                return 1;
            }
            if (verbose) {
                keel::print("Installing package '{}' from source (ref: {})...\n", target.name, resolvedRef);
            }
            sourceDir = keel::path_join(cacheDir_, target.name);
            if (keel::fs_exists(sourceDir)) {
                const keel::StringRef fetchArgv[] = {
                    gitTool.path.as_ref(), "-C", sourceDir.as_ref(),
                    "fetch", "--depth", "1", "origin", "--", resolvedRef.as_ref()
                };
                bool switched = false;
                if (runProcessArgv(fetchArgv).ok()) {
                    const keel::StringRef coArgv[] = {
                        gitTool.path.as_ref(), "-C", sourceDir.as_ref(), "checkout", "--force", "FETCH_HEAD"
                    };
                    switched = runProcessArgv(coArgv).ok();
                }
                if (!switched && keel::fs_is_strict_subpath(cacheDir_, sourceDir)) {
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
                const auto cloneRes = runProcessArgv(cloneArgv.as_ref());
                if (!cloneRes.ok()) {
                    keel::eprint("Error cloning repository from {}:\n{}\n", target.gitUrl, cloneRes.output);
                    return 1;
                }
            }
            const keel::StringRef revArgv[] = {
                gitTool.path.as_ref(), "-C", sourceDir.as_ref(), "rev-parse", "--short", "HEAD"
            };
            if (const auto revRes = runProcessArgv(revArgv); revRes.ok()) {
                shortSha = keel::String::from(detail::trimRef(revRes.output.as_ref()));
            }
            if (!resolvedRef.empty() && (resolvedRef[0u] == 'v' || resolvedRef[0u] == 'V')) {
                versionLabel = resolvedRef.clone();
            } else if (!shortSha.empty() && shortSha != "local") {
                versionLabel = keel::format("{}@{}", resolvedRef, shortSha);
            } else {
                versionLabel = resolvedRef.clone();
            }
        }

        const keel::String buildDir = keel::path_join(sourceDir, "build");
        keel::Array<keel::String> cfgArgs;
        cfgArgs.push_back(cmakeTool.path.clone());
        cfgArgs.push_back(keel::String::from("-B"));
        cfgArgs.push_back(buildDir.clone());
        cfgArgs.push_back(keel::String::from("-S"));
        cfgArgs.push_back(sourceDir.clone());
        cfgArgs.push_back(keel::String::from("-DCMAKE_BUILD_TYPE=Release"));
        appendToolchainArgs(buildDir, cfgArgs);
        if (const auto cfgRes = runProcessArgvOwned(cfgArgs.as_ref()); !cfgRes.ok()) {
            keel::eprint("CMake configuration failed:\n{}\n", cfgRes.output);
            return 1;
        }

        const keel::StringRef buildArgv[] = {
            cmakeTool.path.as_ref(), "--build", buildDir.as_ref(), "--config", "Release", "--parallel"
        };
        if (const auto buildRes = runProcessArgv(buildArgv); !buildRes.ok()) {
            keel::eprint("CMake build failed:\n{}\n", buildRes.output);
            return 1;
        }

        const keel::String libPath = locateSharedLibrary(buildDir, target.name);
        if (libPath.empty()) {
            keel::eprint("Error: Could not locate built module library in {}\n", buildDir);
            return 1;
        }

        const keel::String destDir = keel::path_join(modulesDir_, target.name);
        const keel::String destLibDir = keel::path_join(destDir, "lib");
        keel::discard(keel::fs_create_dirs(destLibDir));

        const keel::String libFilename = keel::String::from(keel::path_basename(libPath));
        const keel::String destLib = keel::path_join(destLibDir, libFilename);
        if (keel::fs_copy_file(libPath, destLib).is_err()) {
            keel::eprint("Error copying module library to {}\n", destLib);
            return 1;
        }

        detail::PackageManifest mf;
        mf.name = target.name.clone();
        mf.version = versionLabel.clone();
        mf.platform = keel::String::from(currentPlatformTag());
        mf.library = keel::format("numkit_{}", target.name);
        const keel::String srcManifest = keel::path_join(sourceDir, "manifest.json");
        if (auto srcTxt = keel::fs_read_text(srcManifest); srcTxt.is_ok()) {
            if (auto parsed = detail::parsePackageManifest(srcTxt.value().as_ref()); parsed.is_ok()) {
                mf = keel::move(parsed.value());
            }
        }
        mf.platform = keel::String::from(currentPlatformTag());
        mf.resolvedVersion = versionLabel.clone();
        mf.ref = resolvedRef.clone();
        mf.commit = shortSha.clone();
        mf.gitUrl = target.gitUrl.clone();

        const keel::String destManifest = keel::path_join(destDir, "manifest.json");
        keel::discard(keel::fs_write_text(destManifest, detail::serializePackageManifest(mf)));
        detail::bumpPkgMutationGeneration();

        if (verbose) {
            keel::print("Package '{}' ({}) installed to:\n  {}\n", target.name, versionLabel, destDir);
        }
        return 0;
    }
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
        for (keel::usize i = 0u; i < names.size(); ++i) {
            const keel::String clean = detail::normalizePackageName(names[i].as_ref());
            bool found = false;
            for (keel::usize k = 0u; k < installed.size(); ++k) {
                if (installed[k].name == clean) {
                    toCheck.push_back(detail::cloneInstalledPackage(installed[k]));
                    found = true;
                    break;
                }
            }
            if (!found) {
                keel::eprint("Package '{}' is not installed.\n", names[i]);
                return 1;
            }
        }
    }

    keel::i32 failures = 0;
    keel::i32 updatedCount = 0;
    for (keel::usize i = 0u; i < toCheck.size(); ++i) {
        const InstalledPackage &pkg = toCheck[i];
        const keel::StringRef targetSpec = !pkg.gitUrl.empty() ? pkg.gitUrl.as_ref() : pkg.name.as_ref();
        if constexpr (detail::hostSupportsToolchainProcesses()) {
            const auto gitTool = sys::findGit();
            if (gitTool.found && !pkg.gitUrl.empty() && !pkg.commit.empty() && pkg.commit != "local") {
                const PackageTarget t = resolveTarget(targetSpec);
                const keel::String desiredRef = resolveRemoteRef(t, forceHead);
                const keel::String remoteSha = queryRemoteRefCommit(gitTool.path, t.gitUrl, desiredRef);
                if (!remoteSha.empty() && remoteSha == pkg.commit && desiredRef == pkg.ref) {
                    if (verbose) {
                        keel::print("Package '{}' is already up to date ({}).\n", pkg.name, pkg.version);
                    }
                    continue;
                }
            }
        }
        if (install(pkg.name.as_ref(), verbose, forceHead) == 0) {
            ++updatedCount;
        } else {
            ++failures;
        }
    }
    if (updatedCount == 0 && failures == 0 && verbose) {
        keel::print("All checked packages are up to date.\n");
    }
    return failures == 0 ? 0 : 1;
}

keel::i32 PackageManager::build(keel::StringRef dir, bool verbose)
{
    if constexpr (!detail::hostSupportsToolchainProcesses()) {
        keel::unused(dir, verbose);
        keel::eprint("Error: 'pkg build' requires CMake and is not supported on platform '{}'.\n",
                     currentPlatformTag());
        return 1;
    } else {
        const auto cmakeTool = sys::findCMake();
        if (!cmakeTool.found) {
            keel::eprint("Error: CMake not found in PATH.\n");
            return 1;
        }
        if (detail::hasControlChars(dir)) {
            keel::eprint("Error: Directory path contains invalid control characters.\n");
            return 1;
        }
        const keel::String buildDir = keel::path_join(dir, "build");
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
        appendToolchainArgs(buildDir, cfgArgs);
        if (const auto cfgRes = runProcessArgvOwned(cfgArgs.as_ref()); !cfgRes.ok()) {
            keel::eprint("CMake configuration failed:\n{}\n", cfgRes.output);
            return 1;
        }
        const keel::StringRef buildArgv[] = {
            cmakeTool.path.as_ref(), "--build", buildDir.as_ref(), "--config", "Release", "--parallel"
        };
        if (const auto buildRes = runProcessArgv(buildArgv); !buildRes.ok()) {
            keel::eprint("CMake build failed:\n{}\n", buildRes.output);
            return 1;
        }
        if (verbose) {
            keel::print("Build finished successfully.\n");
        }
        return 0;
    }
}

} // namespace numkit::pkg
