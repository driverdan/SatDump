#include "helpers/temp_files.h"
#include "nlohmann/json_utils.h"
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

using test_helpers::TempDir;
using test_helpers::TempFile;

TEST_CASE("saveCborFile/loadCborFile round-trip", "[json_utils][cbor]")
{
    TempDir dir("cbor_roundtrip");
    // Keys in sorted order: saveCborFile goes through nlohmann::json, which sorts them
    nlohmann::ordered_json j = {{"a", {1.5, "text"}}, {"b", 1}, {"c", {{"nested", true}}}};
    saveCborFile(dir.file("x.cbor"), j);
    CHECK(loadCborFile(dir.file("x.cbor")) == j);
}

TEST_CASE("loadCborFile reads the last byte of the file", "[json_utils][cbor]")
{
    // A lone small unsigned integer is a single CBOR byte
    TempDir dir("cbor_single");
    saveCborFile(dir.file("x.cbor"), 7);
    CHECK(std::filesystem::file_size(dir.file("x.cbor")) == 1);
    CHECK(loadCborFile(dir.file("x.cbor")) == 7);
}

TEST_CASE("loadCborFile throws on a file it cannot open", "[json_utils][cbor]")
{
    // Used to loop forever, growing memory, as a stream that failed to open never reaches EOF
    TempDir dir("cbor_bad");
    CHECK_THROWS(loadCborFile(dir.file("missing.cbor")));
    CHECK_THROWS(loadCborFile(dir.str()));

    TempFile unreadable("unreadable.cbor", "\x07");
    std::filesystem::permissions(unreadable.path, std::filesystem::perms::none);
    if (std::ifstream(unreadable.path).is_open())
        SKIP("Running with permissions that can read a mode 000 file");
    CHECK_THROWS(loadCborFile(unreadable.str()));
}

TEST_CASE("loadCborFile throws on an empty or invalid file", "[json_utils][cbor]")
{
    TempFile empty("empty.cbor", "");
    CHECK_THROWS(loadCborFile(empty.str()));
    TempFile garbage("garbage.cbor", "\xff\xff");
    CHECK_THROWS(loadCborFile(garbage.str()));
}
