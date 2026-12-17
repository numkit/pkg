// src/pkg_resolve.cpp
//
// Package catalog, target parsing, remote Git ref resolution, and installed-package discovery.

#include "pkg_internal.hpp"

#include <keel/algo.h>
#include <keel/dynlib.h>
#include <keel/number.h>
#include <keel/ref.h>
#include <keel/small_array.h>
#include <keel/tuple.h>
#include <keel/array.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>

namespace numkit::pkg {

namespace {

struct SemVerTag {
    keel::i32 major = 0;
    keel::i32 minor = 0;
    keel::i32 patch = 0;
    keel::String raw;  // e.g. "v1.0.0"

    bool operator<(const SemVerTag &o) const
    {
        return keel::tie(major, minor, patch) < keel::tie(o.major, o.minor, o.patch);
    }
};

bool parseSemVerTag(keel::StringRef tag, SemVerTag &out)
{
    if (tag.size() < 2 || (tag[0] != 'v' && tag[0] != 'V'))
        return false;
    // Reject pre-release tags (-alpha, -beta, -rc, etc.) for default stable selection.
    if (tag.contains('-') || tag.contains('+'))
        return false;

    keel::StringRef rem = tag.substr(1);
    keel::SmallArray<keel::i32, 4> nums;
    while (true) {
        keel::usize dot = rem.find('.');
        keel::StringRef part = (dot == keel::kInvalidIndex) ? rem : rem.substr(0, dot);
        if (part.empty()) return false;
        for (char c : part) {
            if (!keel::is_ascii_digit(c))
                return false;
        }
        auto parsed = keel::parse_i64(part);
        if (!parsed.is_ok())
            return false;
        nums.push_back(keel::as<keel::i32>(*parsed));
        if (dot == keel::kInvalidIndex)
            break;
        rem = rem.substr(dot + 1);
        if (nums.size() > 3)
            return false;
    }
    if (nums.size() < 2 || nums.size() > 3)
        return false;
    out.major = nums[0];
    out.minor = nums[1];
    out.patch = (nums.size() == 3) ? nums[2] : 0;
    out.raw   = keel::String::from(tag);
    return true;
}

keel::Array<SemVerTag> fetchRemoteSemVerTags(keel::StringRef gitPath, keel::StringRef gitUrl)
{
    keel::Array<SemVerTag> tags;
    if (gitUrl.empty() || gitUrl[0] == '-' || detail::hasControlChars(gitUrl) || detail::hasControlChars(gitPath))
        return tags;
    const keel::StringRef argv[] = {gitPath, "ls-remote", "--tags", "--refs", "--", gitUrl};
    auto res = detail::runArgv(argv);
    if (!res.ok()) return tags;

    const keel::StringRef prefix = "refs/tags/";
    keel::StringRef rem = res.output.as_ref();
    while (!rem.empty()) {
        keel::usize nl = rem.find('\n');
        keel::StringRef line = (nl == keel::kInvalidIndex) ? rem : rem.substr(0, nl);
        rem = (nl == keel::kInvalidIndex) ? keel::StringRef{} : rem.substr(nl + 1);
        keel::usize pos = line.find(prefix);
        if (pos == keel::kInvalidIndex) continue;
        keel::StringRef tag = detail::trimRef(line.substr(pos + prefix.size()));
        SemVerTag sv;
        if (parseSemVerTag(tag, sv)) {
            tags.push_back(keel::move(sv));
        }
    }
    keel::sort(tags.begin(), tags.end());
    return tags;
}

// Lightweight JSON string field extractor for top-level string keys in manifest.json.
keel::String extractJsonStringField(keel::StringRef json, keel::StringRef key)
{
    keel::String pattern = keel::format("\"{}\"", key);
    keel::usize kpos = json.find(pattern);
    if (kpos == keel::kInvalidIndex) return {};
    keel::usize colon = json.find(':', kpos + pattern.size());
    if (colon == keel::kInvalidIndex) return {};
    keel::usize q1 = json.find('"', colon + 1);
    if (q1 == keel::kInvalidIndex) return {};
    keel::usize q2 = json.find('"', q1 + 1);
    if (q2 == keel::kInvalidIndex) return {};
    return keel::String::from(json.substr(q1 + 1, q2 - q1 - 1));
}

} // namespace

const keel::Array<OfficialPackageInfo> &PackageManager::officialCatalog()
{
    static const keel::Array<OfficialPackageInfo> kCatalog = []() {
        keel::Array<OfficialPackageInfo> cat;
        cat.reserve(8);
        auto add = [&](keel::StringRef name, keel::StringRef desc) {
            OfficialPackageInfo info;
            info.name = keel::String::from(name);
            info.description = keel::String::from(desc);
            cat.push_back(keel::move(info));
        };
        add("signal",  "Signal Processing Toolbox (filters, spectral analysis, waveforms, multirate)");
        add("wavelet", "Wavelet Toolbox (DWT, CWT, MODWT, wavelet packets, denoising)");
        add("stats",   "Statistics and Machine Learning Toolbox (distributions, tests, PCA, clustering)");
        add("control", "Control System Toolbox (LTI models, state-space, PID, Bode/Nyquist, LQR)");
        add("audio",   "Audio Toolbox (Mel/Bark/ERB scales, MFCC, pitch & spectral descriptors, I/O)");
        add("comm",    "Communications Toolbox (QAM/PSK/OFDM, AWGN/fading channels, error coding)");
        add("image",   "Image Processing Toolbox (morphology, filtering, Canny/Hough, color spaces)");
        add("cas",     "Symbolic Math Toolbox (exact symbolic algebra, calculus, ODE/PDE & transforms)");
        return cat;
    }();
    return kCatalog;
}

bool PackageManager::isOfficialPackageName(keel::StringRef name)
{
    for (const auto &item : officialCatalog()) {
        if (item.name == name) return true;
    }
    return false;
}

PackageManager::PackageManager(keel::StringRef modulesDir)
{
    keel::String prefix = detail::getNumkitPrefix();
    if (!modulesDir.empty()) {
        modulesDir_ = keel::String::from(modulesDir);
    } else {
        keel::String custom = sys::envGet("NUMKIT_MODULES_PATH");
        if (!custom.empty()) {
            modulesDir_ = keel::move(custom);
        } else if (!sys::envGet("NUMKIT_PREFIX").empty()
                   || detail::hasInstalledSdkConfig(prefix)) {
            modulesDir_ = keel::path_join(prefix, "modules");
        } else if (keel::fs_is_dir("modules")) {
            auto absMods = keel::fs_absolute("modules");
            modulesDir_ = absMods.is_ok() ? keel::move(absMods.value()) : keel::String::from("modules");
        } else {
            modulesDir_ = keel::path_join(prefix, "modules");
        }
    }

    cacheDir_ = keel::path_join(prefix, "cache");

    keel::discard(keel::fs_create_dirs(modulesDir_));
    keel::discard(keel::fs_create_dirs(cacheDir_));
}

keel::String PackageManager::readCoreVersionRef() const
{
    keel::String verFile = keel::path_join(detail::getNumkitPrefix(), "VERSION");
    auto res = keel::fs_read_text(verFile);
    if (res.is_ok()) {
        keel::StringRef txt = res.value().as_ref();
        keel::usize nl = txt.find('\n');
        keel::StringRef line = detail::trimRef((nl == keel::kInvalidIndex) ? txt : txt.substr(0, nl));
        if (!line.empty()) return keel::String::from(line);
    }
    return {};
}

PackageTarget PackageManager::resolveTarget(keel::StringRef input)
{
    PackageTarget target;
    target.raw = keel::String::from(input);

    keel::StringRef trimmed = detail::trimRef(input);

    // Check for branch or tag suffix (@tag or #branch).
    keel::usize tagPos = keel::kInvalidIndex;
    if (trimmed.starts_with("git@")) {
        tagPos = trimmed.find('#');
    } else {
        tagPos = detail::findFirstOf(trimmed, "@#");
    }

    keel::StringRef baseTarget = trimmed;
    if (tagPos != keel::kInvalidIndex) {
        target.tagOrBranch = keel::String::from(trimmed.substr(tagPos + 1));
        baseTarget = trimmed.substr(0, tagPos);
    }

    // 1. Check if explicit local directory path (starts with ./, ../, /, \, or drive letter).
    if (baseTarget == "." || baseTarget == ".." ||
        baseTarget.starts_with("./") || baseTarget.starts_with(".\\") ||
        baseTarget.starts_with("../") || baseTarget.starts_with("..\\") ||
        baseTarget.starts_with("/") || baseTarget.starts_with("\\") ||
        (baseTarget.size() >= 2 && baseTarget[1] == ':'))
    {
        target.isLocal = true;
        auto absRes = keel::fs_absolute(baseTarget);
        keel::String p = absRes.is_ok() ? keel::move(absRes.value()) : keel::path_normalize(baseTarget);
        keel::String resolvedName;
        keel::String localManifest = keel::path_join(p, "manifest.json");
        if (auto mfRes = keel::fs_read_text(localManifest); mfRes.is_ok()) {
            keel::String mfName = extractJsonStringField(mfRes.value().as_ref(), "name");
            keel::StringRef cleanMf = detail::trimRef(mfName.as_ref());
            if (cleanMf.starts_with("numkit-")) {
                cleanMf = cleanMf.substr(7);
            }
            if (detail::isValidPackageName(cleanMf)) {
                resolvedName = keel::String::from(cleanMf);
            }
        }
        if (resolvedName.empty()) {
            keel::StringRef base = keel::path_basename(p);
            if (base.starts_with("numkit-")) {
                base = base.substr(7);
            }
            resolvedName = keel::String::from(base);
        }
        target.name = keel::move(resolvedName);
        target.isOfficial = isOfficialPackageName(target.name);
        target.localPath = keel::move(p);
        return target;
    }

    // 2. Official NumKit prefix: numkit-<name>
    if (baseTarget.starts_with("numkit-")) {
        target.name = keel::String::from(baseTarget.substr(7));
        target.gitUrl = keel::format("https://github.com/numkit/{}.git", target.name);
        target.isOfficial = true;
        return target;
    }

    // 3. Full Git URL (https://, http://, git@)
    if (baseTarget.starts_with("https://") || baseTarget.starts_with("http://") ||
        baseTarget.starts_with("git@"))
    {
        target.gitUrl = keel::String::from(baseTarget);
        keel::StringRef n = baseTarget;
        if (n.size() > 4 && n.ends_with(".git")) {
            n = n.substr(0, n.size() - 4);
        }
        keel::usize slash = detail::findLastOf(n, "/\\:");
        keel::StringRef leaf = (slash != keel::kInvalidIndex) ? n.substr(slash + 1) : n;
        if (leaf.starts_with("numkit-")) {
            leaf = leaf.substr(7);
        }
        target.name = keel::String::from(leaf);
        if (baseTarget.contains("github.com/numkit/") ||
            baseTarget.contains("github.com:numkit/")) {
            target.isOfficial = true;
        }
        return target;
    }

    // 4. GitHub shorthand: owner/repo
    if (baseTarget.contains('/')) {
        target.gitUrl = keel::format("https://github.com/{}.git", baseTarget);
        keel::usize slash = baseTarget.rfind('/');
        keel::StringRef owner = baseTarget.substr(0, slash);
        keel::StringRef leaf = baseTarget.substr(slash + 1);
        if (leaf.size() > 4 && leaf.ends_with(".git")) {
            leaf = leaf.substr(0, leaf.size() - 4);
        }
        if (leaf.starts_with("numkit-")) {
            leaf = leaf.substr(7);
        }
        target.name = keel::String::from(leaf);
        target.isOfficial = (owner == "numkit");
        return target;
    }

    // 5. Bare package name: signal -> default to official numkit organization.
    target.name = keel::String::from(baseTarget);
    target.gitUrl = keel::format("https://github.com/numkit/{}.git", target.name);
    target.isOfficial = true;
    return target;
}

keel::String PackageManager::resolveRemoteRef(const PackageTarget &target, bool forceHead) const
{
    if (forceHead || sys::envGet("NUMKIT_HEAD") == "1") {
        return keel::String::from("main");
    }
    if (!target.tagOrBranch.empty()) {
        return target.tagOrBranch.clone();
    }

    auto gitTool = sys::findGit();
    if (!gitTool.found) {
        return keel::String::from("main");
    }

    auto remoteTags = fetchRemoteSemVerTags(gitTool.path, target.gitUrl);
    if (remoteTags.empty()) {
        return keel::String::from("main");
    }

    if (target.isOfficial) {
        keel::String coreRef = readCoreVersionRef();
        if (coreRef == "main") {
            return keel::String::from("main");
        }
        SemVerTag coreVer;
        if (parseSemVerTag(coreRef, coreVer)) {
            // 1. Exact lockstep tag match.
            for (const auto &t : remoteTags) {
                if (t.raw == coreRef) return t.raw.clone();
            }
            // 2. Highest patch within the same MAJOR.MINOR series.
            for (keel::usize i = remoteTags.size(); i > 0; --i) {
                const auto &t = remoteTags[i - 1];
                if (t.major == coreVer.major && t.minor == coreVer.minor) {
                    return t.raw.clone();
                }
            }
        }
    }

    // Default to the latest stable SemVer tag.
    return remoteTags.back().raw.clone();
}

keel::String PackageManager::locateSharedLibrary(keel::StringRef buildDir, keel::StringRef name) const
{
    keel::StringRef ext = keel::dynlib_extension();
    keel::String expected1 = keel::format("numkit_{}{}", name, ext);
    keel::String expected2 = keel::format("{}{}", name, ext);

    keel::String found;
    keel::discard(keel::fs_walk_dir(buildDir, [&](const keel::DirEntry &entry) {
        if (entry.is_file && (entry.name == expected1 || entry.name == expected2)) {
            found = keel::String::from(entry.full_path);
            return false;
        }
        return true;
    }));
    return found;
}

keel::Array<InstalledPackage> PackageManager::scanInstalled(const Engine *engine) const
{
    keel::Array<InstalledPackage> pkgs;
    if (!keel::fs_exists(modulesDir_))
        return pkgs;

    keel::discard(keel::fs_read_dir(modulesDir_, [&](const keel::DirEntry &entry) {
        if (entry.is_dir) {
            keel::String libPath = locateSharedLibrary(entry.full_path, entry.name);
            if (!libPath.empty()) {
                InstalledPackage p;
                p.name = keel::String::from(entry.name);
                p.libraryPath = keel::move(libPath);
                keel::String mfPath = keel::path_join(entry.full_path, "manifest.json");
                auto mfRes = keel::fs_read_text(mfPath);
                if (mfRes.is_ok()) {
                    keel::StringRef json = mfRes.value().as_ref();
                    p.version = extractJsonStringField(json, "resolved_version");
                    if (p.version.empty()) {
                        p.version = extractJsonStringField(json, "version");
                    }
                    p.ref     = extractJsonStringField(json, "ref");
                    p.commit  = extractJsonStringField(json, "commit");
                    p.gitUrl  = extractJsonStringField(json, "git_url");
                }
                if (engine) {
                    p.isLoaded = engine->pluginLoader().isLoaded(p.libraryPath);
                }
                pkgs.push_back(keel::move(p));
            }
        }
        return true;
    }));
    keel::sort(pkgs.begin(), pkgs.end(), [](const InstalledPackage &a, const InstalledPackage &b) {
        return a.name < b.name;
    });
    return pkgs;
}

} // namespace numkit::pkg
