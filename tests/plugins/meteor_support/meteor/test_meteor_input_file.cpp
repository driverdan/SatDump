#include "meteor_support/meteor/instruments/msumr/module_meteor_msumr_lrpt.h"
#include "meteor_support/meteor/module_meteor_instruments.h"
#include "meteor_support/meteor/module_meteor_xband_instruments.h"
#include "pipeline/pipeline_test_helpers.h"
#include <catch2/catch_test_macros.hpp>

using namespace pipeline_test;
namespace pl = satdump::pipeline;

// These modules read their input with their own std::ifstream and loop on !eof(). A stream
// that failed to open never gets EOF, so they used to loop forever on such a file (#596).

TEST_CASE("METEORMSUMRLRPTDecoderModule reports an input file it cannot open", "[plugins][meteor_support][meteor_msumr_lrpt]")
{
    TempDir tmp("pipe_meteor");
    auto m = std::make_shared<meteor::msumr::METEORMSUMRLRPTDecoderModule>(tmp.file("missing.cadu"), tmp.file("out"), nlohmann::json{{"m2x_mode", true}});
    bool threw = false;
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
}

TEST_CASE("MeteorInstrumentsDecoderModule reports an input file it cannot open", "[plugins][meteor_support][meteor_instruments]")
{
    TempDir tmp("pipe_meteor");
    auto m = std::make_shared<meteor::instruments::MeteorInstrumentsDecoderModule>(tmp.file("missing.cadu"), tmp.file("out"), nlohmann::json::object());
    bool threw = false;
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
}

TEST_CASE("MeteorXBandInstrumentsDecoderModule reports an input file it cannot open", "[plugins][meteor_support][meteor_xband_instruments]")
{
    TempDir tmp("pipe_meteor");
    auto m = std::make_shared<meteor::instruments::MeteorXBandInstrumentsDecoderModule>(tmp.file("missing.frm"), tmp.file("out"), nlohmann::json{{"instrument_type", "mtvza"}});
    bool threw = false;
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
}
