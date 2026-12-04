#include "projection/projection.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <memory>
#include <type_traits>

using Catch::Matchers::WithinAbs;
using satdump::projection::Projection;

namespace
{
    // 360x180 full-globe equirectangular image, 1 degree per pixel, (0,0) = 180W 90N
    nlohmann::json globeCfg() { return {{"type", "equirec"}, {"offset_x", -180.0}, {"offset_y", 90.0}, {"scalar_x", 1.0}, {"scalar_y", -1.0}, {"width", 360}, {"height", 180}}; }

    // Two-line synthetic GCP raytracer: line y has GCPs at x=0 (lon 10) and x=10 (lon 20), lat = y
    nlohmann::json gcpLineCfg(int lines)
    {
        nlohmann::json cfg;
        cfg["type"] = "gcps_timestamps_line";
        cfg["width"] = 11;
        cfg["height"] = lines;
        int n = 0;
        for (int y = 0; y < lines; y++)
        {
            cfg["gcps"][n++] = {{"x", 0}, {"y", y}, {"lat", 1.0 * y}, {"lon", 10.0}};
            cfg["gcps"][n++] = {{"x", 10}, {"y", y}, {"lat", 1.0 * y}, {"lon", 20.0}};
            cfg["timestamps"][y] = 1000.0 + y;
        }
        cfg["gcp_cnt"] = n;
        return cfg;
    }
} // namespace

TEST_CASE("Projection from_json requires width and height", "[projection][projection_class]")
{
    nlohmann::json cfg = globeCfg();
    cfg.erase("width");
    Projection p;
    CHECK_THROWS(p.from_json(cfg));

    cfg = globeCfg();
    cfg.erase("height");
    Projection p2;
    CHECK_THROWS(p2.from_json(cfg));
}

TEST_CASE("Projection with a standard config is standard in both directions", "[projection][projection_class]")
{
    Projection p;
    p.from_json(globeCfg());
    CHECK(p.width == 360);
    CHECK(p.height == 180);
    REQUIRE(p.init(true, true));
    CHECK(p.getFwdType() == Projection::PROJ_STANDARD);
    CHECK(p.getInvType() == Projection::PROJ_STANDARD);

    double x = 0, y = 0;
    REQUIRE_FALSE(p.forward(geodetic::geodetic_coords_t(45, -90, 0), x, y));
    CHECK_THAT(x, WithinAbs(90, 1e-9));
    CHECK_THAT(y, WithinAbs(45, 1e-9));

    // Input in radians is converted to degrees before projecting
    REQUIRE_FALSE(p.forward(geodetic::geodetic_coords_t(45 * DEG_TO_RAD, -90 * DEG_TO_RAD, 0, true), x, y));
    CHECK_THAT(x, WithinAbs(90, 1e-9));
    CHECK_THAT(y, WithinAbs(45, 1e-9));

    geodetic::geodetic_coords_t pos;
    REQUIRE_FALSE(p.inverse(270, 120, pos));
    CHECK_THAT(pos.lon, WithinAbs(90, 1e-9));
    CHECK_THAT(pos.lat, WithinAbs(-30, 1e-9));
    CHECK_FALSE(pos.is_radians);
}

TEST_CASE("Projection forward/inverse round-trip on a geostationary config", "[projection][projection_class]")
{
    nlohmann::json cfg = {{"type", "geos"},         {"altitude", 35786023.0}, {"lon0", 0.0},   {"scalar_x", 4000.0}, {"scalar_y", -4000.0},
                          {"offset_x", -5424000.0}, {"offset_y", 5424000.0},  {"width", 2712}, {"height", 2712}};
    Projection p;
    p.from_json(cfg);
    REQUIRE(p.init(true, true));

    for (double lat = -60; lat <= 60; lat += 20)
    {
        for (double lon = -60; lon <= 60; lon += 20)
        {
            double x, y;
            REQUIRE_FALSE(p.forward(geodetic::geodetic_coords_t(lat, lon, 0), x, y));
            geodetic::geodetic_coords_t pos;
            REQUIRE_FALSE(p.inverse(x, y, pos));
            CHECK_THAT(pos.lat, WithinAbs(lat, 1e-8));
            CHECK_THAT(pos.lon, WithinAbs(lon, 1e-8));
        }
    }

    // The far side of the Earth and space are reported as errors
    double x, y;
    CHECK(p.forward(geodetic::geodetic_coords_t(0, 180, 0), x, y));
    geodetic::geodetic_coords_t pos;
    CHECK(p.inverse(0, 0, pos)); // Image corner is off-disk
}

