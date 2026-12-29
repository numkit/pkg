/// @file pkg.hpp
/// @defgroup group_pkg NumKit Package Manager
/// @brief Unified `.nkpkg` archive & source package manager for Desktop, WebAssembly, and cmdeck.
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/ref.h>
#include <keel/result.h>
#include <keel/string.h>

#ifndef NUMKIT_PKG_API
#  if defined(_WIN32) || defined(__CYGWIN__)
#    if defined(NUMKIT_PKG_EXPORTS)
#      define NUMKIT_PKG_API __declspec(dllexport)
#    elif defined(NUMKIT_PKG_STATIC)
#      define NUMKIT_PKG_API
#    else
#      define NUMKIT_PKG_API __declspec(dllimport)
#    endif
#  else
#    if defined(__GNUC__) && __GNUC__ >= 4
#      define NUMKIT_PKG_API __attribute__((visibility("default")))
#    else
#      define NUMKIT_PKG_API
#    endif
#  endif
#endif

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::pkg {

/// @addtogroup group_pkg
/// @{

enum class PackageKind : keel::u8 {
    Package = 0u,
    Resource = 1u,
};

struct NUMKIT_PKG_API OfficialPackageInfo {
    keel::String name;
    keel::String description;
};

struct NUMKIT_PKG_API PackageTarget {
    keel::String raw;
    keel::String name;
    keel::String gitUrl;
    keel::String tagOrBranch;
    bool isLocal = false;
    bool isArchive = false;
    bool isUrl = false;
    bool isOfficial = false;
    keel::String localPath;
};

struct NUMKIT_PKG_API InstalledPackage {
    keel::String name;
    keel::String libraryPath;
    keel::String rootDir;
    keel::String version;
    keel::String description;
    keel::String platform;
    keel::String ref;
    keel::String commit;
    keel::String gitUrl;
    PackageKind kind = PackageKind::Package;
    bool hasScripts = false;
    bool hasExamples = false;
    bool hasDocs = false;
    bool isLoaded = false;
};

struct NUMKIT_PKG_API ExampleEntry {
    keel::String packageName;
    keel::String domain;
    keel::String relPath;
    keel::String title;
    keel::u64 archiveBytes = 0u;
    bool isInstalled = false;
};

struct NUMKIT_PKG_API CatalogPackageInfo {
    keel::String name;
    keel::String version;
    keel::String installedVersion;
    keel::String description;
    keel::String author;
    keel::String license;
    keel::String readme;
    keel::String platform;
    keel::String downloadUrl;
    keel::String sha256;
    keel::u64 archiveBytes = 0u;
    PackageKind kind = PackageKind::Package;
    bool isOfficial = false;
    bool isInstalled = false;
    bool isLoaded = false;
    bool isStaticBuiltin = false;
};

class NUMKIT_PKG_API PackageManager {
public:
    explicit PackageManager(keel::StringRef modulesDir = "");

    static keel::StringRef currentPlatformTag() noexcept;
    static bool isCompatiblePlatform(keel::StringRef pkgPlatform,
                                     keel::StringRef hostPlatform = currentPlatformTag()) noexcept;
    static keel::u64 mutationGeneration() noexcept;

    static const keel::Array<OfficialPackageInfo> &officialCatalog();
    static bool isOfficialPackageName(keel::StringRef name);
    static PackageTarget resolveTarget(keel::StringRef input);
    keel::String resolveRemoteRef(const PackageTarget &target, bool forceHead = false) const;

    void setRegistryUrl(keel::StringRef urlOrPath);
    const keel::String &registryUrl() const noexcept { return registryUrl_; }

    keel::Result<keel::String> pack(keel::StringRef sourceDir,
                                    keel::StringRef outArchivePath = {},
                                    keel::StringRef platformOverride = {}) const;

    keel::i32 install(keel::StringRef target, bool verbose = true, bool forceHead = false);
    keel::i32 installFromSource(keel::StringRef target, bool verbose = true, bool forceHead = false);
    keel::i32 installMany(keel::ArrayRef<keel::String> targets, bool installAll = false,
                          bool verbose = true, bool forceHead = false, bool forceSource = false);
    keel::i32 update(keel::ArrayRef<keel::String> names = {}, bool verbose = true, bool forceHead = false);
    keel::i32 list(keel::String &out, bool includeResources = false) const;
    keel::i32 list(bool includeResources = false) const;
    keel::i32 avail(keel::String &out, const Engine *engine = nullptr) const;
    keel::i32 avail(const Engine *engine = nullptr) const;
    keel::i32 build(keel::StringRef dir = ".", bool verbose = true);
    keel::i32 remove(keel::StringRef name, Engine *engine = nullptr);
    keel::i32 load(keel::StringRef name, Engine &engine, keel::StringRef targetNamespace = "");

    void restoreAutoloadPackages(Engine &engine) const;
    keel::Array<CatalogPackageInfo> queryCatalog(const Engine *engine = nullptr,
                                                 bool includeResources = false) const;
    keel::Array<ExampleEntry> queryExamples(const Engine *engine = nullptr) const;
    keel::Result<keel::String> openExample(keel::StringRef packageName, keel::StringRef relExamplePath,
                                           keel::StringRef workspaceRoot, Engine *engine = nullptr);
    bool resolveLazyHelp(Engine &engine, keel::StringRef query);

    const keel::String &modulesDir() const noexcept { return modulesDir_; }
    const keel::String &cacheDir() const noexcept { return cacheDir_; }
    keel::Array<InstalledPackage> scanInstalled(const Engine *engine = nullptr,
                                                bool includeResources = false) const;

private:
    keel::String modulesDir_;
    keel::String cacheDir_;
    keel::String registryUrl_;

    keel::String locateSharedLibrary(keel::StringRef buildDir, keel::StringRef name) const;
    keel::String readCoreVersionRef() const;
    keel::i32 installWithVisited(keel::StringRef target, bool verbose, bool forceHead,
                                 bool forceSource, keel::Array<keel::String> &visiting);
};

NUMKIT_PKG_API void install(Engine &engine);

/// @}

} // namespace numkit::pkg
