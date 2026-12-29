// SPDX-License-Identifier: 0BSD
// src/archive_codec.hpp — Freestanding-clean `.nkpkg` ZIP + SHA-256 codec (zero exceptions/RTTI).
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/error.h>
#include <keel/ref.h>
#include <keel/result.h>
#include <keel/string.h>

namespace numkit::pkg::detail {

struct ArchiveLimits {
    keel::usize maxArchiveBytes = 64u * 1024u * 1024u;
    keel::u64 maxTotalUncompressedBytes = 128ULL * 1024ULL * 1024ULL;
    keel::usize maxSingleEntryBytes = 64u * 1024u * 1024u;
    keel::usize maxEntries = 4096u;
};

struct PackEntrySpec {
    keel::String archivePath; // Forward-slash relative path inside .nkpkg (e.g. "src/foo.m")
    keel::String localPath;   // Optional file on disk (used when inlineBytes is empty and !hasInlineBytes)
    keel::Array<keel::u8> inlineBytes;
    bool hasInlineBytes = false;
};

[[nodiscard]] keel::String computeSha256Hex(keel::ByteRef data);
[[nodiscard]] bool verifySha256Hex(keel::ByteRef data, keel::StringRef expectedHex) noexcept;
[[nodiscard]] keel::String parseSha256SidecarText(keel::StringRef text);

[[nodiscard]] keel::Result<keel::Array<keel::u8>> buildArchiveBytes(
    keel::ArrayRef<PackEntrySpec> entries
);

[[nodiscard]] keel::Result<keel::String> writeArchiveWithSha256(
    keel::ArrayRef<PackEntrySpec> entries,
    keel::StringRef outArchivePath,
    keel::String *outSha256Hex = nullptr
);

[[nodiscard]] keel::Result<keel::String> readArchiveManifestJson(
    keel::ByteRef archiveBytes,
    const ArchiveLimits &limits = {}
);

[[nodiscard]] keel::Error extractArchiveAtomically(
    keel::ByteRef archiveBytes,
    keel::StringRef expectedSha256Hex,
    keel::StringRef destDir,
    const ArchiveLimits &limits = {}
);

} // namespace numkit::pkg::detail
