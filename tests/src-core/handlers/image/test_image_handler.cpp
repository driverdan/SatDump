#include "db/db_handler.h"
#include "handlers/image/image_handler.h"
#include "handlers/vector/shapefile_handler.h"
#include "image/meta.h"
#include "image/processing.h"
#include "pipeline/pipeline_test_helpers.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>

using namespace pipeline_test;
using satdump::handlers::ImageHandler;

namespace
{
    // 4x3 single channel image with distinct values
    satdump::image::Image smallImage()
    {
        satdump::image::Image img(8, 4, 3, 1);
        for (int y = 0; y < 3; y++)
            for (int x = 0; x < 4; x++)
                img.set(0, x, y, 10 + y * 4 + x);
        return img;
    }
} // namespace

TEST_CASE("ImageHandler names and IDs", "[handlers][image_handler]")
{
    ImageHandler h(smallImage(), "My Image/Ch 1\\x");
    CHECK(h.getID() == "image_handler");
    CHECK(h.getName() == "My Image/Ch 1\\x");
    CHECK(h.getSaneName() == "My_Image_Ch_1_x");

    h.setName("Other");
    CHECK(h.getName() == "Other");

    ImageHandler unnamed;
    CHECK(unnamed.getName() == "Unknown Image");
    CHECK(unnamed.getImage().size() == 0);
}

TEST_CASE("ImageHandler without settings returns the raw image", "[handlers][image_handler]")
{
    auto img = smallImage();
    ImageHandler h(img);

    auto &cur = h.getImage();
    REQUIRE(cur.width() == 4);
    REQUIRE(cur.height() == 3);
    for (size_t i = 0; i < img.size(); i++)
        CHECK(cur.get(i) == img.get(i));
    CHECK(&h.getImage(true) == &h.getImage(false));
}

TEST_CASE("ImageHandler::getConfig default values", "[handlers][image_handler]")
{
    ImageHandler h(smallImage());
    auto cfg = h.getConfig();
    CHECK(cfg["rotate"] == 0);
    CHECK(cfg["geocorrect"] == false);
    CHECK(cfg["filters"].is_array());
    CHECK(cfg["filters"].empty());
}

TEST_CASE("ImageHandler applies configured filters on process", "[handlers][image_handler]")
{
    auto img = smallImage();
    ImageHandler h(img);

    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"invert", nlohmann::json::object()})})}});
    auto cfg = h.getConfig();
    REQUIRE(cfg["filters"].size() == 1);
    CHECK(cfg["filters"][0][0] == "invert");

    h.process();

    auto &cur = h.getImage();
    auto &raw = h.getImage(false);
    REQUIRE(cur.size() == img.size());
    for (size_t i = 0; i < img.size(); i++)
    {
        CHECK(cur.get(i) == 255 - img.get(i));
        CHECK(raw.get(i) == img.get(i));
    }

    // Applying the same filter twice restores the original
    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"invert", nlohmann::json::object()}), nlohmann::json::array({"invert", nlohmann::json::object()})})}});
    h.process();
    for (size_t i = 0; i < img.size(); i++)
        CHECK(h.getImage().get(i) == img.get(i));

    // Clearing the filters goes back to the raw image
    h.setConfig(nlohmann::json::object());
    h.process();
    CHECK(h.getConfig()["filters"].empty());
    CHECK(&h.getImage() == &h.getImage(false));
}

TEST_CASE("ImageHandler skips unknown filters", "[handlers][image_handler]")
{
    auto img = smallImage();
    ImageHandler h(img);
    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"unit_no_such_filter", nlohmann::json::object()})})}});
    h.process();

    for (size_t i = 0; i < img.size(); i++)
        CHECK(h.getImage().get(i) == img.get(i));
}

TEST_CASE("ImageHandler rotates the processed image by 180 degrees", "[handlers][image_handler]")
{
    auto img = smallImage();
    ImageHandler h(img);

    // Note: setConfig reads the rotation from "rotate180", unlike getConfig which writes "rotate"
    h.setConfig({{"rotate180", 180}});
    CHECK(h.getConfig()["rotate"] == 180);
    h.process();

    auto &cur = h.getImage();
    REQUIRE(cur.width() == 4);
    REQUIRE(cur.height() == 3);
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 4; x++)
            CHECK(cur.get(0, x, y) == img.get(0, 3 - x, 2 - y));
}

