// tests/cpp_api_test.cpp
//
// Direct C++ API and safety tests for numkit::pkg (<numkit/pkg.hpp>).

#include <gtest/gtest.h>

#include <keel/core.h>
#include <keel/format.h>
#include <keel/fs.h>
#include <keel/string.h>
#include <numkit/core/engine.hpp>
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

TEST(PackageManagerTest, HookAndInstallRegisterPkgBuiltin)
{
    numkit::Engine engine;
    numkit::Engine::runStandardLibraryHooks(engine);
    EXPECT_TRUE(engine.hasFunction("pkg"));

    numkit::Value modeVal = engine.eval("pkg('mode');");
    EXPECT_TRUE(modeVal.isText());
    EXPECT_EQ(modeVal.toString(), "compat");
}
