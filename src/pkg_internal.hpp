// SPDX-License-Identifier: 0BSD
// src/pkg_internal.hpp — Shared internal helpers for `numkit_pkg`.
#pragma once

#include "pkg_manifest.hpp"
#include "pkg_platform.hpp"

#include <keel/array.h>
#include <keel/atomic.h>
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

inline keel::Atomic<keel::u64> &pkgMutationCounter() noexcept
{
    static keel::Atomic<keel::u64> counter{1ULL};
    return counter;
}

inline void bumpPkgMutationGeneration() noexcept
{
    pkgMutationCounter().fetch_add(1ULL, keel::MemoryOrder::AcqRel);
}

inline keel::u64 currentPkgMutationGeneration() noexcept
{
    return pkgMutationCounter().load(keel::MemoryOrder::Acquire);
}

inline keel::StringRef trimRef(keel::StringRef s) noexcept
{
    return s.trim();
}

inline keel::usize findFirstOf(keel::StringRef s, keel::StringRef chars) noexcept
{
    for (keel::usize i = 0u; i < s.size(); ++i) {
        if (chars.contains(s[i])) {
            return i;
        }
    }
    return keel::kInvalidIndex;
}

inline keel::usize findLastOf(keel::StringRef s, keel::StringRef chars) noexcept
{
    for (keel::usize i = s.size(); i > 0u; --i) {
        if (chars.contains(s[i - 1u])) {
            return i - 1u;
        }
    }
    return keel::kInvalidIndex;
}

inline InstalledPackage cloneInstalledPackage(const InstalledPackage &p)
{
    InstalledPackage cp;
    cp.name = p.name.clone();
    cp.libraryPath = p.libraryPath.clone();
    cp.rootDir = p.rootDir.clone();
    cp.version = p.version.clone();
    cp.description = p.description.clone();
    cp.platform = p.platform.clone();
    cp.ref = p.ref.clone();
    cp.commit = p.commit.clone();
    cp.gitUrl = p.gitUrl.clone();
    cp.kind = p.kind;
    cp.hasScripts = p.hasScripts;
    cp.hasExamples = p.hasExamples;
    cp.hasDocs = p.hasDocs;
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
    if constexpr (hostIsWebAssembly()) {
        return keel::String::from("/packages");
    }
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

inline keel::String discoverDefaultRegistryLocation(keel::StringRef prefix)
{
    keel::String envUrl = sys::envGet("NUMKIT_REGISTRY_URL");
    if (!envUrl.empty()) {
        return envUrl;
    }
    if constexpr (hostIsWebAssembly()) {
        return keel::String::from("./packages/registry.json");
    }
    if (auto exeDir = keel::fs_exe_dir(); exeDir.is_ok() && !exeDir->empty()) {
        keel::String cand1 = keel::path_normalize(keel::path_join(*exeDir, "packages", "registry.json"));
        if (keel::fs_is_file(cand1.as_ref())) return cand1;
        const keel::String sharePkgs = keel::path_join(*exeDir, "..", "share", "numkit");
        keel::String cand2 = keel::path_normalize(keel::path_join(sharePkgs, "packages", "registry.json"));
        if (keel::fs_is_file(cand2.as_ref())) return cand2;
        keel::String cand3 = keel::path_normalize(keel::path_join(*exeDir, "..", "packages", "registry.json"));
        if (keel::fs_is_file(cand3.as_ref())) return cand3;
    }
    const keel::String prefixShare = keel::path_join(prefix, "share", "numkit");
    keel::String prefixReg = keel::path_normalize(keel::path_join(prefixShare, "packages", "registry.json"));
    if (keel::fs_is_file(prefixReg.as_ref())) {
        return prefixReg;
    }
    if (keel::fs_is_file("packages/registry.json")) {
        auto abs = keel::fs_absolute("packages/registry.json");
        return abs.is_ok() ? keel::move(abs.value()) : keel::String::from("packages/registry.json");
    }
    return {};
}

class PkgLockGuard {
public:
    explicit PkgLockGuard(keel::StringRef modulesDir)
    {
        if constexpr (!hostSupportsToolchainProcesses()) {
            acquired_ = true;
            return;
        }
        if (depth_ > 0u) {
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
        ++depth_;
        acquired_ = true;
    }

    ~PkgLockGuard()
    {
        if constexpr (hostSupportsToolchainProcesses()) {
            if (acquired_ && depth_ > 0u) {
                --depth_;
                if (depth_ == 0u) {
                    lock_.release();
                }
            }
        }
    }

    PkgLockGuard(const PkgLockGuard &) = delete;
    PkgLockGuard &operator=(const PkgLockGuard &) = delete;

    [[nodiscard]] bool ok() const noexcept { return acquired_; }

private:
    keel::ProcessLock lock_;
    bool acquired_ = false;
    static inline thread_local keel::u32 depth_ = 0u;
};

inline bool hasControlChars(keel::StringRef s) noexcept
{
    for (keel::usize i = 0u; i < s.size(); ++i) {
        const keel::u8 ch = keel::as<keel::u8>(s[i]);
        if (ch < 0x20u || ch == 0x7Fu) {
            return true;
        }
    }
    return false;
}

inline bool isValidPackageName(keel::StringRef name) noexcept
{
    return isSafePackageIdentifier(name);
}

inline bool hasArchiveExtension(keel::StringRef pathOrUrl) noexcept
{
    keel::StringRef clean = pathOrUrl.trim();
    const keel::usize qpos = clean.find('?');
    if (qpos != keel::kInvalidIndex) {
        clean = clean.substr(0u, qpos);
    }
    const keel::usize hpos = clean.find('#');
    if (hpos != keel::kInvalidIndex) {
        clean = clean.substr(0u, hpos);
    }
    return keel::ascii_equals_ignore_case(keel::path_extension(clean), ".nkpkg");
}

void registerInstalledPackageDocs(keel::StringRef pkgDir,
                                  const PackageManifest &mf,
                                  Engine &engine);

void recordAutoloadPackage(keel::StringRef modulesDir, keel::StringRef pkgName);
void removeAutoloadPackage(keel::StringRef modulesDir, keel::StringRef pkgName);
keel::Array<keel::String> readAutoloadPackages(keel::StringRef modulesDir);

} // namespace numkit::pkg::detail
