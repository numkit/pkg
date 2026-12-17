// src/pkg_internal.hpp
//
// Shared internal helpers for numkit_pkg.
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/format.h>
#include <keel/fs.h>
#include <keel/io.h>
#include <keel/process.h>
#include <keel/ref.h>
#include <keel/string.h>
#include <keel/utf8.h>
#include <numkit/pkg.hpp>
#include <numkit/sys/env.hpp>
#include <numkit/sys/plugin.hpp>
#include <numkit/sys/process.hpp>
#include <numkit/sys/toolchain.hpp>

namespace numkit::pkg::detail {

inline keel::StringRef trimRef(keel::StringRef s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s = s.substr(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s = s.substr(0, s.size() - 1);
    return s;
}

inline keel::usize findFirstOf(keel::StringRef s, keel::StringRef chars)
{
    for (keel::usize i = 0; i < s.size(); ++i) {
        if (chars.contains(s[i]))
            return i;
    }
    return keel::kInvalidIndex;
}

inline keel::usize findLastOf(keel::StringRef s, keel::StringRef chars)
{
    for (keel::usize i = s.size(); i > 0; --i) {
        if (chars.contains(s[i - 1]))
            return i - 1;
    }
    return keel::kInvalidIndex;
}

inline InstalledPackage cloneInstalledPackage(const InstalledPackage &p)
{
    InstalledPackage cp;
    cp.name = p.name.clone();
    cp.libraryPath = p.libraryPath.clone();
    cp.version = p.version.clone();
    cp.ref = p.ref.clone();
    cp.commit = p.commit.clone();
    cp.gitUrl = p.gitUrl.clone();
    cp.isLoaded = p.isLoaded;
    return cp;
}

inline keel::String getUserHomeDir()
{
    auto home = keel::fs_home_dir();
    return (home.is_ok() && !home->empty()) ? keel::move(*home) : keel::String::from(".");
}

inline bool hasInstalledSdkConfig(keel::StringRef prefix)
{
    if (prefix.empty()) return false;
    return keel::fs_exists(keel::path_join(keel::path_join(prefix, "lib", "cmake", "numkitSdk"),
                                           "numkitSdkConfig.cmake"))
        || keel::fs_exists(keel::path_join(keel::path_join(prefix, "lib64", "cmake", "numkitSdk"),
                                           "numkitSdkConfig.cmake"));
}

inline keel::String getNumkitPrefix()
{
    keel::String custom = sys::envGet("NUMKIT_PREFIX");
    if (!custom.empty()) return keel::path_normalize(custom);
    if (auto exeDir = keel::fs_exe_dir(); exeDir.is_ok() && !exeDir->empty()) {
        keel::String exePrefix = keel::path_normalize(keel::path_join(*exeDir, ".."));
        if (hasInstalledSdkConfig(exePrefix)) {
            return exePrefix;
        }
    }
    return keel::path_join(getUserHomeDir(), ".numkit");
}

// Reentrant per-prefix cross-process lock guarding mutating pkg commands
// (installMany / update may call install() recursively on the same thread).
class PkgLockGuard {
public:
    explicit PkgLockGuard(keel::StringRef modulesDir)
    {
        if (depth_ > 0) {
            ++depth_;
            acquired_ = true;
            return;
        }
        keel::String key = keel::format("numkit-pkg:{}", modulesDir);
        auto res = keel::ProcessLock::try_acquire(key, keel::LockScope::User);
        if (res.is_ok()) {
            lock_ = keel::move(*res);
            ++depth_;
            acquired_ = true;
            return;
        }
        if (res.error().code == keel::ErrorCode::AlreadyExists) {
            keel::eprint("Error: Another 'numkit pkg' operation is already in progress for '{}'.\n",
                         modulesDir);
            acquired_ = false;
            return;
        }
        // Fallback: if the OS environment cannot create lock files (e.g., restricted sandbox),
        // do not block the user's package operation.
        ++depth_;
        acquired_ = true;
    }

    ~PkgLockGuard()
    {
        if (acquired_) {
            --depth_;
            lock_.release();
        }
    }

    PkgLockGuard(const PkgLockGuard &) = delete;
    PkgLockGuard &operator=(const PkgLockGuard &) = delete;

    bool ok() const noexcept { return acquired_; }

private:
    keel::ProcessLock lock_;
    bool acquired_ = false;
    static inline thread_local keel::u32 depth_ = 0;
};

inline bool hasControlChars(keel::StringRef s)
{
    for (char chRaw : s) {
        keel::u8 ch = keel::as<keel::u8>(chRaw);
        if (ch < 0x20 || ch == 0x7F)
            return true;
    }
    return false;
}

inline bool isValidPackageName(keel::StringRef name)
{
    if (name.empty() || name == "." || name == ".." || name[0] == '-')
        return false;
    for (char chRaw : name) {
        keel::u8 ch = keel::as<keel::u8>(chRaw);
        if (!(keel::is_ascii_alnum(ch) || ch == '_' || ch == '-' || ch == '.'))
            return false;
    }
    return true;
}

inline void appendCmakeToolchainArgs(keel::StringRef buildDir, keel::Array<keel::String> &args)
{
    const keel::String prefix = getNumkitPrefix();
    const bool hasInstalledSdk = hasInstalledSdkConfig(prefix);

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

    auto compilers = sys::findAllCxxCompilers();
    bool hasNativeCompiler = false;
    for (const auto &c : compilers) {
        if (c.name != "zig c++") {
            hasNativeCompiler = true;
            break;
        }
    }

    bool forceZig = (sys::envGet("NUMKIT_USE_ZIG") == "1");
    if (!hasNativeCompiler || forceZig) {
        auto zig = sys::findZig();
        auto ninja = sys::findNinja();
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

inline sys::ProcessResult runArgv(keel::ArrayRef<keel::StringRef> argv)
{
    sys::ProcessResult out;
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

inline sys::ProcessResult runArgvOwned(keel::ArrayRef<keel::String> ownedArgs)
{
    keel::Array<keel::StringRef> refs;
    refs.reserve(ownedArgs.size());
    for (const auto &a : ownedArgs) refs.push_back(a.as_ref());
    return runArgv(refs.as_ref());
}

inline void writeManifestWithMetadata(keel::StringRef srcManifest, keel::StringRef destManifest,
                                      keel::StringRef pkgName, keel::StringRef libFilename,
                                      keel::StringRef versionStr, keel::StringRef refStr,
                                      keel::StringRef commitSha, keel::StringRef gitUrl)
{
    keel::String content;
    if (keel::fs_exists(srcManifest)) {
        auto readRes = keel::fs_read_text(srcManifest);
        if (readRes.is_ok()) {
            content = keel::move(readRes.value());
        }
    }

    if (!content.empty()) {
        // Strip existing injected metadata fields if re-generating from an already annotated manifest.
        keel::usize firstBrace = content.find('{');
        if (firstBrace != keel::kInvalidIndex) {
            keel::String patched = keel::format(
                "{}{{\n"
                "  \"abi_version\": {},\n"
                "  \"resolved_version\": \"{}\",\n"
                "  \"ref\": \"{}\",\n"
                "  \"commit\": \"{}\",\n"
                "  \"git_url\": \"{}\",{}",
                content.substr(0, firstBrace),
                keel::u32{NUMKIT_PLUGIN_ABI_VERSION},
                versionStr,
                refStr,
                commitSha,
                gitUrl,
                content.substr(firstBrace + 1));
            keel::discard(keel::fs_write_text(destManifest, patched));
            return;
        }
    }

    keel::String mf = keel::format(
        "{{\n"
        "  \"name\": \"{}\",\n"
        "  \"library\": \"{}\",\n"
        "  \"abi_version\": {},\n"
        "  \"resolved_version\": \"{}\",\n"
        "  \"ref\": \"{}\",\n"
        "  \"commit\": \"{}\",\n"
        "  \"git_url\": \"{}\"\n"
        "}}\n",
        pkgName, libFilename, keel::u32{NUMKIT_PLUGIN_ABI_VERSION}, versionStr, refStr, commitSha, gitUrl);
    keel::discard(keel::fs_write_text(destManifest, mf));
}

} // namespace numkit::pkg::detail