TEST_CASE("Projection applies the channel transform around the projection", "[projection][projection_class]")
{
    // Channel pixels are half the resolution of the reference grid, shifted by 1 reference pixel
    nlohmann::json cfg = globeCfg();
    cfg["width"] = 180;
    cfg["height"] = 90;
    cfg["transform"] = satdump::ChannelTransform().init_affine(2, 2, 1, 1);
    Projection p;
    p.from_json(cfg);
    REQUIRE(p.init(true, true));

    // Channel (10, 20) -> reference (21, 41) -> 159W 49N
    geodetic::geodetic_coords_t pos;
    REQUIRE_FALSE(p.inverse(10, 20, pos));
    CHECK_THAT(pos.lon, WithinAbs(-159, 1e-9));
    CHECK_THAT(pos.lat, WithinAbs(49, 1e-9));

    double x, y;
    REQUIRE_FALSE(p.forward(geodetic::geodetic_coords_t(49, -159, 0), x, y));
    CHECK_THAT(x, WithinAbs(10, 1e-9));
    CHECK_THAT(y, WithinAbs(20, 1e-9));
}

TEST_CASE("Projection applies transform2 before the main transform on inverse", "[projection][projection_class]")
{
    nlohmann::json cfg = globeCfg();
    cfg["transform"] = satdump::ChannelTransform().init_affine(2, 2, 0, 0);
    cfg["transform2"] = satdump::ChannelTransform().init_affine(1, 1, 5, 0);
    Projection p;
    p.from_json(cfg);
    REQUIRE(p.init(true, true));

    // inverse: transform2.forward (x + 5) then transform.forward (* 2)
    geodetic::geodetic_coords_t pos;
    REQUIRE_FALSE(p.inverse(10, 10, pos));
    CHECK_THAT(pos.lon, WithinAbs(-180 + 30, 1e-9));
    CHECK_THAT(pos.lat, WithinAbs(90 - 20, 1e-9));

    double x, y;
    REQUIRE_FALSE(p.forward(pos, x, y));
    CHECK_THAT(x, WithinAbs(10, 1e-9));
    CHECK_THAT(y, WithinAbs(10, 1e-9));
}

TEST_CASE("Projection inverse reports proj_timestamp for standard projections", "[projection][projection_class]")
{
    nlohmann::json cfg = globeCfg();
    cfg["proj_timestamp"] = 1700000000.5;
    Projection p;
    p.from_json(cfg);
    REQUIRE(p.init(false, true));

    geodetic::geodetic_coords_t pos;
    double t = -1;
    REQUIRE_FALSE(p.inverse(5, 5, pos, &t));
    CHECK(t == 1700000000.5);

    // Without the key the timestamp is reported as -1
    Projection p2;
    p2.from_json(globeCfg());
    REQUIRE(p2.init(false, true));
    t = 0;
    REQUIRE_FALSE(p2.inverse(5, 5, pos, &t));
    CHECK(t == -1);
}

TEST_CASE("Projection to_json returns the config with width and height", "[projection][projection_class]")
{
    nlohmann::json cfg = globeCfg();
    cfg["custom_key"] = "kept";
    Projection p;
    p.from_json(cfg);
    nlohmann::json out;
    p.to_json(out);
    CHECK(out == cfg);

    p.width = 720;
    p.height = 360;
    p.to_json(out);
    CHECK(out["width"] == 720);
    CHECK(out["height"] == 360);
    CHECK(out["custom_key"] == "kept");
}

TEST_CASE("Projection with an unknown type is invalid", "[projection][projection_class]")
{
    nlohmann::json cfg = {{"type", "definitely_not_a_projection"}, {"width", 10}, {"height", 10}};
    Projection p;
    p.from_json(cfg);
    CHECK_FALSE(p.init(true, true));
    CHECK(p.getFwdType() == Projection::PROJ_INVALID);
    CHECK(p.getInvType() == Projection::PROJ_INVALID);

    double x, y;
    geodetic::geodetic_coords_t pos;
    CHECK_THROWS(p.forward(geodetic::geodetic_coords_t(0, 0, 0), x, y));
    CHECK_THROWS(p.inverse(0, 0, pos));
    CHECK(p.forward(geodetic::geodetic_coords_t(0, 0, 0), x, y, false));
    CHECK(p.inverse(0, 0, pos, nullptr, false));
}

