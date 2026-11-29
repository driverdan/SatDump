#include "noaa_metop_support/instruments/avhrr/avhrr_calibrator.h"
#include "products/image_product.h"
#include <catch2/catch_test_macros.hpp>

using satdump::products::ImageProduct;

namespace
{
    // Calibration shaped like the noaa_apt decoder output: the 6 AVHRR channels, with the
    // visible coefficients the calibrator reads in its constructor
    nlohmann::json makeCalibration()
    {
        nlohmann::json cfg;
        for (int c = 0; c < 6; c++)
            cfg["vars"]["perChannel"][c] = {{"slope_lo", 0.1}, {"int_lo", 0.0}, {"slope_hi", 0.2}, {"int_hi", -50.0}, {"F", 100.0}};
        return cfg;
    }

    void addChannel(ImageProduct &p)
    {
        ImageProduct::ImageHolder h;
        h.abs_index = 0;
        h.channel_name = "1";
        h.image = satdump::image::Image(8, 4, 4, 1);
        h.bit_depth = 8;
        p.images.push_back(h);
    }
} // namespace

// The raw APT-A and APT-B images have no calibration of their own. Negative indices,
// used for them by older noaa_apt products, used to reach perChannel[-1] (#491)
TEST_CASE("NoaaAVHRR3Calibrator rejects channels outside 0-5", "[noaa_metop][avhrr][calibration]")
{
    ImageProduct p;
    addChannel(p);
    noaa_metop::NoaaAVHRR3Calibrator cal(&p, makeCalibration());

    CHECK(cal.compute(-1, 0, 0, 100) == CALIBRATION_INVALID_VALUE);
    CHECK(cal.compute(-2, 0, 0, 100) == CALIBRATION_INVALID_VALUE);
    CHECK(cal.compute(6, 0, 0, 100) == CALIBRATION_INVALID_VALUE);
    CHECK(cal.compute(7, 0, 0, 100) == CALIBRATION_INVALID_VALUE);

    // A real channel still calibrates
    CHECK(cal.compute(0, 0, 0, 100) != CALIBRATION_INVALID_VALUE);
    CHECK(cal.compute(0, 0, 0, 0) == CALIBRATION_INVALID_VALUE);
}
