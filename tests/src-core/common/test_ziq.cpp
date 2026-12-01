#include "common/ziq.h"
#include "helpers/temp_files.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>
#include <zstd.h>

namespace
{
    using test_helpers::TempFile;
    using test_helpers::writeBytes;

    // Raw ZIQ header: signature, compressed flag, bits, samplerate, annotation size, annotation
    std::vector<uint8_t> ziqHeader(const char *sig, bool compressed, uint8_t bits, uint64_t samplerate, const std::string &annotation)
    {
        std::vector<uint8_t> out(sig, sig + 4);
        out.push_back(compressed);
        out.push_back(bits);
        for (int i = 0; i < 8; i++)
            out.push_back(samplerate >> (8 * i));
        uint64_t len = annotation.size();
        for (int i = 0; i < 8; i++)
            out.push_back(len >> (8 * i));
        out.insert(out.end(), annotation.begin(), annotation.end());
        return out;
    }

    // The reader reads the compressed data in blocks of this size (ZIQ_DECOMPRESS_BUFSIZE)
    const size_t ZIQ_BLOCK = 8192;

    // Distinct samples, so a sample read twice or out of order is noticed
    std::vector<complex_t> testSamples(int n, float offset)
    {
        std::vector<complex_t> out(n);
        for (int i = 0; i < n; i++)
            out[i] = complex_t(offset + i, -offset - i);
        return out;
    }

    // One complete zstd frame holding the samples
    std::vector<uint8_t> zstdFrame(const std::vector<complex_t> &samples)
    {
        size_t size = samples.size() * sizeof(complex_t);
        std::vector<uint8_t> out(ZSTD_compressBound(size));
        size_t ret = ZSTD_compress(out.data(), out.size(), samples.data(), size, 1);
        REQUIRE_FALSE(ZSTD_isError(ret));
        out.resize(ret);
        return out;
    }

    // zstd skippable frame of exactly total_size bytes (>= 8), its content filled with fill
    std::vector<uint8_t> skippableFrame(size_t total_size, uint8_t fill)
    {
        REQUIRE(total_size >= 8);
        uint32_t magic = 0x184D2A50, content = total_size - 8;
        std::vector<uint8_t> out;
        for (int i = 0; i < 4; i++)
            out.push_back(magic >> (8 * i));
        for (int i = 0; i < 4; i++)
            out.push_back(content >> (8 * i));
        out.resize(total_size, fill);
        return out;
    }

    void append(std::vector<uint8_t> &out, const std::vector<uint8_t> &in) { out.insert(out.end(), in.begin(), in.end()); }

    // Compressed 32-bit ZIQ file with the given payload
    void writeCompressedZIQ(const std::filesystem::path &path, const std::vector<uint8_t> &payload)
    {
        std::vector<uint8_t> file = ziqHeader("ZIQ_", true, 32, 1000000, "");
        append(file, payload);
        writeBytes(path, file);
    }
} // namespace

TEST_CASE("ziq::isValidZIQ checks the file signature", "[common][ziq]")
{
    TempFile good("good.ziq");
    writeBytes(good.path, ziqHeader("ZIQ_", true, 8, 1000, ""));
    CHECK(ziq::isValidZIQ(good.path.string()));

    TempFile bad("bad.ziq");
    writeBytes(bad.path, ziqHeader("ZIQ2", true, 8, 1000, ""));
    CHECK_FALSE(ziq::isValidZIQ(bad.path.string()));
}

TEST_CASE("ziq::getCfgFromFile parses the header", "[common][ziq]")
{
    TempFile f("cfg.ziq");
    writeBytes(f.path, ziqHeader("ZIQ_", false, 16, 6000000, R"({"frequency":137100000})"));

    ziq::ziq_cfg cfg = ziq::getCfgFromFile(f.path.string());

    CHECK_FALSE(cfg.is_compressed);
    CHECK(cfg.bits_per_sample == 16);
    CHECK(cfg.samplerate == 6000000);
    CHECK(cfg.annotation == R"({"frequency":137100000})");
}

