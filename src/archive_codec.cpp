// SPDX-License-Identifier: 0BSD
// src/archive_codec.cpp — Deterministic `.nkpkg` packing, SHA-256 integrity, and atomic extraction.

#include "archive_codec.hpp"
#include "pkg_platform.hpp"

#include <keel/algo.h>
#include <keel/compress/zip.h>
#include <keel/crypto/digest.h>
#include <keel/format.h>
#include <keel/fs.h>

namespace numkit::pkg::detail {

namespace {

constexpr char kHexDigits[16] = {
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'
};

[[nodiscard]] char toLowerHexChar(char c) noexcept
{
    if (c >= 'A' && c <= 'F') {
        return keel::as<char>(c - 'A' + 'a');
    }
    return c;
}

[[nodiscard]] bool isHexChar(char c) noexcept
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

[[nodiscard]] keel::String normalizeArchiveEntryPath(keel::StringRef raw)
{
    keel::String out;
    out.reserve(raw.size());
    for (keel::usize i = 0u; i < raw.size(); ++i) {
        const char c = (raw[i] == '\\') ? '/' : raw[i];
        out.push_back(c);
    }
    while (out.size() > 1u && out.back() == '/') {
        out = keel::String::from(out.as_ref().substr(0u, out.size() - 1u));
    }
    return out;
}

[[nodiscard]] keel::Error validateArchiveEntries(
    const keel::compress::ZipReader &zr,
    const ArchiveLimits &limits,
    bool requireManifest
) noexcept
{
    if (zr.entry_count() == 0u || (limits.maxEntries > 0u && zr.entry_count() > limits.maxEntries)) {
        return keel::Error{keel::ErrorCode::OutOfRange, 0};
    }

    keel::u64 cumulativeBytes = 0ULL;
    bool hasManifest = false;

    for (keel::usize i = 0u; i < zr.entry_count(); ++i) {
        const keel::compress::ZipEntry &ent = zr.entry(i);
        keel::StringRef entryPath = ent.name.as_ref();
        if (ent.is_directory()) {
            while (!entryPath.empty() && (entryPath.back() == '/' || entryPath.back() == '\\')) {
                entryPath = entryPath.substr(0u, entryPath.size() - 1u);
            }
            if (entryPath.empty()) {
                return keel::Error{keel::ErrorCode::InvalidData, 0};
            }
        }
        if (!keel::compress::is_safe_zip_path(entryPath)) {
            return keel::Error{keel::ErrorCode::PermissionDenied, 0};
        }
        if (!ent.is_directory()) {
            if (entryPath == "manifest.json") {
                hasManifest = true;
            }
            if (limits.maxSingleEntryBytes > 0u &&
                ent.uncompressed_size > keel::as<keel::u64>(limits.maxSingleEntryBytes)) {
                return keel::Error{keel::ErrorCode::OutOfRange, 0};
            }
            if (limits.maxTotalUncompressedBytes > 0ULL) {
                if (ent.uncompressed_size > limits.maxTotalUncompressedBytes - cumulativeBytes) {
                    return keel::Error{keel::ErrorCode::OutOfRange, 0};
                }
            }
            cumulativeBytes += ent.uncompressed_size;
        }
    }

    if (requireManifest && !hasManifest) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }
    return keel::Error::ok();
}

} // namespace

keel::String computeSha256Hex(keel::ByteRef data)
{
    const auto digest = keel::crypto::Sha256::hash(data);
    keel::String hex;
    hex.reserve(64u);
    for (keel::usize i = 0u; i < digest.size(); ++i) {
        const keel::u8 b = digest[i];
        hex.push_back(kHexDigits[(b >> 4u) & 0x0Fu]);
        hex.push_back(kHexDigits[b & 0x0Fu]);
    }
    return hex;
}

bool verifySha256Hex(keel::ByteRef data, keel::StringRef expectedHex) noexcept
{
    keel::StringRef trimmed = expectedHex.trim();
    if (trimmed.size() != 64u) {
        return false;
    }
    for (keel::usize i = 0u; i < 64u; ++i) {
        if (!isHexChar(trimmed[i])) {
            return false;
        }
    }
    const auto digest = keel::crypto::Sha256::hash(data);
    for (keel::usize i = 0u; i < 32u; ++i) {
        const keel::u8 b = digest[i];
        const char hi = kHexDigits[(b >> 4u) & 0x0Fu];
        const char lo = kHexDigits[b & 0x0Fu];
        if (toLowerHexChar(trimmed[i * 2u]) != hi ||
            toLowerHexChar(trimmed[i * 2u + 1u]) != lo) {
            return false;
        }
    }
    return true;
}

