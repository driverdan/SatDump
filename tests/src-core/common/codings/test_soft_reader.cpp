#include "common/codings/soft_reader.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    std::string makeSoftString(int count)
    {
        std::string s(count, '\0');
        for (int i = 0; i < count; i++)
            s[i] = (char)(int8_t)((i * 13) % 255 - 127);
        return s;
    }
} // namespace

TEST_CASE("SoftSymbolReader reads soft symbols straight from a file stream", "[common][codings][soft_reader]")
{
    std::string content = makeSoftString(3000);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = nlohmann::json::object();

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    std::vector<int8_t> buf(1000);
    reader.readSoftSymbols(buf.data(), 1000);
    {
        size_t mismatches = 0, first = 0;
        for (int i = 0; i < 1000; i++)
            if (!(buf[i] == (int8_t)content[i]) && mismatches++ == 0)
                first = i;
        INFO("first mismatch at symbol " << first);
        REQUIRE(mismatches == 0);
    }

    // Reads continue where the last one stopped
    std::vector<int8_t> buf2(2000);
    reader.readSoftSymbols(buf2.data(), 2000);
    {
        size_t mismatches = 0, first = 0;
        for (int i = 0; i < 2000; i++)
            if (!(buf2[i] == (int8_t)content[1000 + i]) && mismatches++ == 0)
                first = i;
        INFO("first mismatch at symbol " << first);
        REQUIRE(mismatches == 0);
    }
    // The reader looked ahead and found the end, which sets EOF (and makes tellg() fail)
    CHECK(in.eof());
    in.clear();
    CHECK(in.tellg() == 3000);
}

TEST_CASE("SoftSymbolReader with hard_symbols explicitly false stays in soft mode", "[common][codings][soft_reader]")
{
    std::string content = makeSoftString(16);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = {{"hard_symbols", false}};

    satdump::SoftSymbolReader reader(in, fifo, type, params);
    std::vector<int8_t> buf(16);
    reader.readSoftSymbols(buf.data(), 16);
    for (int i = 0; i < 16; i++)
        CHECK(buf[i] == (int8_t)content[i]);
}

TEST_CASE("SoftSymbolReader reads soft symbols from a ring buffer in stream mode", "[common][codings][soft_reader]")
{
    std::string content = makeSoftString(500);
    std::istringstream in; // unused in stream mode
    auto fifo = std::make_shared<dsp::RingBuffer<uint8_t>>(1000000);
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_STREAM;
    nlohmann::json params = nlohmann::json::object();

    fifo->write((uint8_t *)content.data(), content.size());

    satdump::SoftSymbolReader reader(in, fifo, type, params);
    std::vector<int8_t> buf(300);
    reader.readSoftSymbols(buf.data(), 300);
    for (int i = 0; i < 300; i++)
        REQUIRE(buf[i] == (int8_t)content[i]);

    reader.readSoftSymbols(buf.data(), 200);
    for (int i = 0; i < 200; i++)
        REQUIRE(buf[i] == (int8_t)content[300 + i]);
}

namespace
{
    // The soft symbol hard_symbols mode should give for bit `bit` (MSB first) of `bytes`
    int8_t expectedHardSymbol(const std::string &bytes, size_t bit)
    {
        return (((uint8_t)bytes[bit / 8] >> (7 - (bit % 8))) & 1) ? 70 : -70;
    }

    // Every 1024 byte block differs, so data left over from another block can't match by chance
    std::string makeHardBytes(int count)
    {
        std::string s(count, '\0');
        for (int i = 0; i < count; i++)
            s[i] = (char)(uint8_t)((i * 37 + 11) ^ ((i / 1024 + 1) * 73));
        return s;
    }
} // namespace

