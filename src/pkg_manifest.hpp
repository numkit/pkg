// SPDX-License-Identifier: 0BSD
// src/pkg_manifest.hpp — Unified `.nkpkg` `manifest.json` and `packages/registry.json` schemas.
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/error.h>
#include <keel/result.h>
#include <keel/string.h>
#include <numkit/pkg.hpp>

namespace numkit::pkg::detail {

struct ManifestExampleMeta {
    keel::String path;   // Relative to examples/ (e.g. "audio_waveform_spectrogram.m")
    keel::String title;  // Human-readable title
    keel::String domain; // Optional domain grouping (e.g. "signal", "graphics")
};

struct PackageManifest {
    keel::u32 formatVersion = 1u;
    keel::String name;
    keel::String version;
    keel::String description;
    keel::String author;
    keel::String license;
    keel::String platform{keel::String::from("any")};
    keel::String minNumkitVersion;
    keel::String library;
    keel::String resolvedVersion;
    keel::String ref;
    keel::String commit;
    keel::String gitUrl;
    PackageKind kind = PackageKind::Package;
    keel::Array<keel::String> dependencies;
    keel::Array<keel::String> paths;
    keel::Array<keel::String> exports;
    keel::Array<keel::String> varDeclCommands;
    keel::Array<ManifestExampleMeta> examples;
    keel::Array<keel::String> helpTopics;
};

struct RegistryArtifact {
    keel::String platform;
    keel::String url;
    keel::String sha256;
    keel::u64 bytes = 0ULL;
};

struct RegistryPackageEntry {
    keel::String name;
    keel::String version;
    keel::String description;
    keel::String author;
    keel::String license;
    keel::String domain;
    PackageKind kind = PackageKind::Package;
    keel::Array<keel::String> dependencies;
    keel::Array<RegistryArtifact> artifacts;
    keel::Array<ManifestExampleMeta> examples;
    keel::Array<keel::String> helpTopics;
};

struct PackageRegistry {
    keel::u32 formatVersion = 1u;
    keel::Array<RegistryPackageEntry> packages;
};

[[nodiscard]] bool isSafePackageIdentifier(keel::StringRef name) noexcept;
[[nodiscard]] keel::String normalizePackageName(keel::StringRef raw);
[[nodiscard]] keel::String extractLeadingScriptTitle(keel::StringRef scriptSource,
                                                     keel::StringRef fallbackFileName);

[[nodiscard]] keel::Result<PackageManifest> parsePackageManifest(keel::StringRef jsonText);
[[nodiscard]] keel::String serializePackageManifest(const PackageManifest &mf);

[[nodiscard]] keel::Result<PackageRegistry> parsePackageRegistry(keel::StringRef jsonText);
[[nodiscard]] keel::String serializePackageRegistry(const PackageRegistry &reg);

[[nodiscard]] const RegistryArtifact *selectBestArtifact(
    const RegistryPackageEntry &entry,
    keel::StringRef hostPlatform
) noexcept;

} // namespace numkit::pkg::detail
