#include "image/geotiff/geotiff.h"
#include "image/image_test_helpers.h"
#include "image/io.h"
#include "image/meta.h"
#include "projection/standard/proj_json.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <tiffio.h>
#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#endif

using Catch::Matchers::ContainsSubstring;
using satdump::image::Image;
namespace img = satdump::image;

#ifdef __linux__
namespace
{
    // Limits the size of the files this process can write, until it goes out of scope.
    // SIGXFSZ, which ends the process by default, is ignored meanwhile, so that a write past
    // the limit fails with EFBIG instead. Nothing else may be written to a file while this
    // is in place, so keep its scope to the call under test.
    struct FileSizeLimit
    {
        struct rlimit saved;
        void (*saved_handler)(int);
        bool ok;

        explicit FileSizeLimit(rlim_t bytes) : saved_handler(signal(SIGXFSZ, SIG_IGN))
        {
            ok = getrlimit(RLIMIT_FSIZE, &saved) == 0;
            struct rlimit limited = saved;
            limited.rlim_cur = bytes;
            ok = ok && setrlimit(RLIMIT_FSIZE, &limited) == 0;
        }

        ~FileSizeLimit()
        {
            if (ok)
                setrlimit(RLIMIT_FSIZE, &saved);
            signal(SIGXFSZ, saved_handler);
        }
    };

    // Whether this process still has a file descriptor open on path
    bool isFileOpen(const std::string &path)
    {
        std::error_code ec;
        auto target = std::filesystem::canonical(path, ec);
        if (ec)
            return false;
        for (auto &fd : std::filesystem::directory_iterator("/proc/self/fd", ec))
        {
            std::error_code ec2;
            if (std::filesystem::read_symlink(fd.path(), ec2) == target)
                return true;
        }
        return false;
    }
} // namespace
#endif

TEST_CASE("image::save_tiff / load_tiff round-trip exactly", "[image][io][tiff]")
{
    auto depth = GENERATE(8, 16);
    auto channels = GENERATE(1, 3, 4);
    INFO("depth " << depth << " channels " << channels);
    image_test::TempDir dir;
    std::string path = dir.file("rt.tif");
    Image in = image_test::makePattern(depth, 11, 6, channels);
    img::save_tiff(in, path);

    Image out;
    img::load_tiff(out, path);
    REQUIRE(image_test::sameShape(out, in));
    CHECK(image_test::samePixels(out, in));
    // No projection metadata was written
    CHECK_FALSE(img::has_metadata_proj_cfg(out));
}

// Issue #158: gray+alpha images were written as 2-sample RGB, which is not a valid TIFF
TEST_CASE("image::save_tiff writes gray+alpha images as gray with an alpha sample", "[image][io][tiff]")
{
    auto depth = GENERATE(8, 16);
    INFO("depth " << depth);
    image_test::TempDir dir;
    std::string path = dir.file("ga.tif");
    Image in = image_test::makePattern(depth, 5, 4, 2);
    img::save_tiff(in, path);

    {
        TIFF *tif = TIFFOpen(path.c_str(), "r");
        REQUIRE(tif != nullptr);
        uint16_t photometric = 0, spp = 0, extra_count = 0;
        uint16_t *extra = nullptr;
        CHECK(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric));
        CHECK(TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp));
        CHECK(photometric == PHOTOMETRIC_MINISBLACK);
        CHECK(spp == 2);
        REQUIRE(TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extra_count, &extra));
        REQUIRE(extra_count == 1);
        CHECK(extra[0] == EXTRASAMPLE_UNASSALPHA);
        TIFFClose(tif);
    }

    Image out;
    img::load_tiff(out, path);
    REQUIRE(image_test::sameShape(out, in));
    CHECK(image_test::samePixels(out, in));
}

// Issue #158: other depths were written with the wrong sample size
TEST_CASE("image::save_tiff scales depths other than 8 and 16", "[image][io][tiff]")
{
    auto depth = GENERATE(1, 4, 7, 10, 12);
    auto channels = GENERATE(1, 2, 3, 4);
    INFO("depth " << depth << " channels " << channels);
    image_test::TempDir dir;
    std::string path = dir.file("depth.tif");
    Image in = image_test::makePattern(depth, 9, 5, channels);
    img::save_tiff(in, path);

    Image out;
    img::load_tiff(out, path);
    Image ref = image_test::scaledTo(in, depth > 8 ? 16 : 8);
    REQUIRE(image_test::sameShape(out, ref));
    CHECK(image_test::samePixels(out, ref));
}

// Image does not keep samples within its depth: those above it are written as the maximum
TEST_CASE("image::save_tiff clamps samples above the image depth", "[image][io][tiff]")
{
    image_test::TempDir dir;
    std::string path = dir.file("clamp.tif");

    SECTION("scaled up")
    {
        // 10-bit: 1500 is out of range, 1023 is the maximum, 0 the minimum
        Image in(10, 3, 1, 1);
        in.set(0, 1500);
        in.set(1, 1023);
        in.set(2, 0);
        img::save_tiff(in, path);
        Image out;
        img::load_tiff(out, path);
        REQUIRE(out.width() == 3);
        CHECK(out.get(0, 0) == 65535);
        CHECK(out.get(0, 1) == 65535);
        CHECK(out.get(0, 2) == 0);
    }

    SECTION("below 8 bits")
    {
        // 4-bit: 200 is out of range, 5 is a third of the range
        Image in(4, 2, 1, 1);
        in.set(0, 200);
        in.set(1, 5);
        img::save_tiff(in, path);
        Image out;
        img::load_tiff(out, path);
        REQUIRE(out.depth() == 8);
        REQUIRE(out.width() == 2);
        CHECK(out.get(0, 0) == 255);
        CHECK(out.get(0, 1) == 85);
    }
}