TEST_CASE("Projection with a raytracer config is raytraced inverse-only by default", "[projection][projection_class][raytrace]")
{
    Projection p;
    p.from_json(gcpLineCfg(3));
    REQUIRE(p.init(false, true));
    CHECK(p.getFwdType() == Projection::PROJ_INVALID);
    CHECK(p.getInvType() == Projection::PROJ_RAYTRACER);

    geodetic::geodetic_coords_t pos;
    REQUIRE_FALSE(p.inverse(5, 0, pos));
    CHECK_THAT(pos.lon, WithinAbs(15, 1e-9));
    CHECK_THAT(pos.lat, WithinAbs(0, 1e-9));

    // Off the equator the interpolation happens in a rotated frame, so it is only
    // approximately linear in lat/lon
    double t = -1;
    REQUIRE_FALSE(p.inverse(5, 2, pos, &t));
    CHECK_THAT(pos.lon, WithinAbs(15, 0.05));
    CHECK_THAT(pos.lat, WithinAbs(2, 0.05));
    CHECK(t == 1002);

    double x, y;
    CHECK_THROWS(p.forward(pos, x, y));
}

TEST_CASE("Projection forward on a raytracer config uses a TPS through the GCPs", "[projection][projection_class][raytrace]")
{
    nlohmann::json cfg = gcpLineCfg(5);
    cfg["gcp_spacing_x"] = 5;
    cfg["gcp_spacing_y"] = 1;
    Projection p;
    p.from_json(cfg);
    REQUIRE(p.init(true, true));
    CHECK(p.getFwdType() == Projection::PROJ_THINPLATESPLINE);
    CHECK(p.getInvType() == Projection::PROJ_RAYTRACER);

    // The TPS is exact at its GCPs (every pixel at x = 0, 5, 10 of every line)
    for (int y = 0; y < 5; y++)
    {
        for (int x : {0, 5, 10})
        {
            geodetic::geodetic_coords_t pos;
            REQUIRE_FALSE(p.inverse(x, y, pos));
            double fx, fy;
            REQUIRE_FALSE(p.forward(pos, fx, fy));
            CHECK_THAT(fx, WithinAbs(x, 1e-6));
            CHECK_THAT(fy, WithinAbs(y, 1e-6));
        }
    }
}

namespace
{
    // Checks that p projects the globeCfg() grid correctly in both directions
    void checkGlobe(Projection &p)
    {
        REQUIRE(p.getFwdType() == Projection::PROJ_STANDARD);
        REQUIRE(p.getInvType() == Projection::PROJ_STANDARD);

        double x = 0, y = 0;
        REQUIRE_FALSE(p.forward(geodetic::geodetic_coords_t(45, -90, 0), x, y));
        CHECK_THAT(x, WithinAbs(90, 1e-9));
        CHECK_THAT(y, WithinAbs(45, 1e-9));

        geodetic::geodetic_coords_t pos;
        REQUIRE_FALSE(p.inverse(270, 120, pos));
        CHECK_THAT(pos.lon, WithinAbs(90, 1e-9));
        CHECK_THAT(pos.lat, WithinAbs(-30, 1e-9));
    }

    // Full-disk geostationary image. Unlike equirec, geos reads its proj_dat when projecting.
    nlohmann::json geosCfg()
    {
        return {{"type", "geos"}, {"altitude", 35786023.0}, {"scalar_x", 4000.0}, {"scalar_y", -4000.0}, {"offset_x", -5424000.0}, {"offset_y", 5424000.0}, {"width", 2712}, {"height", 2712}};
    }

    // Checks that p is a working geosCfg() projection
    void checkGeos(Projection &p)
    {
        REQUIRE(p.getFwdType() == Projection::PROJ_STANDARD);
        REQUIRE(p.getInvType() == Projection::PROJ_STANDARD);

        double x = 0, y = 0;
        REQUIRE_FALSE(p.forward(geodetic::geodetic_coords_t(20, 30, 0), x, y));
        geodetic::geodetic_coords_t pos;
        REQUIRE_FALSE(p.inverse(x, y, pos));
        CHECK_THAT(pos.lat, WithinAbs(20, 1e-8));
        CHECK_THAT(pos.lon, WithinAbs(30, 1e-8));
    }
} // namespace

// A reallocating std::vector<Projection> moves the elements instead of copying them
static_assert(std::is_nothrow_move_constructible_v<Projection>);
static_assert(std::is_nothrow_move_assignable_v<Projection>);
// Projection's moves are noexcept because those of its members are
static_assert(std::is_nothrow_move_assignable_v<nlohmann::json>);
static_assert(std::is_nothrow_move_assignable_v<satdump::ChannelTransform>);

