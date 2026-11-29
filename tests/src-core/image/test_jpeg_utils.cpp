#include "cli_test_helpers.h"
#include "image/image_test_helpers.h"
#include "image/jpeg12_utils.h"
#include "image/jpeg_test_helpers.h"
#include "image/jpeg_utils.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using jpeg_test::encodeJpeg;
using jpeg_test::makeSamples;
using satdump::image::Image;

// The round-trip with save_jpeg_mem is tested in io/test_jpegio.cpp

TEST_CASE("image::decompress_jpeg decodes lossless 8-bit data exactly", "[image][jpeg_utils]")
{
    const int w = 21, h = 13;
    auto samples = makeSamples(w, h, 8);
    auto data = encodeJpeg(samples, w, h, 8, true);
    REQUIRE(!data.empty());

    Image out = satdump::image::decompress_jpeg(data.data(), data.size());
    REQUIRE(out.depth() == 8);
    REQUIRE(out.channels() == 1);
    REQUIRE(out.width() == size_t(w));
    REQUIRE(out.height() == size_t(h));
    for (int i = 0; i < w * h; i++)
        REQUIRE(out.get(i) == samples[i]);
}

TEST_CASE("image::decompress_jpeg scales data of more than 8 bits down to 8", "[image][jpeg_utils]")
{
    auto precision = GENERATE(10, 12, 16);
    INFO("precision " << precision);
    const int w = 21, h = 13;
    auto samples = makeSamples(w, h, precision);
    auto data = encodeJpeg(samples, w, h, precision, true);
    REQUIRE(!data.empty());

    Image out = satdump::image::decompress_jpeg(data.data(), data.size());
    REQUIRE(out.depth() == 8);
    REQUIRE(out.width() == size_t(w));
    REQUIRE(out.height() == size_t(h));
    for (int i = 0; i < w * h; i++)
        REQUIRE(out.get(i) == samples[i] >> (precision - 8));
}

TEST_CASE("image::decompress_jpeg converts colour JPEGs to a single channel", "[image][jpeg_utils]")
{
    // All components used to be written into the single-channel buffer, overrunning it
    const int w = 40, h = 24;
    std::vector<int> samples(w * h * 3);
    for (int i = 0; i < w * h; i++)
    {
        samples[i * 3 + 0] = 200;
        samples[i * 3 + 1] = 100;
        samples[i * 3 + 2] = 50;
    }
    auto data = encodeJpeg(samples, w, h, 8, false, 3);
    REQUIRE(!data.empty());

    Image out = satdump::image::decompress_jpeg(data.data(), data.size());
    REQUIRE(out.channels() == 1);
    REQUIRE(out.width() == size_t(w));
    REQUIRE(out.height() == size_t(h));
    // Luma of (200, 100, 50)
    for (int i = 0; i < w * h; i++)
        REQUIRE(std::abs(out.get(i) - 124) <= 3);
}

TEST_CASE("image::decompress_jpeg returns an empty image for lossless colour JPEGs", "[image][jpeg_utils]")
{
    // libjpeg does not convert the colours of lossless images to grayscale
    const int w = 20, h = 12;
    std::vector<int> samples(w * h * 3, 100);
    auto data = encodeJpeg(samples, w, h, 8, true, 3);
    REQUIRE(!data.empty());

    Image out = satdump::image::decompress_jpeg(data.data(), data.size());
    CHECK(out.size() == 0);
    Image out12 = satdump::image::decompress_jpeg12(data.data(), data.size());
    CHECK(out12.size() == 0);
}

TEST_CASE("image::decompress_jpeg decodes a truncated JPEG", "[image][jpeg_utils]")
{
    // libjpeg pads the missing data with a warning, as received files can be cut short
    auto ignore_errors = GENERATE(false, true);
    const int w = 64, h = 64;
    auto samples = makeSamples(w, h, 8);
    auto data = encodeJpeg(samples, w, h, 8, false);
    REQUIRE(!data.empty());
    data.resize(data.size() / 2);

    Image out = satdump::image::decompress_jpeg(data.data(), data.size(), ignore_errors);
    REQUIRE(out.width() == size_t(w));
    REQUIRE(out.height() == size_t(h));
    // The first rows are intact
    for (int x = 0; x < w; x++)
        REQUIRE(std::abs(out.get(x) - samples[x]) <= 8);
}

