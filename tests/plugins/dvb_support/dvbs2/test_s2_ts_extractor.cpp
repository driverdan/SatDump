#include "dvb_support/dvbs2/module_s2_ts_extractor.h"
#include "pipeline/pipeline_test_helpers.h"
#include <catch2/catch_test_macros.hpp>

using namespace pipeline_test;

// The module reads its input with its own std::ifstream and loops on !eof(). A stream that
// failed to open never gets EOF, so it used to loop forever on such a file (#596).
TEST_CASE("S2TStoTCPModule reports an input file it cannot open", "[plugins][dvb_support][s2_ts_extractor]")
{
    TempDir tmp("pipe_s2_ts");
    auto m = std::make_shared<dvbs2::S2TStoTCPModule>(tmp.file("missing.bbframe"), tmp.file("out"), nlohmann::json{{"bb_size", 7032}});
    bool threw = false;
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
}
