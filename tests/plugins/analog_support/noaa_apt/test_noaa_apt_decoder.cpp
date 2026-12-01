#include "analog_support/noaa_apt/module_noaa_apt_decoder.h"
#include "common/wav.h"
#include "helpers/temp_files.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <thread>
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

    // 16-bit samples of a 2400 Hz tone
    std::vector<int16_t> toneSamples(int samplerate, int channels, size_t frames)
    {
        std::vector<int16_t> samples(frames * channels);
        for (size_t i = 0; i < frames; i++)
            for (int c = 0; c < channels; c++)
                samples[i * channels + c] = 16000 * sin(2 * M_PI * 2400.0 * i / samplerate);
        return samples;
    }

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

        std::vector<int16_t> samples = toneSamples(samplerate, channels, frames);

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

// From a stream (the decoder after the demodulator), the consumer loop stopped as soon as
// input_active was cleared, dropping what was still in the resampler and filters, and the feeder
// sent one more full buffer of stale samples once the input FIFO was stopped (#602)
TEST_CASE("NOAAAPTDecoderModule decodes a stream up to its last sample", "[noaa_apt_decoder]")
{
    const int samplerate = 11025;
    const double out_per_in = (double)(APT_IMG_WIDTH * 2 * APT_IMG_OVERS) / samplerate;
    const int line_size = APT_IMG_WIDTH * APT_IMG_OVERS;

    // Whole feeder buffers (1024 samples), so that every sample is read before the input is
    // stopped. Both sizes give 20 full lines: one 516 output samples over (the 20th line needs
    // the end of the chain), one 76 output samples short of the 21st line (reached with the
    // stale buffer sent after the input was stopped)
    auto input_samples = GENERATE(as<size_t>{}, 108 * 1024, 113 * 1024);
    INFO("samples = " << input_samples);

    const int expected_lines = (int)(input_samples * out_per_in) / line_size;
    REQUIRE(expected_lines == 20);

    std::vector<int16_t> samples = toneSamples(samplerate, 1, input_samples);
    test_helpers::TempDir tmp("noaa_apt_stream");

    // Several runs, as how much was lost depended on the timing of the threads
    for (int run = 0; run < 3; run++)
    {
        INFO("run " << run);
        TestAPTDecoder module("", tmp.file("out"), {{"audio_samplerate", samplerate}, {"save_unsynced", false}});
        pl::ProcessingModule *m = &module; // init() is protected in the module class
        m->input_fifo = std::make_shared<dsp::RingBuffer<uint8_t>>(1000000);
        m->setInputType(pl::DATA_STREAM);
        m->setOutputType(pl::DATA_FILE);
        m->input_active = true;
        m->init();

        std::thread process_thread([&module]() { module.process(); });

        // Same as the pipeline running a module after the demodulator: wait until the module has
        // read all of its input, then stop the input
        m->input_fifo->write((uint8_t *)samples.data(), samples.size() * sizeof(int16_t));
        for (int i = 0; i < 30000 && m->input_fifo->getReadable() > 0; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        m->input_active = false;
        m->input_fifo->stopReader();
        m->input_fifo->stopWriter();
        m->stop();
        process_thread.join();

        CHECK(module.lineCount() == expected_lines);
    }
}
