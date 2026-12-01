#include "common/tracking/scheduler/scheduler.h"
#include "common/tracking/tracking.h"
#include "core/plugin.h"
#include "helpers/kepler_db.h"
#include "helpers/satdump_guards.h"
#include "helpers/wait.h"
#include "image/image.h"
#include "pipeline/pipeline_test_helpers.h"
#include "utils/time.h"
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

TEST_CASE("AutoTrackCfg defaults", "[common][tracking][scheduler]")
{
    satdump::AutoTrackCfg cfg;
    CHECK(cfg.autotrack_min_elevation == 0);
    CHECK_FALSE(cfg.stop_sdr_when_idle);
    CHECK_FALSE(cfg.multi_mode);
    CHECK_FALSE(cfg.use_localtime);
}

TEST_CASE("AutoTrackCfg JSON serialisation round-trips", "[common][tracking][scheduler]")
{
    satdump::AutoTrackCfg cfg;
    cfg.autotrack_min_elevation = 12.5;
    cfg.stop_sdr_when_idle = true;
    cfg.multi_mode = true;
    cfg.use_localtime = false;

    nlohmann::ordered_json j = cfg;
    CHECK(j["autotrack_min_elevation"].get<float>() == 12.5f);
    CHECK(j["stop_sdr_when_idle"] == true);
    CHECK(j["multi_mode"] == true);
    CHECK(j["use_localtime"] == false);

    satdump::AutoTrackCfg back = j.get<satdump::AutoTrackCfg>();
    CHECK(back.autotrack_min_elevation == 12.5f);
    CHECK(back.stop_sdr_when_idle);
    CHECK(back.multi_mode);
    CHECK_FALSE(back.use_localtime);
}

TEST_CASE("AutoTrackCfg JSON deserialisation keeps defaults for missing fields", "[common][tracking][scheduler]")
{
    nlohmann::ordered_json j = nlohmann::ordered_json::parse(R"({"multi_mode": true})");
    satdump::AutoTrackCfg cfg = j.get<satdump::AutoTrackCfg>();
    CHECK(cfg.multi_mode);
    CHECK(cfg.autotrack_min_elevation == 0);
    CHECK_FALSE(cfg.stop_sdr_when_idle);
    CHECK_FALSE(cfg.use_localtime);

    satdump::AutoTrackCfg empty = nlohmann::ordered_json::object().get<satdump::AutoTrackCfg>();
    CHECK_FALSE(empty.multi_mode);
}

// AutoTrackScheduler reads the global TLE database and event bus, and every TrackedObject owns a
// UI pipeline selector, which needs a pipeline to select. The satellite is geostationary:
// getPassesForSatellite() then gives either one pass spanning the whole window, or none at all
// when the station is on the other side of the Earth, so whether there is a pass does not depend
// on when the tests run.
namespace
{
    const int GEO_NORAD = 99101;

    satdump::KeplerData geoSatellite()
    {
        satdump::KeplerData k;
        k.satellite_number = GEO_NORAD;
        k.element_number = 1;
        k.name = "UNIT SCHED GEO";
        k.designator = "2020-002A";
        k.epoch = (double)time(0);
        k.inclination = 0.05;
        k.right_ascension = 10;
        k.eccentricity = 0.0001;
        k.argument_of_perigee = 0;
        k.mean_anomaly = 0;
        k.mean_motion = 1.00273791;
        k.derivative_mean_motion = 0;
        k.second_derivative_mean_motion = 0;
        k.bstar_drag_term = 0;
        k.revolutions_at_epoch = 100;
        return k;
    }

    struct Call
    {
        std::string what;
        satdump::SatellitePass pass;
    };

    struct SchedulerEnv
    {
        test_helpers::KeplerDbFixture keplers;
        test_helpers::EventBusGuard bus;
        pipeline_test::PipelinesStateGuard pipelines;
        double visible_lon = 0, hidden_lon = 0;

        std::mutex calls_mtx;
        std::vector<Call> calls;

        SchedulerEnv()
        {
            keplers.add(geoSatellite());

            satdump::SatelliteTracker tracker(keplers.stored(GEO_NORAD));
            visible_lon = tracker.get_sat_position_at(satdump::getTime()).lon;
            hidden_lon = visible_lon + 180;

            satdump::pipeline::Pipeline p;
            p.id = "unit_scheduler";
            p.name = "Unit Scheduler";
            satdump::pipeline::pipelines.push_back(p);

            satdump::eventBus->register_handler<satdump::events::TrackingSchedulerAOSEvent>([this](satdump::events::TrackingSchedulerAOSEvent e) { record("aos_event", e.pass); });
            satdump::eventBus->register_handler<satdump::events::TrackingSchedulerLOSEvent>([this](satdump::events::TrackingSchedulerLOSEvent e) { record("los_event", e.pass); });
        }

