#include "common/ziq.h"
#include "common/dsp/buffer.h"
#include "helpers/guards.h"
#include "helpers/temp_files.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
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

namespace
{
    // Samples that compress very well, but in a pattern, so a sample read twice or out of order is noticed
    std::vector<complex_t> repeatingSamples(int n)
    {
        std::vector<complex_t> out(n);
        for (int i = 0; i < n; i++)
            out[i] = complex_t(i % 16, -(i % 16));
        return out;
    }

    // Count of samples that differ from expected[offset...]
    int countMismatches(const std::vector<complex_t> &output, const std::vector<complex_t> &expected, size_t offset)
    {
        int mismatches = 0;
        for (size_t i = 0; i < output.size(); i++)
            if (output[i].real != expected[offset + i].real || output[i].imag != expected[offset + i].imag)
                mismatches++;
        return mismatches;
    }
} // namespace

// ziq_reader allocated max_buffer_size * sizeof(complex_t) bytes of decompressed output, but
// offered zstd only max_buffer_size bytes of it, and spun forever once those were full (#627).
// A 32-bit read of max_buffer_size samples needs the whole allocation.
TEST_CASE("ziq::ziq_reader reads a full stream buffer of compressed 32-bit samples", "[common][ziq]")
{
    test_helpers::ValueGuard size_guard(dsp::STREAM_BUFFER_SIZE, 4096);
    const int n = dsp::STREAM_BUFFER_SIZE;

    std::vector<complex_t> input = testSamples(2 * n, 1000);
    TempFile f("fullbuffer.ziq");
    writeCompressedZIQ(f.path, zstdFrame(input));

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);

    for (int r = 0; r < 2; r++)
    {
        CAPTURE(r);
        std::vector<complex_t> output(n, complex_t(9, 9));
        REQUIRE(reader.read(output.data(), n) == 0);
        CHECK(countMismatches(output, input, (size_t)r * n) == 0);
    }
}

// Also #627: one 8192-byte block of compressed input can expand to more than the whole
// decompression buffer. Its remaining input must be kept for the next read, not spun on.
TEST_CASE("ziq::ziq_reader reads a block that expands beyond its buffer", "[common][ziq]")
{
    const int chunk = GENERATE(1000, 1024);
    CAPTURE(chunk);

    test_helpers::ValueGuard size_guard(dsp::STREAM_BUFFER_SIZE, 1024);
    const int n = 64 * dsp::STREAM_BUFFER_SIZE;

    std::vector<complex_t> input = repeatingSamples(n);
    std::vector<uint8_t> frame = zstdFrame(input);
    REQUIRE(frame.size() < ZIQ_BLOCK);

    TempFile f("expanding.ziq");
    writeCompressedZIQ(f.path, frame);

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);

    int mismatches = 0;
    for (int pos = 0; pos + chunk <= n; pos += chunk)
    {
        std::vector<complex_t> output(chunk, complex_t(99, 99));
        REQUIRE(reader.read(output.data(), chunk) == 0);
        mismatches += countMismatches(output, input, pos);
    }
    CHECK(mismatches == 0);
}

// Same in ziq_reader::seekg, which decompresses whole blocks to skip them (#627)
TEST_CASE("ziq::ziq_reader::seekg skips a block that expands beyond its buffer", "[common][ziq]")
{
    test_helpers::ValueGuard size_guard(dsp::STREAM_BUFFER_SIZE, 1024);

    std::vector<uint8_t> payload = zstdFrame(repeatingSamples(64 * dsp::STREAM_BUFFER_SIZE));
    REQUIRE(payload.size() < ZIQ_BLOCK);
    append(payload, skippableFrame(ZIQ_BLOCK - payload.size(), 0));
    std::vector<complex_t> after = testSamples(64, 2000);
    append(payload, zstdFrame(after));

    TempFile f("expandingseek.ziq");
    writeCompressedZIQ(f.path, payload);

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);
    REQUIRE(reader.seekg(ZIQ_BLOCK));

    // The first block was skipped whole, so the next samples come from the second frame
    std::vector<complex_t> output(after.size(), complex_t(9, 9));
    REQUIRE(reader.read(output.data(), after.size()) == 0);
    CHECK(countMismatches(output, after, 0) == 0);
}