keel::String parseSha256SidecarText(keel::StringRef text)
{
    keel::StringRef s = text.trim();
    if (s.size() < 64u) {
        return {};
    }
    keel::StringRef token = s.substr(0u, 64u);
    for (keel::usize i = 0u; i < 64u; ++i) {
        if (!isHexChar(token[i])) {
            return {};
        }
    }
    if (s.size() > 64u) {
        const char sep = s[64u];
        if (sep != ' ' && sep != '\t' && sep != '\r' && sep != '\n' && sep != '*') {
            return {};
        }
    }
    keel::String out;
    out.reserve(64u);
    for (keel::usize i = 0u; i < 64u; ++i) {
        out.push_back(toLowerHexChar(token[i]));
    }
    return out;
}

keel::Result<keel::Array<keel::u8>> buildArchiveBytes(keel::ArrayRef<PackEntrySpec> entries)
{
    if (entries.empty()) {
        return keel::Error{keel::ErrorCode::InvalidArgument, 0};
    }

    keel::Array<keel::usize> order;
    order.reserve(entries.size());
    for (keel::usize i = 0u; i < entries.size(); ++i) {
        order.push_back(i);
    }
    keel::sort(order.begin(), order.end(), [&](keel::usize a, keel::usize b) {
        if (entries[a].archivePath == "manifest.json" && entries[b].archivePath != "manifest.json") {
            return true;
        }
        if (entries[b].archivePath == "manifest.json" && entries[a].archivePath != "manifest.json") {
            return false;
        }
        return entries[a].archivePath < entries[b].archivePath;
    });

    keel::compress::ZipWriter zw;
    bool sawManifest = false;

    for (keel::usize k = 0u; k < order.size(); ++k) {
        const PackEntrySpec &spec = entries[order[k]];
        const keel::String normPath = normalizeArchiveEntryPath(spec.archivePath.as_ref());
        if (!keel::compress::is_safe_zip_path(normPath.as_ref())) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        if (normPath == "manifest.json") {
            sawManifest = true;
        }
        if (spec.hasInlineBytes) {
            const keel::Error addErr = zw.add_file(normPath.as_ref(), spec.inlineBytes.as_ref(), 6);
            if (addErr.is_err()) {
                return addErr;
            }
        } else {
            auto bytesRes = keel::fs_read_file(spec.localPath.as_ref());
            if (bytesRes.is_err()) {
                return bytesRes.error();
            }
            const keel::Error addErr = zw.add_file(normPath.as_ref(), bytesRes.value().as_ref(), 6);
            if (addErr.is_err()) {
                return addErr;
            }
        }
    }

    if (!sawManifest) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }

    return zw.finish("numkit-nkpkg-v1");
}

keel::Result<keel::String> writeArchiveWithSha256(
    keel::ArrayRef<PackEntrySpec> entries,
    keel::StringRef outArchivePath,
    keel::String *outSha256Hex
)
{
    if (outArchivePath.empty()) {
        return keel::Error{keel::ErrorCode::InvalidArgument, 0};
    }
    auto bytesRes = buildArchiveBytes(entries);
    if (bytesRes.is_err()) {
        return bytesRes.error();
    }
    const keel::Array<keel::u8> &archiveBytes = bytesRes.value();
    const keel::String shaHex = computeSha256Hex(archiveBytes.as_ref());

    const keel::StringRef parentDir = keel::path_dirname(outArchivePath);
    if (!parentDir.empty() && parentDir != ".") {
        const keel::Error mkErr = keel::fs_create_dirs(parentDir);
        if (mkErr.is_err()) {
            return mkErr;
        }
    }

    const keel::Error wrErr = keel::fs_write_file(outArchivePath, archiveBytes.as_ref());
    if (wrErr.is_err()) {
        return wrErr;
    }

    const keel::String sidecarPath = keel::format("{}.sha256", outArchivePath);
    const keel::String sidecarText = keel::format("{}  {}\n", shaHex, keel::path_basename(outArchivePath));
    const keel::Error scErr = keel::fs_write_text(sidecarPath.as_ref(), sidecarText.as_ref());
    if (scErr.is_err()) {
        return scErr;
    }

    if (outSha256Hex != nullptr) {
        *outSha256Hex = shaHex.clone();
    }
    return keel::String::from(outArchivePath);
}