TEST_CASE("image::decompress_jpeg_samples keeps the samples and reports the precision", "[image][jpeg_utils]")
{
    auto precision = GENERATE(4, 8, 12, 16);
    INFO("precision " << precision);
    const int w = 17, h = 9;
    auto samples = makeSamples(w, h, precision);
    auto data = encodeJpeg(samples, w, h, precision, true);
    REQUIRE(!data.empty());

    int got_precision = -1;
    Image out = satdump::image::decompress_jpeg_samples(data.data(), data.size(), false, got_precision);
    CHECK(got_precision == precision);
    REQUIRE(out.depth() == 16);
    REQUIRE(out.width() == size_t(w));
    REQUIRE(out.height() == size_t(h));
    for (int i = 0; i < w * h; i++)
        REQUIRE(out.get(i) == samples[i]);

    std::vector<uint8_t> junk = {0x10, 0x20, 0x30, 0x40};
    Image bad = satdump::image::decompress_jpeg_samples(junk.data(), junk.size(), false, got_precision);
    CHECK(got_precision == 0);
    CHECK(bad.size() == 0);
}

TEST_CASE("image::decompress_jpeg survives corrupted data when ignoring errors", "[image][jpeg_utils]")
{
    // The error handler used to return from fatal libjpeg errors when
    // ignoring errors, and decoding then crashed on the invalid state (#501)
    // Lossy with Huffman or arithmetic coding, lossless (which libjpeg
    // only encodes with Huffman coding) or progressive
    auto mode = GENERATE(0, 1, 2, 3);
    bool lossless = mode == 2;
    bool arithmetic = mode == 1;
    bool progressive = mode == 3;
    INFO("lossless " << lossless << ", arithmetic " << arithmetic << ", progressive " << progressive);
    const int w = 48, h = 32;
    auto samples = makeSamples(w, h, 8);
    auto data = encodeJpeg(samples, w, h, 8, lossless, 1, arithmetic, progressive);
    REQUIRE(!data.empty());

    // Deterministic mutations, a few random bytes changed per try
    uint32_t rng = 12345;
    auto next = [&rng]()
    {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    int partial = 0;
    for (int t = 0; t < 2000; t++)
    {
        std::vector<uint8_t> mutated = data;
        int changes = 1 + next() % 4;
        for (int c = 0; c < changes; c++)
            mutated[next() % mutated.size()] = next() & 0xFF;

        cli_test::LogCapture log;
        Image out = satdump::image::decompress_jpeg(mutated.data(), mutated.size(), true);
        if (log.contains("keeping the image decoded before it"))
            partial++;
        if (out.size() != 0)
        {
            CHECK(out.depth() == 8);
            CHECK(out.channels() == 1);
            CHECK(out.size() == out.width() * out.height());
        }
    }

    // Fatal errors after some lines are decoded only happen with several
    // scans: libjpeg reports damaged entropy-coded data as warnings
    INFO("partial images " << partial);
    if (progressive)
        CHECK(partial > 0);
}

TEST_CASE("image::decompress_jpeg returns an empty image on invalid data when ignoring errors", "[image][jpeg_utils]")
{
    // Nothing can be decoded, the error is fatal before any output
    std::vector<uint8_t> junk = {0x10, 0x20, 0x30, 0x40};
    Image out = satdump::image::decompress_jpeg(junk.data(), junk.size(), true);
    CHECK(out.size() == 0);

    int precision = -1;
    Image samples = satdump::image::decompress_jpeg_samples(junk.data(), junk.size(), true, precision);
    CHECK(samples.size() == 0);
    CHECK(precision == 0);
}

TEST_CASE("image::decompress_jpeg logs why it failed", "[image][jpeg_utils]")
{
    std::vector<uint8_t> junk = {0x10, 0x20, 0x30, 0x40};
    {
        cli_test::LogCapture log;
        satdump::image::decompress_jpeg(junk.data(), junk.size(), true);
        CHECK(log.contains("Could not decompress JPEG: Not a JPEG file", slog::LOG_WARN));
    }
    {
        // Callers not ignoring errors can be decoding many damaged images
        cli_test::LogCapture log;
        satdump::image::decompress_jpeg(junk.data(), junk.size(), false);
        CHECK(log.contains("Could not decompress JPEG: Not a JPEG file", slog::LOG_DEBUG));
    }
}

TEST_CASE("image::decompress_jpeg skips bytes before the SOI marker when ignoring errors", "[image][jpeg_utils]")
{
    const int w = 64, h = 64;
    auto samples = makeSamples(w, h, 8);
    auto data = encodeJpeg(samples, w, h, 8, false);
    REQUIRE(!data.empty());
    Image clean = satdump::image::decompress_jpeg(data.data(), data.size());
    REQUIRE(clean.size() == size_t(w * h));

    auto prefix = GENERATE(std::vector<uint8_t>{0x12, 0x34, 0x56, 0x78}, std::vector<uint8_t>{0xFF, 0x00, 0xFF, 0xFF}, std::vector<uint8_t>{0xFF, 0xD8}, // Repeated SOI
                           std::vector<uint8_t>{0x00, 0xFF, 0xD8, 0xFF, 0xD8});
    std::vector<uint8_t> damaged = prefix;
    damaged.insert(damaged.end(), data.begin(), data.end());

    CHECK(satdump::image::decompress_jpeg(damaged.data(), damaged.size()).size() == 0);
    Image out = satdump::image::decompress_jpeg(damaged.data(), damaged.size(), true);
    REQUIRE(out.size() == clean.size());
    for (size_t i = 0; i < out.size(); i++)
        REQUIRE(out.get(i) == clean.get(i));
}

TEST_CASE("image::decompress_jpeg keeps the scans before a fatal error in a progressive JPEG when ignoring errors", "[image][jpeg_utils]")
{
    const int w = 64, h = 64;
    auto samples = makeSamples(w, h, 8);
    auto data = encodeJpeg(samples, w, h, 8, false, 1, false, true);
    REQUIRE(!data.empty());
    Image clean = satdump::image::decompress_jpeg(data.data(), data.size());
    REQUIRE(clean.size() == size_t(w * h));

    // A component that is not in the frame, in the last SOS, is fatal once
    // the previous scans are decoded
    size_t last_sos = 0;
    for (size_t i = 0; i + 5 < data.size(); i++)
        if (data[i] == 0xFF && data[i + 1] == 0xDA)
            last_sos = i;
    REQUIRE(last_sos > 0);
    data[last_sos + 5] = 0x42; // FF DA, length (2 bytes), number of components, then the first component

    CHECK(satdump::image::decompress_jpeg(data.data(), data.size()).size() == 0);

    cli_test::LogCapture log;
    Image out = satdump::image::decompress_jpeg(data.data(), data.size(), true);
    CHECK(log.contains("Error decompressing JPEG, keeping the image decoded before it", slog::LOG_WARN));
    REQUIRE(out.width() == size_t(w));
    REQUIRE(out.height() == size_t(h));
    // Only the refinement of the last scan is missing
    int max_diff = 0;
    double total_diff = 0;
    for (size_t i = 0; i < out.size(); i++)
    {
        int diff = std::abs(out.get(i) - clean.get(i));
        max_diff = std::max(max_diff, diff);
        total_diff += diff;
    }
    double mean_diff = total_diff / out.size();
    INFO("max difference " << max_diff << ", mean " << mean_diff);
    CHECK(max_diff > 0);
    CHECK(max_diff <= 48);
    CHECK(mean_diff <= 4);
}
