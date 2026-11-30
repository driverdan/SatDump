#include "dsp/io/file_sink.h"
#include "dsp/io/file_source.h"
#include "dsp/ndsp_test_helpers.h"
#include <catch2/catch_test_macros.hpp>
#include <cstring>

using namespace satdump::ndsp;

namespace
{
    // Runs a file source until its terminator and returns what it output
    template <typename T>
    ndsp_test::OutputResult<T> runSource(std::shared_ptr<FileSourceBlock<T>> b)
    {
        ndsp_test::OutputResult<T> r;
        ndsp_test::Collector<T> col(b->get_output(0, 4).fifo);
        b->start();
        bool got = col.waitForTerminator();
        REQUIRE(ndsp_test::stopBlock(b));
        col.finish();
        REQUIRE(got);
        r.data = col.data();
        r.sizes = col.sizes();
        r.terminators = col.terminators();
        r.propagating_terminators = col.propagatingTerminators();
        return r;
    }
} // namespace

///////////////////////////////////////////////////////////////////////////////
// File source
///////////////////////////////////////////////////////////////////////////////

TEST_CASE("ndsp FileSourceBlock reads the file in buffer_size chunks", "[dsp][io][file_source]")
{
    ndsp_test::TempFile tf;
    std::vector<float> data(1000);
    for (size_t i = 0; i < data.size(); i++)
        data[i] = (float)i * 0.5f;
    ndsp_test::writeBytes(tf.str(), data);

    auto b = std::make_shared<FileSourceBlock<float>>();
    REQUIRE(ndsp_test::configure(*b, {{"file", tf.str()}, {"buffer_size", 256}}) == Block::RES_OK);
    auto r = runSource(b);

    // 1000 = 3 * 256 + 232: three full buffers, then the rest
    CHECK(r.data == data);
    CHECK(r.sizes == std::vector<uint32_t>{256, 256, 256, 232});
    CHECK(r.propagating_terminators == 1);
    CHECK(b->d_filesize == data.size() * sizeof(float));
    CHECK(b->is_async());
}

TEST_CASE("ndsp FileSourceBlock reads complex and integer files", "[dsp][io][file_source]")
{
    ndsp_test::TempFile tf;
    auto data = ndsp_test::randomComplex(512, 61);
    ndsp_test::writeBytes(tf.str(), data);
    auto b = std::make_shared<FileSourceBlock<complex_t>>();
    b->set_cfg("file", tf.str());
    b->set_cfg("buffer_size", 128);
    auto r = runSource(b);
    REQUIRE(r.data.size() >= data.size());
    for (size_t i = 0; i < data.size(); i++)
        REQUIRE(ndsp_test::sameBits(r.data[i], data[i]));

    ndsp_test::TempFile tf2;
    std::vector<int16_t> s16 = {-32768, -1, 0, 1, 32767, 1234, -4321, 7};
    ndsp_test::writeBytes(tf2.str(), s16);
    auto b2 = std::make_shared<FileSourceBlock<int16_t>>();
    b2->set_cfg("file", tf2.str());
    b2->set_cfg("buffer_size", 8);
    auto r2 = runSource(b2);
    REQUIRE(r2.data.size() >= s16.size());
    CHECK(std::vector<int16_t>(r2.data.begin(), r2.data.begin() + 8) == s16);
}

TEST_CASE("ndsp FileSourceBlock with a missing file only sends a terminator", "[dsp][io][file_source]")
{
    ndsp_test::TempFile tf; // Never created
    auto b = std::make_shared<FileSourceBlock<uint8_t>>();
    b->set_cfg("file", tf.str());
    auto r = runSource(b);
    CHECK(r.data.empty());
    CHECK(r.propagating_terminators == 1);
}