TEST_CASE("SoftSymbolReader converts hard symbols from a file stream, starting with the first byte", "[common][codings][soft_reader]")
{
    // 3 blocks' worth (the reader works in 1024 byte blocks)
    std::string content = makeHardBytes(3 * 1024);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = {{"hard_symbols", true}};

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    // Read in odd-sized chunks so reads straddle the 1024 byte block boundaries
    const size_t total = content.size() * 8;
    const size_t chunk = 1000;
    std::vector<int8_t> buf(chunk);
    size_t pos = 0, mismatches = 0, first = 0;
    while (pos < total)
    {
        size_t len = std::min(chunk, total - pos);
        reader.readSoftSymbols(buf.data(), (int)len);
        for (size_t i = 0; i < len; i++)
            if (!(buf[i] == expectedHardSymbol(content, pos + i)) && mismatches++ == 0)
                first = pos + i;
        pos += len;
    }
    INFO("first mismatch at symbol " << first);
    REQUIRE(mismatches == 0);
    // Nothing was read ahead of what was asked for. Having handed out the last bit, the reader
    // looked ahead and found the end, which sets EOF (and makes tellg() fail).
    CHECK(in.eof());
    in.clear();
    CHECK(in.tellg() == (std::streampos)content.size());
}

TEST_CASE("SoftSymbolReader converts hard symbols from a ring buffer in stream mode", "[common][codings][soft_reader]")
{
    std::string content = makeHardBytes(2 * 1024);
    std::istringstream in; // unused in stream mode
    auto fifo = std::make_shared<dsp::RingBuffer<uint8_t>>(1000000);
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_STREAM;
    nlohmann::json params = {{"hard_symbols", true}};

    fifo->write((uint8_t *)content.data(), content.size());

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    // Reading exactly all of the data must not block waiting for a further block
    const size_t total = content.size() * 8;
    std::vector<int8_t> buf(total);
    reader.readSoftSymbols(buf.data(), (int)total);
    size_t mismatches = 0, first = 0;
    for (size_t i = 0; i < total; i++)
        if (!(buf[i] == expectedHardSymbol(content, i)) && mismatches++ == 0)
            first = i;
    INFO("first mismatch at symbol " << first);
    REQUIRE(mismatches == 0);
}

// The modules loop while !eof(), so EOF has to be set by the read that takes the last byte.
// Otherwise they run once more, that read gets nothing, and the previous buffer is processed twice.
TEST_CASE("SoftSymbolReader sets EOF when a soft read takes the last byte of a file", "[common][codings][soft_reader]")
{
    std::string content = makeSoftString(2000);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = nlohmann::json::object();

    satdump::SoftSymbolReader reader(in, fifo, type, params);
    std::vector<int8_t> buf(1000);

    reader.readSoftSymbols(buf.data(), 1000);
    CHECK_FALSE(in.eof());

    reader.readSoftSymbols(buf.data(), 1000);
    CHECK(in.eof());
    for (int i = 0; i < 1000; i++)
        REQUIRE(buf[i] == (int8_t)content[1000 + i]);
}

TEST_CASE("SoftSymbolReader hands out a partial last soft buffer and sets EOF", "[common][codings][soft_reader]")
{
    std::string content = makeSoftString(1500);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = nlohmann::json::object();

    satdump::SoftSymbolReader reader(in, fifo, type, params);
    std::vector<int8_t> buf(1000);

    reader.readSoftSymbols(buf.data(), 1000);
    CHECK_FALSE(in.eof());

    reader.readSoftSymbols(buf.data(), 1000);
    CHECK(in.eof());
    for (int i = 0; i < 500; i++)
        REQUIRE(buf[i] == (int8_t)content[1000 + i]);
}

TEST_CASE("SoftSymbolReader sets EOF once the last hard symbol of a file is handed out", "[common][codings][soft_reader]")
{
    // 2 blocks' worth (the reader works in 1024 byte blocks)
    std::string content = makeHardBytes(2 * 1024);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = {{"hard_symbols", true}};

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    // 1024 symbols at a time, so the last call ends exactly at the end of the file
    const size_t total = content.size() * 8;
    const size_t chunk = 1024;
    std::vector<int8_t> buf(chunk);
    size_t pos = 0, mismatches = 0, first = 0;
    while (pos < total)
    {
        // The last block is read from the file well before its bits are all handed out,
        // so EOF must not be set before the last call
        REQUIRE_FALSE(in.eof());
        reader.readSoftSymbols(buf.data(), (int)chunk);
        for (size_t i = 0; i < chunk; i++)
            if (!(buf[i] == expectedHardSymbol(content, pos + i)) && mismatches++ == 0)
                first = pos + i;
        pos += chunk;
    }
    INFO("first mismatch at symbol " << first);
    REQUIRE(mismatches == 0);
    CHECK(in.eof());
}

