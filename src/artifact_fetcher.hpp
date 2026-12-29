// SPDX-License-Identifier: 0BSD
// src/artifact_fetcher.hpp — Local FS + HTTP/HTTPS artifact fetcher (zero exceptions/RTTI).
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/error.h>
#include <keel/result.h>
#include <keel/string.h>

namespace numkit::pkg::detail {

[[nodiscard]] bool isRemoteHttpUrl(keel::StringRef urlOrPath) noexcept;
[[nodiscard]] keel::String resolveArtifactLocation(keel::StringRef baseIndexUrlOrPath,
                                                   keel::StringRef targetRelOrAbs);

[[nodiscard]] keel::Result<keel::Array<keel::u8>> fetchArtifactBytes(
    keel::StringRef urlOrPath,
    keel::usize maxBytes = 64u * 1024u * 1024u,
    keel::u32 timeoutMs = 20000u
);

[[nodiscard]] keel::Result<keel::String> fetchArtifactText(
    keel::StringRef urlOrPath,
    keel::usize maxBytes = 4u * 1024u * 1024u,
    keel::u32 timeoutMs = 15000u
);

} // namespace numkit::pkg::detail