TEST_CASE("ndsp FileSourceBlock can be stopped early", "[dsp][io][file_source]")
{
    ndsp_test::TempFile tf;
    ndsp_test::writeBytes(tf.str(), std::vector<float>(1 << 20, 1.0f));
    auto b = std::make_shared<FileSourceBlock<float>>();
    b->set_cfg("file", tf.str());
    b->set_cfg("buffer_size", 1024);
    ndsp_test::Collector<float> col(b->get_output(0, 4).fifo);
    b->start();
    REQUIRE(col.waitFor(4096));
    REQUIRE(ndsp_test::stopBlock(b, true));
    REQUIRE(col.waitForTerminator());
    col.finish();
    CHECK(col.size() < (1u << 20));
    CHECK(b->d_progress > 0);
    CHECK(b->d_progress <= b->d_filesize);
}

TEST_CASE("ndsp FileSourceBlock id and config round-trip", "[dsp][io][file_source]")
{
    CHECK(FileSourceBlock<complex_t>().d_id == "file_source_c");
    CHECK(FileSourceBlock<float>().d_id == "file_source_f");
    CHECK(FileSourceBlock<int16_t>().d_id == "file_source_s");
    CHECK(FileSourceBlock<int8_t>().d_id == "file_source_h");
    CHECK(FileSourceBlock<uint8_t>().d_id == "file_source_b");

    FileSourceBlock<float> b;
    Block &bb = b;
    CHECK(b.get_inputs().empty());
    CHECK(b.get_cfg("buffer_size") == 8192);
    REQUIRE(bb.set_cfg(nlohmann::json{{"file", "/some/file.f32"}, {"buffer_size", 100}}) == Block::RES_OK);
    nlohmann::json all = bb.get_cfg();
    CHECK(all["file"] == "/some/file.f32");
    CHECK(all["buffer_size"] == 100);
    auto list = b.get_cfg_list();
    CHECK(list["file"]["disable"] == false);
    CHECK(list["buffer_size"]["disable"] == false);
    CHECK_THROWS(b.get_cfg("x"));
    CHECK_THROWS(b.set_cfg("x", 1));
}