TEST_CASE("ziq::ziq_writer writes a header getCfgFromFile can read", "[common][ziq]")
{
    TempFile f("writer.ziq");
    {
        std::ofstream stream(f.path, std::ios::binary);
        ziq::ziq_cfg cfg;
        cfg.is_compressed = true;
        cfg.bits_per_sample = 8;
        cfg.samplerate = 2400000;
        cfg.annotation = "hello";
        ziq::ziq_writer writer(cfg, stream);
    }

    REQUIRE(ziq::isValidZIQ(f.path.string()));
    ziq::ziq_cfg cfg = ziq::getCfgFromFile(f.path.string());
    CHECK(cfg.is_compressed);
    CHECK(cfg.bits_per_sample == 8);
    CHECK(cfg.samplerate == 2400000);
    CHECK(cfg.annotation == "hello");
    CHECK(std::filesystem::file_size(f.path) >= 4 + 1 + 1 + 8 + 8 + 5);
}

// The uncompressed writer and reader used to size their 8 and 16-bit sample buffers from an
// uninitialised max_buffer_size and free a zstd context that was never created (#120).
TEST_CASE("ziq::ziq_writer and ziq_reader round-trip uncompressed samples", "[common][ziq]")
{
    const int bits = GENERATE(8, 16, 32);
    CAPTURE(bits);

    TempFile f("uncompressed.ziq");
    const int n = 4096;
    std::vector<complex_t> input(n);
    for (int i = 0; i < n; i++)
        input[i] = complex_t(((i * 37) % 255 - 127) / 127.0f, ((i * 91) % 255 - 127) / 127.0f);

    {
        std::ofstream stream(f.path, std::ios::binary);
        ziq::ziq_cfg cfg;
        cfg.is_compressed = false;
        cfg.bits_per_sample = bits;
        cfg.samplerate = 1000000;
        cfg.annotation = "uncompressed";
        ziq::ziq_writer writer(cfg, stream);
        CHECK(writer.write(input.data(), n) == n * 2 * (bits / 8));
    }

    CHECK(std::filesystem::file_size(f.path) == 4 + 1 + 1 + 8 + 8 + 12 + (uint64_t)n * 2 * (bits / 8));

    std::vector<complex_t> output(n, complex_t(9, 9));
    {
        std::ifstream stream(f.path, std::ios::binary);
        ziq::ziq_reader reader(stream);
        REQUIRE(reader.read(output.data(), n) == 0);
    }

    // 8 and 16-bit samples are quantized, 32-bit ones are stored as is
    const float tolerance = bits == 8 ? 1.0f / 127 : bits == 16 ? 1.0f / 32767 : 0.0f;
    int mismatches = 0;
    for (int i = 0; i < n; i++)
        if (std::fabs(output[i].real - input[i].real) > tolerance || std::fabs(output[i].imag - input[i].imag) > tolerance)
            mismatches++;
    CHECK(mismatches == 0);
}

// Bug: ziq.cpp - the compressed writer only ever calls ZSTD_compressStream2 with
// ZSTD_e_continue and never flushes/ends the frame (not even in the destructor),
// so the tail of every recording (here: all of it) is lost.
TEST_CASE("ziq::ziq_writer and ziq_reader round-trip compressed samples", "[common][ziq][!shouldfail]")
{
    TempFile f("roundtrip.ziq");
    const int n = 1000;
    std::vector<complex_t> input(n);
    for (int i = 0; i < n; i++)
        input[i] = complex_t(((i * 37) % 255 - 127) / 127.0f, ((i * 91) % 255 - 127) / 127.0f);

    {
        std::ofstream stream(f.path, std::ios::binary);
        ziq::ziq_cfg cfg;
        cfg.is_compressed = true;
        cfg.bits_per_sample = 32; // Float, so a failed read leaves the output untouched
        cfg.samplerate = 1000000;
        cfg.annotation = "";
        ziq::ziq_writer writer(cfg, stream);
        writer.write(input.data(), n);
    }

    std::vector<complex_t> output(n, complex_t(9, 9));
    {
        std::ifstream stream(f.path, std::ios::binary);
        ziq::ziq_reader reader(stream);
        reader.read(output.data(), n);
    }

    bool all_match = true;
    for (int i = 0; i < n; i++)
        if (output[i].real != input[i].real || output[i].imag != input[i].imag)
            all_match = false;
    CHECK(all_match);
}

