// SPDX-License-Identifier: 0BSD
// tests/cpp_api_test.cpp — Direct C++ API, `.nkpkg` lifecycle, lazy catalog/help, and security tests.

#include <gtest/gtest.h>

#include <keel/compress/zip.h>
#include <keel/core.h>
#include <keel/crypto/digest.h>
#include <keel/format.h>
#include <keel/fs.h>
#include <keel/json.h>
#include <keel/string.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>
#include <numkit/pkg.hpp>
#include <numkit/sys/process.hpp>
#ifdef NUMKIT_PKG_TEST_HAS_M_LANG
#include <numkit/m_lang/lang.hpp>
#endif

using namespace numkit::pkg;

namespace {

keel::String sha256HexOfFile(keel::StringRef path)
{
    auto bytes = keel::fs_read_file(path);
    if (bytes.is_err()) return {};
    const auto dig = keel::crypto::Sha256::hash(bytes.value().as_ref());
    static constexpr char kHex[16] = {
        '0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'
    };
    keel::String out;
    out.reserve(64u);
    for (keel::usize i = 0u; i < dig.size(); ++i) {
        out.push_back(kHex[(dig[i] >> 4u) & 0x0Fu]);
        out.push_back(kHex[dig[i] & 0x0Fu]);
    }
    return out;
}

void attachTestMLangIfAvailable(numkit::Engine &eng)
{
#ifdef NUMKIT_PKG_TEST_HAS_M_LANG
    numkit::m_lang::installLanguageRuntime(eng);
#else
    keel::unused(eng);
#endif
}

} // namespace

TEST(PackageManagerTest, ResolveOfficialNumkitPrefix)
{
    auto t = PackageManager::resolveTarget("numkit-signal");
    EXPECT_EQ(t.name, "signal");
    EXPECT_EQ(t.gitUrl, "https://github.com/numkit/signal.git");
    EXPECT_FALSE(t.isLocal);
    EXPECT_TRUE(t.tagOrBranch.empty());
}

TEST(PackageManagerTest, ResolveOfficialNumkitWithTag)
{
    auto t = PackageManager::resolveTarget("numkit-signal@v1.2.3");
    EXPECT_EQ(t.name, "signal");
    EXPECT_EQ(t.gitUrl, "https://github.com/numkit/signal.git");
    EXPECT_EQ(t.tagOrBranch, "v1.2.3");
}

TEST(PackageManagerTest, ResolveGitHubShorthand)
{
    auto t = PackageManager::resolveTarget("alice/dsp-filters");
    EXPECT_EQ(t.name, "dsp-filters");
    EXPECT_EQ(t.gitUrl, "https://github.com/alice/dsp-filters.git");
    EXPECT_FALSE(t.isLocal);
}

TEST(PackageManagerTest, ResolveFullGitUrl)
{
    auto t = PackageManager::resolveTarget("https://gitlab.com/company/telecom.git#main");
    EXPECT_EQ(t.name, "telecom");
    EXPECT_EQ(t.gitUrl, "https://gitlab.com/company/telecom.git");
    EXPECT_EQ(t.tagOrBranch, "main");
    EXPECT_FALSE(t.isLocal);
}

TEST(PackageManagerTest, ResolveBareNameDefaultsToNumkitOrg)
{
    auto t = PackageManager::resolveTarget("signal");
    EXPECT_EQ(t.name, "signal");
    EXPECT_EQ(t.gitUrl, "https://github.com/numkit/signal.git");
}

