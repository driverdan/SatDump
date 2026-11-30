#include "common/mpeg_ts/fazzt_processor.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <vector>

namespace
{
    const int PAYLOAD = 100;

    void putLE16(std::vector<uint8_t> &f, int pos, uint16_t v)
    {
        f[pos] = v & 0xFF;
        f[pos + 1] = v >> 8;
    }

    void putLE32(std::vector<uint8_t> &f, int pos, uint32_t v)
    {
        for (int i = 0; i < 4; i++)
            f[pos + i] = v >> (8 * i);
    }

    std::vector<uint8_t> headFrame(uint32_t id, const std::string &name, uint16_t parts, uint32_t length)
    {
        std::vector<uint8_t> f(300, 0);
        f[1] = 0x03;
        putLE16(f, 2, f.size());
        putLE32(f, 4, id);
        putLE16(f, 72, parts);
        memcpy(&f[84], name.c_str(), name.size() + 1);
        putLE32(f, 84 + name.size() + 56, length);
        memcpy(&f[84 + name.size() + 72], "path", 5);
        return f;
    }

    std::vector<uint8_t> bodyFrame(uint32_t id, uint16_t part, const std::vector<uint8_t> &payload)
    {
        std::vector<uint8_t> f(16, 0);
        f.insert(f.end(), payload.begin(), payload.end());
        f[1] = 0x01;
        putLE16(f, 2, f.size());
        putLE32(f, 4, id);
        putLE16(f, 8, part);
        return f;
    }

    std::vector<uint8_t> tailFrame(uint32_t id)
    {
        std::vector<uint8_t> f(16, 0);
        f[1] = 0xFF;
        putLE16(f, 2, f.size());
        putLE32(f, 4, id);
        return f;
    }

    std::vector<uint8_t> partData(int part)
    {
        std::vector<uint8_t> d(PAYLOAD);
        for (int i = 0; i < PAYLOAD; i++)
            d[i] = part * 31 + i;
        return d;
    }
} // namespace

TEST_CASE("fazzt::FazztProcessor reassembles a file from head, body and tail", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    const uint32_t id = 0xA1B2C3D4;

    CHECK(proc.work(headFrame(id, "image.png", 3, 250)).empty());
    // Parts may arrive out of order
    CHECK(proc.work(bodyFrame(id, 2, partData(2))).empty());
    CHECK(proc.work(bodyFrame(id, 0, partData(0))).empty());
    CHECK(proc.work(bodyFrame(id, 1, partData(1))).empty());
    auto files = proc.work(tailFrame(id));

    REQUIRE(files.size() == 1);
    const fazzt::FazztFile &file = files[0];
    CHECK(file.name == "image.png");
    CHECK(file.size == 250);
    CHECK(file.parts == 3);
    REQUIRE(file.data.size() == 250);

    std::vector<uint8_t> expected;
    for (int p = 0; p < 3; p++)
    {
        auto d = partData(p);
        expected.insert(expected.end(), d.begin(), d.end());
    }
    expected.resize(250);
    CHECK(file.data == expected);

    // The file is done; a second tail yields nothing
    CHECK(proc.work(tailFrame(id)).empty());
}

TEST_CASE("fazzt::FazztProcessor keeps concurrent files apart", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);

    proc.work(headFrame(1, "first.bin", 1, 10));
    proc.work(headFrame(2, "second.bin", 1, 20));
    proc.work(bodyFrame(2, 0, partData(2)));
    proc.work(bodyFrame(1, 0, partData(1)));

    auto f2 = proc.work(tailFrame(2));
    REQUIRE(f2.size() == 1);
    CHECK(f2[0].name == "second.bin");
    auto d2 = partData(2);
    CHECK(f2[0].data == std::vector<uint8_t>(d2.begin(), d2.begin() + 20));

    auto f1 = proc.work(tailFrame(1));
    REQUIRE(f1.size() == 1);
    CHECK(f1[0].name == "first.bin");
    auto d1 = partData(1);
    CHECK(f1[0].data == std::vector<uint8_t>(d1.begin(), d1.begin() + 10));
}

TEST_CASE("fazzt::FazztProcessor ignores packets for unknown files", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    CHECK(proc.work(bodyFrame(5, 0, partData(0))).empty());
    CHECK(proc.work(tailFrame(5)).empty());
    // Body before head is dropped, so a later head + tail gives a zero filled file
    proc.work(headFrame(5, "late.bin", 1, 4));
    auto files = proc.work(tailFrame(5));
    REQUIRE(files.size() == 1);
    CHECK(files[0].data == std::vector<uint8_t>(4, 0));
}

