#include "common/tracking/obj_tracker/object_tracker.h"
#include "helpers/kepler_db.h"
#include "helpers/satdump_guards.h"
#include "helpers/wait.h"
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <ctime>
#include <thread>

TEST_CASE("ObjectTracker::SatAzEl defaults to zero", "[common][tracking][obj_tracker]")
{
    satdump::ObjectTracker::SatAzEl p;
    CHECK(p.az == 0);
    CHECK(p.el == 0);
}

TEST_CASE("ObjectTracker::SatAzEl JSON serialisation round-trips", "[common][tracking][obj_tracker]")
{
    satdump::ObjectTracker::SatAzEl p;
    p.az = 271.25f;
    p.el = -3.5f;
    nlohmann::json j = p;
    CHECK(j["az"].get<float>() == 271.25f);
    CHECK(j["el"].get<float>() == -3.5f);

    satdump::ObjectTracker::SatAzEl back = j.get<satdump::ObjectTracker::SatAzEl>();
    CHECK(back.az == 271.25f);
    CHECK(back.el == -3.5f);

    CHECK_THROWS(nlohmann::json::parse(R"({"az": 1.0})").get<satdump::ObjectTracker::SatAzEl>());
}

namespace
{
    const int NORAD = 99101;

    // Circular polar orbit at about 830 km, with elements as of now
    satdump::KeplerData polarSatellite()
    {
        satdump::KeplerData k;
        k.satellite_number = NORAD;
        k.element_number = 1;
        k.name = "UNIT TRACKER POLAR";
        k.designator = "2020-002A";
        k.epoch = (double)time(0);
        k.inclination = 90;
        k.right_ascension = 0;
        k.eccentricity = 0.001;
        k.argument_of_perigee = 0;
        k.mean_anomaly = 0;
        k.mean_motion = 14.2;
        k.derivative_mean_motion = 0;
        k.second_derivative_mean_motion = 0;
        k.bstar_drag_term = 0;
        k.revolutions_at_epoch = 1;
        return k;
    }

    // Always connected, records how often it was moved
    class FakeRotator : public rotator::RotatorHandler
    {
    public:
        std::atomic<int> set_pos_calls{0};

        std::string get_id() { return "unit_fake_rotator"; }
        void set_settings(nlohmann::json) {}
        nlohmann::json get_settings() { return {}; }
        rotator::rotator_status_t get_pos(float *az, float *el)
        {
            *az = 10;
            *el = 20;
            return rotator::ROT_ERROR_OK;
        }
        rotator::rotator_status_t set_pos(float, float)
        {
            set_pos_calls++;
            return rotator::ROT_ERROR_OK;
        }
        void render() {}
        bool is_connected() { return true; }
        void connect() {}
        void disconnect() {}
    };
} // namespace

// The tracker's backend and rotator threads run while its state is read and changed from
// others, the way the autotrack scheduler and web API use it. Its results are checked here;
// a ThreadSanitizer build also checks that this is free of data races (#625).
TEST_CASE("ObjectTracker can be used from other threads while it tracks", "[common][tracking][obj_tracker]")
{
    test_helpers::EventBusGuard bus;
    test_helpers::KeplerDbFixture keplers;
    keplers.add(polarSatellite());
    satdump::db_keplers->all_ = {keplers.stored(NORAD)};

    auto rot = std::make_shared<FakeRotator>();

    {
        satdump::ObjectTracker tracker;
        tracker.setQTH(15.5, 89.0, 35);
        tracker.setRotatorConfig({{"update_period", 0.01}, {"meridian_flip_correction", true}, {"rotator_az_min", -180}, {"rotator_az_max", 540}});
        tracker.setRotator(rot);
        tracker.setRotatorEngaged(true);
        tracker.setRotatorTracking(true);
        tracker.setObject(satdump::ObjectTracker::TRACKING_SATELLITE, NORAD);

        std::atomic<bool> stop{false};
        std::thread changer(
            [&]()
            {
                while (!stop)
                {
                    tracker.setObject(satdump::ObjectTracker::TRACKING_SATELLITE, NORAD);
                    tracker.setRotatorConfig(tracker.getRotatorConfig());
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            });

        // The elements are loaded, the pass computed and the rotator moved by the tracker's
        // threads while its status and plot are read
        bool tracked = test_helpers::waitUntil(
            [&]()
            {
                nlohmann::json status = tracker.getStatus();
                image::Image img = tracker.getPolarPlotImg(64);
                return status["object_name"] == "UNIT TRACKER POLAR" && status.contains("sat_current_range") && status["next_los_time"].get<double>() > 0 &&
                       status["rot_current_pos"]["el"].get<float>() == 20 && rot->set_pos_calls > 0 && img.width() == 64;
            },
            test_helpers::kTimeout, std::chrono::milliseconds(1));

        stop = true;
        changer.join();
        CHECK(tracked);

        nlohmann::json status = tracker.getStatus();
        CHECK(status["rotator_engaged"] == true);
        CHECK(status["rotator_tracking"] == true);
        CHECK(status["rot_current_pos"]["az"].get<float>() == 10);
    }

    // The tracker's threads are stopped and joined when it is destroyed
    int calls = rot->set_pos_calls;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(rot->set_pos_calls == calls);
}