        void record(std::string what, satdump::SatellitePass pass)
        {
            std::lock_guard<std::mutex> lock(calls_mtx);
            calls.push_back({what, pass});
        }

        std::vector<Call> recorded()
        {
            std::lock_guard<std::mutex> lock(calls_mtx);
            return calls;
        }

        int count(std::string what)
        {
            int n = 0;
            for (auto &c : recorded())
                if (c.what == what)
                    n++;
            return n;
        }

        void setup(satdump::AutoTrackScheduler &s, bool multi_mode, int tracked_copies = 1)
        {
            s.eng_callback = [this](satdump::AutoTrackCfg, satdump::SatellitePass p, satdump::TrackedObject) { record("eng", p); };
            s.aos_callback = [this](satdump::AutoTrackCfg, satdump::SatellitePass p, satdump::TrackedObject) { record("aos", p); };
            s.los_callback = [this](satdump::AutoTrackCfg, satdump::SatellitePass p, satdump::TrackedObject) { record("los", p); };

            satdump::AutoTrackCfg cfg;
            cfg.multi_mode = multi_mode;
            s.setAutoTrackCfg(cfg);

            std::vector<satdump::TrackedObject> tracked(tracked_copies);
            for (auto &obj : tracked)
                obj.norad = GEO_NORAD;
            s.setTracked(tracked);
        }
    };
} // namespace

TEST_CASE("AutoTrackScheduler does not engage when no tracked object has an upcoming pass", "[common][tracking][scheduler]")
{
    SchedulerEnv env;
    satdump::AutoTrackScheduler scheduler;
    // The same object many times over, so that each setEngaged() spends a while computing passes
    env.setup(scheduler, false, 300);
    scheduler.setQTH(env.hidden_lon, 0, 0);

    scheduler.setEngaged(true, satdump::getTime());
    CHECK_FALSE(scheduler.getEngaged());

    // The scheduler thread looks every 100 ms. It used to see the engaged flag set while
    // setEngaged() was still computing the passes, wait for the lock, and then go on with the
    // empty pass list (#126)
    scheduler.start();
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < end)
    {
        scheduler.setEngaged(true, satdump::getTime());
        CHECK_FALSE(scheduler.getEngaged());
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // Lets the scheduler thread take the lock
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    CHECK_FALSE(scheduler.getEngaged());
    CHECK(env.recorded().empty());
}

TEST_CASE("AutoTrackScheduler engages on a visible satellite", "[common][tracking][scheduler]")
{
    SchedulerEnv env;
    satdump::AutoTrackScheduler scheduler;
    env.setup(scheduler, false);
    scheduler.setQTH(env.visible_lon, 0, 0);

    double now = satdump::getTime();
    scheduler.setEngaged(true, now);
    CHECK(scheduler.getEngaged());
    auto calls = env.recorded();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "eng");
    CHECK(calls[0].pass.norad == GEO_NORAD);
    CHECK(calls[0].pass.los_time == now + 12 * 3600);

    scheduler.setEngaged(false, now);
    CHECK_FALSE(scheduler.getEngaged());
    CHECK(env.recorded().size() == 1);
}

// The only pass has already ended when the scheduler thread first looks at it, and the station has
// since moved to where the satellite is never visible: after the LOS there is no pass left (#126)
TEST_CASE("AutoTrackScheduler keeps running once no pass is left after a LOS", "[common][tracking][scheduler]")
{
    bool multi_mode = GENERATE(false, true);
    INFO("multi_mode " << multi_mode);

    SchedulerEnv env;
    satdump::AutoTrackScheduler scheduler;
    env.setup(scheduler, multi_mode);
    scheduler.setQTH(env.visible_lon, 0, 0);

    // A pass from 13 hours ago to 1 hour ago
    scheduler.setEngaged(true, satdump::getTime() - 13 * 3600);
    REQUIRE(scheduler.getEngaged());
    scheduler.setQTH(env.hidden_lon, 0, 0);

    scheduler.start();
    REQUIRE(test_helpers::waitUntil([&] { return env.count("los") > 0; }));
    // A few more rounds of the scheduler thread with the empty list
    std::this_thread::sleep_for(std::chrono::milliseconds(350));

    CHECK(env.count("eng") == 1); // Only from setEngaged(), none for the missing next pass
    CHECK(env.count("aos") == 1);
    CHECK(env.count("los") == 1);
    CHECK(env.count("aos_event") == 1);
    CHECK(env.count("los_event") == 1);
    for (auto &c : env.recorded())
        CHECK(c.pass.norad == GEO_NORAD);
}

