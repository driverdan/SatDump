// A library that declares another plugin ABI version, and that needs plugin_dep.
// dlopen() fails on it until plugin_dep has been loaded; after that it loads, and
// loadPlugin() rejects it for its ABI version.
#include "core/plugin.h"

extern "C" int satdump_test_plugin_dep_value();

extern "C" __attribute__((visibility("default"))) const int SATDUMP_ABI_VERSION = PLUGIN_ABI_VERSION + 1;

extern "C" __attribute__((visibility("default"))) int satdump_test_bad_abi_plugin_value() { return satdump_test_plugin_dep_value(); }
