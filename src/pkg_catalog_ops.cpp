// SPDX-License-Identifier: 0BSD
// src/pkg_catalog_ops.cpp — Unified package/example catalog queries, lazy `help`, and `openExample`.

#include "pkg_internal.hpp"
#include "artifact_fetcher.hpp"

#include <keel/algo.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>

namespace numkit::pkg {

namespace {

struct ParsedDocHelpEntry {
    keel::String name;
    keel::String signature;
    keel::String summary;
};

void parseMarkdownOrTextDoc(keel::StringRef stem, keel::StringRef content, ParsedDocHelpEntry &out)
{
    out.name = keel::String::from(stem);
    keel::usize pos = 0u;
    while (pos < content.size()) {
        const keel::usize nl = content.find('\n', pos);
        const keel::usize end = (nl == keel::kInvalidIndex) ? content.size() : nl;
        keel::StringRef line = content.substr(pos, end - pos).trim();
        pos = (nl == keel::kInvalidIndex) ? content.size() : (nl + 1u);
        if (line.empty()) continue;
        if (line[0u] == '#') {
            while (!line.empty() && (line[0u] == '#' || line[0u] == ' ')) {
                line = line.substr(1u);
            }
            if (out.summary.empty() && !line.empty()) {
                out.summary = keel::String::from(line.trim());
            }
            continue;
        }
        if (line.starts_with("Syntax:") || line.starts_with("Usage:")) {
            out.signature = keel::String::from(line.substr(7u).trim());
            continue;
        }
        if (out.summary.empty()) {
            out.summary = keel::String::from(line);
        } else if (out.signature.empty() && line.contains('(') && line.contains(')')) {
            out.signature = keel::String::from(line);
        }
        if (!out.summary.empty() && !out.signature.empty()) {
            break;
        }
    }
    if (out.summary.empty()) {
        out.summary = keel::format("{} function", stem);
    }
}

bool containsHelpEntry(keel::ArrayRef<ParsedDocHelpEntry> list, keel::StringRef name) noexcept
{
    for (keel::usize i = 0u; i < list.size(); ++i) {
        if (list[i].name.as_ref() == name) return true;
    }
    return false;
}

} // namespace

namespace detail {

void registerInstalledPackageDocs(
    keel::StringRef pkgDir,
    const PackageManifest &mf,
    Engine &engine
)
{
    keel::Array<ParsedDocHelpEntry> parsed;

    const keel::String docsDir = keel::path_join(pkgDir, "docs");
    if (keel::fs_is_dir(docsDir.as_ref())) {
        keel::discard(keel::fs_walk_dir(docsDir.as_ref(), [&](const keel::DirEntry &ent) {
            if (!ent.is_file) return true;
            const keel::StringRef ext = keel::path_extension(ent.name);
            if (!keel::ascii_equals_ignore_case(ext, ".md") &&
                !keel::ascii_equals_ignore_case(ext, ".txt")) {
                return true;
            }
            const keel::StringRef stem = keel::path_stem(ent.name);
            if (stem.empty() || keel::ascii_equals_ignore_case(stem, "README")) {
                return true;
            }
            if (auto txt = keel::fs_read_text(ent.full_path); txt.is_ok()) {
                ParsedDocHelpEntry item;
                parseMarkdownOrTextDoc(stem, txt.value().as_ref(), item);
                if (!containsHelpEntry(parsed.as_ref(), item.name.as_ref())) {
                    parsed.push_back(keel::move(item));
                }
            }
            return true;
        }));
    }

    const keel::String srcDir = keel::path_join(pkgDir, "src");
    if (keel::fs_is_dir(srcDir.as_ref())) {
        keel::discard(keel::fs_walk_dir(srcDir.as_ref(), [&](const keel::DirEntry &ent) {
            if (!ent.is_file) return true;
            const keel::StringRef ext = keel::path_extension(ent.name);
            if (!keel::ascii_equals_ignore_case(ext, ".m") &&
                !keel::ascii_equals_ignore_case(ext, ".nk")) {
                return true;
            }
            const keel::StringRef stem = keel::path_stem(ent.name);
            if (stem.empty() || containsHelpEntry(parsed.as_ref(), stem)) {
                return true;
            }
            if (auto txt = keel::fs_read_text(ent.full_path); txt.is_ok()) {
                ParsedDocHelpEntry item;
                item.name = keel::String::from(stem);
                item.summary = extractLeadingScriptTitle(txt.value().as_ref(), stem);
                parsed.push_back(keel::move(item));
            }
            return true;
        }));
    }

    if (parsed.empty()) {
        return;
    }

    keel::sort(parsed.begin(), parsed.end(), [](const ParsedDocHelpEntry &a, const ParsedDocHelpEntry &b) {
        return a.name < b.name;
    });

    keel::Array<PluginContext::HelpItem> items;
    items.reserve(parsed.size());
    for (keel::usize i = 0u; i < parsed.size(); ++i) {
        items.push_back(PluginContext::HelpItem{
            parsed[i].name.as_ref(),
            parsed[i].signature.as_ref(),
            parsed[i].summary.as_ref()
        });
    }

    const keel::StringRef title = !mf.description.empty() ? mf.description.as_ref() : mf.name.as_ref();
    engine.registerHelpTopic(mf.name.as_ref(), title, mf.kind == PackageKind::Package, items.as_ref());
}

} // namespace detail

keel::Array<CatalogPackageInfo> PackageManager::queryCatalog(
    const Engine *engine,
    bool includeResources
) const
{
    keel::Array<CatalogPackageInfo> out;
    const auto installed = scanInstalled(engine, /*includeResources=*/true);

    auto findOutIdx = [&](keel::StringRef name) -> keel::usize {
        for (keel::usize i = 0u; i < out.size(); ++i) {
            if (out[i].name == name) return i;
        }
        return keel::kInvalidIndex;
    };

    // 1. Seed from registry.json if configured and reachable.
    if (!registryUrl_.empty()) {
        if (auto regText = detail::fetchArtifactText(registryUrl_.as_ref()); regText.is_ok()) {
            if (auto regRes = detail::parsePackageRegistry(regText.value().as_ref()); regRes.is_ok()) {
                const detail::PackageRegistry &reg = regRes.value();
                for (keel::usize i = 0u; i < reg.packages.size(); ++i) {
                    const detail::RegistryPackageEntry &re = reg.packages[i];
                    if (!includeResources && re.kind == PackageKind::Resource) {
                        continue;
                    }
                    const detail::RegistryArtifact *art = detail::selectBestArtifact(re, currentPlatformTag());
                    if (art == nullptr) {
                        continue;
                    }
                    CatalogPackageInfo info;
                    info.name = re.name.clone();
                    info.version = re.version.clone();
                    info.description = re.description.clone();
                    info.author = re.author.clone();
                    info.license = re.license.clone();
                    info.platform = art->platform.clone();
                    info.downloadUrl = detail::resolveArtifactLocation(registryUrl_.as_ref(), art->url.as_ref());
                    info.sha256 = art->sha256.clone();
                    info.archiveBytes = art->bytes;
                    info.kind = re.kind;
                    info.isOfficial = isOfficialPackageName(re.name.as_ref());
                    out.push_back(keel::move(info));
                }
            }
        }
    }

    // 2. Merge installed packages on disk.
    for (keel::usize i = 0u; i < installed.size(); ++i) {
        const InstalledPackage &inst = installed[i];
        if (!includeResources && inst.kind == PackageKind::Resource) {
            continue;
        }
        keel::String readmeTxt;
        if (auto rm = keel::fs_read_text(keel::path_join(inst.rootDir, "README.md")); rm.is_ok()) {
            readmeTxt = keel::move(rm.value());
        }
        const keel::usize idx = findOutIdx(inst.name.as_ref());
        if (idx != keel::kInvalidIndex) {
            out[idx].isInstalled = true;
            out[idx].isLoaded = inst.isLoaded;
            out[idx].installedVersion = inst.version.clone();
            if (out[idx].description.empty()) out[idx].description = inst.description.clone();
            if (!readmeTxt.empty()) out[idx].readme = keel::move(readmeTxt);
        } else {
            CatalogPackageInfo info;
            info.name = inst.name.clone();
            info.version = inst.version.clone();
            info.installedVersion = inst.version.clone();
            info.description = inst.description.clone();
            info.readme = keel::move(readmeTxt);
            info.platform = inst.platform.clone();
            info.kind = inst.kind;
            info.isOfficial = isOfficialPackageName(inst.name.as_ref());
            info.isInstalled = true;
            info.isLoaded = inst.isLoaded;
            out.push_back(keel::move(info));
        }
    }

    // 3. Ensure all 8 official toolboxes appear (and reflect static WASM/cmdeck registration).
    for (keel::usize i = 0u; i < officialCatalog().size(); ++i) {
        const OfficialPackageInfo &off = officialCatalog()[i];
        const bool isStatic = PluginLoader::hasStaticModule(off.name.as_ref());
        bool staticLoaded = false;
        if (isStatic && engine != nullptr) {
            const keel::String staticKey = keel::format("numkit_{}", off.name);
            staticLoaded = engine->pluginLoader().isLoaded(staticKey) ||
                           engine->pluginLoader().isLoaded(off.name.as_ref());
        }
        const keel::usize idx = findOutIdx(off.name.as_ref());
        if (idx != keel::kInvalidIndex) {
            out[idx].isOfficial = true;
            if (isStatic) {
                out[idx].isStaticBuiltin = true;
                out[idx].isLoaded = out[idx].isLoaded || staticLoaded;
            }
            if (out[idx].description.empty()) {
                out[idx].description = off.description.clone();
            }
        } else {
            CatalogPackageInfo info;
            info.name = off.name.clone();
            info.description = off.description.clone();
            info.platform = keel::String::from(currentPlatformTag());
            info.isOfficial = true;
            info.isStaticBuiltin = isStatic;
            info.isInstalled = isStatic;
            info.isLoaded = staticLoaded;
            out.push_back(keel::move(info));
        }
    }

    keel::sort(out.begin(), out.end(), [](const CatalogPackageInfo &a, const CatalogPackageInfo &b) {
        if (a.isOfficial != b.isOfficial) return a.isOfficial;
        return a.name < b.name;
    });
    return out;
}

keel::Array<ExampleEntry> PackageManager::queryExamples(const Engine *engine) const
{
    keel::Array<ExampleEntry> out;
    const auto installed = scanInstalled(engine, /*includeResources=*/true);

    auto hasExample = [&](keel::StringRef pkg, keel::StringRef relPath) -> bool {
        for (keel::usize i = 0u; i < out.size(); ++i) {
            if (out[i].packageName == pkg && out[i].relPath == relPath) return true;
        }
        return false;
    };

    // 1. Scan installed packages on disk (`<modulesDir>/<pkg>/examples`).
    for (keel::usize i = 0u; i < installed.size(); ++i) {
        const InstalledPackage &inst = installed[i];
        const keel::String exRoot = keel::path_normalize(keel::path_join(inst.rootDir, "examples"));
        if (!keel::fs_is_dir(exRoot.as_ref())) continue;

        detail::PackageManifest mf;
        if (auto mfTxt = keel::fs_read_text(keel::path_join(inst.rootDir, "manifest.json")); mfTxt.is_ok()) {
            if (auto parsed = detail::parsePackageManifest(mfTxt.value().as_ref()); parsed.is_ok()) {
                mf = keel::move(parsed.value());
            }
        }

        if (!mf.examples.empty()) {
            for (keel::usize k = 0u; k < mf.examples.size(); ++k) {
                ExampleEntry e;
                e.packageName = inst.name.clone();
                e.domain = mf.examples[k].domain.empty() ? inst.name.clone() : mf.examples[k].domain.clone();
                e.relPath = mf.examples[k].path.clone();
                e.title = mf.examples[k].title.clone();
                e.isInstalled = true;
                out.push_back(keel::move(e));
            }
            continue;
        }

        keel::discard(keel::fs_walk_dir(exRoot.as_ref(), [&](const keel::DirEntry &ent) {
            if (!ent.is_file) return true;
            const keel::StringRef ext = keel::path_extension(ent.name);
            if (!keel::ascii_equals_ignore_case(ext, ".m") &&
                !keel::ascii_equals_ignore_case(ext, ".nk")) {
                return true;
            }
            const keel::String normFull = keel::path_normalize(ent.full_path);
            if (normFull.size() <= exRoot.size() + 1u) return true;
            keel::String rel = keel::String::from(normFull.as_ref().substr(exRoot.size() + 1u));
            for (keel::usize c = 0u; c < rel.size(); ++c) {
                if (rel[c] == '\\') rel[c] = '/';
            }
            ExampleEntry e;
            e.packageName = inst.name.clone();
            e.domain = inst.name.clone();
            e.title = rel.clone();
            if (auto src = keel::fs_read_text(normFull.as_ref()); src.is_ok()) {
                e.title = detail::extractLeadingScriptTitle(src.value().as_ref(), rel.as_ref());
            }
            e.relPath = keel::move(rel);
            e.isInstalled = true;
            out.push_back(keel::move(e));
            return true;
        }));
    }

    // 2. Append unloaded examples advertised in `registry.json`.
    if (!registryUrl_.empty()) {
        if (auto regText = detail::fetchArtifactText(registryUrl_.as_ref()); regText.is_ok()) {
            if (auto regRes = detail::parsePackageRegistry(regText.value().as_ref()); regRes.is_ok()) {
                const detail::PackageRegistry &reg = regRes.value();
                for (keel::usize i = 0u; i < reg.packages.size(); ++i) {
                    const detail::RegistryPackageEntry &re = reg.packages[i];
                    const detail::RegistryArtifact *art = detail::selectBestArtifact(re, currentPlatformTag());
                    if (art == nullptr) continue;

                    bool pkgInstalled = false;
                    for (keel::usize p = 0u; p < installed.size(); ++p) {
                        if (installed[p].name == re.name) {
                            pkgInstalled = true;
                            break;
                        }
                    }

                    for (keel::usize k = 0u; k < re.examples.size(); ++k) {
                        if (hasExample(re.name.as_ref(), re.examples[k].path.as_ref())) {
                            continue;
                        }
                        ExampleEntry e;
                        e.packageName = re.name.clone();
                        e.domain = !re.examples[k].domain.empty()
                            ? re.examples[k].domain.clone()
                            : (!re.domain.empty() ? re.domain.clone() : re.name.clone());
                        e.relPath = re.examples[k].path.clone();
                        e.title = re.examples[k].title.clone();
                        e.archiveBytes = art->bytes;
                        e.isInstalled = pkgInstalled;
                        out.push_back(keel::move(e));
                    }
                }
            }
        }
    }

    keel::sort(out.begin(), out.end(), [](const ExampleEntry &a, const ExampleEntry &b) {
        if (a.domain != b.domain) return a.domain < b.domain;
        return a.title < b.title;
    });
    return out;
}

keel::Result<keel::String> PackageManager::openExample(
    keel::StringRef packageName,
    keel::StringRef relExamplePath,
    keel::StringRef workspaceRoot,
    Engine *engine
)
{
    const keel::String pkg = detail::normalizePackageName(packageName);
    if (!detail::isValidPackageName(pkg.as_ref()) || relExamplePath.empty()) {
        return keel::Error{keel::ErrorCode::InvalidArgument, 0};
    }

    const keel::String pkgDir = keel::path_join(modulesDir_, pkg.as_ref());
    if (!keel::fs_is_dir(keel::path_join(pkgDir, "examples"))) {
        if (install(pkg.as_ref(), /*verbose=*/false) != 0) {
            return keel::Error{keel::ErrorCode::NotFound, 0};
        }
    }

    if (engine != nullptr) {
        keel::discard(load(pkg.as_ref(), *engine));
    }

    const keel::String srcExamplesDir = keel::path_normalize(keel::path_join(pkgDir, "examples"));
    const keel::String srcExampleFile = keel::path_normalize(keel::path_join(srcExamplesDir, relExamplePath));
    if (!keel::fs_is_strict_subpath(srcExamplesDir, srcExampleFile) ||
        !keel::fs_is_file(srcExampleFile.as_ref())) {
        return keel::Error{keel::ErrorCode::NotFound, 0};
    }

    auto defaultWorkspaceDir = []() -> keel::String {
        if constexpr (detail::hostIsWebAssembly()) {
            keel::String home = keel::path_normalize(detail::getUserHomeDir());
            keel::String proj = keel::path_normalize(keel::path_join(home.as_ref(), "projects").as_ref());
            if (keel::fs_is_dir(proj.as_ref())) {
                return proj;
            }
            return home;
        }
        return keel::String::from(".");
    };
    keel::String baseWs = workspaceRoot.empty()
        ? defaultWorkspaceDir()
        : keel::path_normalize(workspaceRoot);
    // Avoid nesting `<ws>/examples/<A>/examples/<B>` if `cwd` is already inside an `examples` directory.
    {
        keel::String slashWs = baseWs.clone();
        for (keel::usize i = 0u; i < slashWs.size(); ++i) {
            if (slashWs[i] == '\\') slashWs[i] = '/';
        }
        while (slashWs.size() > 1u && slashWs.back() == '/') {
            slashWs.pop_back();
        }
        const keel::usize nestedPos = slashWs.as_ref().find("/examples/");
        if (nestedPos != keel::kInvalidIndex) {
            baseWs = (nestedPos == 0u)
                ? keel::String::from("/")
                : keel::path_normalize(slashWs.as_ref().substr(0u, nestedPos));
        } else if (slashWs.as_ref().ends_with("/examples")) {
            const keel::usize tailPos = slashWs.size() - 9u;
            baseWs = (tailPos == 0u)
                ? keel::String::from("/")
                : keel::path_normalize(slashWs.as_ref().substr(0u, tailPos));
        }
        if constexpr (detail::hostIsWebAssembly()) {
            const keel::String homeNorm = keel::path_normalize(detail::getUserHomeDir());
            if (baseWs.empty() || baseWs.as_ref() == "/" ||
                (!homeNorm.empty() && homeNorm.as_ref() != "/" &&
                 baseWs != homeNorm && !keel::fs_is_strict_subpath(homeNorm.as_ref(), baseWs.as_ref()))) {
                baseWs = defaultWorkspaceDir();
            }
        }
    }
    const keel::String dstPkgExDir = keel::path_normalize(keel::path_join(baseWs, "examples", pkg.as_ref()));
    keel::String dstFile = keel::path_normalize(keel::path_join(dstPkgExDir, relExamplePath));
    if (!keel::fs_is_strict_subpath(dstPkgExDir, dstFile)) {
        return keel::Error{keel::ErrorCode::PermissionDenied, 0};
    }

    keel::discard(keel::fs_create_dirs(keel::path_dirname(dstFile.as_ref())));

    // Copy companion data files from `data/` into `<workspace>/examples/<pkg>/` so relative `load('foo.mat')` works.
    const keel::String pkgDataDir = keel::path_join(pkgDir, "data");
    if (keel::fs_is_dir(pkgDataDir.as_ref())) {
        keel::discard(keel::fs_read_dir(pkgDataDir.as_ref(), [&](const keel::DirEntry &ent) {
            if (ent.is_file) {
                const keel::String dstData = keel::path_join(dstPkgExDir, ent.name);
                if (!keel::fs_is_file(dstData.as_ref())) {
                    keel::discard(keel::fs_copy_file(ent.full_path, dstData.as_ref()));
                }
            }
            return true;
        }));
    }

    if (!keel::fs_is_file(dstFile.as_ref())) {
        const keel::Error cpErr = keel::fs_copy_file(srcExampleFile.as_ref(), dstFile.as_ref());
        if (cpErr.is_err()) {
            return cpErr;
        }
    }
    return keel::move(dstFile);
}

bool PackageManager::resolveLazyHelp(Engine &engine, keel::StringRef query)
{
    const keel::StringRef clean = query.trim();
    if (clean.empty()) return false;

    auto tryRegisterInstalled = [&](keel::StringRef pkgName) -> bool {
        const keel::String pkgDir = keel::path_join(modulesDir_, pkgName);
        const keel::String mfPath = keel::path_join(pkgDir, "manifest.json");
        if (!keel::fs_is_file(mfPath.as_ref())) return false;
        auto mfTxt = keel::fs_read_text(mfPath.as_ref());
        if (mfTxt.is_err()) return false;
        auto mfRes = detail::parsePackageManifest(mfTxt.value().as_ref());
        if (mfRes.is_err()) return false;
        const detail::PackageManifest &mf = mfRes.value();
        bool matches = (mf.name.as_ref() == clean);
        for (keel::usize i = 0u; !matches && i < mf.helpTopics.size(); ++i) {
            if (mf.helpTopics[i].as_ref() == clean) matches = true;
        }
        for (keel::usize i = 0u; !matches && i < mf.exports.size(); ++i) {
            if (mf.exports[i].as_ref() == clean) matches = true;
        }
        if (!matches) {
            const keel::String docMd = keel::path_join(pkgDir, "docs", keel::format("{}.md", clean));
            const keel::String docTxt = keel::path_join(pkgDir, "docs", keel::format("{}.txt", clean));
            if (keel::fs_is_file(docMd.as_ref()) || keel::fs_is_file(docTxt.as_ref())) {
                matches = true;
            }
        }
        if (matches) {
            detail::registerInstalledPackageDocs(pkgDir.as_ref(), mf, engine);
            return true;
        }
        return false;
    };

    // 1. Check already-installed packages first (zero network requests!).
    const auto installed = scanInstalled(&engine, /*includeResources=*/true);
    for (keel::usize i = 0u; i < installed.size(); ++i) {
        if (tryRegisterInstalled(installed[i].name.as_ref())) {
            return true;
        }
    }

    // 2. Check `registry.json` for a lazy package providing `query` in `helpTopics` or `name`.
    if (registryUrl_.empty()) {
        return false;
    }
    auto regText = detail::fetchArtifactText(registryUrl_.as_ref());
    if (regText.is_err()) return false;
    auto regRes = detail::parsePackageRegistry(regText.value().as_ref());
    if (regRes.is_err()) return false;

    const detail::PackageRegistry &reg = regRes.value();
    for (keel::usize i = 0u; i < reg.packages.size(); ++i) {
        const detail::RegistryPackageEntry &re = reg.packages[i];
        bool match = (re.name.as_ref() == clean);
        for (keel::usize k = 0u; !match && k < re.helpTopics.size(); ++k) {
            if (re.helpTopics[k].as_ref() == clean) match = true;
        }
        if (!match) continue;
        if (detail::selectBestArtifact(re, currentPlatformTag()) == nullptr) continue;
        if (install(re.name.as_ref(), /*verbose=*/false) == 0) {
            return tryRegisterInstalled(re.name.as_ref());
        }
    }
    return false;
}

} // namespace numkit::pkg