// Owners whose callbacks use their own members stop the scheduler first in their destructors
// (#97): stop() must wait for a callback that is running, and no callback may run after it.
TEST_CASE("AutoTrackScheduler stop() waits for a running callback", "[common][tracking][scheduler]")
{
    SchedulerEnv env;
    satdump::AutoTrackScheduler scheduler;
    env.setup(scheduler, false);
    scheduler.setQTH(env.visible_lon, 0, 0);

    // Stopping a scheduler that was never started does nothing
    scheduler.stop();

    std::atomic<bool> entered{false}, done{false};
    scheduler.aos_callback = [&](satdump::AutoTrackCfg, satdump::SatellitePass p, satdump::TrackedObject)
    {
        entered = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        env.record("aos", p);
        done = true;
    };

    // A pass from 13 hours ago to 1 hour ago: the scheduler thread starts it, then ends it
    scheduler.setEngaged(true, satdump::getTime() - 13 * 3600);
    REQUIRE(scheduler.getEngaged());

    scheduler.start();
    REQUIRE(test_helpers::waitUntil([&] { return entered.load(); }));
    scheduler.stop();
    CHECK(done);

    size_t calls = env.recorded().size();
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    CHECK(env.recorded().size() == calls);

    // A second stop(), and the one of the destructor, do nothing
    scheduler.stop();
}

// The geostationary pass spans the whole 12 hours window, so its block runs to the right edge of
// the image, and the last block ends on the last row. The bottom separator of the last block and
// the right edge of the selected pass outline used to be drawn one pixel outside the image. The
// separator went past the end of the channel it is drawn in, into the first row of the next one
// and past the end of the buffer (#510)
TEST_CASE("AutoTrackScheduler draws the schedule image inside its bounds", "[common][tracking][scheduler]")
{
    bool engaged = GENERATE(false, true);
    int satellites = GENERATE(1, 3);
    INFO("engaged " << engaged << " satellites " << satellites);

    SchedulerEnv env;
    satdump::AutoTrackScheduler scheduler;
    env.setup(scheduler, false, satellites);
    scheduler.setQTH(env.visible_lon, 0, 0);

    double now = satdump::getTime();
    scheduler.setEngaged(engaged, now);
    REQUIRE(scheduler.getEngaged() == engaged);

    const int width = 512;
    satdump::image::Image img = scheduler.getScheduleImage(width, now);
    REQUIRE(img.width() == (size_t)width);
    REQUIRE(img.height() == 20 * (size_t)satellites);
    REQUIRE(img.channels() == 3);

    size_t last = img.height() - 1;
    for (int c = 0; c < 3; c++)
    {
        INFO("channel " << c);
        if (engaged)
        {
            // The outline of the selected pass, in every block, is white on its top row, its
            // bottom row and its right edge, which is the last column
            CHECK(img.get(c, width / 2, 0) == 255);
            CHECK(img.get(c, width / 2, last) == 255);
            for (size_t y = 0; y < img.height(); y++)
                CHECK(img.get(c, width - 1, y) == 255);
        }
        else
        {
            // No separator under the last block: its last row is the pass, as the rows above it
            CHECK(img.get(c, width / 2, last) == img.get(c, width / 2, last - 1));
        }
    }
}

// Drawn as of 12 hours before the pass, the selected pass starts exactly on the right edge of the
// image. Its outline used to be drawn there, one pixel outside the image: past the end of the
// buffer on the last row, and wrapped onto column 0 of the following row on the others (#510)
TEST_CASE("AutoTrackScheduler leaves a pass starting after the schedule image out", "[common][tracking][scheduler]")
{
    SchedulerEnv env;
    satdump::AutoTrackScheduler scheduler;
    env.setup(scheduler, false);
    scheduler.setQTH(env.visible_lon, 0, 0);

    double now = satdump::getTime();
    scheduler.setEngaged(true, now);
    REQUIRE(scheduler.getEngaged());

    const int width = 512;
    satdump::image::Image img = scheduler.getScheduleImage(width, now - 12 * 3600);
    REQUIRE(img.width() == (size_t)width);
    REQUIRE(img.height() == 20);

    // Neither the pass nor its outline is drawn, only the separators, on neither edge
    for (size_t y = 14; y < img.height() - 1; y++)
        for (int c = 0; c < 3; c++)
        {
            INFO("y " << y << " channel " << c);
            CHECK(img.get(c, width - 1, y) == 0);
            CHECK(img.get(c, 0, y) == 0);
        }
}
