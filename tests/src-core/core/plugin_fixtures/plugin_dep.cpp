// A plain shared library, not a SatDump plugin. bad_abi_plugin needs it, so that
// plugin can only be loaded after this library has been.
extern "C" __attribute__((visibility("default"))) int satdump_test_plugin_dep_value() { return 42; }
