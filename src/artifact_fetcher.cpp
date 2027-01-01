// SPDX-License-Identifier: 0BSD
// src/artifact_fetcher.cpp — Unified local file + `keel::http` fetcher across Desktop, WASM, and cmdeck.

#include "artifact_fetcher.hpp"
#include "pkg_platform.hpp"

#include <keel/fs.h>
#include <keel/http.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace numkit::pkg::detail {

namespace {

#if defined(__EMSCRIPTEN__)
EM_JS(keel::u32, numkit_pkg_wasm_resolve_base_url, (keel::usize relPtr, keel::u32 relLen, keel::usize outPtr, keel::u32 outCap), {
    try {
        var rel = UTF8ToString(relPtr, relLen);
        var base = (typeof self !== "undefined" && self.location && self.location.href)
            ? self.location.href
            : "";
        if (!base) return 0;
        var resolved = new URL(rel, base).href;
        var bytes = new TextEncoder().encode(resolved);
        if (bytes.length >= outCap) return 0;
        HEAPU8.set(bytes, outPtr);
        HEAPU8[outPtr + bytes.length] = 0;
        return bytes.length;
    } catch (_e) {
        return 0;
    }
});

[[nodiscard]] keel::String resolveBrowserRelativeUrl(keel::StringRef relUrl)
{
    char buf[2048];
    const keel::u32 n = numkit_pkg_wasm_resolve_base_url(
        reinterpret_cast<keel::usize>(relUrl.data()),
        keel::as<keel::u32>(relUrl.size()),
        reinterpret_cast<keel::usize>(&buf[0]),
        keel::as<keel::u32>(sizeof(buf))
    );
    if (n == 0u) {
        return {};
    }
    return keel::String::from(keel::StringRef(&buf[0], keel::as<keel::usize>(n)));
}
#endif

} // namespace

bool isRemoteHttpUrl(keel::StringRef urlOrPath) noexcept
{
    const keel::StringRef s = urlOrPath.trim();
    return s.starts_with("https://") || s.starts_with("http://");
}

keel::String resolveArtifactLocation(keel::StringRef baseIndexUrlOrPath,
                                     keel::StringRef targetRelOrAbs)
{
    const keel::StringRef tgt = targetRelOrAbs.trim();
    if (tgt.empty()) {
        return {};
    }
    if (isRemoteHttpUrl(tgt)) {
        return keel::String::from(tgt);
    }

    const keel::StringRef base = baseIndexUrlOrPath.trim();
    if (isRemoteHttpUrl(base)) {
        auto resolved = keel::http::resolve_url(base, tgt);
        if (resolved.is_ok()) {
            return keel::move(resolved.value());
        }
        return keel::String::from(tgt);
    }

#if defined(__EMSCRIPTEN__)
    if (!base.empty() && !keel::fs_is_file(base)) {
        const keel::String absBase = resolveBrowserRelativeUrl(base);
        if (!absBase.empty()) {
            auto resolved = keel::http::resolve_url(absBase.as_ref(), tgt);
            if (resolved.is_ok()) {
                return keel::move(resolved.value());
            }
        }
    }
#endif

    if (tgt.starts_with("/") || (tgt.size() >= 2u && tgt[1u] == ':')) {
        return keel::path_normalize(tgt);
    }

    if (!base.empty()) {
        const keel::StringRef parent = keel::path_dirname(base);
        if (!parent.empty() && parent != ".") {
            return keel::path_normalize(keel::path_join(parent, tgt));
        }
    }
    return keel::path_normalize(tgt);
}

keel::Result<keel::Array<keel::u8>> fetchArtifactBytes(
    keel::StringRef urlOrPath,
    keel::usize maxBytes,
    keel::u32 timeoutMs
)
{
    const keel::StringRef loc = urlOrPath.trim();
    if (loc.empty()) {
        return keel::Error{keel::ErrorCode::InvalidArgument, 0};
    }

    if (!isRemoteHttpUrl(loc) && keel::fs_is_file(loc)) {
        auto st = keel::fs_stat(loc);
        if (st.is_err()) {
            return st.error();
        }
        if (maxBytes > 0u && st.value().size > keel::as<keel::u64>(maxBytes)) {
            return keel::Error{keel::ErrorCode::OutOfRange, 0};
        }
        return keel::fs_read_file(loc);
    }

    keel::String effectiveUrl;
    if (isRemoteHttpUrl(loc)) {
        effectiveUrl = keel::String::from(loc);
    } else {
#if defined(__EMSCRIPTEN__)
        effectiveUrl = resolveBrowserRelativeUrl(loc);
#endif
    }

    if (effectiveUrl.empty()) {
        return keel::Error{keel::ErrorCode::NotFound, 0};
    }

    keel::http::HttpClient client("numkit-pkg/1.0");
    if constexpr (hostForcesPureKeelNetHttp()) {
        client.set_force_keel_net(true);
    }

    keel::http::HttpRequestView req{};
    req.url = effectiveUrl.as_ref();
    req.method = keel::http::HttpMethod::Get;
    req.connect_timeout_ms = timeoutMs;
    req.read_timeout_ms = timeoutMs;
    req.max_response_bytes = maxBytes;
    req.follow_redirects = true;
    req.verify_tls_peer = true;

    auto res = client.execute(req);
    if (res.is_err()) {
        return keel::Error{res.error().code, res.error().os_error};
    }
    const keel::http::HttpResponse &resp = res.value();
    if (resp.status_code == 404) {
        return keel::Error{keel::ErrorCode::NotFound, 0};
    }
    if (!resp.is_success()) {
        return keel::Error{keel::ErrorCode::IoError, resp.status_code};
    }
    return keel::move(res.value().body);
}

keel::Result<keel::String> fetchArtifactText(
    keel::StringRef urlOrPath,
    keel::usize maxBytes,
    keel::u32 timeoutMs
)
{
    auto bytesRes = fetchArtifactBytes(urlOrPath, maxBytes, timeoutMs);
    if (bytesRes.is_err()) {
        return bytesRes.error();
    }
    const keel::Array<keel::u8> &bytes = bytesRes.value();
    keel::String text;
    text.reserve(bytes.size());
    for (keel::usize i = 0u; i < bytes.size(); ++i) {
        text.push_back(keel::as<char>(bytes[i]));
    }
    return text;
}

} // namespace numkit::pkg::detail
