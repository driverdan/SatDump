#include "cli_test_helpers.h"
#include "helpers/kepler_db.h"
#include "helpers/wait.h"
#include "legacy/autotrack/autotrack.h"
#include "libs/predict/predict.h"
#include "pipeline/pipeline_test_helpers.h"
#include "satdump_vars.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

// "satdump legacy autotrack" is run against the built-in file source, with its rotator pointed
// at a closed 127.0.0.1 port, tracking a made-up satellite from a made-up location: no SDR, no
// rotator and no real TLE is involved. AutoTrackApp calls exit() when its parameters are
// incomplete or its source is not found, so only complete configurations are used.
//
// The tracked satellite is in a polar orbit and the station is next to the north pole, so that
// there is a pass on every orbit whenever the tests run, and the scheduler engages. The
// scheduler with no upcoming pass is tested in test_scheduler.cpp. The satellite has no
// live or recorded downlink, so its passes start nothing.
//
// Everything in AutoTrackApp is private. What it does is observed through the log and through
// its status webserver, which is queried with the POSIX client of the helpers.

using namespace cli_test;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

namespace
{
    const int SAMPLERATE = 48000;
    const int NORAD = 99001;

    // Circular polar orbit at about 830 km, with elements as of now
    satdump::KeplerData polarSatellite()
    {
        satdump::KeplerData k;
        k.satellite_number = NORAD;
        k.element_number = 1;
        k.name = "UNIT POLAR";
        k.designator = "2020-001A";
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

    struct AutotrackEnv : CommandEnv
    {
        // The tracker and scheduler read the TLE database, and register event handlers
        // capturing themselves (dropped with the event bus of CommandEnv)
        test_helpers::KeplerDbFixture keplers;
        // Every tracked object owns a pipeline selector, which needs a pipeline to select
        pipeline_test::PipelinesStateGuard pipelines;
        // Font of the schedule
        ValueGuard<std::string> respath{satdump::RESPATH, std::string(SATDUMP_TEST_SOURCE_DIR) + "/"};
        LogCapture log;
        std::string input, out;

        AutotrackEnv() : input(writeRampBaseband(dir, 1000)), out(dir.file("autotrack_out"))
        {
            keplers.add(polarSatellite());
            // The tracker lists satellites from this cache, which is normally filled by
            // KeplerDBHandler::init() and on TLE updates
            satdump::db_keplers->all_ = {keplers.stored(NORAD)};

            satdump::pipeline::Pipeline p;
            p.id = "unit_cli_autotrack";
            p.name = "Unit CLI Autotrack";
            satdump::pipeline::pipelines.push_back(p);
        }

        // A complete configuration
        nlohmann::json settings()
        {
            nlohmann::json s;
            s["output_folder"] = out;
            s["parameters"] = {{"source", "file"}, {"file_path", input}, {"samplerate", SAMPLERATE}, {"initial_frequency", 137100000}};
            s["qth"] = {{"lon", 15.5}, {"lat", 89.0}, {"alt", 35}};
            s["tracked_objects"] = {{{"norad", NORAD}}};
#ifndef _WIN32
            s["tracking"]["rotator_cfg"] = {{"address", "127.0.0.1"}, {"port", test_helpers::closedPort()}};
#endif
            return s;
        }
    };
} // namespace

TEST_CASE("main_autotrack prints its usage without a configuration file", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;

    CHECK(call(main_autotrack, {"satdump legacy", "autotrack"}) == 1);

    INFO(env.log.dump());
    CHECK(env.log.contains("Usage : satdump legacy autotrack autotrack_config.json", slog::LOG_ERROR));
}

TEST_CASE("main_autotrack fails when the configuration file does not exist", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;
    std::string missing = env.dir.file("missing.json");

    CHECK(call(main_autotrack, {"satdump legacy", "autotrack", missing}) == 1);

    INFO(env.log.dump());
    CHECK(env.log.contains(missing + " does not exist! Exiting", slog::LOG_CRIT));
    CHECK_FALSE(std::filesystem::exists(env.out));
}

TEST_CASE("autotrack_status_page shows N/A for what the tracker does not have", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;
    AutoTrackStatusPageInfo info;
    info.hardware = "Unit Hardware";
    info.started = true;
    info.samplerate = 2.4e6;
    info.frequency = 137.1e6;
    info.cache_buster = 1234;

    SECTION("no satellite tracked")
    {
        // A tracker that was never given an object has no range: reading it used to throw
        // out of the HTTP callback (#195)
        nlohmann::json status;
        {
            satdump::ObjectTracker tracker;
            status = tracker.getStatus();
        }
        REQUIRE_FALSE(status.contains("sat_current_range"));

        std::string page;
        REQUIRE_NOTHROW(page = autotrack_status_page(status, info));
        CHECK_THAT(page, ContainsSubstring("<p>Hardware: <span class=\"fakeinput\">Unit Hardware</span></p>"));
        CHECK_THAT(page, ContainsSubstring("<p>Started: <span class=\"fakeinput\">YES</span></p>"));
        CHECK_THAT(page, ContainsSubstring("<p>Sample rate: <span class=\"fakeinput\">2.400000</span> Msps</p>"));
        CHECK_THAT(page, ContainsSubstring("<p>Current object: <span class=\"fakeinput\">None</span></p>"));
        CHECK_THAT(page, ContainsSubstring("Range <span class=\"fakeinput\">N/A</span> km"));
        CHECK_THAT(page, ContainsSubstring("Azimuth <span class=\"fakeinput\">0.00</span>"));
        CHECK_THAT(page, ContainsSubstring("<img src=\"polarplot.jpeg?r=1234\""));
        CHECK_THAT(page, !ContainsSubstring("<h2>FFT</h2>"));
    }

    SECTION("a satellite tracked")
    {
        nlohmann::json status = {{"object_name", "UNIT POLAR"},
                                 {"sat_current_pos", {{"az", 12.345}, {"el", 6.789}}},
                                 {"sat_current_range", 1500.25},
                                 {"next_aos_time", 0.0},
                                 {"next_los_time", 0.0},
                                 {"next_event_in", 42.9},
                                 {"next_event_is_aos", true},
                                 {"rotator_engaged", true},
                                 {"rotator_tracking", false},
                                 {"rot_current_pos", {{"az", 1.0}, {"el", 2.0}}},
                                 {"rot_current_req_pos", {{"az", 3.0}, {"el", 4.0}}}};
        info.fft_enabled = true;

        std::string page = autotrack_status_page(status, info);
        CHECK_THAT(page, ContainsSubstring("<p>Current object: <span class=\"fakeinput\">UNIT POLAR</span></p>"));
        CHECK_THAT(page, ContainsSubstring("Azimuth <span class=\"fakeinput\">12.35</span>"));
        CHECK_THAT(page, ContainsSubstring("Elevation <span class=\"fakeinput\">6.79</span>"));
        CHECK_THAT(page, ContainsSubstring("Range <span class=\"fakeinput\">1500.25</span> km"));
        CHECK_THAT(page, ContainsSubstring("</span> (in <span class=\"fakeinput\">42</span> seconds)</p><p>Next LOS time"));
        CHECK_THAT(page, ContainsSubstring("<span class=\"fakeinput true\">engaged</span>"));
        CHECK_THAT(page, ContainsSubstring("<span class=\"fakeinput false\">not tracking</span>"));
        CHECK_THAT(page, ContainsSubstring("requested <span class=\"fakeinput\">3.00</span> °, actual <span class=\"fakeinput\">1.00</span>"));
        CHECK_THAT(page, ContainsSubstring("<h2>FFT</h2><img src=\"fft.jpeg?r=1234\""));
    }

    SECTION("an empty status")
    {
        std::string page;
        REQUIRE_NOTHROW(page = autotrack_status_page(nlohmann::json::object(), info));
        CHECK_THAT(page, ContainsSubstring("<p>Next AOS time: <span class=\"fakeinput\">N/A</span></p>"));
        CHECK_THAT(page, ContainsSubstring("(in <span class=\"fakeinput\">N/A</span> seconds)"));
        CHECK_THAT(page, ContainsSubstring("<span class=\"fakeinput false\">not engaged</span>"));
        CHECK_THAT(page, ContainsSubstring("Range <span class=\"fakeinput\">N/A</span> km"));
    }
}

#ifndef _WIN32
TEST_CASE("main_autotrack sets everything up and stops on its signal flag", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;
    autotrack_should_exit = true;

    std::string config = env.dir.file("autotrack.json");
    test_helpers::writeFile(config, env.settings().dump(4));

    CHECK(call(main_autotrack, {"satdump legacy", "autotrack", config}) == 0);

    INFO(env.log.dump());
    CHECK(env.log.contains("Using QTH 15.5", slog::LOG_TRACE));
    CHECK(env.log.contains("Setup Done!", slog::LOG_INFO));
    CHECK(env.log.contains("Signal Received. Stopping.", slog::LOG_WARN));
    CHECK(std::filesystem::is_directory(env.out));

    // Nothing is recorded or processed for an object without downlinks
    CHECK(std::filesystem::is_empty(env.out));
    CHECK_FALSE(env.log.contains("Start webserver"));
}

TEST_CASE("AutoTrackApp serves its status over HTTP", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;
    int port = test_helpers::closedPort();

    nlohmann::json settings = env.settings();
    settings["http_server"] = loopback(port);
    std::filesystem::create_directories(env.out);

    {
        AutoTrackApp app(settings, settings["parameters"], env.out);

        INFO(env.log.dump());
        CHECK(env.log.contains("Start webserver on " + loopback(port), slog::LOG_INFO));

        SECTION("/api is the status as JSON")
        {
            HttpResponse res = httpRequest(port, "/api");
            REQUIRE(res.ok);
            CHECK(res.hasHeader("Content-Type: application/json"));

            nlohmann::json status = nlohmann::json::parse(res.body);
            CHECK(status["frequency"] == 137100000);
            CHECK(status["object_tracker"]["object_name"] == "UNIT POLAR");
            CHECK(status["object_tracker"]["rotator_engaged"] == true);
            CHECK(status["object_tracker"]["rotator_tracking"] == true);

            // Only present while something is processed or recorded
            CHECK_FALSE(status.contains("live_pipeline"));
            CHECK_FALSE(status.contains("recording"));
            CHECK_FALSE(status.contains("vfos"));
        }

        SECTION("/ is a page that loads /status")
        {
            HttpResponse res = httpRequest(port, "/");
            REQUIRE(res.ok);
            CHECK(res.hasHeader("Content-Type: text/html"));
            CHECK_THAT(res.body, StartsWith("<!DOCTYPE html>"));
            CHECK_THAT(res.body, ContainsSubstring("<title>SatDump Status Page</title>"));
            CHECK_THAT(res.body, ContainsSubstring("var url = \"/status\";"));
        }

        SECTION("other pages do not exist")
        {
            HttpResponse res = httpRequest(port, "/unit_cli_no_such_page");
            REQUIRE(res.ok);
            CHECK(res.body == "Error 404");

            // /status is only matched exactly
            CHECK(httpRequest(port, "/status/").body == "Error 404");
        }

        SECTION("/polarplot.jpeg is a JPEG")
        {
            HttpResponse res = httpRequest(port, "/polarplot.jpeg");
            REQUIRE(res.ok);
            CHECK(res.hasHeader("Content-Type: image/jpeg"));
            REQUIRE(res.body.size() > 4);
            CHECK((uint8_t)res.body[0] == 0xFF);
            CHECK((uint8_t)res.body[1] == 0xD8);
            CHECK((uint8_t)res.body[res.body.size() - 2] == 0xFF);
            CHECK((uint8_t)res.body[res.body.size() - 1] == 0xD9);
        }

        SECTION("/status can be asked for before the elements are loaded")
        {
            // The tracker may not have the range of the satellite yet (#195)
            HttpResponse res = httpRequest(port, "/status");
            REQUIRE(res.ok);
            CHECK(res.status == 200);
            CHECK_THAT(res.body, ContainsSubstring("<p>Hardware: <span class=\"fakeinput\">File Source</span></p>"));
        }

        SECTION("/status is the body of the page")
        {
            // Wait for the range of the tracked satellite, which the tracker only has once its
            // thread has loaded the elements
            REQUIRE(test_helpers::waitUntil(
                [&]()
                {
                    nlohmann::json status = nlohmann::json::parse(httpRequest(port, "/api").body, nullptr, false);
                    return status.is_object() && status["object_tracker"].contains("sat_current_range");
                },
                test_helpers::kTimeout, std::chrono::milliseconds(10)));

            HttpResponse res = httpRequest(port, "/status");
            REQUIRE(res.ok);
            CHECK(res.hasHeader("Content-Type: text/html"));
            CHECK_THAT(res.body, ContainsSubstring("<p>Hardware: <span class=\"fakeinput\">File Source</span></p>"));
            CHECK_THAT(res.body, ContainsSubstring("<p>Started: <span class=\"fakeinput\">YES</span></p>"));
            CHECK_THAT(res.body, ContainsSubstring("<p>Sample rate: <span class=\"fakeinput\">0.048000</span> Msps</p>"));
            CHECK_THAT(res.body, ContainsSubstring("<p>Frequency: <span class=\"fakeinput\">137.100000</span> MHz</p>"));
            CHECK_THAT(res.body, ContainsSubstring("<p>Current object: <span class=\"fakeinput\">UNIT POLAR</span></p>"));
            CHECK_THAT(res.body, ContainsSubstring("<span class=\"fakeinput true\">engaged</span>"));
            CHECK_THAT(res.body, ContainsSubstring("<span class=\"fakeinput true\">tracking</span>"));
            CHECK_THAT(res.body, ContainsSubstring("<img src=\"polarplot.jpeg?r="));
            CHECK_THAT(res.body, ContainsSubstring("<h2>Schedule</h2><img src=\"schedule.jpeg?r="));
            CHECK_THAT(res.body, !ContainsSubstring("<h2>FFT</h2>"));
        }

        SECTION("/schedule.jpeg is a JPEG")
        {
            HttpResponse res = httpRequest(port, "/schedule.jpeg");
            REQUIRE(res.ok);
            CHECK(res.hasHeader("Content-Type: image/jpeg"));
            REQUIRE(res.body.size() > 4);
            CHECK((uint8_t)res.body[0] == 0xFF);
            CHECK((uint8_t)res.body[1] == 0xD8);
        }

        SECTION("the FFT is not served unless enabled")
        {
            // The handler exists, but its callback is the default empty one
            HttpResponse res = httpRequest(port, "/fft.jpeg");
            REQUIRE(res.ok);
            CHECK(res.body.empty());
            app.web_heartbeat();
        }
    }

    // Destroying the app stops the webserver
    CHECK_FALSE(portIsOpen(port));
}

TEST_CASE("AutoTrackApp sets its FFT up when enabled", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;
    int port = test_helpers::closedPort();

    nlohmann::json settings = env.settings();
    settings["http_server"] = loopback(port);
    settings["parameters"]["fft_enable"] = true;
    settings["parameters"]["fft_size"] = 1024;
    settings["parameters"]["fft_rate"] = 20;
    settings["parameters"]["fft_min"] = -100;
    settings["parameters"]["fft_max"] = 0;
    settings["parameters"]["fft_avgn"] = 5.0;
    std::filesystem::create_directories(env.out);

    {
        AutoTrackApp app(settings, settings["parameters"], env.out);

        INFO(env.log.dump());
        CHECK(env.log.contains("FFT GOOD!", slog::LOG_CRIT));
        // Set once in the constructor, and again when the source starts: 48000 / 20 samples per FFT
        CHECK(env.log.contains("FFT Rate 2400, Samplerate 48000, Final Size 1024, Skip 1376", slog::LOG_TRACE));

        // The FFT branch is only enabled by a request for the plot, so before one
        // the heartbeat has nothing to shut down
        app.web_heartbeat();
        CHECK_FALSE(env.log.contains("Enabling FFT"));

        // Drawing the plot used to write past the end of the image (#154)
        HttpResponse fft = httpRequest(port, "/fft.jpeg");
        REQUIRE(fft.ok);
        CHECK(fft.hasHeader("Content-Type: image/jpeg"));
        REQUIRE(fft.body.size() > 4);
        CHECK((uint8_t)fft.body[0] == 0xFF);
        CHECK((uint8_t)fft.body[1] == 0xD8);
        CHECK(env.log.contains("Enabling FFT", slog::LOG_TRACE));

        // It was just requested, so the heartbeat keeps it running
        app.web_heartbeat();
        CHECK_FALSE(env.log.contains("Shutting down FFT"));

        // The rest of the status is served as usual
        nlohmann::json status = nlohmann::json::parse(httpRequest(port, "/api").body);
        CHECK(status["frequency"] == 137100000);
    }

    CHECK_FALSE(portIsOpen(port));
}

TEST_CASE("AutoTrackApp leaves the source stopped when idle if asked to", "[cli][legacy][autotrack]")
{
    AutotrackEnv env;
    int port = test_helpers::closedPort();

    nlohmann::json settings = env.settings();
    settings["http_server"] = loopback(port);
    // With the source never started, its file is never opened: a missing one is not an error
    settings["parameters"]["file_path"] = env.dir.file("missing.cf32");
    std::filesystem::create_directories(env.out);

    SECTION("stop_sdr_when_idle")
    {
        settings["tracking"]["autotrack_cfg"] = {{"stop_sdr_when_idle", true}};
        AutoTrackApp app(settings, settings["parameters"], env.out);

        INFO(env.log.dump());
        CHECK_FALSE(env.log.contains("Invalid file path"));
        nlohmann::json status = nlohmann::json::parse(httpRequest(port, "/api").body);
        CHECK(status["frequency"] == 137100000);
    }

    SECTION("by default the source is started right away")
    {
        AutoTrackApp app(settings, settings["parameters"], env.out);

        // Starting fails on the missing file, which is logged and otherwise ignored
        INFO(env.log.dump());
        CHECK(env.log.contains("Invalid file path", slog::LOG_ERROR));
        CHECK(httpRequest(port, "/api").ok);
    }
}

namespace
{
    const int NORAD_GEO = 99002;