// Bug: image_handler.cpp:518 : setConfig() reads the rotation from p["rotate180"] while getConfig()
// (image_handler.cpp:537) stores it as "rotate", so a saved configuration loses its rotation.
TEST_CASE("ImageHandler::setConfig accepts what getConfig returns", "[handlers][image_handler][!shouldfail]")
{
    ImageHandler a(smallImage());
    a.setConfig({{"rotate180", 90}});
    auto cfg = a.getConfig();
    REQUIRE(cfg["rotate"] == 90);

    ImageHandler b(smallImage());
    b.setConfig(cfg);
    CHECK(b.getConfig()["rotate"] == 90);
}

TEST_CASE("ImageHandler::resetConfig clears images and settings", "[handlers][image_handler]")
{
    ImageHandler h(smallImage());
    h.setConfig({{"rotate180", 180}, {"filters", nlohmann::json::array({nlohmann::json::array({"invert", nlohmann::json::object()})})}});
    h.resetConfig();

    auto cfg = h.getConfig();
    CHECK(cfg["rotate"] == 0);
    CHECK(cfg["filters"].empty());
    CHECK(h.getImage(false).size() == 0);
}

TEST_CASE("ImageHandler::setImage replaces the raw image and reprocesses", "[handlers][image_handler]")
{
    ImageHandler h(smallImage());
    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"invert", nlohmann::json::object()})})}});

    satdump::image::Image other(8, 2, 2, 1);
    other.fill(100);
    h.setImage(other);

    REQUIRE(h.getImage().width() == 2);
    for (size_t i = 0; i < 4; i++)
        CHECK(h.getImage().get(i) == 155);
    CHECK(h.getImage(false).get(0) == 100);
}

TEST_CASE("ImageHandler::saveResult writes the current image", "[handlers][image_handler]")
{
    TempDir tmp("handlers_img");
    ImageHandler h(smallImage(), "saved image.png");

    CHECK(h.saveResult(tmp.str()));
    CHECK(std::filesystem::exists(tmp.file("saved_image.png")));

    ImageHandler empty(satdump::image::Image(), "empty.png");
    CHECK_FALSE(empty.saveResult(tmp.str()));
}

// Issue #474: filters are stored as [enabled, cfg] in the instrument config presets, but were read
// as a bare cfg, so filters reading their cfg (equalize...) failed with json type_error.305.
TEST_CASE("ImageHandler reads filters stored as [enabled, cfg]", "[handlers][image_handler]")
{
    auto img = smallImage();
    nlohmann::json eq_cfg = {{"per_channel", true}};

    auto expected = img;
    satdump::image::equalize(expected, true);

    ImageHandler h(img);
    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"equalize", nlohmann::json::array({true, eq_cfg})})})}});
    auto cfg = h.getConfig();
    REQUIRE(cfg["filters"].size() == 1);
    CHECK(cfg["filters"][0][0] == "equalize");
    CHECK(cfg["filters"][0][1] == nlohmann::json::array({true, eq_cfg}));

    h.process();
    REQUIRE(h.getImage().size() == expected.size());
    for (size_t i = 0; i < expected.size(); i++)
        CHECK(h.getImage().get(i) == expected.get(i));
}

TEST_CASE("ImageHandler skips filters stored as disabled", "[handlers][image_handler]")
{
    auto img = smallImage();
    ImageHandler h(img);
    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"invert", nlohmann::json::array({false, nullptr})}),
                                                    nlohmann::json::array({"equalize", nlohmann::json::array({false, {{"per_channel", false}}})})})}});

    auto cfg = h.getConfig();
    REQUIRE(cfg["filters"].size() == 2);
    CHECK(cfg["filters"][0][1] == nlohmann::json::array({false, nullptr}));
    CHECK(cfg["filters"][1][1][0] == false);

    h.process();
    for (size_t i = 0; i < img.size(); i++)
        CHECK(h.getImage().get(i) == img.get(i));

    // The configuration round-trips, keeping the filters disabled
    ImageHandler b(img);
    b.setConfig(cfg);
    CHECK(b.getConfig()["filters"] == cfg["filters"]);
}

TEST_CASE("ImageHandler still reads filters stored as a bare cfg", "[handlers][image_handler]")
{
    auto img = smallImage();
    auto expected = img;
    satdump::image::equalize(expected, false);

    ImageHandler h(img);
    h.setConfig({{"filters", nlohmann::json::array({nlohmann::json::array({"equalize", {{"per_channel", false}}})})}});
    CHECK(h.getConfig()["filters"][0][1] == nlohmann::json::array({true, {{"per_channel", false}}}));

    h.process();
    for (size_t i = 0; i < expected.size(); i++)
        CHECK(h.getImage().get(i) == expected.get(i));
}

