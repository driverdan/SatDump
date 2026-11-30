#include "common/widgets/fft_plot.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <vector>

using satdump::widgets::FFTPlot;

// drawImg() only, draw() needs an ImGui window

namespace
{
    // 64 x 100 with a 0 to -100 dB scale in 10 steps: the scale lines are on rows
    // 0, 10, ..., 100, and a value v dB maps to row -v
    const int W = 64;
    const int H = 100;

    satdump::image::Image drawFlat(float value)
    {
        std::vector<float> values(256, value);
        FFTPlot plot(values.data(), values.size(), -100, 0, 10);
        return plot.drawImg(W, H);
    }

    bool isCyan(satdump::image::Image &img, int x, int y) { return img.get(0, x, y) == 0 && img.get(1, x, y) == 237 && img.get(2, x, y) == 255; }

    bool isScaleGray(satdump::image::Image &img, int x, int y) { return img.get(0, x, y) == 102 && img.get(1, x, y) == 102 && img.get(2, x, y) == 102; }
} // namespace

TEST_CASE("FFTPlot drawImg draws the trace on its dB row in every column", "[common][widgets][fft_plot]")
{
    auto img = drawFlat(-50);
    REQUIRE(img.width() == W);
    REQUIRE(img.height() == H);
    REQUIRE(img.channels() == 3);

    // On the -50 dB scale line, from the first to the last column
    for (int x = 0; x < W; x++)
    {
        INFO("x = " << x);
        CHECK(isCyan(img, x, 50));
        CHECK_FALSE(isCyan(img, x, 49));
        CHECK_FALSE(isCyan(img, x, 51));
    }
}

// The bottom scale line and values at or below the scale floor are at y == height,
// which has no row. They used to be written past the end of each channel (onto row 0
// of the next one, and past the end of the image for the last), and are now drawn on
// the last row (#154)
TEST_CASE("FFTPlot drawImg draws the bottom scale line on the last row", "[common][widgets][fft_plot]")
{
    auto img = drawFlat(-50);
    // The scale lines end before the last column; the right half has no label
    for (int x = W / 2; x < W - 1; x++)
    {
        INFO("x = " << x);
        CHECK(isScaleGray(img, x, H - 1));
    }
}

TEST_CASE("FFTPlot drawImg draws values at or below the scale floor on the last row", "[common][widgets][fft_plot]")
{
    auto value = GENERATE(-100.0f, -200.0f, -INFINITY);
    INFO("value = " << value);
    auto img = drawFlat(value);

    // The trace runs along the last row
    for (int x = 0; x < W; x++)
    {
        INFO("x = " << x);
        CHECK(isCyan(img, x, H - 1));
    }

    // Row 0 is the top scale line, not overwritten by what was drawn one row below the image
    for (int x = 0; x < W - 1; x++)
    {
        INFO("x = " << x);
        CHECK(isScaleGray(img, x, 0));
    }
    CHECK(img.get(0, W - 1, 0) == 0);
    CHECK(img.get(1, W - 1, 0) == 0);
    CHECK(img.get(2, W - 1, 0) == 0);
}