TEST(PackageManagerTest, ResolveNkpkgArchiveTargets)
{
    auto localTgt = PackageManager::resolveTarget("./ecglab-1.0.0-any.nkpkg");
    EXPECT_TRUE(localTgt.isArchive);
    EXPECT_TRUE(localTgt.isLocal);
    EXPECT_FALSE(localTgt.isUrl);
    EXPECT_EQ(localTgt.name, "ecglab");

    auto urlTgt = PackageManager::resolveTarget("https://numkit.dev/packages/ecglab-1.0.0-any.nkpkg");
    EXPECT_TRUE(urlTgt.isArchive);
    EXPECT_TRUE(urlTgt.isUrl);
    EXPECT_EQ(urlTgt.name, "ecglab");

    EXPECT_TRUE(PackageManager::isCompatiblePlatform("any"));
    EXPECT_TRUE(PackageManager::isCompatiblePlatform(PackageManager::currentPlatformTag()));
    EXPECT_TRUE(PackageManager::isCompatiblePlatform("cmdeck-riscv64", "cmdeck-riscv64"));
    EXPECT_FALSE(PackageManager::isCompatiblePlatform("cmdeck-riscv64", "windows-x64"));
}

TEST(PackageManagerTest, ListEmptyModulesDirectory)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    keel::String tmpDir = keel::path_join(tmpBase.value(), "numkit_empty_modules_test_dir");
    keel::discard(keel::fs_remove_all(tmpDir));
    PackageManager pm(tmpDir.as_ref());
    keel::String out;
    keel::i32 rc = pm.list(out);
    keel::discard(keel::fs_remove_all(tmpDir));
    EXPECT_EQ(rc, 0);
    EXPECT_NE(out.as_ref().find("no packages installed"), keel::kInvalidIndex);
}

TEST(PackageManagerTest, PackageManagerTraversalAndCommandInjectionBlocked)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    keel::String tmpRoot = keel::path_join(tmpBase.value(), "numkit_pkg_safety_test");
    keel::String modsDir = keel::path_join(tmpRoot, "modules");
    keel::String victimDir = keel::path_join(tmpRoot, "victim");
    ASSERT_TRUE(keel::fs_create_dirs(modsDir).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(victimDir).is_ok());
    keel::String keepTxt = keel::path_join(victimDir, "keep.txt");
    ASSERT_TRUE(keel::fs_write_text(keepTxt, "do not delete").is_ok());

    PackageManager pm(modsDir.as_ref());
    EXPECT_NE(pm.remove("../victim"), 0);
    EXPECT_NE(pm.remove(".."), 0);
    EXPECT_NE(pm.remove("."), 0);
    EXPECT_TRUE(keel::fs_exists(keepTxt));

    keel::String marker = keel::path_join(tmpRoot, "injected_marker");
    keel::String cmd = keel::format("sh; touch {}", marker);
    EXPECT_FALSE(numkit::sys::isCommandAvailable(cmd.as_ref()));
    EXPECT_FALSE(keel::fs_exists(marker));

    keel::discard(keel::fs_remove_all(tmpRoot));
}

TEST(PackageManagerTest, InstallRegistersPkgBuiltin)
{
    numkit::Engine engine;
    numkit::pkg::install(engine);
    EXPECT_TRUE(engine.hasFunction("pkg"));

    const numkit::ExternalFunc *fn = engine.findExternal("pkg", &engine.workspaceEnv());
    ASSERT_NE(fn, nullptr);
    const numkit::Value args[1] = {numkit::Value::fromString("mode", engine.allocator())};
    numkit::Value outs[1];
    numkit::CallContext ctx{&engine, &engine.workspaceEnv()};
    (*fn)(keel::ArrayRef<numkit::Value>(args, 1u), 1u, keel::MutArrayRef<numkit::Value>(outs, 1u), ctx);
    EXPECT_TRUE(outs[0u].isText());
    EXPECT_EQ(outs[0u].toString(), "standard");
}

