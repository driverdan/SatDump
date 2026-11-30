#include "cli_test_helpers.h"
#include "image/io.h"
#include "xrit_support/xrit/identify.h"
#include "xrit_support/xrit/processor/xrit_channel_processor.h"
#include "xrit_support/xrit_test_helpers.h"
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <vector>

using namespace xrit_test;
namespace xr = satdump::xrit;

namespace
{
    const std::string MSG_FILENAME = "H-000-MSG4__-MSG4________-VIS006___-000008___-202611210000-__";

    // A segment of a MSG image of 8 bits, channel 1
    xr::XRITFile msgSegment(uint16_t columns, uint16_t lines, uint16_t segment, uint16_t planned_start, uint16_t planned_end)
    {
        xr::XRITFile f;
        f.lrit_data =
            lritFile(0, {imageStructureRecord(8, columns, lines, 0), annotationRecord(MSG_FILENAME), msgSegmentIdentificationRecord(1, segment, planned_start, planned_end)}, Bytes(16 * 4, 7));
        f.parseHeaders();
        return f;
    }

    size_t imageCount(xr::XRITChannelProcessor &processor)
    {
        size_t n = 0;
        for (auto &p : processor.in_memory_products)
            n += p.second->images.size();
        return n;
    }
} // namespace

TEST_CASE("XRITChannelProcessor drops a segment of an image too large to allocate, and decodes the next image", "[plugins][xrit_support][xrit_channel_processor]")
{
    // 65535 x 30000 pixels by 65536 segments. The allocation used to throw out of push()
    xr::XRITChannelProcessor processor;
    processor.in_memory_mode = true;

    cli_test::LogCapture log;
    auto absurd = msgSegment(65535, 30000, 0, 0, 65535);
    auto absurd_info = xr::identifyXRITFIle(absurd);
    REQUIRE(absurd_info.seg_groupid != "");
    REQUIRE_NOTHROW(processor.push(absurd_info, absurd));
    CHECK(log.contains("File " + MSG_FILENAME + " gives an image of 65535x1966080000 pixels, more than the 1073741824 pixels a segmented image may have, its segments are ignored", slog::LOG_WARN));
    CHECK(imageCount(processor) == 0);

    // An image of a single segment, on the same channel
    auto segment = msgSegment(16, 4, 1, 1, 1);
    auto info = xr::identifyXRITFIle(segment);
    REQUIRE_NOTHROW(processor.push(info, segment));
    INFO(log.dump());
    REQUIRE(imageCount(processor) == 1);
    auto &image = processor.in_memory_products.begin()->second->images[0];
    CHECK(image.channel_name == "1");
    CHECK(image.image.width() == 16);
    CHECK(image.image.height() == 4);
    CHECK(image.image.get(0) == 7);
}

TEST_CASE("XRITChannelProcessor writes a channel to disk before making the composites that use it", "[plugins][xrit_support][xrit_channel_processor]")
{
    // Composites lazyload their channels from disk. The new channel used to be written only
    // after they were made, so a composite using it was made without it (#481)
    test_helpers::TempDir res("xrit_composites_res");
    test_helpers::CwdGuard cwd(res.path);
    std::filesystem::create_directories(res.path / "resources" / "instrument_cfgs" / "common");
    test_helpers::writeFile(res.file("resources/instrument_cfgs/seviri.json"), R"({
        "name": "Unit SEVIRI",
        "presets": [ { "name": "Unit Channel 1", "expression": "ch1", "autogen": true } ]
    })");

    test_helpers::ConfigGuard cfg;
    test_helpers::TempDir out("xrit_composites_out");
    satdump::satdump_cfg.main_cfg["satdump_general"]["auto_process_products"]["value"] = true;
    satdump::satdump_cfg.main_cfg["satdump_general"]["image_format"]["value"] = "png";
    satdump::satdump_cfg.main_cfg["satdump_general"]["product_format"]["value"] = "png";
    satdump::satdump_cfg.main_cfg["satdump_directories"]["default_image_output_directory"]["value"] = out.str();
    satdump::satdump_cfg.main_cfg["satdump_directories"]["image_filename_template"]["value"] = "$c";

    xr::XRITChannelProcessor processor;
    processor.directory = out.str();

    cli_test::LogCapture log;
    auto segment = msgSegment(16, 4, 1, 1, 1);
    auto info = xr::identifyXRITFIle(segment);
    REQUIRE_NOTHROW(processor.push(info, segment));
    INFO(log.dump());
    CHECK_FALSE(log.contains("does not exist", slog::LOG_ERROR));
    CHECK_FALSE(log.contains("Image format not specified", slog::LOG_ERROR));

    // The channel and the composite, both in the product directory
    std::vector<std::filesystem::path> channel, composite;
    for (auto &e : std::filesystem::recursive_directory_iterator(out.path))
    {
        std::string name = e.path().filename().string();
        if (name.find("Unit_Channel_1") != std::string::npos)
            composite.push_back(e.path());
        else if (e.path().extension() == ".png")
            channel.push_back(e.path());
    }
    REQUIRE(channel.size() == 1);
    REQUIRE(composite.size() == 1);
    CHECK(composite[0].parent_path() == channel[0].parent_path());

    satdump::image::Image img;
    satdump::image::load_img(img, composite[0].string());
    REQUIRE(img.width() == 16);
    REQUIRE(img.height() == 4);
    REQUIRE(img.channels() == 1);
    // "ch1" of an 8 bit channel is made at 8 bits, so it is the channel itself: every pixel is 7
    REQUIRE(img.depth() == 8);
    for (size_t i = 0; i < img.size(); i++)
        CHECK(img.get(i) == 7);
}
