#include "noaa_metop_support/noaa/module_noaa_gac_decoder.h"
#include "pipeline/pipeline_test_helpers.h"
#include <catch2/catch_test_macros.hpp>

using namespace pipeline_test;

// The module reads its input with its own std::ifstream and loops on !eof(). A stream that
// failed to open never gets EOF, so it used to loop forever on such a file (#596).
TEST_CASE("NOAAGACDecoderModule reports an input file it cannot open", "[plugins][noaa_metop_support][noaa_gac_decoder]")
{
    TempDir tmp("pipe_noaa_gac");
    auto m = std::make_shared<noaa::NOAAGACDecoderModule>(tmp.file("missing.soft"), tmp.file("out"), nlohmann::json{{"backward", false}});
    bool threw = false;
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
}
