#include "pipeline/modules/base/filestream_to_filestream.h"
#include "pipeline/pipeline_test_helpers.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace pipeline_test;
namespace pl = satdump::pipeline;

namespace
{
    // Copies 8-byte chunks from input to output, XORing every byte with 0xFF
    class XorModule : public pl::base::FileStreamToFileStreamModule
    {
    public:
        int chunks = 0;
        nlohmann::json stats_mid;

        XorModule(std::string in, std::string hint, nlohmann::json params, std::string ext = ".bin", bool output = true) : FileStreamToFileStreamModule(in, hint, params)
        {
            fsfsm_file_ext = ext;
            fsfsm_enable_output = output;
        }

        void process()
        {
            uint8_t buf[8];
            while (should_run())
            {
                read_data(buf, 8);
                if (input_data_type == pl::DATA_FILE && chunks == 0)
                    stats_mid = getModuleStats();
                for (auto &b : buf)
                    b ^= 0xFF;
                write_data(buf, 8);
                chunks++;
            }
            cleanup();
        }

        void drawUI(bool) {}
        std::string getIDM() { return "unit_xor"; }

        void publicInit() { init(); }
        nlohmann::json stats() { return getModuleStats(); }
    };

    // Mimics the interleaved Meteor LRPT decoder: a reader pulls 8-byte blocks through a callback
    // that reports whether the read succeeded, and stops pulling after the first failed read
    class BlockReaderModule : public pl::base::FileStreamToFileStreamModule
    {
    public:
        std::vector<std::string> blocks;

        BlockReaderModule(std::string in, std::string hint, nlohmann::json params) : FileStreamToFileStreamModule(in, hint, params) { fsfsm_enable_output = false; }

        void process()
        {
            std::function<bool(uint8_t *, size_t)> input_function = [this](uint8_t *buf, size_t len) { return read_data(buf, len); };

            bool error = false;
            while (should_run() && !error)
            {
                uint8_t buf[8];
                error = !input_function(buf, 8);
                if (!error)
                    blocks.push_back(std::string((char *)buf, 8));
            }
            cleanup();
        }

        void drawUI(bool) {}
        std::string getIDM() { return "unit_block_reader"; }

        void publicInit() { init(); }
        bool publicRead(uint8_t *buf, size_t len) { return read_data(buf, len); }
    };

    std::string xorString(const std::string &s)
    {
        std::string out = s;
        for (auto &c : out)
            c = (char)((uint8_t)c ^ 0xFF);
        return out;
    }
} // namespace

TEST_CASE("FileStreamToFileStreamModule advertises file and stream types", "[pipeline][modules][filestream_to_filestream]")
{
    XorModule with_output("in", "hint", {});
    CHECK(with_output.getInputTypes() == std::vector<pl::ModuleDataType>{pl::DATA_FILE, pl::DATA_STREAM});
    CHECK(with_output.getOutputTypes() == std::vector<pl::ModuleDataType>{pl::DATA_FILE, pl::DATA_STREAM});

    XorModule without_output("in", "hint", {}, ".bin", false);
    CHECK(without_output.getOutputTypes() == std::vector<pl::ModuleDataType>{pl::DATA_FILE});
}

TEST_CASE("FileStreamToFileStreamModule::init opens <hint><ext> as the output file", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "ABCDEFGH12345678");

    XorModule m(input, tmp.file("result"), {}, ".xor");
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();

    CHECK(m.getOutput() == tmp.file("result") + ".xor");
    CHECK(m.stats()["progress"] == 0.0);

    m.process();

    CHECK(m.stats_mid["progress"].get<double>() == Catch::Approx(50.0));
    CHECK(readFile(tmp.file("result.xor")) == xorString("ABCDEFGH12345678"));
}

TEST_CASE("FileStreamToFileStreamModule reports an input file it cannot open", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    auto m = std::make_shared<XorModule>(tmp.file("missing.raw"), tmp.file("result"), nlohmann::json::object());
    bool threw = false;
    // Used to loop forever, as eof() is never set on a stream that failed to open (#596)
    REQUIRE(runFileModuleBounded(m, threw));
    CHECK(threw);
    CHECK(m->chunks == 0);
}