TEST(PackageManagerTest, OfficialCatalogIncludesAllEightToolboxes)
{
    const auto &cat = PackageManager::officialCatalog();
    EXPECT_EQ(cat.size(), 8u);
    EXPECT_TRUE(PackageManager::isOfficialPackageName("signal"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("wavelet"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("stats"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("control"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("audio"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("comm"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("image"));
    EXPECT_TRUE(PackageManager::isOfficialPackageName("cas"));
}

TEST(PackageManagerTest, ResolveLocalDirectoryReadsManifestName)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    keel::String customDir = keel::path_join(tmpBase.value(), "numkit_arbitrary_plugin_folder_123");
    keel::discard(keel::fs_remove_all(customDir));
    ASSERT_TRUE(keel::fs_create_dirs(customDir).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(customDir, "manifest.json"),
        "{\n  \"name\": \"numkit-audio\",\n  \"version\": \"1.0.0\"\n}\n").is_ok());

    auto t = PackageManager::resolveTarget(customDir.as_ref());
    keel::discard(keel::fs_remove_all(customDir));

    EXPECT_TRUE(t.isLocal);
    EXPECT_EQ(t.name, "audio");
    EXPECT_TRUE(t.isOfficial);
}

TEST(PackageManagerTest, PackInstallLoadAutoloadAndRemoveNkpkgWithoutGitOrCmake)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    const keel::String root = keel::path_join(tmpBase.value(), "numkit_nkpkg_e2e_test");
    keel::discard(keel::fs_remove_all(root));

    const keel::String pkgSrc = keel::path_join(root, "ecglab_src");
    const keel::String modsDir = keel::path_join(root, "installed_modules");
    const keel::String archiveOut = keel::path_join(root, "dist", "ecglab-1.2.0-any.nkpkg");

    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(pkgSrc, "src")).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(pkgSrc, "docs")).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(pkgSrc, "examples")).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(pkgSrc, "data")).is_ok());

    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(pkgSrc, "manifest.json"),
        "{\n"
        "  \"formatVersion\": 1,\n"
        "  \"name\": \"ecglab\",\n"
        "  \"version\": \"1.2.0\",\n"
        "  \"description\": \"ECG Signal Analysis Toolkit\",\n"
        "  \"author\": \"NumKit\",\n"
        "  \"license\": \"0BSD\",\n"
        "  \"platform\": \"any\",\n"
        "  \"exports\": [\"ecg_energy\"]\n"
        "}\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(keel::path_join(pkgSrc, "README.md"), "# ecglab\nECG toolkit.\n").is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(pkgSrc, "src", "ecg_energy.m"),
        "% Compute 2-sample energy a^2 + b^2\n"
        "function e = ecg_energy(a, b)\n"
        "    e = a * a + b * b;\n"
        "end\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(pkgSrc, "docs", "ecg_energy.md"),
        "# Compute total energy of an ECG vector\n"
        "Syntax: e = ecg_energy(x)\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(pkgSrc, "examples", "ecg_demo.m"),
        "%% ECG Energy Demo\n"
        "e = ecg_energy([3, 4]);\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(keel::path_join(pkgSrc, "data", "lead_ii.csv"), "0.1,0.5,1.2\n").is_ok());

    PackageManager pm(modsDir.as_ref());
    auto packed = pm.pack(pkgSrc.as_ref(), archiveOut.as_ref());
    ASSERT_TRUE(packed.is_ok());
    EXPECT_TRUE(keel::fs_is_file(archiveOut.as_ref()));
    EXPECT_TRUE(keel::fs_is_file(keel::format("{}.sha256", archiveOut).as_ref()));

    const keel::u64 genBefore = PackageManager::mutationGeneration();
    ASSERT_EQ(pm.install(archiveOut.as_ref(), /*verbose=*/false), 0);
    EXPECT_GT(PackageManager::mutationGeneration(), genBefore);

    keel::String listOut;
    EXPECT_EQ(pm.list(listOut), 0);
    EXPECT_NE(listOut.as_ref().find("ecglab"), keel::kInvalidIndex);
    EXPECT_NE(listOut.as_ref().find("1.2.0"), keel::kInvalidIndex);

    numkit::Engine eng;
    attachTestMLangIfAvailable(eng);
    numkit::pkg::install(eng);
    ASSERT_EQ(pm.load("ecglab", eng), 0);

