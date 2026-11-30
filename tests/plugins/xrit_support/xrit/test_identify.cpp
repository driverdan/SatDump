#include "cli_test_helpers.h"
#include "xrit_support/xrit/identify.h"
#include "xrit_support/xrit/msg/msg_headers.h"
#include "xrit_support/xrit_test_helpers.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <tuple>

using namespace xrit_test;
namespace xr = satdump::xrit;

namespace
{
    xr::XRITFile parsedFile(const Bytes &data)
    {
        xr::XRITFile f;
        f.lrit_data = data;
        f.parseHeaders();
        return f;
    }

    // Segment 2 of a GOES-15 full disk image of 400 lines, whose navigation is shifted by the
    // lines of the segments before it
    xr::XRITFile goesNSegment(uint16_t max_segment)
    {
        return parsedFile(lritFile(0,
                                   {imageStructureRecord(8, 16, 4, 0), annotationRecord("GOES15_SEGMENT.lrit"), timeStampRecord(24228, 0), noaaRecord(15, 1, 0, 0),
                                    imageNavigationRecord("GEOS(-75.0)", 1, 1, 50, 100), segmentIdentificationRecord(1, 2, 0, 200, max_segment, 16, 400)},
                                   Bytes(64, 1)));
    }
} // namespace

TEST_CASE("identifyXRITFIle shifts the navigation of a GOES-N segment by the segments before it", "[plugins][xrit_support][identify]")
{
    auto file = goesNSegment(4);
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.type == xr::XRIT_GOESN_IMAGER);
    CHECK(info.seg_groupid != "");
    REQUIRE(info.image_navigation_record);
    CHECK(info.image_navigation_record->line_offset == 100 + 2 * (400 / 4));
}

TEST_CASE("identifyXRITFIle keeps a GOES segment of an image of 0 segments as an image of its own", "[plugins][xrit_support][identify]")
{
    // The lines of a segment are max_row / max_segment
    cli_test::LogCapture log;
    auto file = goesNSegment(0);
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.type == xr::XRIT_GOESN_IMAGER);
    CHECK(info.channel == "4");
    CHECK(info.seg_groupid == "");
    REQUIRE(info.image_navigation_record);
    CHECK(info.image_navigation_record->line_offset == 100);
    CHECK(log.contains("File GOES15_SEGMENT.lrit has 0 segments in its segment identification header", slog::LOG_WARN));
}

namespace
{
    // 24228 days after 1958-01-01 is 2024-05-02, 1714608000 as Unix time
    const uint16_t CCSDS_DAYS = 24228;
    const time_t CCSDS_TIME = 1714608000 + 3600;
    const time_t FRAME_START_TIME = 1714608000 + 7200 + 21;

    xr::XRITFile goesFile(uint16_t product_id, const std::string &filename, const std::string &ancillary_text)
    {
        std::vector<Bytes> records = {imageStructureRecord(8, 16, 4, 0), annotationRecord(filename), timeStampRecord(CCSDS_DAYS, 3600 * 1000), noaaRecord(product_id, 1, 0, 0),
                                      segmentIdentificationRecord(1, 0, 0, 0, 1, 16, 4)};
        if (ancillary_text != "")
            records.push_back(ancillaryTextRecord(ancillary_text));
        return parsedFile(lritFile(0, records, Bytes(64, 1)));
    }

    const std::string ABI_FILENAME = "OR_ABI-L2-CMIPF-M6C13_G16_s20241231200021_e20241231209329_c20241231209384.lrit";
} // namespace

TEST_CASE("identifyXRITFIle times a GOES image by its CCSDS time stamp when it has no frame start time", "[plugins][xrit_support][identify]")
{
    // Without the default, the time stays -1 and images of different times share a group
    auto [product_id, filename, ancillary_text] = GENERATE(std::make_tuple(16, ABI_FILENAME, std::string("Region = Full Disk")), std::make_tuple(15, std::string("GOES15_IMAGE.lrit"), std::string("")),
                                                           std::make_tuple(15, std::string("GOES15_IMAGE.lrit"), std::string("Satellite = GOES-15")));
    auto file = goesFile(product_id, filename, ancillary_text);
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.timestamp == CCSDS_TIME);
    CHECK(info.groupid == std::to_string(product_id) + "_" + std::to_string(CCSDS_TIME));
    CHECK(info.seg_groupid == info.channel + "_" + std::to_string(product_id) + "_" + std::to_string(CCSDS_TIME));
}

