#include "image/image_test_helpers.h"
#include "image/io.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

using Catch::Matchers::ContainsSubstring;
using satdump::image::Image;
namespace img = satdump::image;

TEST_CASE("image::save_qoi / load_qoi round-trip 8-bit exactly", "[image][io][qoi]")
{
    auto channels = GENERATE(1, 3, 4);
    INFO("channels " << channels);
    image_test::TempDir dir;
    std::string path = dir.file("rt.qoi");
    Image in = image_test::makePattern(8, 12, 9, channels);
    img::save_qoi(in, path);

    Image out;
    img::load_qoi(out, path);
    REQUIRE(image_test::sameShape(out, in));
    CHECK(image_test::samePixels(out, in));
}

TEST_CASE("image::save_qoi stores 16-bit images as 8-bit", "[image][io][qoi]")
{
    auto channels = GENERATE(1, 3, 4);
    image_test::TempDir dir;
    std::string path = dir.file("rt16.qoi");
    Image in = image_test::makePattern(16, 7, 5, channels);
    img::save_qoi(in, path);

    Image out;
    img::load_qoi(out, path);
    REQUIRE(out.depth() == 8);
    REQUIRE(out.channels() == channels);
    Image ref = in.to8bits();
    CHECK(image_test::samePixels(out, ref));
}

// Issue #158: the buffer of a gray+alpha image was left uninitialised
TEST_CASE("image::save_qoi stores gray+alpha images as RGBA", "[image][io][qoi]")
{
    auto depth = GENERATE(1, 4, 7, 8, 10, 12, 16);
    INFO("depth " << depth);
    image_test::TempDir dir;
    std::string path = dir.file("ga.qoi");
    Image in = image_test::makePattern(depth, 6, 4, 2);
    img::save_qoi(in, path);

    Image out;
    img::load_qoi(out, path);
    REQUIRE(out.depth() == 8);
    REQUIRE(out.channels() == 4);
    REQUIRE(out.width() == in.width());
    REQUIRE(out.height() == in.height());
    Image ref = image_test::scaledTo(in, 8);
    for (size_t i = 0; i < in.width() * in.height(); i++)
    {
        INFO("pixel " << i);
        CHECK(out.get(0, i) == ref.get(0, i));
        CHECK(out.get(1, i) == ref.get(0, i));
        CHECK(out.get(2, i) == ref.get(0, i));
        CHECK(out.get(3, i) == ref.get(1, i));
    }
}

// Issue #158: depths below 8 shifted by a negative amount
TEST_CASE("image::save_qoi scales depths other than 8 and 16", "[image][io][qoi]")
{
    auto depth = GENERATE(1, 4, 7, 10, 12);
    auto channels = GENERATE(1, 3, 4);
    INFO("depth " << depth << " channels " << channels);
    image_test::TempDir dir;
    std::string path = dir.file("depth.qoi");
    Image in = image_test::makePattern(depth, 7, 5, channels);
    img::save_qoi(in, path);

    Image out;
    img::load_qoi(out, path);
    Image ref = image_test::scaledTo(in, 8);
    REQUIRE(image_test::sameShape(out, ref));
    CHECK(image_test::samePixels(out, ref));
}

// Image does not keep samples within its depth: those above it are written as the maximum
TEST_CASE("image::save_qoi clamps samples above the image depth", "[image][io][qoi]")
{
    image_test::TempDir dir;
    std::string path = dir.file("clamp.qoi");

    SECTION("scaled down")
    {
        // 10-bit, stored as 8: 1500 is out of range, 1023 is the maximum, 0 the minimum
        Image in(10, 3, 1, 1);
        in.set(0, 1500);
        in.set(1, 1023);
        in.set(2, 0);
        img::save_qoi(in, path);
        Image out;
        img::load_qoi(out, path);
        REQUIRE(out.width() == 3);
        CHECK(out.get(0, 0) == 255);
        CHECK(out.get(0, 1) == 255);
        CHECK(out.get(0, 2) == 0);
    }

    SECTION("below 8 bits")
    {
        // 4-bit: 200 is out of range, 5 is a third of the range
        Image in(4, 2, 1, 1);
        in.set(0, 200);
        in.set(1, 5);
        img::save_qoi(in, path);
        Image out;
        img::load_qoi(out, path);
        REQUIRE(out.depth() == 8);
        REQUIRE(out.width() == 2);
        CHECK(out.get(0, 0) == 255);
        CHECK(out.get(0, 1) == 85);
    }
}

TEST_CASE("image::save_qoi refuses channel counts it cannot store", "[image][io][qoi]")
{
    image_test::TempDir dir;
    std::string path = dir.file("five.qoi");
    Image in = image_test::makePattern(8, 2, 2, 5);
    CHECK_THROWS_WITH(img::save_qoi(in, path), ContainsSubstring("5-channel"));
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("image::save_qoi marks single-channel files with a trailing byte", "[image][io][qoi]")
{
    image_test::TempDir dir;
    Image gray(8, 2, 2, 1), rgb(8, 2, 2, 3);
    img::save_qoi(gray, dir.file("g.qoi"));
    img::save_qoi(rgb, dir.file("c.qoi"));
    auto g = image_test::readBytes(dir.file("g.qoi"));
    auto c = image_test::readBytes(dir.file("c.qoi"));
    REQUIRE(g.size() >= 4);
    CHECK(std::string(g.begin(), g.begin() + 4) == "qoif");
    CHECK(g.back() == 0xAA);
    CHECK(c.back() != 0xAA);
    CHECK(g.size() == c.size() + 1);
}

TEST_CASE("image::load_qoi leaves the image untouched on a missing file", "[image][io][qoi]")
{
    image_test::TempDir dir;
    Image out(8, 2, 2, 1);
    out.fill(1);
    img::load_qoi(out, dir.file("missing.qoi"));
    CHECK(out.width() == 2);
    CHECK(out.get(0) == 1);
}

TEST_CASE("image::save_qoi refuses empty images", "[image][io][qoi]")
{
    image_test::TempDir dir;
    Image empty;
    img::save_qoi(empty, dir.file("empty.qoi"));
    CHECK_FALSE(std::filesystem::exists(dir.file("empty.qoi")));
}

TEST_CASE("image::save_qoi throws when the file cannot be opened", "[image][io][qoi]")
{
    image_test::TempDir dir;
    std::string path = dir.file("dir.qoi");
    std::filesystem::create_directories(path); // A directory where the file goes
    Image in = image_test::makeGradient(8, 4, 4, 1);
    CHECK_THROWS_WITH(img::save_qoi(in, path), ContainsSubstring("cannot open " + path));
}

#ifdef __linux__
TEST_CASE("image::save_qoi throws when the file cannot be written", "[image][io][qoi]")
{
    if (!std::filesystem::exists("/dev/full"))
        SKIP("No /dev/full");

    // A small image fails when the file is closed, a large one while it is written
    auto size = GENERATE(4, 512);
    INFO("size " << size);
    Image in = image_test::makePattern(8, size, size, 3);
    CHECK_THROWS_WITH(img::save_qoi(in, "/dev/full"), ContainsSubstring("cannot write /dev/full"));

    // Nothing is left in a bad state for the next save
    image_test::TempDir dir;
    std::string path = dir.file("after.qoi");
    img::save_qoi(in, path);
    Image out;
    img::load_qoi(out, path);
    CHECK(image_test::sameShape(out, in));
}
#endif
