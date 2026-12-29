// SPDX-License-Identifier: 0BSD
// src/pkg_platform.hpp — Canonical `<os>-<arch>` platform tags & host capabilities.
#pragma once

#include <keel/core.h>
#include <keel/fs.h>
#include <keel/string.h>
#include <numkit/sys/env.hpp>

namespace numkit::pkg::detail {

[[nodiscard]] inline constexpr keel::StringRef hostPlatformTag() noexcept
{
#if defined(__EMSCRIPTEN__)
    return "wasm32";
#elif defined(__CMDECK__) || defined(CMDECK) || defined(KEEL_FREESTANDING)
#  if defined(__aarch64__) || defined(_M_ARM64)
    return "cmdeck-arm64";
#  elif defined(__riscv) && (__riscv_xlen == 64)
    return "cmdeck-riscv64";
#  elif defined(__loongarch64) || defined(__loongarch_lp64)
    return "cmdeck-loongarch64";
#  else
    return "cmdeck-x64";
#  endif
#elif defined(_WIN32)
#  if defined(_M_ARM64) || defined(__aarch64__)
    return "windows-arm64";
#  else
    return "windows-x64";
#  endif
#elif defined(__APPLE__)
#  if defined(__aarch64__) || defined(__arm64__)
    return "macos-arm64";
#  else
    return "macos-x64";
#  endif
#elif defined(__linux__)
#  if defined(__aarch64__)
    return "linux-arm64";
#  elif defined(__riscv) && (__riscv_xlen == 64)
    return "linux-riscv64";
#  elif defined(__loongarch64) || defined(__loongarch_lp64)
    return "linux-loongarch64";
#  else
    return "linux-x64";
#  endif
#else
    return "any";
#endif
}

[[nodiscard]] inline constexpr bool hostSupportsToolchainProcesses() noexcept
{
#if defined(__EMSCRIPTEN__) || defined(__CMDECK__) || defined(CMDECK) || defined(KEEL_FREESTANDING)
    return false;
#else
    return true;
#endif
}

[[nodiscard]] inline constexpr bool hostIsWebAssembly() noexcept
{
#if defined(__EMSCRIPTEN__)
    return true;
#else
    return false;
#endif
}

[[nodiscard]] inline constexpr bool hostForcesPureKeelNetHttp() noexcept
{
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(KEEL_FREESTANDING)
    return true;
#else
    return false;
#endif
}

[[nodiscard]] inline bool isKnownCanonicalPlatform(keel::StringRef tag) noexcept
{
    if (tag == "any" || tag == "wasm32") {
        return true;
    }
    const keel::usize dash = tag.find('-');
    if (dash == keel::kInvalidIndex) {
        return false;
    }
    const keel::StringRef os = tag.substr(0u, dash);
    const keel::StringRef arch = tag.substr(dash + 1u);
    const bool valid_os = (os == "windows" || os == "linux" || os == "macos" || os == "cmdeck");
    const bool valid_arch = (arch == "x64" || arch == "arm64" || arch == "riscv64" || arch == "loongarch64");
    return valid_os && valid_arch;
}

} // namespace numkit::pkg::detail
