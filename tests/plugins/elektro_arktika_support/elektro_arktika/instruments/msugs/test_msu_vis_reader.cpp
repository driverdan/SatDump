#include "elektro_arktika_support/elektro_arktika/instruments/msugs/msu_vis_reader.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <vector>

using Catch::Matchers::WithinAbs;

namespace
{
    // The size of the frames from the VIS deframers in module_msugs.cpp (121680 bits)
    const size_t FRAME_SIZE = 15210;
} // namespace

// Bytes 10 to 14 of a VIS frame are a 40-bit big-endian time, in 1/256 s
TEST_CASE("MSUVISReader reads the 40-bit line time", "[plugins][elektro_arktika_support][msugs]")
{
    elektro_arktika::msugs::MSUVISReader reader;
    std::vector<uint8_t> frame(FRAME_SIZE, 0);
    const int counter = 5;
    frame[8] = counter >> 8;
    frame[9] = counter & 0xFF;

    // The top byte must land above bit 32, and byte 11 is >= 0x80, so it must not be sign extended
    frame[10] = 0x12;
    frame[11] = 0x9A;
    frame[12] = 0xBC;
    frame[13] = 0xDE;
    frame[14] = 0xF0;

    reader.pushFrame(frame.data(), false);

    // 0x129ABCDEF0 = 79905480432, / 256 = 312130782.9375, then the reader's fixed offset
    double expected = 312130782.9375 + 1735204808.2837029 - 1800 - 88;
    REQUIRE(reader.frames == 1);
    CHECK_THAT(reader.timestamps[counter], WithinAbs(expected, 1e-6));
}

// The last 10-bit group of a line is in bytes 15195 to 15199, and the frame ends at byte 15209
TEST_CASE("MSUVISReader unpacks the last pixels of a line", "[plugins][elektro_arktika_support][msugs]")
{
    elektro_arktika::msugs::MSUVISReader reader;
    std::vector<uint8_t> frame(FRAME_SIZE, 0);
    const int counter = 7;
    frame[8] = counter >> 8;
    frame[9] = counter & 0xFF;

    // 10-bit values 0x3FF, 0x000, 0x2AA, 0x255
    frame[15195] = 0xFF;
    frame[15196] = 0xC0;
    frame[15197] = 0x0A;
    frame[15198] = 0xAA;
    frame[15199] = 0x55;

    reader.pushFrame(frame.data(), false);

    // Even values go to the first image and odd values to the second, scaled to 16 bits
    image::Image img1 = reader.getImage1();
    image::Image img2 = reader.getImage2();
    REQUIRE(reader.frames == 1);
    CHECK(img1.get(0, 6002, counter) == 0x3FF << 6);
    CHECK(img2.get(0, 6002, counter) == 0x000);
    CHECK(img1.get(0, 6003, counter) == 0x2AA << 6);
    CHECK(img2.get(0, 6003, counter) == 0x255 << 6);
    CHECK(img1.get(0, 6001, counter) == 0);
}
