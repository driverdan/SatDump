#include "analog_support/sstv/module_sstv_decoder.h"
#include "common/wav.h"
#include "helpers/guards.h"
#include "helpers/temp_files.h"
#include "image/image.h"
#include "image/io.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace pl = satdump::pipeline;

namespace
{
    // Line layout of the BW8 mode in resources/sstv.json
    const double LINE_TIME = 0.066875;
    const double SYNC_TIME = 0.005;
    const double IMG_OFFSET = 0.00687;
    const double IMG_TIME = 0.060;
    const int IMG_WIDTH = 120;
    const int LINES = 40;

    struct ModeFreqs
    {
        double samplerate;
        double sync;
        double black;
        double white;
    };

    // BW8 layout with the given frequencies and sample rate. Each frequency key is only written
    // when it differs from the decoder's default, as no mode in resources/sstv.json sets them
    nlohmann::json bw8Mode(const ModeFreqs &f)
    {
        nlohmann::json m = {{"mode", "grayscale"},      {"samplerate", f.samplerate}, {"line_time", LINE_TIME}, {"sync_time", SYNC_TIME},
                            {"img_offset", IMG_OFFSET}, {"img_time", IMG_TIME},       {"img_width", IMG_WIDTH}};
        if (f.sync != 1200)
            m["sync_freq"] = f.sync;
        if (f.black != 1488)
            m["freq_img_black"] = f.black;
        if (f.white != 2300)
            m["freq_img_white"] = f.white;
        return m;
    }

    // Pixel value (0-1) sent at column x: a ramp from black to white across the line
    double rampValue(double x) { return x / (IMG_WIDTH - 1); }

    // 16-bit mono WAV of LINES lines of the BW8 layout, the image being the ramp
    void writeSSTVWav(const std::string &path, const ModeFreqs &f)
    {
        const double sr = f.samplerate;
        std::vector<double> freqs;
        auto pad = [&]()
        {
            for (int i = 0; i < int(sr * 0.2); i++)
                freqs.push_back(f.black);
        };

        pad();
        for (int line = 0; line < LINES; line++)
        {
            size_t n0 = std::round(line * LINE_TIME * sr);
            size_t n1 = std::round((line + 1) * LINE_TIME * sr);
            for (size_t n = n0; n < n1; n++)
            {
                double t = n / sr - line * LINE_TIME;
                double fr = f.black;
                if (t < SYNC_TIME)
                    fr = f.sync;
                else if (t >= IMG_OFFSET && t < IMG_OFFSET + IMG_TIME)
                    fr = f.black + rampValue((t - IMG_OFFSET) / IMG_TIME * (IMG_WIDTH - 1)) * (f.white - f.black);
                freqs.push_back(fr);
            }
        }
        pad();

        std::vector<int16_t> samples(freqs.size());
        double phase = 0;
        for (size_t i = 0; i < freqs.size(); i++)
        {
            phase = fmod(phase + 2 * M_PI * freqs[i] / sr, 2 * M_PI);
            samples[i] = 16000 * sin(phase);
        }

        wav::WavHeader hdr;
        memcpy(hdr.RIFF, "RIFF", 4);
        memcpy(hdr.WAVE, "WAVE", 4);
        memcpy(hdr.fmt, "fmt ", 4);
        memcpy(hdr.data, "data", 4);
        hdr.sub_chunk_size = 16;
        hdr.audio_Format = 1;
        hdr.channel_cnt = 1;
        hdr.samplerate = sr;
        hdr.bits_per_sample = 16;
        hdr.block_align = 2;
        hdr.bytes_per_sec = sr * hdr.block_align;
        hdr.dw_data_length = samples.size() * hdr.block_align;
        hdr.chunk_size = 36 + hdr.dw_data_length;

        std::ofstream out(path, std::ios::binary);
        out.write((char *)&hdr, sizeof(hdr));
        out.write((char *)samples.data(), samples.size() * sizeof(int16_t));
    }

    // Decodes a synthetic signal sent with f, in a mode that declares f, and returns the image
    image::Image decode(const ModeFreqs &f)
    {
        test_helpers::TempDir tmp("sstv");
        std::filesystem::create_directories(tmp.path / "resources");
        {
            // The module loads its modes from resources/sstv.json, relative to the current directory
            std::ofstream modes(tmp.file("resources/sstv.json"));
            modes << nlohmann::json({{"TEST", bw8Mode(f)}}).dump();
        }
        writeSSTVWav(tmp.file("in.wav"), f);

        test_helpers::CwdGuard cwd(tmp.path);
        sstv::SSTVDecoderModule module(tmp.file("in.wav"), tmp.file("out"), {{"audio_samplerate", f.samplerate}, {"sstv_mode", "TEST"}});
        pl::ProcessingModule *m = &module; // init() is protected in the module class
        m->setInputType(pl::DATA_FILE);
        m->setOutputType(pl::DATA_FILE);
        m->init();
        module.process();

        image::Image img;
        image::load_img(img, tmp.file("out.png"));
        return img;
    }

    // Checks that every column of the decoded lines holds the ramp that was sent. The median over
    // the lines skips the first and last ones, which hold the padding around the transmission
    void checkRamp(image::Image &img)
    {
        REQUIRE(img.width() == (size_t)IMG_WIDTH);
        REQUIRE(img.height() >= (size_t)LINES / 2);

        // The ends of the ramp are smeared by the filters
        for (int x = 8; x < IMG_WIDTH - 8; x++)
        {
            std::vector<int> col;
            for (size_t y = 4; y < img.height() - 4; y++)
                col.push_back(img.get(0, x, y));
            std::nth_element(col.begin(), col.begin() + col.size() / 2, col.end());
            int got = col[col.size() / 2];
            int expected = std::round(rampValue(x) * 255);
            INFO("column " << x << ": got " << got << ", expected " << expected);
            CHECK(std::abs(got - expected) <= 12);
        }
    }
} // namespace

// The module used to read sync_freq, freq_img_black, freq_img_white and samplerate from the mode,
// but only gave them to the band-pass filter: the line-sync block, which finds the syncs and
// scales the pixels, kept its own defaults (#119)
TEST_CASE("SSTVDecoderModule demodulates with the frequencies of the mode", "[sstv_decoder]")
{
    SECTION("default frequencies")
    {
        image::Image img = decode({48000, 1200, 1488, 2300});
        checkRamp(img);
    }

    SECTION("frequencies set by the mode")
    {
        image::Image img = decode({48000, 700, 1000, 1800});
        checkRamp(img);
    }
}

TEST_CASE("SSTVDecoderModule demodulates with the sample rate of the mode", "[sstv_decoder]")
{
    image::Image img = decode({44100, 1200, 1488, 2300});
    checkRamp(img);
}
