// SPDX-License-Identifier: 0BSD
// src/pkg_pack_ops.cpp — `PackageManager::pack` directory-to-`.nkpkg` packager.

#include "pkg_internal.hpp"
#include "archive_codec.hpp"

namespace numkit::pkg {

namespace {

bool isCppBuildArtifactOrSource(keel::StringRef relPath) noexcept
{
    const keel::StringRef ext = keel::path_extension(relPath);
    return keel::ascii_equals_ignore_case(ext, ".cpp") ||
           keel::ascii_equals_ignore_case(ext, ".cc") ||
           keel::ascii_equals_ignore_case(ext, ".cxx") ||
           keel::ascii_equals_ignore_case(ext, ".c") ||
           keel::ascii_equals_ignore_case(ext, ".hpp") ||
           keel::ascii_equals_ignore_case(ext, ".hxx") ||
           keel::ascii_equals_ignore_case(ext, ".h") ||
           keel::ascii_equals_ignore_case(ext, ".o") ||
           keel::ascii_equals_ignore_case(ext, ".obj") ||
           keel::ascii_equals_ignore_case(ext, ".pdb") ||
           keel::ascii_equals_ignore_case(ext, ".ilk") ||
           keel::ascii_equals_ignore_case(ext, ".exp") ||
           keel::ascii_equals_ignore_case(ext, ".lib") ||
           keel::ascii_equals_ignore_case(ext, ".a");
}

void collectSubtreeEntries(
    keel::StringRef baseLocalDir,
    keel::StringRef archivePrefix,
    bool skipCppFiles,
    keel::Array<detail::PackEntrySpec> &out
)
{
    if (!keel::fs_is_dir(baseLocalDir)) {
        return;
    }
    const keel::String normBase = keel::path_normalize(baseLocalDir);
    keel::discard(keel::fs_walk_dir(normBase.as_ref(), [&](const keel::DirEntry &ent) {
        if (!ent.is_file || ent.name.empty() || ent.name[0u] == '.') {
            return true;
        }
        const keel::String normFull = keel::path_normalize(ent.full_path);
        if (normFull.size() <= normBase.size() + 1u) {
            return true;
        }
        keel::String rel = keel::String::from(normFull.as_ref().substr(normBase.size() + 1u));
        for (keel::usize i = 0u; i < rel.size(); ++i) {
            if (rel[i] == '\\') rel[i] = '/';
        }
        if (skipCppFiles && isCppBuildArtifactOrSource(rel.as_ref())) {
            return true;
        }
        detail::PackEntrySpec spec;
        spec.archivePath = archivePrefix.empty()
            ? keel::move(rel)
            : keel::format("{}/{}", archivePrefix, rel);
        spec.localPath = normFull.clone();
        spec.hasInlineBytes = false;
        out.push_back(keel::move(spec));
        return true;
    }));
}

bool containsTopicString(keel::ArrayRef<keel::String> list, keel::StringRef item) noexcept
{
    for (keel::usize i = 0u; i < list.size(); ++i) {
        if (list[i].as_ref() == item) return true;
    }
    return false;
}

} // namespace

keel::Result<keel::String> PackageManager::pack(
    keel::StringRef sourceDir,
    keel::StringRef outArchivePath,
    keel::StringRef platformOverride
) const
{
    if (sourceDir.empty() || !keel::fs_is_dir(sourceDir)) {
        return keel::Error{keel::ErrorCode::NotFound, 0};
    }
    const keel::String mfPath = keel::path_join(sourceDir, "manifest.json");
    auto mfTextRes = keel::fs_read_text(mfPath.as_ref());
    if (mfTextRes.is_err()) {
        return mfTextRes.error();
    }
    auto mfRes = detail::parsePackageManifest(mfTextRes.value().as_ref());
    if (mfRes.is_err()) {
        return mfRes.error();
    }
    detail::PackageManifest mf = keel::move(mfRes.value());

    if (!platformOverride.empty()) {
        if (!detail::isKnownCanonicalPlatform(platformOverride)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        mf.platform = keel::String::from(platformOverride);
    }

    const bool isHybridCppRepo = keel::fs_is_file(keel::path_join(sourceDir, "CMakeLists.txt"));
    keel::Array<detail::PackEntrySpec> entries;

    static constexpr keel::StringRef kTopFiles[] = {"LICENSE", "README.md"};
    for (keel::usize i = 0u; i < 2u; ++i) {
        keel::String p = keel::path_join(sourceDir, kTopFiles[i]);
        if (keel::fs_is_file(p.as_ref())) {
            detail::PackEntrySpec spec;
            spec.archivePath = keel::String::from(kTopFiles[i]);
            spec.localPath = keel::move(p);
            entries.push_back(keel::move(spec));
        }
    }

    const keel::usize beforeSrc = entries.size();
    if (isHybridCppRepo && keel::fs_is_dir(keel::path_join(sourceDir, "scripts"))) {
        collectSubtreeEntries(keel::path_join(sourceDir, "scripts"), "src", /*skipCppFiles=*/true, entries);
    } else {
        collectSubtreeEntries(keel::path_join(sourceDir, "src"), "src", /*skipCppFiles=*/true, entries);
    }
    if (entries.size() > beforeSrc && mf.paths.empty()) {
        mf.paths.push_back(keel::String::from("src"));
    }

    if (mf.platform != "any" && mf.platform != "wasm32") {
        const keel::usize beforeLib = entries.size();
        collectSubtreeEntries(keel::path_join(sourceDir, "lib"), "lib", /*skipCppFiles=*/true, entries);
        if (entries.size() == beforeLib) {
            keel::String builtLib = locateSharedLibrary(sourceDir, mf.name.as_ref());
            if (!builtLib.empty()) {
                detail::PackEntrySpec libSpec;
                libSpec.archivePath = keel::format("lib/{}", keel::path_basename(builtLib.as_ref()));
                libSpec.localPath = keel::move(builtLib);
                entries.push_back(keel::move(libSpec));
            }
        }
    } else if (mf.platform == "wasm32") {
        mf.library.clear();
    }

    collectSubtreeEntries(keel::path_join(sourceDir, "data"), "data", /*skipCppFiles=*/false, entries);
    collectSubtreeEntries(keel::path_join(sourceDir, "examples"), "examples", /*skipCppFiles=*/true, entries);
    collectSubtreeEntries(keel::path_join(sourceDir, "docs"), "docs", /*skipCppFiles=*/false, entries);
    collectSubtreeEntries(keel::path_join(sourceDir, "tests"), "tests", /*skipCppFiles=*/true, entries);

    if (mf.examples.empty()) {
        for (keel::usize i = 0u; i < entries.size(); ++i) {
            const keel::StringRef ap = entries[i].archivePath.as_ref();
            if (!ap.starts_with("examples/")) continue;
            const keel::StringRef ext = keel::path_extension(ap);
            if (!keel::ascii_equals_ignore_case(ext, ".m") && !keel::ascii_equals_ignore_case(ext, ".nk")) {
                continue;
            }
            const keel::StringRef relEx = ap.substr(9u);
            keel::String title = keel::String::from(relEx);
            if (auto srcTxt = keel::fs_read_text(entries[i].localPath.as_ref()); srcTxt.is_ok()) {
                title = detail::extractLeadingScriptTitle(srcTxt.value().as_ref(), relEx);
            }
            detail::ManifestExampleMeta ex;
            ex.path = keel::String::from(relEx);
            ex.title = keel::move(title);
            ex.domain = mf.name.clone();
            mf.examples.push_back(keel::move(ex));
        }
    }

    if (mf.helpTopics.empty()) {
        for (keel::usize i = 0u; i < entries.size(); ++i) {
            const keel::StringRef ap = entries[i].archivePath.as_ref();
            if (ap.starts_with("docs/")) {
                const keel::StringRef stem = keel::path_stem(ap);
                if (!stem.empty() && !containsTopicString(mf.helpTopics.as_ref(), stem)) {
                    mf.helpTopics.push_back(keel::String::from(stem));
                }
            } else if (ap.starts_with("src/")) {
                const keel::StringRef ext = keel::path_extension(ap);
                if (keel::ascii_equals_ignore_case(ext, ".m") || keel::ascii_equals_ignore_case(ext, ".nk")) {
                    const keel::StringRef stem = keel::path_stem(ap);
                    if (!stem.empty() && !containsTopicString(mf.helpTopics.as_ref(), stem)) {
                        mf.helpTopics.push_back(keel::String::from(stem));
                    }
                }
            }
        }
    }

    const keel::String normalizedMfText = detail::serializePackageManifest(mf);
    detail::PackEntrySpec mfSpec;
    mfSpec.archivePath = keel::String::from("manifest.json");
    mfSpec.hasInlineBytes = true;
    mfSpec.inlineBytes.resize(normalizedMfText.size(), 0u);
    for (keel::usize i = 0u; i < normalizedMfText.size(); ++i) {
        mfSpec.inlineBytes[i] = keel::as<keel::u8>(normalizedMfText[i]);
    }
    entries.push_back(keel::move(mfSpec));

    const keel::String outPath = outArchivePath.empty()
        ? keel::format("{}-{}-{}.nkpkg", mf.name, mf.version, mf.platform)
        : keel::String::from(outArchivePath);

    return detail::writeArchiveWithSha256(entries.as_ref(), outPath.as_ref());
}

} // namespace numkit::pkg