// Bug: ziq.cpp - the reader constructor sets isValid = false on a bad signature,
// then unconditionally overwrites it with true, so read() never reports the error.
TEST_CASE("ziq::ziq_reader read fails on a file with a bad signature", "[common][ziq][!shouldfail]")
{
    TempFile f("badsig.ziq");
    writeBytes(f.path, ziqHeader("NOPE", true, 32, 1000, ""));

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);
    complex_t out[4];
    CHECK(reader.read(out, 4) == 1);
}

// ziq_reader used to give zstd a full block after the short final read of a compressed file,
// so the stale end of the previous block was decompressed again (#597). The payload is
// one full block, holding frame A at offset k, then a short block of k bytes holding frame B,
// so the stale bytes of the short read are frame A.
TEST_CASE("ziq::ziq_reader does not decompress stale bytes after a short final read", "[common][ziq]")
{
    const int na = 64, nb = 48;
    std::vector<complex_t> a = testSamples(na, 1000), b = testSamples(nb, 2000);
    std::vector<uint8_t> frame_a = zstdFrame(a), frame_b = zstdFrame(b);

    const size_t k = frame_b.size() + 64;
    REQUIRE(k + frame_a.size() + 8 <= ZIQ_BLOCK);

    std::vector<uint8_t> payload;
    append(payload, skippableFrame(k, 0));
    append(payload, frame_a);
    append(payload, skippableFrame(ZIQ_BLOCK - payload.size(), 0));
    REQUIRE(payload.size() == ZIQ_BLOCK);
    append(payload, frame_b);
    append(payload, skippableFrame(k - frame_b.size(), 0));
    REQUIRE(payload.size() == ZIQ_BLOCK + k);

    TempFile f("shortread.ziq");
    writeCompressedZIQ(f.path, payload);

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);

    std::vector<complex_t> output(na + nb, complex_t(9, 9));
    reader.read(output.data(), na + nb);
    int mismatches = 0;
    for (int i = 0; i < na + nb; i++)
    {
        const complex_t &expected = i < na ? a[i] : b[i - na];
        if (output[i].real != expected.real || output[i].imag != expected.imag)
            mismatches++;
    }
    CHECK(mismatches == 0);

    // The file holds nothing more, so a 32-bit read must leave the output untouched
    std::vector<complex_t> extra(na, complex_t(9, 9));
    reader.read(extra.data(), na);
    int touched = 0;
    for (int i = 0; i < na; i++)
        if (extra[i].real != 9 || extra[i].imag != 9)
            touched++;
    CHECK(touched == 0);
}

// Same bug in ziq_reader::seekg (#597). Here the stale bytes of the short final read are the
// middle of a skippable frame (0xFF), which zstd rejects, so seekg used to report a failure.
TEST_CASE("ziq::ziq_reader::seekg handles a short final read", "[common][ziq]")
{
    std::vector<uint8_t> frame_a = zstdFrame(testSamples(64, 1000)), frame_b = zstdFrame(testSamples(48, 2000));

    const size_t k = std::max(frame_a.size(), frame_b.size()) + 64;

    std::vector<uint8_t> payload;
    append(payload, frame_a);
    append(payload, skippableFrame(ZIQ_BLOCK - frame_a.size(), 0xFF));
    REQUIRE(payload.size() == ZIQ_BLOCK);
    append(payload, frame_b);
    append(payload, skippableFrame(k - frame_b.size(), 0));
    REQUIRE(payload.size() == ZIQ_BLOCK + k);

    TempFile f("shortseek.ziq");
    writeCompressedZIQ(f.path, payload);

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);
    CHECK(reader.seekg(payload.size()));
}