// Issue #171: a copy used to share the original's proj_dat buffer, which the first
// destructor freed. ASan reports the use after free and the double free.
TEST_CASE("Projection copies own their standard projection data", "[projection][projection_class]")
{
    SECTION("Copy construction")
    {
        auto orig = std::make_unique<Projection>();
        orig->from_json(globeCfg());
        REQUIRE(orig->init(true, true));
        Projection copy(*orig);
        orig.reset();
        checkGlobe(copy);
    }

    SECTION("Copy assignment, also over an initialized projection")
    {
        Projection copy;
        copy.from_json(globeCfg());
        REQUIRE(copy.init(true, true));
        {
            Projection orig;
            orig.from_json(geosCfg());
            REQUIRE(orig.init(true, true));
            copy = orig;
            checkGeos(orig);
        }
        checkGeos(copy);

        Projection &self = copy;
        copy = self; // Self-assignment keeps it usable
        checkGeos(copy);
    }

    SECTION("Move construction and assignment")
    {
        Projection orig;
        orig.from_json(globeCfg());
        REQUIRE(orig.init(true, true));
        Projection moved(std::move(orig));
        checkGlobe(moved);

        Projection target;
        target.from_json(globeCfg());
        target = std::move(moved);
        checkGlobe(target);
    }

    SECTION("Self-move and the moved-from projection")
    {
        Projection p;
        p.from_json(geosCfg());
        REQUIRE(p.init(true, true));
        Projection &self = p;
        p = std::move(self);
        checkGeos(p);

        Projection moved(std::move(p));
        checkGeos(moved);

        // The moved-from projection is invalid, and can be set up again
        CHECK(p.getFwdType() == Projection::PROJ_INVALID);
        CHECK(p.getInvType() == Projection::PROJ_INVALID);
        double x, y;
        CHECK(p.forward(geodetic::geodetic_coords_t(0, 0, 0), x, y, false));
        CHECK_THROWS(p.init(true, true)); // Its config went with the move
        p.from_json(globeCfg());
        REQUIRE(p.init(true, true));
        checkGlobe(p);

        Projection discarded;
        discarded.from_json(geosCfg());
        Projection taker(std::move(discarded));
        checkGeos(taker);
        // discarded is destroyed in its moved-from state at the end of the scope
    }

    SECTION("Copies of projections that are not set up")
    {
        Projection empty;
        Projection empty_copy(empty);
        CHECK(empty_copy.getFwdType() == Projection::PROJ_INVALID);
        CHECK(empty_copy.getInvType() == Projection::PROJ_INVALID);

        // init() failed
        Projection invalid;
        invalid.from_json({{"type", "definitely_not_a_projection"}, {"width", 10}, {"height", 10}});
        REQUIRE_FALSE(invalid.init(true, true));
        Projection invalid_copy = invalid;
        CHECK(invalid_copy.getFwdType() == Projection::PROJ_INVALID);
        CHECK(invalid_copy.getInvType() == Projection::PROJ_INVALID);

        // from_json() threw
        nlohmann::json no_width = globeCfg();
        no_width.erase("width");
        Projection thrown;
        CHECK_THROWS(thrown.from_json(no_width));
        Projection thrown_copy = thrown;
        CHECK(thrown_copy.getFwdType() == Projection::PROJ_INVALID);
        CHECK(thrown_copy.getInvType() == Projection::PROJ_INVALID);

        // Copying one of them over a set-up projection makes it invalid
        Projection target;
        target.from_json(geosCfg());
        target = invalid;
        CHECK(target.getFwdType() == Projection::PROJ_INVALID);
        CHECK(target.getInvType() == Projection::PROJ_INVALID);
    }

    SECTION("Copy of a raytraced projection")
    {
        Projection orig;
        orig.from_json(gcpLineCfg(3));
        REQUIRE(orig.init(false, true));
        Projection copy = orig;
        CHECK(copy.getInvType() == Projection::PROJ_RAYTRACER);
        geodetic::geodetic_coords_t pos;
        REQUIRE_FALSE(copy.inverse(5, 0, pos));
        CHECK_THAT(pos.lon, WithinAbs(15, 1e-9));
    }
}

// Callers write "p = cfg;", which converts the JSON to a temporary Projection and assigns
// it. That used to leave p holding the temporary's freed buffer.
TEST_CASE("Projection assigned from JSON is usable without another init()", "[projection][projection_class]")
{
    Projection p;
    p = geosCfg();
    checkGeos(p);

    // Assigning again and re-initializing replace the projection data (LSan reports a leak otherwise)
    p = globeCfg();
    REQUIRE(p.init(true, true));
    REQUIRE(p.init(true, true));
    checkGlobe(p);

    // Direct initialization from JSON, as std::make_shared<Projection>(cfg) does
    auto ptr = std::make_shared<Projection>(geosCfg());
    checkGeos(*ptr);
}
