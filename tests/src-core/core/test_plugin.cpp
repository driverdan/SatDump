#include "core/plugin.h"
#include "helpers/guards.h"
#include "helpers/temp_files.h"
#include "satdump_vars.h"
#include <catch2/catch_test_macros.hpp>
#include <filesystem>

#if defined(SATDUMP_TEST_PLUGIN_DEP) && defined(SATDUMP_TEST_BAD_ABI_PLUGIN)
#include <dlfcn.h>
#endif

// loadPlugins() is only pointed at a temporary ./plugins folder holding files that are not
// SatDump plugins, with LIBPATH redirected to an empty location so no installed plugins are
// touched. A private map is used instead of satdump::loaded_plugins.

namespace
{
    using test_helpers::CwdGuard;
    using test_helpers::TempDir;
    using test_helpers::writeFile;

    class DummyPlugin : public satdump::Plugin
    {
    public:
        std::string getID() { return "dummy_preexisting"; }
        void init() {}
    };
} // namespace

TEST_CASE("Plugin globals are created at startup", "[core][plugin]")
{
    CHECK(satdump::eventBus != nullptr);
    CHECK(satdump::taskScheduler != nullptr);
    CHECK(PLUGIN_ABI_VERSION == 1);
}

TEST_CASE("loadPlugins with no plugin directory loads nothing", "[core][plugin]")
{
    TempDir cwd("nodir");
    CwdGuard cg(cwd.path);
    test_helpers::ValueGuard lg(satdump::LIBPATH, (cwd.path / "no_system_libs").string() + "/");

    std::map<std::string, std::shared_ptr<satdump::Plugin>> plugins;
    CHECK_NOTHROW(loadPlugins(plugins));
    CHECK(plugins.empty());
}

TEST_CASE("loadPlugins skips non-plugin files and invalid libraries", "[core][plugin]")
{
    TempDir cwd("plugins");
    writeFile(cwd.path / "plugins" / "readme.txt", "not a library");
    writeFile(cwd.path / "plugins" / "broken.so", "not an ELF file either");
    writeFile(cwd.path / "plugins" / "nested" / "also_broken.so", "garbage");
    std::filesystem::create_directories(cwd.path / "plugins" / "dir.so"); // A directory with the extension

    // A real shared library that is not a SatDump plugin (no SATDUMP_ABI_VERSION symbol)
    for (const char *candidate : {"/usr/lib/x86_64-linux-gnu/libz.so.1", "/lib/x86_64-linux-gnu/libz.so.1", "/usr/lib/libz.so.1", "/usr/lib64/libz.so.1"})
    {
        if (std::filesystem::exists(candidate))
        {
            std::filesystem::copy_file(std::filesystem::canonical(candidate), cwd.path / "plugins" / "notaplugin.so");
            break;
        }
    }

    CwdGuard cg(cwd.path);
    test_helpers::ValueGuard lg(satdump::LIBPATH, (cwd.path / "no_system_libs").string() + "/");

    std::map<std::string, std::shared_ptr<satdump::Plugin>> plugins;
    plugins["dummy_preexisting"] = std::make_shared<DummyPlugin>();
    CHECK_NOTHROW(loadPlugins(plugins));

    // Nothing was added and existing entries are kept
    REQUIRE(plugins.size() == 1);
    CHECK(plugins.count("dummy_preexisting") == 1);
}

#if defined(SATDUMP_TEST_PLUGIN_DEP) && defined(SATDUMP_TEST_BAD_ABI_PLUGIN)
TEST_CASE("loadPlugins retry skips a plugin rejected for its ABI", "[core][plugin]")
{
    // ./plugins is searched before LIBPATH/plugins. The plugin fails to load at first,
    // as the library it needs is not loaded yet. It is then loaded from LIBPATH/plugins
    // (it is not a plugin, so it is skipped), and the retry loads the plugin, which
    // loadPlugin() rejects for its ABI version.
    //
    // That the retry ran is checked from the loader: the plugin ends up loaded, bound to
    // the copy of its dependency in LIBPATH/plugins, which is only loaded after the first
    // attempt at the plugin. Had the plugin loaded on the first attempt, its dependency
    // would have come from somewhere else.
    TempDir cwd("plugins_retry");
    std::filesystem::path bad_abi = SATDUMP_TEST_BAD_ABI_PLUGIN;
    std::filesystem::path dep = SATDUMP_TEST_PLUGIN_DEP;
    std::filesystem::create_directories(cwd.path / "plugins");
    std::filesystem::create_directories(cwd.path / "system" / "plugins");
    std::filesystem::copy_file(bad_abi, cwd.path / "plugins" / bad_abi.filename());
    std::filesystem::copy_file(dep, cwd.path / "system" / "plugins" / dep.filename());

    // The dependency must not be loaded yet, or the plugin would load on the first attempt
    REQUIRE(dlopen(dep.filename().c_str(), RTLD_LAZY | RTLD_NOLOAD) == nullptr);

    CwdGuard cg(cwd.path);
    test_helpers::ValueGuard lg(satdump::LIBPATH, (cwd.path / "system").string() + "/");

    std::map<std::string, std::shared_ptr<satdump::Plugin>> plugins;
    plugins["dummy_preexisting"] = std::make_shared<DummyPlugin>();
    CHECK_NOTHROW(loadPlugins(plugins));

    REQUIRE(plugins.size() == 1);
    CHECK(plugins.count("dummy_preexisting") == 1);

    // The plugin was loaded, and its dependency is the copy loaded from LIBPATH/plugins
    void *plugin_handle = dlopen((cwd.path / "plugins" / bad_abi.filename()).c_str(), RTLD_LAZY | RTLD_NOLOAD);
    REQUIRE(plugin_handle != nullptr);
    void *dep_symbol = dlsym(plugin_handle, "satdump_test_plugin_dep_value");
    REQUIRE(dep_symbol != nullptr);
    Dl_info info;
    REQUIRE(dladdr(dep_symbol, &info) != 0);
    REQUIRE(info.dli_fname != nullptr);
    CHECK(std::filesystem::equivalent(info.dli_fname, cwd.path / "system" / "plugins" / dep.filename()));
    dlclose(plugin_handle);
}
#endif