namespace
{
    // Very compressible samples like repeatingSamples, offset so two frames can be told apart
    std::vector<complex_t> repeatingSamples(int n, float offset)
    {
        std::vector<complex_t> out = repeatingSamples(n);
        for (auto &s : out)
            s = complex_t(s.real + offset, s.imag - offset);
        return out;
    }

    // One zstd frame per block: each frame is padded to a full block with a skippable frame
    std::vector<uint8_t> blockPerFrame(const std::vector<std::vector<complex_t>> &frames)
    {
        std::vector<uint8_t> payload;
        for (auto &samples : frames)
        {
            std::vector<uint8_t> frame = zstdFrame(samples);
            REQUIRE(frame.size() + 8 <= ZIQ_BLOCK);
            append(payload, frame);
            append(payload, skippableFrame(ZIQ_BLOCK - frame.size(), 0));
        }
        return payload;
    }

    std::vector<complex_t> readSamples(ziq::ziq_reader &reader, int n)
    {
        std::vector<complex_t> output(n, complex_t(99, 99));
        REQUIRE(reader.read(output.data(), n) == 0);
        return output;
    }
} // namespace

// After a partial read, the rest of the block is kept in zstd_input for the next read (#627).
// A seek backwards resets zstd, so it must drop that input as well, or zstd gets the middle
// of a frame from the old position.
TEST_CASE("ziq::ziq_reader::seekg backwards after a partial read", "[common][ziq]")
{
    test_helpers::ValueGuard size_guard(dsp::STREAM_BUFFER_SIZE, 1024);
    const int n = 16 * dsp::STREAM_BUFFER_SIZE, chunk = 1000;

    std::vector<complex_t> a = repeatingSamples(n, 100), b = repeatingSamples(n, 200), c = repeatingSamples(n, 300);
    TempFile f("seekback.ziq");
    writeCompressedZIQ(f.path, blockPerFrame({a, b, c}));

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);

    // Into the second frame, which expands beyond the buffer, so its block is only partly used
    CHECK(countMismatches(readSamples(reader, chunk), a, 0) == 0);
    REQUIRE(reader.seekg(ZIQ_BLOCK));
    CHECK(countMismatches(readSamples(reader, chunk), b, 0) == 0);
    CHECK(countMismatches(readSamples(reader, chunk), b, chunk) == 0);

    SECTION("to an earlier frame")
    {
        REQUIRE(reader.seekg(ZIQ_BLOCK));
        CHECK(countMismatches(readSamples(reader, chunk), b, 0) == 0);
        CHECK(countMismatches(readSamples(reader, chunk), b, chunk) == 0);
    }

    SECTION("to the start")
    {
        REQUIRE(reader.seekg(0));
        CHECK(countMismatches(readSamples(reader, chunk), a, 0) == 0);
        CHECK(countMismatches(readSamples(reader, chunk), a, chunk) == 0);
    }
}

// A seek forwards after a partial read must first use up the input kept from the current block
// (zstd is not reset), then skip to the next block (#627)
TEST_CASE("ziq::ziq_reader::seekg forwards after a partial read", "[common][ziq]")
{
    test_helpers::ValueGuard size_guard(dsp::STREAM_BUFFER_SIZE, 1024);
    const int n = 16 * dsp::STREAM_BUFFER_SIZE, chunk = 1000;

    std::vector<complex_t> a = repeatingSamples(n, 100), b = repeatingSamples(n, 200), c = repeatingSamples(n, 300);
    TempFile f("seekforward.ziq");
    writeCompressedZIQ(f.path, blockPerFrame({a, b, c}));

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);

    CHECK(countMismatches(readSamples(reader, chunk), a, 0) == 0);

    const int skip = GENERATE(1, 2);
    CAPTURE(skip);
    REQUIRE(reader.seekg(skip * ZIQ_BLOCK));
    const std::vector<complex_t> &expected = skip == 1 ? b : c;
    CHECK(countMismatches(readSamples(reader, chunk), expected, 0) == 0);
    CHECK(countMismatches(readSamples(reader, chunk), expected, chunk) == 0);
}