// Issue #252: the last buffer used to be padded to buffer_size with stale data
TEST_CASE("ndsp FileSourceBlock outputs exactly the samples of a partial last buffer", "[dsp][io][file_source]")
{
    ndsp_test::TempFile tf;
    ndsp_test::writeBytes(tf.str(), std::vector<float>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    auto b = std::make_shared<FileSourceBlock<float>>();
    b->set_cfg("file", tf.str());
    b->set_cfg("buffer_size", 4);
    auto r = runSource(b);
    CHECK(r.data.size() == 10);
    CHECK(r.data == std::vector<float>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    CHECK(r.sizes == std::vector<uint32_t>{4, 4, 2});
    CHECK(r.propagating_terminators == 1);
}

// Issue #252: a file that is a whole number of buffers used to get an extra
// buffer of stale data, as EOF is only seen after a short (here empty) read
TEST_CASE("ndsp FileSourceBlock outputs exactly the samples of a buffer-aligned file", "[dsp][io][file_source]")
{
    ndsp_test::TempFile tf;
    ndsp_test::writeBytes(tf.str(), std::vector<float>{1, 2, 3, 4, 5, 6, 7, 8});
    auto b = std::make_shared<FileSourceBlock<float>>();
    b->set_cfg("file", tf.str());
    b->set_cfg("buffer_size", 4);
    auto r = runSource(b);
    CHECK(r.data.size() == 8);
    CHECK(r.data == std::vector<float>{1, 2, 3, 4, 5, 6, 7, 8});
    CHECK(r.sizes == std::vector<uint32_t>{4, 4});
    CHECK(r.propagating_terminators == 1);
}

namespace
{
    // Writes data to a file, reads it back with a FileSourceBlock<T> and
    // checks that exactly the file's samples come out, in buffer_size chunks
    template <typename T>
    void checkExactRead(const std::vector<T> &data, int buffer_size)
    {
        ndsp_test::TempFile tf;
        ndsp_test::writeBytes(tf.str(), data);
        auto b = std::make_shared<FileSourceBlock<T>>();
        b->set_cfg("file", tf.str());
        b->set_cfg("buffer_size", buffer_size);
        auto r = runSource(b);
        REQUIRE(r.data.size() == data.size());
        for (size_t i = 0; i < data.size(); i++)
            REQUIRE(memcmp(&r.data[i], &data[i], sizeof(T)) == 0);
        std::vector<uint32_t> sizes;
        for (size_t left = data.size(); left > 0; left -= std::min<size_t>(left, buffer_size))
            sizes.push_back((uint32_t)std::min<size_t>(left, buffer_size));
        CHECK(r.sizes == sizes);
        CHECK(r.propagating_terminators == 1);
    }
} // namespace

TEST_CASE("ndsp FileSourceBlock outputs exactly the file for every sample type", "[dsp][io][file_source]")
{
    auto c = ndsp_test::randomComplex(37, 63);
    std::vector<float> f(37);
    std::vector<int16_t> s16(37);
    std::vector<int8_t> s8(37);
    std::vector<uint8_t> u8(37);
    for (size_t i = 0; i < 37; i++)
    {
        f[i] = (float)i * 0.25f - 3.0f;
        s16[i] = (int16_t)(i * 1777 - 30000);
        s8[i] = (int8_t)(i * 7 - 128);
        u8[i] = (uint8_t)(i * 11);
    }

    for (int bs : {1, 8, 37, 64})
    {
        INFO("buffer_size " << bs);
        // Partial last buffer (8), aligned (1, 37) and a single short buffer (64)
        checkExactRead(c, bs);
        checkExactRead(f, bs);
        checkExactRead(s16, bs);
        checkExactRead(s8, bs);
        checkExactRead(u8, bs);
        // Aligned to a buffer of 8
        checkExactRead(std::vector<complex_t>(c.begin(), c.begin() + 32), bs);
        checkExactRead(std::vector<int16_t>(s16.begin(), s16.begin() + 32), bs);
        checkExactRead(std::vector<uint8_t>(u8.begin(), u8.begin() + 32), bs);
    }
}

TEST_CASE("ndsp FileSourceBlock with an empty file only sends a terminator", "[dsp][io][file_source]")
{
    checkExactRead(std::vector<float>{}, 16);
    checkExactRead(std::vector<complex_t>{}, 16);
    checkExactRead(std::vector<uint8_t>{}, 16);
}

TEST_CASE("ndsp FileSourceBlock drops a trailing partial sample", "[dsp][io][file_source]")
{
    // 3 complex samples (24 bytes) plus 5 bytes that do not make a whole one
    auto c = ndsp_test::randomComplex(3, 64);
    std::vector<uint8_t> bytes((uint8_t *)c.data(), (uint8_t *)(c.data() + c.size()));
    for (int i = 0; i < 5; i++)
        bytes.push_back(0xAA);
    ndsp_test::TempFile tf;
    ndsp_test::writeBytes(tf.str(), bytes);

    auto b = std::make_shared<FileSourceBlock<complex_t>>();
    b->set_cfg("file", tf.str());
    b->set_cfg("buffer_size", 2);
    auto r = runSource(b);
    REQUIRE(r.data.size() == 3);
    for (size_t i = 0; i < 3; i++)
        CHECK(ndsp_test::sameBits(r.data[i], c[i]));
    CHECK(r.sizes == std::vector<uint32_t>{2, 1});

    ndsp_test::TempFile tf2;
    ndsp_test::writeBytes(tf2.str(), std::vector<uint8_t>{1, 2, 3});
    auto b2 = std::make_shared<FileSourceBlock<int16_t>>();
    b2->set_cfg("file", tf2.str());
    b2->set_cfg("buffer_size", 4);
    auto r2 = runSource(b2);
    CHECK(r2.data.size() == 1);
    CHECK(r2.sizes == std::vector<uint32_t>{1});
}

///////////////////////////////////////////////////////////////////////////////
// File sink
///////////////////////////////////////////////////////////////////////////////

TEST_CASE("ndsp FileSinkBlock writes raw samples", "[dsp][io][file_sink]")
{
    ndsp_test::TempFile tf;
    auto data = ndsp_test::randomComplex(3000, 62);
    auto b = std::make_shared<FileSinkBlock<complex_t>>();
    REQUIRE(ndsp_test::configure(*b, {{"file", tf.str()}}) == Block::RES_OK);
    auto r = ndsp_test::runSimple<complex_t, complex_t>(b, data, 1000);
    REQUIRE(r.completed);
    CHECK(r.outputs.empty());
    auto back = ndsp_test::readBytes<complex_t>(tf.str());
    REQUIRE(back.size() == data.size());
    size_t mismatches = 0, first = 0;
    for (size_t i = 0; i < data.size(); i++)
        if (!ndsp_test::sameBits(back[i], data[i]) && mismatches++ == 0)
            first = i;
    INFO("first mismatch at sample " << first);
    REQUIRE(mismatches == 0);
}

TEST_CASE("ndsp FileSinkBlock truncates on restart and handles non-propagating terminators", "[dsp][io][file_sink]")
{
    ndsp_test::TempFile tf;
    auto b = std::make_shared<FileSinkBlock<int8_t>>();
    b->set_cfg("file", tf.str());
    auto r1 = ndsp_test::runSimple<int8_t, int8_t>(b, {1, 2, 3, 4, 5}, 2);
    REQUIRE(r1.completed);
    CHECK(ndsp_test::readBytes<int8_t>(tf.str()) == std::vector<int8_t>{1, 2, 3, 4, 5});

    auto r2 = ndsp_test::runSimple<int8_t, int8_t>(b, {-9, -8}, 2, 2);
    REQUIRE(r2.completed);
    CHECK(ndsp_test::readBytes<int8_t>(tf.str()) == std::vector<int8_t>{-9, -8});
}

TEST_CASE("ndsp FileSinkBlock throws on start when the file cannot be opened", "[dsp][io][file_sink]")
{
    FileSinkBlock<float> b;
    b.set_cfg("file", (std::filesystem::temp_directory_path() / "satdump_ndsp_no_such_dir" / "x" / "y.f32").string());
    CHECK_THROWS_AS(b.start(), satdump::satdump_exception_t);
}

TEST_CASE("ndsp FileSinkBlock id and config round-trip", "[dsp][io][file_sink]")
{
    CHECK(FileSinkBlock<complex_t>().d_id == "file_sink_c");
    CHECK(FileSinkBlock<float>().d_id == "file_sink_f");
    CHECK(FileSinkBlock<int16_t>().d_id == "file_sink_s");
    CHECK(FileSinkBlock<int8_t>().d_id == "file_sink_h");
    CHECK(FileSinkBlock<uint8_t>().d_id == "file_sink_b");

    FileSinkBlock<float> b;
    CHECK(b.get_outputs().empty());
    CHECK(b.get_inputs().size() == 1);
    CHECK_FALSE(b.is_async());
    b.set_cfg("file", "/x/y");
    CHECK(b.get_cfg("file") == "/x/y");
    CHECK(b.get_cfg_list()["file"]["type"] == "string");
    CHECK_THROWS(b.get_cfg("x"));
    CHECK_THROWS(b.set_cfg("x", 1));
}

TEST_CASE("ndsp FileSourceBlock to FileSinkBlock copies a file", "[dsp][io][file_source][file_sink]")
{
    ndsp_test::TempFile src, dst;
    // Not a multiple of the buffer size
    std::vector<uint8_t> data(4096 + 100);
    for (size_t i = 0; i < data.size(); i++)
        data[i] = (uint8_t)(i * 7);
    ndsp_test::writeBytes(src.str(), data);

    auto source = std::make_shared<FileSourceBlock<uint8_t>>();
    auto sink = std::make_shared<FileSinkBlock<uint8_t>>();
    source->set_cfg("file", src.str());
    source->set_cfg("buffer_size", 512);
    sink->set_cfg("file", dst.str());
    sink->link(source.get(), 0, 0, 4);
    sink->start();
    source->start();
    REQUIRE(ndsp_test::stopBlock(sink));
    REQUIRE(ndsp_test::stopBlock(source));
    auto back = ndsp_test::readBytes<uint8_t>(dst.str());
    CHECK(back == data);
}