    // Geostationary satellite, with elements as of now
    satdump::KeplerData geoSatellite()
    {
        satdump::KeplerData k = polarSatellite();
        k.satellite_number = NORAD_GEO;
        k.name = "UNIT GEO";
        k.designator = "2020-002A";
        k.inclination = 0.05;
        k.eccentricity = 0.0001;
        k.mean_motion = 1.00273791;
        return k;
    }

    // Longitude in degrees of the point below the satellite right now
    double subSatelliteLongitude(const satdump::TLE &tle)
    {
        predict_orbital_elements_t *elements = predict_parse_tle(tle.line1.c_str(), tle.line2.c_str());
        predict_position pos;
        predict_orbit(elements, &pos, predict_to_julian_double((double)time(0)));
        predict_destroy_orbital_elements(elements);
        double lon = pos.longitude * 180.0 / M_PI;
        return lon > 180 ? lon - 360 : lon;
    }

    // Live module that throws as soon as it is started. It names an output file first, so that
    // the pass would be processed further if a failed pipeline were not skipped.
    class AutotrackFailingModule : public satdump::pipeline::ProcessingModule
    {
    public:
        AutotrackFailingModule(std::string in, std::string hint, nlohmann::json params) : ProcessingModule(in, hint, params) {}
        std::vector<satdump::pipeline::ModuleDataType> getInputTypes() { return {satdump::pipeline::DATA_DSP_STREAM}; }
        std::vector<satdump::pipeline::ModuleDataType> getOutputTypes() { return {satdump::pipeline::DATA_FILE}; }
        void process()
        {
            d_output_file = d_output_file_hint + ".soft";
            test_helpers::writeFile(d_output_file, "SOFT");
            throw std::runtime_error("unit_cli_autotrack_bad broke");
        }
        void drawUI(bool) {}
        std::string getIDM() { return "unit_cli_autotrack_bad"; }
    };