TEST_CASE("FileStreamToFileStreamModule without output does not create a file", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "ABCDEFGH");

    XorModule m(input, tmp.file("result"), {}, ".bin", false);
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();

    CHECK(m.getOutput() == "");
    m.process();
    CHECK_FALSE(std::filesystem::exists(tmp.file("result.bin")));
}

TEST_CASE("FileStreamToFileStreamModule reports 100% progress after processing a whole file", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "ABCDEFGH12345678");

    XorModule m(input, tmp.file("result"), {});
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();
    m.process();

    CHECK(m.stats()["progress"].get<double>() == Catch::Approx(100.0));
}

// Issue #220: after the last full read EOF was not yet set, so the loop ran once more, its read
// came up empty and the last buffer was processed a second time.
TEST_CASE("FileStreamToFileStreamModule processes the last buffer of a file only once", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "ABCDEFGH12345678");

    XorModule m(input, tmp.file("result"), {});
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();
    m.process();

    CHECK(m.chunks == 2);
    CHECK(readFile(tmp.file("result.bin")) == xorString("ABCDEFGH12345678"));
}

TEST_CASE("FileStreamToFileStreamModule does not process anything from an empty file", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "");

    XorModule m(input, tmp.file("result"), {});
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();
    m.process();

    CHECK(m.chunks == 0);
    CHECK(readFile(tmp.file("result.bin")) == "");
}

TEST_CASE("FileStreamToFileStreamModule::read_data reports whether a full buffer was read", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "ABCDEFGH1234");

    BlockReaderModule m(input, tmp.file("result"), {});
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();

    uint8_t buf[8];
    CHECK(m.publicRead(buf, 8));
    CHECK(std::string((char *)buf, 8) == "ABCDEFGH");
    CHECK_FALSE(m.publicRead(buf, 8)); // Only 4 bytes left
    CHECK_FALSE(m.publicRead(buf, 8)); // Past the end
}

// Review of #220: the interleaved Meteor LRPT decoder used should_run() as the success value of
// its reads. Once EOF is set right after the last byte, that drops the last block of a file whose
// size is a multiple of the block size.
TEST_CASE("FileStreamToFileStreamModule delivers every block of an aligned file once through a read callback", "[pipeline][modules][filestream_to_filestream]")
{
    TempDir tmp("pipe_fsfs");
    std::string input = tmp.file("in.raw");
    writeFile(input, "ABCDEFGH12345678abcdefgh");

    BlockReaderModule m(input, tmp.file("result"), {});
    m.setInputType(pl::DATA_FILE);
    m.setOutputType(pl::DATA_FILE);
    m.publicInit();
    m.process();

    CHECK(m.blocks == std::vector<std::string>{"ABCDEFGH", "12345678", "abcdefgh"});
}

TEST_CASE("FileStreamToFileStreamModule streams FIFO input to FIFO output", "[pipeline][modules][filestream_to_filestream]")
{
    XorModule m("", "unused_hint", {});
    m.input_fifo = std::make_shared<dsp::RingBuffer<uint8_t>>(1000);
    m.output_fifo = std::make_shared<dsp::RingBuffer<uint8_t>>(1000);
    m.setInputType(pl::DATA_STREAM);
    m.setOutputType(pl::DATA_STREAM);
    m.publicInit();
    m.input_active = true;

    // No file progress when streaming
    CHECK_FALSE(m.stats().contains("progress"));

    std::thread t([&m]() { m.process(); });

    std::string payload = "0123456789abcdef";
    m.input_fifo->write((uint8_t *)payload.data(), payload.size());

    bool got = test_helpers::waitUntil([&]() { return m.output_fifo->getReadable() >= 16; }, std::chrono::seconds(30));

    m.input_active = false;
    m.input_fifo->stopReader();
    m.input_fifo->stopWriter();
    t.join();

    REQUIRE(got);
    std::string out(16, '\0');
    m.output_fifo->read((uint8_t *)out.data(), 16);
    CHECK(out == xorString(payload));
}