TEST_CASE("fazzt::FazztProcessor rejects invalid heads", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);

    SECTION("filename of 4 characters or less")
    {
        proc.work(headFrame(1, "a.b", 1, 10));
        CHECK(proc.work(tailFrame(1)).empty());
    }

    SECTION("length larger than parts can hold")
    {
        proc.work(headFrame(1, "big.bin", 2, 201));
        CHECK(proc.work(tailFrame(1)).empty());
    }

    SECTION("length above MAX_SIZE")
    {
        proc.MAX_SIZE = 100;
        proc.work(headFrame(1, "big.bin", 2, 150));
        CHECK(proc.work(tailFrame(1)).empty());
    }

    SECTION("zero length file never completes")
    {
        proc.work(headFrame(1, "empty.bin", 1, 0));
        CHECK(proc.work(tailFrame(1)).empty());
    }

    SECTION("packet length field larger than the frame")
    {
        auto head = headFrame(1, "file.bin", 1, 10);
        putLE16(head, 2, head.size() + 1);
        proc.work(head);
        CHECK(proc.work(tailFrame(1)).empty());
    }

    SECTION("head frame shorter than 85 bytes")
    {
        auto head = headFrame(1, "file.bin", 1, 10);
        head.resize(84);
        putLE16(head, 2, head.size());
        proc.work(head);
        CHECK(proc.work(tailFrame(1)).empty());
    }
}

TEST_CASE("fazzt::FazztProcessor ignores frames shorter than the header", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    CHECK(proc.work({}).empty());
    CHECK(proc.work(std::vector<uint8_t>(7, 0xFF)).empty());
}

TEST_CASE("fazzt::FazztProcessor drops files older than MAX_TIME", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    proc.MAX_TIME = -1; // Everything counts as expired

    proc.work(headFrame(1, "stale.bin", 1, 10)); // Expiry check runs after the first frame
    proc.work(bodyFrame(1, 0, partData(0)));
    CHECK(proc.work(tailFrame(1)).empty());
}

TEST_CASE("fazzt::FazztProcessor checks for expired files once every 1000 frames", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    proc.MAX_TIME = -1; // Everything counts as expired

    // Frame 0 runs the expiry check, frames 1 to 999 do not
    proc.work(std::vector<uint8_t>(8, 0));
    proc.work(headFrame(1, "fresh.bin", 1, 10));
    proc.work(bodyFrame(1, 0, partData(0)));
    auto files = proc.work(tailFrame(1));
    REQUIRE(files.size() == 1);
    CHECK(files[0].name == "fresh.bin");

    // Frame 4 to 998, then a head at frame 999
    for (int i = 4; i < 999; i++)
        proc.work(std::vector<uint8_t>(8, 0));
    proc.work(headFrame(2, "stale.bin", 1, 10));

    // Frame 1000 runs the expiry check again and drops the file
    proc.work(bodyFrame(2, 0, partData(0)));
    CHECK(proc.work(tailFrame(2)).empty());
}

TEST_CASE("fazzt::FazztProcessor resizes a file on a repeated head", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    const uint32_t id = 7;

    SECTION("more parts grows the buffer and keeps parts already received")
    {
        proc.work(headFrame(id, "grow.bin", 1, 50));
        proc.work(bodyFrame(id, 0, partData(0)));
        proc.work(headFrame(id, "grow.bin", 4, 350));
        // This wrote past the end of the one part buffer before the fix
        proc.work(bodyFrame(id, 3, partData(3)));
        auto files = proc.work(tailFrame(id));

        REQUIRE(files.size() == 1);
        CHECK(files[0].parts == 4);
        CHECK(files[0].has_parts == std::vector<bool>{true, false, false, true});
        REQUIRE(files[0].data.size() == 350);

        std::vector<uint8_t> expected(4 * PAYLOAD, 0);
        auto d0 = partData(0), d3 = partData(3);
        std::copy(d0.begin(), d0.end(), expected.begin());
        std::copy(d3.begin(), d3.end(), expected.begin() + 3 * PAYLOAD);
        expected.resize(350);
        CHECK(files[0].data == expected);
    }

    SECTION("fewer parts shrinks the buffer and ignores parts past the new count")
    {
        proc.work(headFrame(id, "shrink.bin", 3, 250));
        proc.work(bodyFrame(id, 0, partData(0)));
        proc.work(headFrame(id, "shrink.bin", 1, 60));
        proc.work(bodyFrame(id, 2, partData(2))); // Past the new part count
        auto files = proc.work(tailFrame(id));

        REQUIRE(files.size() == 1);
        CHECK(files[0].parts == 1);
        CHECK(files[0].has_parts == std::vector<bool>{true});
        auto d0 = partData(0);
        CHECK(files[0].data == std::vector<uint8_t>(d0.begin(), d0.begin() + 60));
    }
}