#ifdef NUMKIT_PKG_TEST_HAS_M_LANG
    auto evalRes = eng.evalSafe("ecg_energy(3, 4)");
    ASSERT_TRUE(evalRes.ok) << evalRes.errorMessage.c_str();
    EXPECT_NEAR(evalRes.value.toScalar(), 25.0, 1e-12);

    auto helpRes = eng.evalSafe("h = help('ecg_energy'); h;");
    ASSERT_TRUE(helpRes.ok) << helpRes.errorMessage.c_str();
    EXPECT_TRUE(helpRes.value.isText());
    EXPECT_NE(helpRes.value.toString().as_ref().find("ECG vector"), keel::kInvalidIndex);

    // Verify autoload restoration into a brand-new Engine session (simulates browser F5 restart).
    numkit::Engine restartedEng;
    attachTestMLangIfAvailable(restartedEng);
    pm.restoreAutoloadPackages(restartedEng);
    auto evalAfterRestart = restartedEng.evalSafe("ecg_energy(5, 12)");
    ASSERT_TRUE(evalAfterRestart.ok) << evalAfterRestart.errorMessage.c_str();
    EXPECT_NEAR(evalAfterRestart.value.toScalar(), 169.0, 1e-12);
#endif

    EXPECT_EQ(pm.remove("ecglab", &eng), 0);
    EXPECT_FALSE(keel::fs_exists(keel::path_join(modsDir, "ecglab")));
    for (keel::usize i = 0u; i < eng.path().size(); ++i) {
        EXPECT_EQ(eng.path()[i].as_ref().find("ecglab"), keel::kInvalidIndex);
    }
    keel::discard(keel::fs_remove_all(root));
}

