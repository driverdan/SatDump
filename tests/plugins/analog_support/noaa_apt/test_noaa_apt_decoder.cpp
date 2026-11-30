#include "analog_support/noaa_apt/module_noaa_apt_decoder.h"
#include "common/wav.h"
#include "helpers/temp_files.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace pl = satdump::pipeline;

namespace
{
    // Exposes the number of lines the module got out of its DSP chain
    class TestAPTDecoder : public noaa_apt::NOAAAPTDecoderModule
    {
    public:
        using noaa_apt::NOAAAPTDecoderModule::NOAAAPTDecoderModule;
        int lineCount() const { return gl_line_cnt; }
    };

    // 16-bit WAV of a 2400 Hz tone, with frames samples per channel after the header
    void writeToneWav(const std::string &path, int samplerate, int channels, size_t frames)
    {
        wav::WavHeader hdr;
        memcpy(hdr.RIFF, "RIFF", 4);
        memcpy(hdr.WAVE, "WAVE", 4);
        memcpy(hdr.fmt, "fmt ", 4);
        memcpy(hdr.data, "data", 4);
        hdr.sub_chunk_size = 16;
        hdr.audio_Format = 1;
        hdr.channel_cnt = channels;
        hdr.samplerate = samplerate;
        hdr.bits_per_sample = 16;
        hdr.block_align = 2 * channels;
        hdr.bytes_per_sec = samplerate * hdr.block_align;
        hdr.dw_data_length = frames * hdr.block_align;
        hdr.chunk_size = 36 + hdr.dw_data_length;

        std::vector<int16_t> samples(frames * channels);
        for (size_t i = 0; i < frames; i++)
            for (int c = 0; c < channels; c++)
                samples[i * channels + c] = 16000 * sin(2 * M_PI * 2400.0 * i / samplerate);

        std::ofstream out(path, std::ios::binary);
        out.write((char *)&hdr, sizeof(hdr));
        out.write((char *)samples.data(), samples.size() * sizeof(int16_t));
    }
} // namespace

// The consumer loop used to stop as soon as the feeder thread hit the end of the file (reading
// data_in from the main thread), dropping what was still in the resampler and filters. The last
// short read of the file was also sent in full, with stale samples from the read before (#599)
TEST_CASE("NOAAAPTDecoderModule decodes a file up to its last sample", "[noaa_apt_decoder]")
{
    const int samplerate = 11025;
    // The chain resamples to APT_IMG_WIDTH * 2 * APT_IMG_OVERS samples per second, a line
    // being APT_IMG_WIDTH * APT_IMG_OVERS samples: two lines per second
    const double out_per_in = (double)(APT_IMG_WIDTH * 2 * APT_IMG_OVERS) / samplerate;
    const int line_size = APT_IMG_WIDTH * APT_IMG_OVERS;

    // The module reads the WAV header as samples too, so input_frames counts it. Both sizes
    // give 20 full lines: one just over (lost when the end of the chain is dropped), and one
    // 42 output samples short of the 21st line (reached with stale samples after the last read)
    auto [channels, input_frames] = GENERATE(table<int, size_t>({{1, 110516}, {1, 115732}, {2, 110516}, {2, 115732}}));
    const size_t header_frames = sizeof(wav::WavHeader) / sizeof(int16_t) / channels;
    INFO("channels = " << channels << ", frames = " << input_frames);

    const int expected_lines = (int)(input_frames * out_per_in) / line_size;
    REQUIRE(expected_lines == 20);

    test_helpers::TempDir tmp("noaa_apt");
    std::string input = tmp.file("in.wav");
    writeToneWav(input, samplerate, channels, input_frames - header_frames);

    // Several runs, as how much was lost depended on the timing of the threads
    for (int run = 0; run < 3; run++)
    {
        INFO("run " << run);
        TestAPTDecoder module(input, tmp.file("out"), {{"audio_samplerate", samplerate}, {"save_unsynced", false}});
        pl::ProcessingModule *m = &module; // init() is protected in the module class
        m->setInputType(pl::DATA_FILE);
        m->setOutputType(pl::DATA_FILE);
        m->init();
        module.process();
        CHECK(module.lineCount() == expected_lines);
    }
}