TEST_CASE("image::save_tiff refuses channel counts it cannot store", "[image][io][tiff]")
{
    image_test::TempDir dir;
    std::string path = dir.file("five.tif");
    Image in = image_test::makePattern(8, 2, 2, 5);
    CHECK_THROWS_WITH(img::save_tiff(in, path), ContainsSubstring("5-channel"));
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("image::load_tiff reads tiled TIFFs", "[image][io][tiff]")
{
    // Tiled 8-bit RGB file written directly with libtiff, 20x20 with 16x16 tiles
    image_test::TempDir dir;
    std::string path = dir.file("tiled.tif");
    const int W = 20, H = 20, T = 16;
    Image ref = image_test::makePattern(8, W, H, 3);
    {
        TIFF *tif = TIFFOpen(path.c_str(), "w");
        REQUIRE(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, W);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, H);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, T);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, T);
        std::vector<uint8_t> tile(T * T * 3);
        for (int ty = 0; ty < H; ty += T)
            for (int tx = 0; tx < W; tx += T)
            {
                std::fill(tile.begin(), tile.end(), 0);
                for (int y = 0; y < T; y++)
                    for (int x = 0; x < T; x++)
                        if (tx + x < W && ty + y < H)
                            for (int c = 0; c < 3; c++)
                                tile[(y * T + x) * 3 + c] = ref.get(c, tx + x, ty + y);
                TIFFWriteTile(tif, tile.data(), tx, ty, 0, 0);
            }
        TIFFClose(tif);
    }

    Image out;
    img::load_tiff(out, path);
    REQUIRE(image_test::sameShape(out, ref));
    CHECK(image_test::samePixels(out, ref));
}

TEST_CASE("image::load_tiff rejects unsupported bit depths", "[image][io][tiff]")
{
    image_test::TempDir dir;
    std::string path = dir.file("float.tif");
    {
        TIFF *tif = TIFFOpen(path.c_str(), "w");
        REQUIRE(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 2);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 32);
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        proj::projection_t eq;
        eq.type = proj::ProjType_Equirectangular;
        REQUIRE_FALSE(satdump::geotiff::try_write_geotiff(tif, &eq)); // false is success
        float row[2] = {0.5f, 1.0f};
        TIFFWriteScanline(tif, row, 0, 0);
        TIFFClose(tif);
    }
    Image out(8, 3, 3, 1);
    out.fill(4);
    img::load_tiff(out, path);
    CHECK(out.width() == 3);
    CHECK(out.get(0) == 4);
    // Nor is the projection of the rejected file attached to it
    CHECK_FALSE(img::has_metadata_proj_cfg(out));
#ifdef __linux__
    // The file is closed again (issue #211)
    CHECK_FALSE(isFileOpen(path));
#endif
}

TEST_CASE("image::load_tiff leaves the image untouched on missing or corrupt files", "[image][io][tiff]")
{
    image_test::TempDir dir;
    Image out(8, 3, 3, 1);
    out.fill(6);
    img::load_tiff(out, dir.file("missing.tif"));
    CHECK(out.width() == 3);

    std::string bad = dir.file("bad.tif");
    image_test::writeBytes(bad, {'I', 'I', '*', 0, 0xFF, 0xFF, 0xFF, 0x7F, 1, 2, 3});
    img::load_tiff(out, bad);
    CHECK(out.width() == 3);
    CHECK(out.get(0) == 6);
}

TEST_CASE("image::save_tiff refuses empty images", "[image][io][tiff]")
{
    image_test::TempDir dir;
    Image empty;
    img::save_tiff(empty, dir.file("empty.tif"));
    CHECK_FALSE(std::filesystem::exists(dir.file("empty.tif")));
}

TEST_CASE("image::save_tiff throws when the file cannot be opened", "[image][io][tiff]")
{
    image_test::TempDir dir;
    std::string path = dir.file("dir.tif");
    std::filesystem::create_directories(path); // A directory where the file goes
    Image in = image_test::makeGradient(8, 4, 4, 1);
    CHECK_THROWS_WITH(img::save_tiff(in, path), ContainsSubstring("cannot open " + path));
}

#ifdef __linux__
TEST_CASE("image::save_tiff throws when the file cannot be written", "[image][io][tiff]")
{
    Image in = image_test::makePattern(8, 512, 512, 3);

    SECTION("/dev/full")
    {
        if (!std::filesystem::exists("/dev/full"))
            SKIP("No /dev/full");
        // libtiff writes the header when it opens the file, so this fails there
        CHECK_THROWS_WITH(img::save_tiff(in, "/dev/full"), ContainsSubstring("cannot open /dev/full: "));
    }

    image_test::TempDir dir;

    SECTION("the disk fills up after the header")
    {
        // Writes past 64 KiB fail. The limit is lifted before anything is checked, as Catch2
        // may be writing its report to a file
        std::string path = dir.file("big.tif");
        bool limited = false;
        bool threw = false;
        std::string what;
        {
            FileSizeLimit limit(64 * 1024);
            limited = limit.ok;
            try
            {
                img::save_tiff(in, path);
            }
            catch (std::exception &e)
            {
                threw = true;
                what = e.what();
            }
        }
        REQUIRE(limited);
        CHECK(threw);
        CHECK_THAT(what, ContainsSubstring("cannot write " + path));
    }

    // Nothing is left in a bad state for the next save
    std::string path = dir.file("after.tif");
    img::save_tiff(in, path);
    Image out;
    img::load_tiff(out, path);
    CHECK(image_test::sameShape(out, in));
}
#endif
