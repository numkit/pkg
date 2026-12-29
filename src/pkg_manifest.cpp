// SPDX-License-Identifier: 0BSD
// src/pkg_manifest.cpp — Parser and deterministic writer for `manifest.json` & `registry.json`.

#include "pkg_manifest.hpp"
#include "pkg_platform.hpp"

#include <keel/json.h>
#include <keel/utf8.h>

namespace numkit::pkg::detail {

namespace {

void parseStringArrayField(keel::json::ObjectView obj, keel::StringRef key, keel::Array<keel::String> &out)
{
    const keel::json::ValueView val = obj[key];
    if (!val.is_array()) {
        return;
    }
    const keel::json::ArrayView arr = val.array_or_empty();
    for (keel::usize i = 0u; i < arr.size(); ++i) {
        if (const auto s = arr[i].as_str(); s.has_value() && !s->empty()) {
            out.push_back(keel::String::from(*s));
        }
    }
}

void parseExamplesArray(keel::json::ObjectView obj, keel::StringRef defaultDomain,
                        keel::Array<ManifestExampleMeta> &out)
{
    const keel::json::ValueView val = obj["examples"];
    if (!val.is_array()) {
        return;
    }
    const keel::json::ArrayView arr = val.array_or_empty();
    for (keel::usize i = 0u; i < arr.size(); ++i) {
        const keel::json::ValueView elem = arr[i];
        if (elem.is_string()) {
            const keel::StringRef p = elem.str_or();
            if (!p.empty()) {
                ManifestExampleMeta ex;
                ex.path = keel::String::from(p);
                ex.title = keel::String::from(p);
                ex.domain = keel::String::from(defaultDomain);
                out.push_back(keel::move(ex));
            }
        } else if (elem.is_object()) {
            const keel::json::ObjectView eo = elem.object_or_empty();
            const keel::StringRef p = eo["path"].str_or();
            if (p.empty()) {
                continue;
            }
            ManifestExampleMeta ex;
            ex.path = keel::String::from(p);
            const keel::StringRef t = eo["title"].str_or();
            ex.title = t.empty() ? keel::String::from(p) : keel::String::from(t);
            const keel::StringRef dom = eo["domain"].str_or();
            ex.domain = dom.empty() ? keel::String::from(defaultDomain) : keel::String::from(dom);
            out.push_back(keel::move(ex));
        }
    }
}

void writeStringArray(keel::json::Writer &w, keel::StringRef key, keel::ArrayRef<keel::String> items)
{
    if (items.empty()) {
        return;
    }
    w.key(key);
    w.begin_array();
    for (keel::usize i = 0u; i < items.size(); ++i) {
        w.string_value(items[i].as_ref());
    }
    w.end_array();
}

void writeExamplesArray(keel::json::Writer &w, keel::ArrayRef<ManifestExampleMeta> items)
{
    if (items.empty()) {
        return;
    }
    w.key("examples");
    w.begin_array();
    for (keel::usize i = 0u; i < items.size(); ++i) {
        w.begin_object();
        w.field("path", items[i].path.as_ref());
        w.field("title", items[i].title.as_ref());
        if (!items[i].domain.empty()) {
            w.field("domain", items[i].domain.as_ref());
        }
        w.end_object();
    }
    w.end_array();
}

} // namespace

bool isSafePackageIdentifier(keel::StringRef name) noexcept
{
    if (name.empty() || name == "." || name == ".." || name[0u] == '-') {
        return false;
    }
    for (keel::usize i = 0u; i < name.size(); ++i) {
        const keel::u8 ch = keel::as<keel::u8>(name[i]);
        if (!(keel::is_ascii_alnum(ch) || ch == '_' || ch == '-' || ch == '.')) {
            return false;
        }
    }
    return true;
}

keel::String normalizePackageName(keel::StringRef raw)
{
    keel::StringRef clean = raw.trim();
    if (clean.starts_with("numkit-") && clean.size() > 7u) {
        clean = clean.substr(7u);
    } else if (clean.starts_with("numkit_") && clean.size() > 7u) {
        clean = clean.substr(7u);
    }
    return keel::String::from(clean);
}

keel::String extractLeadingScriptTitle(keel::StringRef scriptSource, keel::StringRef fallbackFileName)
{
    keel::usize pos = 0u;
    if (scriptSource.size() >= 3u &&
        keel::as<keel::u8>(scriptSource[0u]) == 0xEFu &&
        keel::as<keel::u8>(scriptSource[1u]) == 0xBBu &&
        keel::as<keel::u8>(scriptSource[2u]) == 0xBFu) {
        pos = 3u;
    }
    while (pos < scriptSource.size()) {
        const keel::usize nl = scriptSource.find('\n', pos);
        const keel::usize end = (nl == keel::kInvalidIndex) ? scriptSource.size() : nl;
        keel::StringRef line = scriptSource.substr(pos, end - pos).trim();
        if (!line.empty()) {
            if (line[0u] == '%' || (line.size() >= 2u && line[0u] == '/' && line[1u] == '/')) {
                while (!line.empty() && (line[0u] == '%' || line[0u] == '/' || line[0u] == ' ' || line[0u] == '\t' || line[0u] == '=' || line[0u] == '-')) {
                    line = line.substr(1u);
                }
                line = line.trim();
                if (!line.empty()) {
                    return keel::String::from(line);
                }
            } else {
                break;
            }
        }
        if (nl == keel::kInvalidIndex) {
            break;
        }
        pos = nl + 1u;
    }
    return keel::String::from(fallbackFileName);
}

keel::Result<PackageManifest> parsePackageManifest(keel::StringRef jsonText)
{
    auto docRes = keel::json::parse(jsonText);
    if (docRes.is_err()) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }
    const keel::json::ValueView root = docRes.value().root();
    if (!root.is_object()) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }
    const keel::json::ObjectView obj = root.object_or_empty();

    PackageManifest mf;
    mf.formatVersion = obj["formatVersion"].u32_or(1u);
    mf.name = normalizePackageName(obj["name"].str_or());
    if (!isSafePackageIdentifier(mf.name.as_ref())) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }

    const keel::StringRef ver = obj["version"].str_or();
    mf.version = ver.empty() ? keel::String::from("0.1.0") : keel::String::from(ver);
    mf.description = keel::String::from(obj["description"].str_or());
    mf.author = keel::String::from(obj["author"].str_or());
    mf.license = keel::String::from(obj["license"].str_or());

    const keel::StringRef plat = obj["platform"].str_or("any");
    mf.platform = plat.empty() ? keel::String::from("any") : keel::String::from(plat);
    if (!isKnownCanonicalPlatform(mf.platform.as_ref())) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }

    const keel::StringRef kindStr = obj["kind"].str_or("package");
    if (kindStr == "resource") {
        mf.kind = PackageKind::Resource;
    } else {
        mf.kind = PackageKind::Package;
    }

    mf.minNumkitVersion = keel::String::from(obj["minNumkitVersion"].str_or());
    mf.library = keel::String::from(obj["library"].str_or());
    mf.resolvedVersion = keel::String::from(obj["resolved_version"].str_or());
    mf.ref = keel::String::from(obj["ref"].str_or());
    mf.commit = keel::String::from(obj["commit"].str_or());
    mf.gitUrl = keel::String::from(obj["git_url"].str_or());

    parseStringArrayField(obj, "dependencies", mf.dependencies);
    parseStringArrayField(obj, "paths", mf.paths);
    parseStringArrayField(obj, "exports", mf.exports);
    if (mf.exports.empty()) {
        parseStringArrayField(obj, "functions", mf.exports);
    }
    parseStringArrayField(obj, "varDeclCommands", mf.varDeclCommands);
    parseExamplesArray(obj, mf.name.as_ref(), mf.examples);
    parseStringArrayField(obj, "helpTopics", mf.helpTopics);
    return mf;
}