    // Tracks a geostationary satellite seen from the equator below it, so that its pass has
    // already begun: the scheduler then starts it at once. The live part of its pipeline is the
    // failing module, and unit_cli_autotrack_frames would process its output after the pass.
    struct FailingLiveEnv : AutotrackEnv
    {
        pipeline_test::ModuleRegistryGuard reg;
        pipeline_test::CallsGuard calls;
        int port = test_helpers::closedPort();

        FailingLiveEnv()
        {
            keplers.add(geoSatellite());
            satdump::db_keplers->all_ = {keplers.stored(NORAD_GEO)};

            satdump::pipeline::modules_registry.push_back({"unit_cli_autotrack_bad", nlohmann::json::object(),
                                                           [](std::string in, std::string hint, nlohmann::json params) -> std::shared_ptr<satdump::pipeline::ProcessingModule>
                                                           { return std::make_shared<AutotrackFailingModule>(in, hint, params); }});
            satdump::pipeline::modules_registry.push_back(pipeline_test::recordingEntry("unit_cli_autotrack_frames"));
            satdump::pipeline::Pipeline p;
            p.id = "unit_cli_autotrack_bad";
            p.name = "Unit CLI Autotrack Bad";
            p.live = true;
            p.steps = {{"baseband", "", {}, ""}, {"soft", "unit_cli_autotrack_bad", {}, ""}, {"frames", "unit_cli_autotrack_frames", {}, ""}};
            p.live_cfg.normal_live = {1};
            satdump::pipeline::pipelines.push_back(p);
        }

