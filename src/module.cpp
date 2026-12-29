// SPDX-License-Identifier: 0BSD
// src/module.cpp — Runtime binding for `pkg` builtin and lazy `help` / autoload registration.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/format.h>
#include <keel/ref.h>
#include <keel/string.h>
#include <numkit/engine/engine.hpp>
#include <numkit/pkg.hpp>
#include <numkit/value/error.hpp>

namespace numkit::pkg {
namespace {

void emitTextOrAssign(Engine &eng, keel::StringRef text, keel::usize nargout, keel::MutArrayRef<Value> outs)
{
    if (nargout > 0u && !outs.empty()) {
        outs[0u] = Value::fromString(text, eng.allocator());
    } else if (!text.empty()) {
        eng.outputText(text);
    }
}

void rt_pkg(keel::ArrayRef<Value> args, keel::usize nargout, keel::MutArrayRef<Value> outs, CallContext &ctx)
{
    Engine &eng = coreEngine(ctx);
    PackageManager pm;

    if (args.empty()) {
        keel::String buf;
        pm.list(buf);
        emitTextOrAssign(eng, buf.as_ref(), nargout, outs);
        return;
    }

    if (!args[0u].isText()) {
        throw Error("pkg: action must be a string (e.g. 'install', 'load', 'pack', 'list', 'avail', 'remove', 'mode')");
    }

    const keel::String action = args[0u].toString();
    if (action == "list" || action == "status") {
        bool includeAll = false;
        for (keel::usize i = 1u; i < args.size(); ++i) {
            if (args[i].isText()) {
                const keel::String flag = args[i].toString();
                if (flag == "--all" || flag == "-a") includeAll = true;
            }
        }
        keel::String buf;
        pm.list(buf, includeAll);
        emitTextOrAssign(eng, buf.as_ref(), nargout, outs);
    } else if (action == "avail" || action == "available" || action == "catalog" || action == "search") {
        keel::String buf;
        pm.avail(buf, &eng);
        emitTextOrAssign(eng, buf.as_ref(), nargout, outs);
    } else if (action == "pack") {
        const keel::String srcDir = (args.size() >= 2u && args[1u].isText())
            ? args[1u].toString()
            : keel::String::from(".");
        keel::String outPath;
        keel::String platOverride;
        for (keel::usize i = 2u; i < args.size(); ++i) {
            if (!args[i].isText()) continue;
            const keel::String tok = args[i].toString();
            if ((tok == "-o" || tok == "--output") && i + 1u < args.size() && args[i + 1u].isText()) {
                outPath = args[++i].toString();
            } else if (tok == "--platform" && i + 1u < args.size() && args[i + 1u].isText()) {
                platOverride = args[++i].toString();
            } else if (outPath.empty()) {
                outPath = tok.clone();
            }
        }
        auto packed = pm.pack(srcDir.as_ref(), outPath.as_ref(), platOverride.as_ref());
        if (packed.is_err()) {
            throw Error(keel::format("pkg pack failed for '{}': {}", srcDir, keel::error_message(packed.error())));
        }
        const keel::String msg = keel::format("Packed archive: {}\n", packed.value());
        emitTextOrAssign(eng, nargout > 0u ? packed.value().as_ref() : msg.as_ref(), nargout, outs);
    } else if (action == "update" || action == "upgrade") {
        keel::Array<keel::String> names;
        for (keel::usize i = 1u; i < args.size(); ++i) {
            if (args[i].isText()) {
                keel::String s = args[i].toString();
                if (s != "--all" && s != "-a") names.push_back(keel::move(s));
            }
        }
        if (pm.update(names.as_ref()) != 0) {
            throw Error("pkg update failed");
        }
    } else if (action == "mode") {
        if (args.size() >= 2u) {
            if (!args[1u].isText()) {
                throw Error("pkg mode: argument must be 'standard' or 'isolated'");
            }
            const keel::String m = args[1u].toString();
            if (m == "isolated" || m == "strict") {
                eng.setNamespaceMode(NamespaceMode::Isolated);
            } else if (m == "standard" || m == "global") {
                eng.setNamespaceMode(NamespaceMode::Standard);
            } else {
                throw Error(keel::format("pkg mode: unknown mode '{}' (expected 'standard' or 'isolated')", m));
            }
        }
        const keel::StringRef cur = (eng.namespaceMode() == NamespaceMode::Isolated)
            ? keel::StringRef("isolated")
            : keel::StringRef("standard");
        if (!outs.empty()) {
            outs[0u] = Value::fromString(cur, eng.allocator());
        }
    } else if (action == "install") {
        if (args.size() < 2u || !args[1u].isText()) {
            throw Error("pkg install: requires a package name, .nkpkg file, or URL");
        }
        bool installAll = false;
        bool forceHead = false;
        bool forceSource = false;
        keel::Array<keel::String> targets;
        for (keel::usize i = 1u; i < args.size(); ++i) {
            if (!args[i].isText()) continue;
            keel::String s = args[i].toString();
            if (s == "--all" || s == "-a") installAll = true;
            else if (s == "--head") forceHead = true;
            else if (s == "--from-source") forceSource = true;
            else targets.push_back(keel::move(s));
        }
        if (pm.installMany(targets.as_ref(), installAll, /*verbose=*/true, forceHead, forceSource) != 0) {
            throw Error("pkg install failed");
        }
        eng.outputText("Package installation complete.\n");
    } else if (action == "load") {
        if (args.size() < 2u || !args[1u].isText()) {
            throw Error("pkg load: requires a package name argument (e.g. pkg load signal)");
        }
        const keel::String name = args[1u].toString();
        keel::String targetNs;
        if (args.size() == 3u) {
            if (!args[2u].isText()) {
                throw Error("pkg load: target namespace must be a string");
            }
            targetNs = args[2u].toString();
        } else if (args.size() == 4u) {
            if (!args[2u].isText() || args[2u].toString() != "as" || !args[3u].isText()) {
                throw Error("pkg load: expected 'pkg load <pkg> as <namespace>'");
            }
            targetNs = args[3u].toString();
        } else if (args.size() > 4u) {
            throw Error("pkg load: too many arguments");
        }
        if (pm.load(name.as_ref(), eng, targetNs.as_ref()) != 0) {
            throw Error(keel::format("pkg load failed for '{}'", name));
        }
        eng.outputText(keel::format("Package '{}' loaded.\n", name));
    } else if (action == "remove" || action == "uninstall") {
        if (args.size() < 2u || !args[1u].isText()) {
            throw Error("pkg remove: requires a package name argument");
        }
        const keel::String name = args[1u].toString();
        if (pm.remove(name.as_ref(), &eng) != 0) {
            throw Error(keel::format("pkg remove failed for '{}'", name));
        }
        eng.outputText(keel::format("Package '{}' removed.\n", name));
    } else if (action == "build") {
        const keel::String dir = (args.size() >= 2u && args[1u].isText())
            ? args[1u].toString()
            : keel::String::from(".");
        if (pm.build(dir.as_ref()) != 0) {
            throw Error(keel::format("pkg build failed for directory '{}'", dir));
        }
    } else {
        throw Error(keel::format(
            "pkg: unknown action '{}'. Supported: 'install', 'load', 'pack', 'list', 'avail', 'remove', 'update', 'build', 'mode'",
            action));
    }
}

static constexpr HelpItem kPkgHelp[] = {
    {"pkg", "pkg(action, [args...])", "Manage, pack (.nkpkg), install, and load NumKit packages"},
};

} // namespace

void install(Engine &engine)
{
    engine.registerFunction("pkg", &rt_pkg);
    engine.registerHelpTopic("pkg", "Package manager for .nkpkg archives and extension modules.",
                             false, keel::ArrayRef<HelpItem>(kPkgHelp));
    engine.setLazyHelpResolver([](Engine &eng, keel::StringRef query) -> bool {
        PackageManager pm;
        return pm.resolveLazyHelp(eng, query);
    });
    PackageManager pm;
    pm.restoreAutoloadPackages(engine);
}

} // namespace numkit::pkg