keel::String serializePackageManifest(const PackageManifest &mf)
{
    keel::String out;
    keel::json::WriteOptions opts{};
    opts.pretty = true;
    opts.indent_spaces = 2u;
    keel::json::Writer w(out, opts);

    w.begin_object();
    w.field("formatVersion", mf.formatVersion);
    w.field("name", mf.name.as_ref());
    w.field("version", mf.version.as_ref());
    if (!mf.description.empty()) w.field("description", mf.description.as_ref());
    if (!mf.author.empty()) w.field("author", mf.author.as_ref());
    if (!mf.license.empty()) w.field("license", mf.license.as_ref());
    w.field("platform", mf.platform.empty() ? keel::StringRef("any") : mf.platform.as_ref());
    w.field("kind", mf.kind == PackageKind::Resource ? keel::StringRef("resource") : keel::StringRef("package"));
    if (!mf.minNumkitVersion.empty()) w.field("minNumkitVersion", mf.minNumkitVersion.as_ref());
    w.field("library", mf.library.as_ref());
    if (!mf.resolvedVersion.empty()) w.field("resolved_version", mf.resolvedVersion.as_ref());
    if (!mf.ref.empty()) w.field("ref", mf.ref.as_ref());
    if (!mf.commit.empty()) w.field("commit", mf.commit.as_ref());
    if (!mf.gitUrl.empty()) w.field("git_url", mf.gitUrl.as_ref());

    writeStringArray(w, "dependencies", mf.dependencies.as_ref());
    writeStringArray(w, "paths", mf.paths.as_ref());
    writeStringArray(w, "exports", mf.exports.as_ref());
    writeStringArray(w, "varDeclCommands", mf.varDeclCommands.as_ref());
    writeExamplesArray(w, mf.examples.as_ref());
    writeStringArray(w, "helpTopics", mf.helpTopics.as_ref());
    w.end_object();
    w.finish();
    out.push_back('\n');
    return out;
}