keel::Result<keel::String> readArchiveManifestJson(
    keel::ByteRef archiveBytes,
    const ArchiveLimits &limits
)
{
    if (limits.maxArchiveBytes > 0u && archiveBytes.size() > limits.maxArchiveBytes) {
        return keel::Error{keel::ErrorCode::OutOfRange, 0};
    }
    auto zrRes = keel::compress::ZipReader::open(archiveBytes);
    if (zrRes.is_err()) {
        return zrRes.error();
    }
    const keel::compress::ZipReader &zr = zrRes.value();
    const keel::Error valErr = validateArchiveEntries(zr, limits, /*requireManifest=*/true);
    if (valErr.is_err()) {
        return valErr;
    }

    keel::compress::InflateOptions infOpts{};
    infOpts.max_output_bytes = 2u * 1024u * 1024u;
    auto mfBytesRes = zr.extract("manifest.json", infOpts);
    if (mfBytesRes.is_err()) {
        return mfBytesRes.error();
    }
    const auto &mfBytes = mfBytesRes.value();
    keel::String mfText;
    mfText.reserve(mfBytes.size());
    for (keel::usize i = 0u; i < mfBytes.size(); ++i) {
        mfText.push_back(keel::as<char>(mfBytes[i]));
    }
    return mfText;
}

keel::Error extractArchiveAtomically(
    keel::ByteRef archiveBytes,
    keel::StringRef expectedSha256Hex,
    keel::StringRef destDir,
    const ArchiveLimits &limits
)
{
    if (destDir.empty()) {
        return keel::Error{keel::ErrorCode::InvalidArgument, 0};
    }
    if (limits.maxArchiveBytes > 0u && archiveBytes.size() > limits.maxArchiveBytes) {
        return keel::Error{keel::ErrorCode::OutOfRange, 0};
    }
    if (!expectedSha256Hex.empty() && !verifySha256Hex(archiveBytes, expectedSha256Hex)) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }

    auto zrRes = keel::compress::ZipReader::open(archiveBytes);
    if (zrRes.is_err()) {
        return zrRes.error();
    }
    const keel::compress::ZipReader &zr = zrRes.value();
    const keel::Error valErr = validateArchiveEntries(zr, limits, /*requireManifest=*/true);
    if (valErr.is_err()) {
        return valErr;
    }

    const keel::String normDest = keel::path_normalize(destDir);
    const keel::StringRef parentDir = keel::path_dirname(normDest.as_ref());
    if (!parentDir.empty() && parentDir != ".") {
        const keel::Error mkParent = keel::fs_create_dirs(parentDir);
        if (mkParent.is_err()) {
            return mkParent;
        }
    }

    const keel::String stageDir = keel::format("{}.nkpkg_tmp", normDest);
    if (keel::fs_exists(stageDir.as_ref())) {
        keel::discard(keel::fs_remove_all(stageDir.as_ref()));
    }
    const keel::Error mkStage = keel::fs_create_dirs(stageDir.as_ref());
    if (mkStage.is_err()) {
        return mkStage;
    }

    keel::compress::ZipExtractOptions extOpts{};
    extOpts.max_entry_bytes = limits.maxSingleEntryBytes;
    extOpts.max_total_bytes = limits.maxTotalUncompressedBytes;
    extOpts.max_entries = limits.maxEntries;
    extOpts.overwrite = true;
    extOpts.atomic_writes = false;
    extOpts.parallel = hostSupportsToolchainProcesses();

    const keel::Error extErr = zr.extract_all_to_dir(stageDir.as_ref(), extOpts);
    if (extErr.is_err()) {
        keel::discard(keel::fs_remove_all(stageDir.as_ref()));
        return extErr;
    }

    const keel::String backupDir = keel::format("{}.nkpkg_old", normDest);
    if (keel::fs_exists(backupDir.as_ref())) {
        keel::discard(keel::fs_remove_all(backupDir.as_ref()));
    }

    bool movedOld = false;
    if (keel::fs_exists(normDest.as_ref())) {
        if (keel::fs_rename(normDest.as_ref(), backupDir.as_ref()).is_ok()) {
            movedOld = true;
        } else {
            keel::discard(keel::fs_remove_all(normDest.as_ref()));
        }
    }

    const keel::Error renErr = keel::fs_rename(stageDir.as_ref(), normDest.as_ref());
    if (renErr.is_err()) {
        keel::discard(keel::fs_remove_all(stageDir.as_ref()));
        if (movedOld) {
            keel::discard(keel::fs_rename(backupDir.as_ref(), normDest.as_ref()));
        }
        return renErr;
    }

    if (movedOld) {
        keel::discard(keel::fs_remove_all(backupDir.as_ref()));
    }
    return keel::Error::ok();
}

} // namespace numkit::pkg::detail
