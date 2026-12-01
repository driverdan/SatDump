#include "common/codings/crc/crc_generic.h"
#include "common/codings/randomization.h"
#include "common/codings/turbo/ccsds_turbo.h"
#include "pipeline/modules/ccsds/module_ccsds_turbo_decoder.h"
#include "pipeline/pipeline_test_helpers.h"
#include <catch2/catch_test_macros.hpp>
#include <random>

using namespace pipeline_test;
namespace pl = satdump::pipeline;

namespace
{
    // Rate 1/2, base 223: a 64 bit ASM and a 3576 bit codeword, one soft symbol each
    const int BASE = 223;
    const int ASM_BITS = 64;
    const int CODEWORD_BITS = 3576;
    const int FRAME_SYMBOLS = ASM_BITS + CODEWORD_BITS;
    const uint64_t ASM = 0x034776C7272895B0;

    nlohmann::json turboParams() { return {{"turbo_rate", "1/2"}, {"turbo_base", BASE}, {"turbo_iters", 4}}; }

    // Frames of random data ending with the CRC the decoder checks
    std::vector<std::vector<uint8_t>> makeFrames(int count, uint32_t seed)
    {
        std::mt19937 rng(seed);
        codings::crc::GenericCRC crc(16, 0x1021, 0xFFFF, 0x0, false, false);
        std::vector<std::vector<uint8_t>> frames;
        for (int f = 0; f < count; f++)
        {
            std::vector<uint8_t> frame(BASE);
            for (int i = 0; i < BASE - 2; i++)
                frame[i] = rng() & 0xFF;
            uint16_t c = crc.compute(frame.data(), BASE - 2);
            frame[BASE - 2] = c >> 8;
            frame[BASE - 1] = c & 0xFF;
            frames.push_back(frame);
        }
        return frames;
    }

    // Soft symbols as a demodulator writes them (1 is positive): ASM, then the randomized codeword
    std::vector<uint8_t> toSoft(const std::vector<std::vector<uint8_t>> &frames)
    {
        codings::turbo::CCSDSTurbo turbo(codings::turbo::BASE_223, codings::turbo::RATE_1_2);
        std::vector<uint8_t> soft;
        for (auto frame : frames)
        {
            std::vector<int8_t> symbols;
            for (int i = ASM_BITS - 1; i >= 0; i--)
                symbols.push_back((ASM >> i) & 1 ? 100 : -100);

            std::vector<uint8_t> codeword(CODEWORD_BITS / 8, 0);
            turbo.encode(frame.data(), codeword.data());
            std::vector<int8_t> cw_symbols;
            for (int i = 0; i < CODEWORD_BITS; i++)
                cw_symbols.push_back((codeword[i / 8] >> (7 - i % 8)) & 1 ? 100 : -100);
            derand_ccsds_soft(cw_symbols.data(), CODEWORD_BITS); // Inverts symbols, so it randomizes as well

            symbols.insert(symbols.end(), cw_symbols.begin(), cw_symbols.end());
            soft.insert(soft.end(), symbols.begin(), symbols.end());
        }
        return soft;
    }

    // The decoder output for frames: each with the CCSDS 32 bit ASM in front
    std::vector<uint8_t> toCadus(const std::vector<std::vector<uint8_t>> &frames)
    {
        std::vector<uint8_t> out;
        for (auto &frame : frames)
        {
            out.insert(out.end(), {0x1A, 0xCF, 0xFC, 0x1D});
            out.insert(out.end(), frame.begin(), frame.end());
        }
        return out;
    }

    std::shared_ptr<pl::ProcessingModule> runDecoder(const std::string &input, const std::string &hint)
    {
        auto m = pl::ccsds::CCSDSTurboDecoderModule::getInstance(input, hint, turboParams());
        m->setInputType(pl::DATA_FILE);
        m->setOutputType(pl::DATA_FILE);
        m->init();
        m->process();
        return m;
    }
} // namespace

// The loop runs while !data_in.eof(). With an input of whole frames, EOF used to be set only by
// a further read that got nothing, after which the last frame was decoded again (#257). That
// decode happened to fail the CRC, as the buffer had already been derandomized in place.
TEST_CASE("CCSDSTurboDecoderModule decodes each frame once for frame-aligned input", "[pipeline][modules][ccsds_turbo_decoder]")
{
    TempDir tmp("pipe_turbo");
    auto frames = makeFrames(3, 1);
    std::string input = tmp.file("in.soft");
    auto soft = toSoft(frames);
    REQUIRE(soft.size() == frames.size() * FRAME_SYMBOLS);
    writeBytes(input, soft);

    auto m = runDecoder(input, tmp.file("out"));
    CHECK(m->getOutput() == tmp.file("out") + ".cadu");
    CHECK(readBytes(m->getOutput()) == toCadus(frames));
}

TEST_CASE("CCSDSTurboDecoderModule ignores a partial frame at the end of the input", "[pipeline][modules][ccsds_turbo_decoder]")
{
    TempDir tmp("pipe_turbo");
    auto frames = makeFrames(3, 2);
    std::string input = tmp.file("in.soft");
    auto soft = toSoft(frames);
    // Half of a further frame, which can't pass the CRC
    auto extra = toSoft(makeFrames(1, 3));
    soft.insert(soft.end(), extra.begin(), extra.begin() + FRAME_SYMBOLS / 2);
    writeBytes(input, soft);

    auto m = runDecoder(input, tmp.file("out"));
    CHECK(readBytes(m->getOutput()) == toCadus(frames));
}

TEST_CASE("CCSDSTurboDecoderModule outputs nothing for an empty input file", "[pipeline][modules][ccsds_turbo_decoder]")
{
    TempDir tmp("pipe_turbo");
    std::string input = tmp.file("in.soft");
    writeBytes(input, std::vector<uint8_t>{});

    auto m = runDecoder(input, tmp.file("out"));
    CHECK(readBytes(m->getOutput()).empty());
}

TEST_CASE("CCSDSTurboDecoderModule reports an input file it cannot open", "[pipeline][modules][ccsds_turbo_decoder]")
{
    TempDir tmp("pipe_turbo");
    auto m = pl::ccsds::CCSDSTurboDecoderModule::getInstance(tmp.file("missing.soft"), tmp.file("out"), turboParams());
    bool threw = false;
    // Used to loop forever, as eof() is never set on a stream that failed to open (#596)
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
}