TEST(PackageManagerTest, RegistryLazyOpenExampleAndLazyHelpResolution)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    const keel::String root = keel::path_join(tmpBase.value(), "numkit_nkpkg_lazy_registry_test");
    keel::discard(keel::fs_remove_all(root));

    const keel::String srcBundle = keel::path_join(root, "src_ctrl_docs");
    const keel::String repoDir = keel::path_join(root, "packages");
    const keel::String modsDir = keel::path_join(root, "modules");
    const keel::String wsDir = keel::path_join(root, "workspace");

    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(srcBundle, "docs")).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(srcBundle, "examples")).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(keel::path_join(srcBundle, "data")).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(repoDir).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(wsDir).is_ok());

    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(srcBundle, "manifest.json"),
        "{\n"
        "  \"formatVersion\": 1,\n"
        "  \"name\": \"ctrl-guide\",\n"
        "  \"version\": \"1.0.0\",\n"
        "  \"description\": \"Control Systems Lazy Examples & Reference\",\n"
        "  \"platform\": \"any\",\n"
        "  \"kind\": \"resource\"\n"
        "}\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(srcBundle, "docs", "lqr_lazy_ref.md"),
        "# Linear-Quadratic Regulator Design Reference\n"
        "Syntax: [K, S, P] = lqr_lazy_ref(A, B, Q, R)\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(srcBundle, "examples", "step_response_demo.m"),
        "%% Closed-Loop Step Response Showcase\n"
        "x = [1, 2, 3];\n"
    ).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(srcBundle, "data", "plant_params.csv"),
        "1.0,0.5\n"
    ).is_ok());

    PackageManager pm(modsDir.as_ref());
    const keel::String nkpkgPath = keel::path_join(repoDir, "ctrl-guide-1.0.0-any.nkpkg");
    ASSERT_TRUE(pm.pack(srcBundle.as_ref(), nkpkgPath.as_ref()).is_ok());

    const auto st = keel::fs_stat(nkpkgPath.as_ref());
    ASSERT_TRUE(st.is_ok());
    const keel::String sha = sha256HexOfFile(nkpkgPath.as_ref());
    ASSERT_EQ(sha.size(), 64u);

    const keel::String regPath = keel::path_join(repoDir, "registry.json");
    const keel::String regJson = keel::format(
        "{{\n"
        "  \"formatVersion\": 1,\n"
        "  \"packages\": [\n"
        "    {{\n"
        "      \"name\": \"ctrl-guide\",\n"
        "      \"version\": \"1.0.0\",\n"
        "      \"description\": \"Control Systems Lazy Examples & Reference\",\n"
        "      \"domain\": \"control\",\n"
        "      \"kind\": \"resource\",\n"
        "      \"artifacts\": [\n"
        "        {{ \"platform\": \"any\", \"url\": \"ctrl-guide-1.0.0-any.nkpkg\", \"bytes\": {}, \"sha256\": \"{}\" }}\n"
        "      ],\n"
        "      \"examples\": [\n"
        "        {{ \"path\": \"step_response_demo.m\", \"title\": \"Closed-Loop Step Response Showcase\", \"domain\": \"control\" }}\n"
        "      ],\n"
        "      \"helpTopics\": [\"lqr_lazy_ref\"]\n"
        "    }}\n"
        "  ]\n"
        "}}\n",
        st.value().size,
        sha
    );
    ASSERT_TRUE(keel::fs_write_text(regPath.as_ref(), regJson.as_ref()).is_ok());
    pm.setRegistryUrl(regPath.as_ref());

    // Resource bundle is NOT unpacked before demand, and hidden from default `list`.
    EXPECT_FALSE(keel::fs_exists(keel::path_join(modsDir, "ctrl-guide")));
    const auto exBefore = pm.queryExamples();
    ASSERT_EQ(exBefore.size(), 1u);
    EXPECT_FALSE(exBefore[0u].isInstalled);
    EXPECT_EQ(exBefore[0u].domain, "control");

    // 1. Lazy help resolution fetches & registers `lqr_lazy_ref` on demand.
    numkit::Engine eng;
    attachTestMLangIfAvailable(eng);
    ASSERT_TRUE(pm.resolveLazyHelp(eng, "lqr_lazy_ref"));
    EXPECT_TRUE(keel::fs_exists(keel::path_join(modsDir, "ctrl-guide")));

    // Default `scanInstalled(includeResources=false)` hides `kind: "resource"`, while `true` includes it.
    EXPECT_EQ(pm.scanInstalled(&eng, false).size(), 0u);
    EXPECT_EQ(pm.scanInstalled(&eng, true).size(), 1u);

    // 2. `openExample` copies example + companion data into `<workspace>/examples/ctrl-guide/`,
    //    even if the caller's cwd is already nested inside `<workspace>/examples/graphics`!
    const keel::String nestedCwd = keel::path_join(wsDir, "examples", "graphics");
    ASSERT_TRUE(keel::fs_create_dirs(nestedCwd).is_ok());
    auto openedPath = pm.openExample("ctrl-guide", "step_response_demo.m", nestedCwd.as_ref(), &eng);
    ASSERT_TRUE(openedPath.is_ok());
    EXPECT_TRUE(keel::fs_is_file(openedPath.value().as_ref()));
    EXPECT_EQ(openedPath.value().as_ref().find("graphics"), keel::kInvalidIndex);
    EXPECT_TRUE(keel::fs_is_file(keel::path_join(wsDir, "examples", "ctrl-guide", "step_response_demo.m")));
    EXPECT_TRUE(keel::fs_is_file(keel::path_join(wsDir, "examples", "ctrl-guide", "plant_params.csv")));

    // 3. Static built-in toolbox registration marks `isStaticBuiltin` in `queryCatalog`.
    numkit::PluginLoader::registerStaticModule(
        "signal",
        [](numkit::PluginContext &) {},
        "{\"name\":\"signal\",\"version\":\"0.1.0\",\"exports\":[\"butter\"]}"
    );
    numkit::Engine staticEng;
    const auto cat = pm.queryCatalog(&staticEng, /*includeResources=*/false);
    bool foundStaticSignal = false;
    for (keel::usize i = 0u; i < cat.size(); ++i) {
        if (cat[i].name == "signal") {
            foundStaticSignal = cat[i].isStaticBuiltin;
            break;
        }
    }
    EXPECT_TRUE(foundStaticSignal);

    keel::discard(keel::fs_remove_all(root));
}