TEST_CASE("Instrument config preset filters are accepted by their filter", "[handlers][image_handler]")
{
    auto filters = satdump::handlers::getImageFilters();
    int checked = 0;

    for (auto &e : std::filesystem::recursive_directory_iterator(std::string(SATDUMP_TEST_SOURCE_DIR) + "/resources/instrument_cfgs"))
    {
        if (e.path().extension() != ".json")
            continue;

        std::ifstream f(e.path());
        nlohmann::json instr = nlohmann::json::parse(f, nullptr, false, true);
        if (!instr.is_object() || !instr.contains("presets"))
            continue;

        for (auto &preset : instr["presets"])
        {
            if (!preset.contains("image") || !preset["image"].contains("filters"))
                continue;

            INFO(e.path().filename().string() << " : " << preset["name"].dump());
            ImageHandler h(smallImage());
            h.setConfig(preset["image"]);
            auto cfg = h.getConfig();
            REQUIRE(cfg["filters"].size() == preset["image"]["filters"].size());

            for (auto &fl : cfg["filters"])
            {
                std::string name = fl[0];
                INFO(name);
                REQUIRE(filters.count(name));
                if (!filters[name].has_menu)
                    continue;

                // The filter must get its own cfg object, not the [enabled, cfg] pair
                nlohmann::json fcfg = fl[1][1];
                CHECK(fcfg.is_object());
                satdump::image::Image img(8, 8, 8, 3);
                CHECK_NOTHROW(filters[name].perform(img, fcfg, nullptr));
                checked++;
            }
        }
    }

    CHECK(checked > 0);
}

TEST_CASE("ImageHandler::setImage ignores invalid projection metadata", "[handlers][image_handler]")
{
    ImageHandler h;

    // No width/height, which makes Projection::init throw
    satdump::image::Image img = smallImage();
    satdump::image::set_metadata_proj_cfg(img, nlohmann::json());
    REQUIRE_NOTHROW(h.setImage(img));
    CHECK(h.getImage().width() == 4);

    satdump::image::Image img2 = smallImage();
    satdump::image::set_metadata_proj_cfg(img2, {{"type", "equirec"}, {"offset_x", -180.0}, {"offset_y", 90.0}, {"scalar_x", 1.0}, {"scalar_y", -1.0}});
    REQUIRE_NOTHROW(h.setImage(img2));
    CHECK(h.getImage().height() == 3);
}

namespace
{
    // ShapefileHandler persists its settings in the user database, so give it a temporary one
    struct TempDatabase
    {
        TempDir dir;
        std::shared_ptr<satdump::DBHandler> saved;

        TempDatabase() : dir("handlers_img_shp_db"), saved(satdump::db)
        {
            satdump::db = std::make_shared<satdump::DBHandler>(dir.file("test.db"));
            satdump::db->init();
        }

        ~TempDatabase() { satdump::db = saved; }
    };
} // namespace

TEST_CASE("ImageHandler draws shapefile overlays on rotated images", "[handlers][image_handler]")
{
    const std::string coastline = std::string(SATDUMP_TEST_SOURCE_DIR) + "/resources/maps/ne_10m_coastline.shp";
    REQUIRE(std::filesystem::exists(coastline));
    TempDatabase db;

    auto angle = GENERATE(0, 90, 180, 270);
    INFO("angle " << angle);

    // Black whole-earth equirectangular image
    satdump::image::Image img(8, 360, 180, 1);
    satdump::image::set_metadata_proj_cfg(img, {{"type", "equirec"}, {"offset_x", -180.0}, {"offset_y", 90.0}, {"scalar_x", 1.0}, {"scalar_y", -1.0}});

    ImageHandler h(img);
    h.addSubHandler(std::make_shared<satdump::handlers::ShapefileHandler>(coastline));
    h.setConfig({{"rotate180", angle}}); // setConfig reads the rotation from "rotate180"
    h.process();

    auto &cur = h.getImage();
    REQUIRE(cur.channels() >= 3);
    CHECK(cur.width() == ((angle == 90 || angle == 270) ? 180 : 360));
    CHECK(satdump::image::has_metadata_proj_cfg(cur));

    // The coastline is drawn in green
    size_t drawn = 0;
    for (size_t y = 0; y < cur.height(); y++)
        for (size_t x = 0; x < cur.width(); x++)
            if (cur.get(1, x, y) > 0)
                drawn++;
    CHECK(drawn > 1000);
}
