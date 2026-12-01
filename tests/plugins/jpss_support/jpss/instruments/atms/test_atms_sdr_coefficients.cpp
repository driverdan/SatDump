#include "jpss_support/jpss/instruments/atms/atms_structs.h"
#include "nlohmann/json_utils.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <string>

using Catch::Matchers::WithinRel;
using namespace jpss::atms;

namespace
{
    const std::string ATMS_CBOR = std::string(SATDUMP_TEST_SOURCE_DIR) + "/resources/calibration/ATMS.cbor";

    ATMS_SDR_CC loadCoeffs(const std::string &sat)
    {
        nlohmann::json all = loadCborFile(ATMS_CBOR);
        REQUIRE(all.contains(sat));
        return all[sat].get<ATMS_SDR_CC>();
    }
} // namespace

TEST_CASE("resources/calibration/ATMS.cbor: every satellite loads into ATMS_SDR_CC", "[atms][resources]")
{
    for (const char *sat : {"Suomi NPP", "NOAA 20 (JPSS-1)", "NOAA 21 (JPSS-2)"})
    {
        INFO(sat);
        ATMS_SDR_CC c = loadCoeffs(sat);
        for (int ch = 0; ch < NUM_CHANNELS; ch++)
        {
            CHECK(c.reflectorEmissivity[ch] > 0);
            CHECK(c.reflectorEmissivity[ch] < 0.01);
        }
    }
}

// #110: the NOAA 21 reflector emissivity was a copy of the NOAA 20 one. The expected values are the
// NOAA-21 column of Table 5 ("NOAA-21/NOAA-20/S-NPP ATMS Reflector Emissivity") of the ATMS SDR
// ATBD, D0001-M01-S01-001 rev. D (effective 04-22-2026), which lists the 45 deg emissivities used
// in the operational PCTs.
TEST_CASE("resources/calibration/ATMS.cbor: NOAA 21 reflector emissivity is the one of ATBD Table 5", "[atms][resources]")
{
    const double expected[NUM_CHANNELS] = {0.00132, 0.00116, 1.8e-4, 1.8e-4, 1.8e-4, 1.8e-4, 1.6e-4, 1.6e-4, 1.6e-4, 2.1e-4, 2.1e-4,
                                           2.1e-4, 2.1e-4, 2.1e-4, 2.1e-4, 0.00168, 0.00225, 0.00242, 0.00242, 0.00242, 0.00242, 0.00242};

    ATMS_SDR_CC n21 = loadCoeffs("NOAA 21 (JPSS-2)");
    ATMS_SDR_CC n20 = loadCoeffs("NOAA 20 (JPSS-1)");

    bool differs_from_n20 = false;
    for (int ch = 0; ch < NUM_CHANNELS; ch++)
    {
        INFO("channel " << ch + 1);
        CHECK_THAT(n21.reflectorEmissivity[ch], WithinRel(expected[ch], 1e-6));
        if (n21.reflectorEmissivity[ch] != n20.reflectorEmissivity[ch])
            differs_from_n20 = true;
    }
    CHECK(differs_from_n20);
}