TEST(PackageManagerTest, SecurityRejectsZipSlipTamperedShaAndIncompatiblePlatform)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    const keel::String root = keel::path_join(tmpBase.value(), "numkit_nkpkg_security_test");
    keel::discard(keel::fs_remove_all(root));
    const keel::String modsDir = keel::path_join(root, "modules");
    ASSERT_TRUE(keel::fs_create_dirs(modsDir).is_ok());

    PackageManager pm(modsDir.as_ref());

    // 1. Zip Slip traversal (`../evil.m`) must be rejected.
    {
        keel::compress::ZipWriter zw;
        const keel::StringRef mf = "{\"name\":\"evilpkg\",\"version\":\"1.0.0\",\"platform\":\"any\"}";
        const keel::StringRef payload = "disp('pwned');";
        ASSERT_TRUE(zw.add_file("manifest.json", keel::ByteRef(reinterpret_cast<const keel::u8 *>(mf.data()), mf.size())).is_ok());
        ASSERT_TRUE(zw.add_file("../evil.m", keel::ByteRef(reinterpret_cast<const keel::u8 *>(payload.data()), payload.size())).is_ok());
        const auto zipBytes = zw.finish();
        const keel::String evilArchive = keel::path_join(root, "evilpkg-1.0.0-any.nkpkg");
        ASSERT_TRUE(keel::fs_write_file(evilArchive.as_ref(), zipBytes.as_ref()).is_ok());

        EXPECT_NE(pm.install(evilArchive.as_ref(), /*verbose=*/false), 0);
        EXPECT_FALSE(keel::fs_exists(keel::path_join(root, "evil.m")));
        EXPECT_FALSE(keel::fs_exists(keel::path_join(modsDir, "evilpkg")));
    }

    // 2. Tampered SHA-256 sidecar must be rejected atomically.
    {
        keel::compress::ZipWriter zw;
        const keel::StringRef mf = "{\"name\":\"goodpkg\",\"version\":\"1.0.0\",\"platform\":\"any\"}";
        ASSERT_TRUE(zw.add_file("manifest.json", keel::ByteRef(reinterpret_cast<const keel::u8 *>(mf.data()), mf.size())).is_ok());
        const auto zipBytes = zw.finish();
        const keel::String goodArchive = keel::path_join(root, "goodpkg-1.0.0-any.nkpkg");
        ASSERT_TRUE(keel::fs_write_file(goodArchive.as_ref(), zipBytes.as_ref()).is_ok());
        ASSERT_TRUE(keel::fs_write_text(
            keel::format("{}.sha256", goodArchive),
            "0000000000000000000000000000000000000000000000000000000000000000  goodpkg-1.0.0-any.nkpkg\n"
        ).is_ok());

        EXPECT_NE(pm.install(goodArchive.as_ref(), /*verbose=*/false), 0);
        EXPECT_FALSE(keel::fs_exists(keel::path_join(modsDir, "goodpkg")));
    }

    // 3. Incompatible target platform must be rejected.
    {
        const keel::StringRef otherPlat = (PackageManager::currentPlatformTag() == "cmdeck-loongarch64")
            ? keel::StringRef("macos-x64")
            : keel::StringRef("cmdeck-loongarch64");
        const keel::String mf = keel::format(
            "{{\"name\":\"platpkg\",\"version\":\"1.0.0\",\"platform\":\"{}\"}}", otherPlat
        );
        keel::compress::ZipWriter zw;
        ASSERT_TRUE(zw.add_file("manifest.json", keel::ByteRef(reinterpret_cast<const keel::u8 *>(mf.data()), mf.size())).is_ok());
        const auto zipBytes = zw.finish();
        const keel::String platArchive = keel::path_join(root, "platpkg-1.0.0.nkpkg");
        ASSERT_TRUE(keel::fs_write_file(platArchive.as_ref(), zipBytes.as_ref()).is_ok());

        EXPECT_NE(pm.install(platArchive.as_ref(), /*verbose=*/false), 0);
        EXPECT_FALSE(keel::fs_exists(keel::path_join(modsDir, "platpkg")));
    }

    keel::discard(keel::fs_remove_all(root));
}