TEST_CASE("SoftSymbolReader does not set EOF while hard symbols of the last block remain", "[common][codings][soft_reader]")
{
    std::string content = makeHardBytes(1024);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = {{"hard_symbols", true}};

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    // The block is read from the file whole, but only part of it is handed out
    std::vector<int8_t> buf(1000);
    reader.readSoftSymbols(buf.data(), 1000);
    CHECK_FALSE(in.eof());

    // The rest of it
    std::vector<int8_t> rest(1024 * 8 - 1000);
    reader.readSoftSymbols(rest.data(), (int)rest.size());
    CHECK(in.eof());
    for (size_t i = 0; i < rest.size(); i++)
        REQUIRE(rest[i] == expectedHardSymbol(content, 1000 + i));
}

TEST_CASE("SoftSymbolReader hands out every hard symbol of a short last block before setting EOF", "[common][codings][soft_reader]")
{
    // One full 1024 byte block, then a short one
    std::string content = makeHardBytes(1024 + 300);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = {{"hard_symbols", true}};

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    // Fewer than 8192 symbols per call, looping on !eof() like the decoders do. The last call
    // asks for more symbols than are left.
    const size_t total = content.size() * 8;
    const size_t chunk = 1000;
    std::vector<int8_t> buf(chunk);
    size_t pos = 0, mismatches = 0, first = 0;
    while (!in.eof())
    {
        REQUIRE(pos < total);
        reader.readSoftSymbols(buf.data(), (int)chunk);
        for (size_t i = 0; i < chunk; i++)
        {
            // Past the end of the file, the rest of the buffer is erasures
            int8_t expected = pos + i < total ? expectedHardSymbol(content, pos + i) : 0;
            if (!(buf[i] == expected) && mismatches++ == 0)
                first = pos + i;
        }
        pos += chunk;
    }
    INFO("first mismatch at symbol " << first);
    REQUIRE(mismatches == 0);
    // Every symbol was handed out, and the loop ran no more than needed for it
    CHECK(pos >= total);
    CHECK(pos < total + chunk);
}

TEST_CASE("SoftSymbolReader does not set EOF before the last hard symbol of a short last block", "[common][codings][soft_reader]")
{
    std::string content = makeHardBytes(300);
    std::istringstream in(content);
    std::shared_ptr<dsp::RingBuffer<uint8_t>> fifo;
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_FILE;
    nlohmann::json params = {{"hard_symbols", true}};

    satdump::SoftSymbolReader reader(in, fifo, type, params);

    // The whole (short) file is read as one block, but only part of it is handed out
    std::vector<int8_t> buf(1000);
    reader.readSoftSymbols(buf.data(), 1000);
    CHECK_FALSE(in.eof());
    for (size_t i = 0; i < buf.size(); i++)
        REQUIRE(buf[i] == expectedHardSymbol(content, i));

    // Exactly the rest of it
    std::vector<int8_t> rest(300 * 8 - 1000);
    reader.readSoftSymbols(rest.data(), (int)rest.size());
    CHECK(in.eof());
    for (size_t i = 0; i < rest.size(); i++)
        REQUIRE(rest[i] == expectedHardSymbol(content, 1000 + i));
}

TEST_CASE("SoftSymbolReader does not touch the file stream in stream mode", "[common][codings][soft_reader]")
{
    std::string content = makeSoftString(100);
    std::istringstream in; // empty, so a look-ahead would set EOF
    auto fifo = std::make_shared<dsp::RingBuffer<uint8_t>>(1000000);
    satdump::pipeline::ModuleDataType type = satdump::pipeline::DATA_STREAM;
    nlohmann::json params = nlohmann::json::object();

    fifo->write((uint8_t *)content.data(), content.size());

    satdump::SoftSymbolReader reader(in, fifo, type, params);
    std::vector<int8_t> buf(100);
    reader.readSoftSymbols(buf.data(), 100);
    CHECK(in.good());
}