TEST_CASE("fazzt::FazztProcessor ignores body frames shorter than the body header", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    const uint32_t id = 9;
    proc.work(headFrame(id, "short.bin", 1, 10));

    SECTION("8 to 15 bytes are dropped")
    {
        // These gave a negative memcpy length, and 8 or 9 bytes also read the part number past the
        // end of the frame
        for (int size = 8; size < 16; size++)
        {
            std::vector<uint8_t> f(size, 0xAA);
            f[1] = 0x01;
            putLE16(f, 2, size);
            putLE32(f, 4, id);
            if (size >= 10)
                putLE16(f, 8, 0);
            CHECK(proc.work(f).empty());
        }

        auto files = proc.work(tailFrame(id));
        REQUIRE(files.size() == 1);
        CHECK(files[0].has_parts == std::vector<bool>{false});
        CHECK(files[0].data == std::vector<uint8_t>(10, 0));
    }

    SECTION("16 bytes, the header with no payload, is accepted")
    {
        proc.work(bodyFrame(id, 0, {}));
        auto files = proc.work(tailFrame(id));
        REQUIRE(files.size() == 1);
        CHECK(files[0].has_parts == std::vector<bool>{true});
        CHECK(files[0].data == std::vector<uint8_t>(10, 0));
    }
}

namespace
{
    // A head frame for one 10 byte part, with a file name of name_len 'A's followed by a NUL and the
    // size, as far as they fit in frame_size bytes. A frame longer than a head (1431 bytes) puts the
    // NUL and the size in the bytes past the head. The processor cuts those off, but they stay in
    // the vector's storage, so reading past the head finds a valid name and size, not garbage.
    std::vector<uint8_t> longHead(uint32_t id, size_t name_len, size_t frame_size = 2000)
    {
        std::vector<uint8_t> f(frame_size, 0);
        f[1] = 0x03;
        putLE16(f, 2, f.size());
        putLE32(f, 4, id);
        putLE16(f, 72, 1);
        memset(&f[84], 'A', std::min(name_len, f.size() - 84));
        if (84 + name_len + 60 <= f.size())
            putLE32(f, 84 + name_len + 56, 10);
        return f;
    }

    // Checks that a head was dropped: no file was started, so a body and a tail give nothing
    void checkDropped(fazzt::FazztProcessor &proc, uint32_t id)
    {
        CHECK(proc.work(bodyFrame(id, 0, partData(0))).empty());
        CHECK(proc.work(tailFrame(id)).empty());
    }
} // namespace

TEST_CASE("fazzt::FazztProcessor drops heads whose file name runs past the frame", "[common][mpeg_ts][fazzt]")
{
    fazzt::FazztProcessor proc(PAYLOAD);
    const uint32_t id = 11;

    SECTION("a name with no NUL inside the head is dropped")
    {
        // Before the fix the name ran on into the bytes past the head and the file was started
        CHECK(proc.work(longHead(id, 1431 - 84)).empty());
        checkDropped(proc, id);

        // A head size frame with no NUL at all, where strlen read past the end of the buffer. Only a
        // sanitizer catches this one against the old code, as what follows the buffer is unknown.
        CHECK(proc.work(longHead(id, 1431 - 84, 1431)).empty());
        checkDropped(proc, id);
    }

    SECTION("a name that puts the path past the end of the head is dropped")
    {
        // Before the fix the path, and for longer names the size, were read past the end of the head
        // and the file was started
        for (size_t len : {1275, 1290, 1340, 1346})
        {
            CHECK(proc.work(longHead(id, len)).empty());
            checkDropped(proc, id);
        }
    }

    SECTION("the longest name that keeps the path in the head is accepted")
    {
        CHECK(proc.work(longHead(id, 1274)).empty());
        auto files = proc.work(tailFrame(id));
        REQUIRE(files.size() == 1);
        CHECK(files[0].name == std::string(1274, 'A'));
        CHECK(files[0].size == 10);
    }

    SECTION("a dropped head still counts toward the expiry check")
    {
        proc.MAX_TIME = -1; // Everything counts as expired

        // Frame 0 runs the expiry check, frames 1 to 998 are dropped heads, then a head at frame 999
        proc.work(std::vector<uint8_t>(8, 0));
        for (int i = 1; i < 999; i++)
            proc.work(longHead(id + 1, 1300));
        proc.work(headFrame(id, "stale.bin", 1, 10));

        // Frame 1000 runs the expiry check again and drops the file
        proc.work(bodyFrame(id, 0, partData(0)));
        CHECK(proc.work(tailFrame(id)).empty());
    }

    SECTION("a dropped repeated head leaves the file in progress untouched")
    {
        proc.work(headFrame(id, "kept.bin", 1, 20));
        proc.work(bodyFrame(id, 0, partData(0)));
        CHECK(proc.work(longHead(id, 1300)).empty());
        auto files = proc.work(tailFrame(id));

        REQUIRE(files.size() == 1);
        CHECK(files[0].name == "kept.bin");
        CHECK(files[0].size == 20);
        CHECK(files[0].has_parts == std::vector<bool>{true});
        auto d0 = partData(0);
        CHECK(files[0].data == std::vector<uint8_t>(d0.begin(), d0.begin() + 20));
    }
}