// 8 and 16-bit reads of up to max_buffer_size samples take 2 and 4 times max_buffer_size bytes,
// more than the max_buffer_size bytes zstd used to be offered (#627)
TEST_CASE("ziq::ziq_reader reads compressed 8 and 16-bit samples up to a full stream buffer", "[common][ziq]")
{
    const int bits = GENERATE(8, 16);
    const int extra = GENERATE(0, 3);
    CAPTURE(bits, extra);

    test_helpers::ValueGuard size_guard(dsp::STREAM_BUFFER_SIZE, 4096);
    const int chunk = dsp::STREAM_BUFFER_SIZE - extra, chunks = 4;
    const int n = chunk * chunks;

    // Samples that compress, in a pattern that does not repeat within a read
    std::vector<int> values(2 * n);
    for (int i = 0; i < 2 * n; i++)
        values[i] = (i * 7 + i / 509) % 255 - 127;

    std::vector<uint8_t> raw;
    for (int v : values)
    {
        if (bits == 8)
            raw.push_back((uint8_t)(int8_t)v);
        else
        {
            int16_t v16 = v * 256;
            raw.push_back(v16 & 0xFF);
            raw.push_back((v16 >> 8) & 0xFF);
        }
    }
    std::vector<uint8_t> frame(ZSTD_compressBound(raw.size()));
    size_t ret = ZSTD_compress(frame.data(), frame.size(), raw.data(), raw.size(), 1);
    REQUIRE_FALSE(ZSTD_isError(ret));
    frame.resize(ret);

    std::vector<uint8_t> file = ziqHeader("ZIQ_", true, bits, 1000000, "");
    append(file, frame);
    TempFile f("smallsamples.ziq");
    writeBytes(f.path, file);

    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);

    const float scale = bits == 8 ? 127.0f : 32767.0f;
    int mismatches = 0;
    for (int r = 0; r < chunks; r++)
    {
        std::vector<complex_t> output = readSamples(reader, chunk);
        for (int i = 0; i < chunk; i++)
        {
            int k = 2 * (r * chunk + i);
            float re = bits == 8 ? values[k] : values[k] * 256, im = bits == 8 ? values[k + 1] : values[k + 1] * 256;
            if (std::fabs(output[i].real - re / scale) > 1e-5f || std::fabs(output[i].imag - im / scale) > 1e-5f)
                mismatches++;
        }
    }
    CHECK(mismatches == 0);
}

// ziq_writer had the same mismatch: max_buffer_size * sizeof(complex_t) bytes allocated for the
// compressed output, but only max_buffer_size offered to zstd, so each write() put out at most
// max_buffer_size bytes and zstd kept the rest. Random 32-bit samples do not compress.
TEST_CASE("ziq::ziq_writer writes full stream buffers of incompressible samples", "[common][ziq]")
{
    const int n = dsp::STREAM_BUFFER_SIZE, writes = 8;
    std::vector<complex_t> input(n);
    std::mt19937 rng(627);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (auto &s : input)
        s = complex_t(dist(rng), dist(rng));

    TempFile f("incompressible.ziq");
    size_t written = 0;
    {
        std::ofstream stream(f.path, std::ios::binary);
        ziq::ziq_cfg cfg;
        cfg.is_compressed = true;
        cfg.bits_per_sample = 32;
        cfg.samplerate = 1000000;
        cfg.annotation = "";
        ziq::ziq_writer writer(cfg, stream);
        for (int i = 0; i < writes; i++)
            written += writer.write(input.data(), n);
    }

    // zstd keeps some of it buffered (the frame is never ended), but far less than all
    CHECK(written > (size_t)writes * n);
    CHECK(std::filesystem::file_size(f.path) == 4 + 1 + 1 + 8 + 8 + written);

    // What was written decompresses to the samples, a full stream buffer at a time
    std::ifstream stream(f.path, std::ios::binary);
    ziq::ziq_reader reader(stream);
    std::vector<complex_t> output(n, complex_t(9, 9));
    REQUIRE(reader.read(output.data(), n) == 0);
    CHECK(countMismatches(output, input, 0) == 0);
}