TEST_CASE("identifyXRITFIle times a GOES image by its frame start time when it has one", "[plugins][xrit_support][identify]")
{
    auto [product_id, filename] = GENERATE(std::make_pair(16, ABI_FILENAME), std::make_pair(15, std::string("GOES15_IMAGE.lrit")));
    auto file = goesFile(product_id, filename, "Time of frame start = 2024-05-02T02:00:21.4Z;Region = Full Disk");
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.timestamp == FRAME_START_TIME);
    CHECK(info.groupid == std::to_string(product_id) + "_" + std::to_string(FRAME_START_TIME));
}

namespace
{
    const std::string MSG_FILENAME = "H-000-MSG4__-MSG4________-VIS006___-000008___-202611210000-__";
    const std::string ELEKTRO_FILENAME = "L-000-GOMS4_-GOMS4_4_____-00_9_0___-000008___-202611210000-__";
} // namespace

TEST_CASE("identifyXRITFIle groups the segments of a MSG or Elektro image", "[plugins][xrit_support][identify]")
{
    auto [filename, type] = GENERATE(std::make_pair(MSG_FILENAME, xr::XRIT_MSG_SEVIRI), std::make_pair(ELEKTRO_FILENAME, xr::XRIT_ELEKTRO_MSUGS));
    uint16_t planned_end = GENERATE(8, 10); // A single segment, or several
    cli_test::LogCapture log;
    auto file = parsedFile(lritFile(0, {imageStructureRecord(8, 16, 4, 0), annotationRecord(filename), msgSegmentIdentificationRecord(1, 8, 8, planned_end)}, Bytes(64, 1)));
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.type == type);
    CHECK(info.seg_groupid != "");
    CHECK_FALSE(log.contains("planned end segment"));
}

TEST_CASE("identifyXRITFIle keeps a MSG or Elektro image without a segment identification header as an image of its own", "[plugins][xrit_support][identify]")
{
    // The segmented decoder could not place it. An Elektro name has a segment part
    auto [filename, type] = GENERATE(std::make_pair(MSG_FILENAME, xr::XRIT_MSG_SEVIRI), std::make_pair(ELEKTRO_FILENAME, xr::XRIT_ELEKTRO_MSUGS));
    auto file = parsedFile(lritFile(0, {imageStructureRecord(8, 16, 4, 0), annotationRecord(filename)}, Bytes(64, 1)));
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.type == type);
    CHECK(info.seg_groupid == "");
    CHECK_FALSE(file.hasHeader<xr::msg::SegmentIdentificationHeader>());
}

TEST_CASE("identifyXRITFIle keeps a MSG or Elektro segment whose planned end segment is before its start as an image of its own", "[plugins][xrit_support][identify]")
{
    // The image would have end - start + 1 segments, 0 or less
    cli_test::LogCapture log;
    auto [filename, type] = GENERATE(std::make_pair(MSG_FILENAME, xr::XRIT_MSG_SEVIRI), std::make_pair(ELEKTRO_FILENAME, xr::XRIT_ELEKTRO_MSUGS));
    uint16_t planned_end = GENERATE(2, 7);
    auto file = parsedFile(lritFile(0, {imageStructureRecord(8, 16, 4, 0), annotationRecord(filename), msgSegmentIdentificationRecord(1, 8, 8, planned_end)}, Bytes(64, 1)));
    auto info = xr::identifyXRITFIle(file);

    CHECK(info.type == type);
    CHECK(info.channel != "");
    CHECK(info.seg_groupid == "");
    CHECK(
        log.contains("File " + filename + " has its planned end segment (" + std::to_string(planned_end) + ") before its planned start segment (8), saving it as an image of its own", slog::LOG_WARN));
}
