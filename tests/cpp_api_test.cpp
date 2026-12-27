// tests/cpp_api_test.cpp
//
// Direct C++ API and safety tests for numkit::pkg (<numkit/pkg.hpp>).

#include <gtest/gtest.h>

#include <keel/core.h>
#include <keel/format.h>
#include <keel/fs.h>
#include <keel/string.h>
#include <numkit/engine/engine.hpp>
#include <numkit/pkg.hpp>
#include <numkit/sys/process.hpp>

using namespace numkit::pkg;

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

TEST(PackageManagerTest, ListEmptyModulesDirectory)
{
    auto tmpBase = keel::fs_temp_dir();
    ASSERT_TRUE(tmpBase.is_ok());
    keel::String tmpDir = keel::path_join(tmpBase.value(), "numkit_empty_modules_test_dir");
    (void)keel::fs_remove_all(tmpDir);
    PackageManager pm(tmpDir.as_ref());
    keel::String out;
    keel::i32 rc = pm.list(out);
    (void)keel::fs_remove_all(tmpDir);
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

    (void)keel::fs_remove_all(tmpRoot);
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
    EXPECT_TRUE(outs[0].isText());
    EXPECT_EQ(outs[0].toString(), "standard");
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
    (void)keel::fs_remove_all(customDir);
    ASSERT_TRUE(keel::fs_create_dirs(customDir).is_ok());
    ASSERT_TRUE(keel::fs_write_text(
        keel::path_join(customDir, "manifest.json"),
        "{\n  \"name\": \"numkit-audio\",\n  \"version\": \"1.0.0\"\n}\n").is_ok());

    auto t = PackageManager::resolveTarget(customDir.as_ref());
    (void)keel::fs_remove_all(customDir);

    EXPECT_TRUE(t.isLocal);
    EXPECT_EQ(t.name, "audio");
    EXPECT_TRUE(t.isOfficial);
}