        nlohmann::json settings()
        {
            nlohmann::json s = AutotrackEnv::settings();
            s["qth"] = {{"lon", subSatelliteLongitude(keplers.stored(NORAD_GEO))}, {"lat", 0.0}, {"alt", 0}};
            s["tracked_objects"] = {{{"norad", NORAD_GEO}, {"frequency", 137100000}, {"live", true}, {"pipeline_name", "unit_cli_autotrack_bad"}}};
            s["finish_processing"] = true;
            s["http_server"] = loopback(port);
            return s;
        }
    };
} // namespace

// LivePipeline::stop() throws the error of a module that failed. AutoTrackApp stops its
// pipelines from its destructor, where an exception ends the program (std::terminate).
TEST_CASE("AutoTrackApp stops a live pipeline whose module failed", "[cli][legacy][autotrack]")
{
    FailingLiveEnv env;
    nlohmann::json settings = env.settings();
    std::filesystem::create_directories(env.out);
    std::string stop_error;
    // Status of a started pipeline: of the pipeline, or of its VFO
    std::function<bool(const nlohmann::json &)> started;
    std::string vfo = std::to_string(NORAD_GEO) + "_137100000_live";

    SECTION("single pipeline")
    {
        stop_error = "Error stopping pipeline : unit_cli_autotrack_bad broke";
        started = [](const nlohmann::json &status) { return status.contains("live_pipeline"); };
    }

    SECTION("multi mode, one VFO per downlink")
    {
        settings["tracking"]["autotrack_cfg"] = {{"multi_mode", true}};
        stop_error = "Error stopping VFO " + vfo + " : unit_cli_autotrack_bad broke";
        started = [vfo](const nlohmann::json &status) { return status.contains("vfos") && status["vfos"].contains(vfo) && status["vfos"][vfo].contains("live_pipeline"); };
    }

    {
        AutoTrackApp app(settings, settings["parameters"], env.out);

        // The scheduler starts the pass, and with it the pipeline, from its own thread. The
        // status lists the pipeline only once start_processing() / add_vfo_live() are done, as
        // it takes their mutex. Destroying the app before that would leave the pipeline running,
        // and the destructor would hang (#97).
        bool listed = test_helpers::waitUntil(
            [&]()
            {
                nlohmann::json status = nlohmann::json::parse(httpRequest(env.port, "/api").body, nullptr, false);
                return status.is_object() && started(status);
            },
            test_helpers::kTimeout, std::chrono::milliseconds(10));
        bool failed = test_helpers::waitUntil([&]() { return env.log.contains("Module unit_cli_autotrack_bad failed! unit_cli_autotrack_bad broke", slog::LOG_ERROR); });
        INFO(env.log.dump());
        REQUIRE(listed);
        REQUIRE(failed);
        CHECK(env.log.contains("AOS!!!!!!!!!!!!!! " + std::to_string(NORAD_GEO)));
    }

    // The destructor waits for the processing queued after the pass, so it would have run by now
    INFO(env.log.dump());
    CHECK(env.log.contains(stop_error, slog::LOG_ERROR));
    CHECK(pipeline_test::callsOf("process").empty());
}

// The scheduler thread logs the AOS just before it calls the AOS callback, which starts the
// pipeline or the VFO. The destructor used to stop the pipelines and VFOs while that callback
// could still be running: the pipeline it then started was never stopped, and the destructor
// hung for good in the destructor of the thread pool its modules run in (#97). It now stops the
// scheduler first, so the pass is either started and then stopped, or not started at all.
TEST_CASE("AutoTrackApp can be destroyed while a pass is being started", "[cli][legacy][autotrack]")
{
    bool multi_mode = false;
    SECTION("single pipeline") {}
    SECTION("multi mode, one VFO per downlink") { multi_mode = true; }

    for (int i = 0; i < 5; i++)
    {
        FailingLiveEnv env;
        nlohmann::json settings = env.settings();
        if (multi_mode)
            settings["tracking"]["autotrack_cfg"] = {{"multi_mode", true}};
        std::filesystem::create_directories(env.out);

        {
            AutoTrackApp app(settings, settings["parameters"], env.out);
            bool aos = test_helpers::waitUntil([&]() { return env.log.contains("AOS!!!!!!!!!!!!!! " + std::to_string(NORAD_GEO)); });
            INFO(env.log.dump());
            REQUIRE(aos);
        }

        // Whatever the callback started was stopped: no module thread is left running
        INFO(env.log.dump());
        CHECK(pipeline_test::callsOf("process").empty());
    }
}
#endif