keel::Result<PackageRegistry> parsePackageRegistry(keel::StringRef jsonText)
{
    auto docRes = keel::json::parse(jsonText);
    if (docRes.is_err()) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }
    const keel::json::ValueView root = docRes.value().root();
    if (!root.is_object()) {
        return keel::Error{keel::ErrorCode::InvalidData, 0};
    }
    const keel::json::ObjectView obj = root.object_or_empty();

    PackageRegistry reg;
    reg.formatVersion = obj["formatVersion"].u32_or(1u);
    const keel::json::ValueView pkgsVal = obj["packages"];
    if (!pkgsVal.is_array()) {
        return reg;
    }

    const keel::json::ArrayView arr = pkgsVal.array_or_empty();
    for (keel::usize i = 0u; i < arr.size(); ++i) {
        if (!arr[i].is_object()) {
            continue;
        }
        const keel::json::ObjectView po = arr[i].object_or_empty();
        RegistryPackageEntry ent;
        ent.name = normalizePackageName(po["name"].str_or());
        if (!isSafePackageIdentifier(ent.name.as_ref())) {
            continue;
        }
        ent.version = keel::String::from(po["version"].str_or("0.1.0"));
        ent.description = keel::String::from(po["description"].str_or());
        ent.author = keel::String::from(po["author"].str_or());
        ent.license = keel::String::from(po["license"].str_or());
        const keel::StringRef dom = po["domain"].str_or();
        ent.domain = dom.empty() ? ent.name.clone() : keel::String::from(dom);
        ent.kind = (po["kind"].str_or("package") == "resource") ? PackageKind::Resource : PackageKind::Package;

        parseStringArrayField(po, "dependencies", ent.dependencies);
        parseExamplesArray(po, ent.domain.as_ref(), ent.examples);
        parseStringArrayField(po, "helpTopics", ent.helpTopics);

        const keel::json::ValueView artsVal = po["artifacts"];
        if (artsVal.is_array()) {
            const keel::json::ArrayView arts = artsVal.array_or_empty();
            for (keel::usize k = 0u; k < arts.size(); ++k) {
                if (!arts[k].is_object()) continue;
                const keel::json::ObjectView ao = arts[k].object_or_empty();
                const keel::StringRef plat = ao["platform"].str_or();
                const keel::StringRef url = ao["url"].str_or();
                if (plat.empty() || url.empty() || !isKnownCanonicalPlatform(plat)) {
                    continue;
                }
                RegistryArtifact art;
                art.platform = keel::String::from(plat);
                art.url = keel::String::from(url);
                art.sha256 = keel::String::from(ao["sha256"].str_or());
                art.bytes = ao["bytes"].u64_or(0ULL);
                ent.artifacts.push_back(keel::move(art));
            }
        }
        reg.packages.push_back(keel::move(ent));
    }
    return reg;
}

keel::String serializePackageRegistry(const PackageRegistry &reg)
{
    keel::String out;
    keel::json::WriteOptions opts{};
    opts.pretty = true;
    opts.indent_spaces = 2u;
    keel::json::Writer w(out, opts);

    w.begin_object();
    w.field("formatVersion", reg.formatVersion);
    w.key("packages");
    w.begin_array();
    for (keel::usize i = 0u; i < reg.packages.size(); ++i) {
        const RegistryPackageEntry &p = reg.packages[i];
        w.begin_object();
        w.field("name", p.name.as_ref());
        w.field("version", p.version.as_ref());
        if (!p.description.empty()) w.field("description", p.description.as_ref());
        if (!p.author.empty()) w.field("author", p.author.as_ref());
        if (!p.license.empty()) w.field("license", p.license.as_ref());
        if (!p.domain.empty()) w.field("domain", p.domain.as_ref());
        w.field("kind", p.kind == PackageKind::Resource ? keel::StringRef("resource") : keel::StringRef("package"));
        writeStringArray(w, "dependencies", p.dependencies.as_ref());

        w.key("artifacts");
        w.begin_array();
        for (keel::usize k = 0u; k < p.artifacts.size(); ++k) {
            const RegistryArtifact &a = p.artifacts[k];
            w.begin_object();
            w.field("platform", a.platform.as_ref());
            w.field("url", a.url.as_ref());
            w.field("bytes", a.bytes);
            if (!a.sha256.empty()) w.field("sha256", a.sha256.as_ref());
            w.end_object();
        }
        w.end_array();

        writeExamplesArray(w, p.examples.as_ref());
        writeStringArray(w, "helpTopics", p.helpTopics.as_ref());
        w.end_object();
    }
    w.end_array();
    w.end_object();
    w.finish();
    out.push_back('\n');
    return out;
}

const RegistryArtifact *selectBestArtifact(
    const RegistryPackageEntry &entry,
    keel::StringRef hostPlatform
) noexcept
{
    const RegistryArtifact *anyFallback = nullptr;
    for (keel::usize i = 0u; i < entry.artifacts.size(); ++i) {
        const RegistryArtifact &art = entry.artifacts[i];
        if (art.platform.as_ref() == hostPlatform) {
            return &art;
        }
        if (art.platform.as_ref() == "any" && anyFallback == nullptr) {
            anyFallback = &art;
        }
    }
    return anyFallback;
}

} // namespace numkit::pkg::detail
