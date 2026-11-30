#include "common/cli_utils.h"
#include "common/dsp/fft/fft_pan.h"
#include "common/dsp/io/file_sink.h"
#include "common/dsp/path/splitter.h"
#include "common/dsp/resamp/smart_resampler.h"
#include "common/dsp_source_sink/dsp_sample_source.h"
#include "init.h"
#include "live.h"
#include "logger.h"
#include "webserver.h"
#include <algorithm>
#include <mutex>
#include <optional>
#include <signal.h>

// Catch CTRL+C to exit live properly!
bool rec_should_exit = false;
void sig_handler_rec(int signo)
{
    if (signo == SIGINT || signo == SIGTERM)
        rec_should_exit = true;
}

int main_record(int argc, char *argv[])
{
    if (argc < 5) // Check overall command
    {
        logger->error("Usage : %s record [output_baseband (without extension!)] [additional options as required]", argv[0]);
        logger->error("Extra options (examples. Any parameter used in sources can be used here) :");
        logger->error(" --samplerate [baseband_samplerate] --baseband_format [cf32/cs32/cs16/cs8/wav/ziq] --dc_block --iq_swap");
        logger->error(" --source [airspy/rtlsdr/etc] --gain 20 --bias");
        logger->error("As well as --timeout in seconds");
        logger->error("Sample command :");
        logger->error("./satdump record baseband_name --source airspy --samplerate 6e6 --frequency 1701.3e6 --general_gain 18 --bias --timeout 780");
        return 1;
    }

    std::string output_file = argv[2];

    // Parse flags
    nlohmann::json parameters = parse_common_flags(argc - 3, &argv[3], {{"source_id", typeid(std::string)}});

    uint64_t samplerate;
    uint64_t frequency;
    uint64_t timeout;
    std::string handler_id;
    std::string hdl_dev_id;
    double decimation = 1;
    int fft_size = 0;
    int fft_rate = 30;
    std::optional<float> fft_avgn;
    std::string http_addr;

    // Everything is parsed before anything is created or started, as nothing would stop it on return
    try
    {
        samplerate = parameters["samplerate"].get<uint64_t>();
        frequency = parameters["frequency"].get<uint64_t>();
        timeout = parameters.contains("timeout") ? parameters["timeout"].get<uint64_t>() : 0;
        handler_id = parameters["source"].get<std::string>();
        if (parameters.contains("decimation"))
            decimation = parameters["decimation"].get<int>();
        if (parameters.contains("source_id"))
            hdl_dev_id = parameters["source_id"].get<std::string>();
        if (parameters.contains("fft_enable"))
        {
            fft_size = parameters.contains("fft_size") ? parameters["fft_size"].get<int>() : 512;
            fft_rate = parameters.contains("fft_rate") ? parameters["fft_rate"].get<int>() : 30;
            if (parameters.contains("fft_avgn"))
                fft_avgn = parameters["fft_avgn"].get<float>();
        }
        if (parameters.contains("http_server"))
            http_addr = parameters["http_server"].get<std::string>();
    }
    catch (std::exception &e)
    {
        logger->error("Error parsing arguments! %s", e.what());
        return 1;
    }

    if (!parameters.contains("baseband_format"))
    {
        logger->error("baseband_format flag is required!");
        return 1;
    }

    dsp::BasebandType baseband_type;
    try
    {
        baseband_type = parameters["baseband_format"].get<std::string>();
    }
    catch (std::exception &e)
    {
        logger->error("Invalid baseband_format! %s", e.what());
        return 1;
    }

#if defined(BUILD_ZIQ) || defined(BUILD_ZIQ2)
    try
    {
        if (parameters.contains("ziq_depth"))
            baseband_type.ziq_depth = parameters["ziq_depth"].get<int>();
    }
    catch (std::exception &e)
    {
        logger->error("Invalid ziq_depth! %s", e.what());
        return 1;
    }
#endif

    // The file sink has no writer for cu8, it would only create an empty file
    if (baseband_type == dsp::CU_8)
    {
        logger->error("Invalid baseband_format! cu8 can not be recorded");
        return 1;
    }

#ifdef BUILD_ZIQ
    // The ZIQ writer only writes 8, 16 or 32 bit samples, and nothing for any other depth
    if (baseband_type == dsp::ZIQ && baseband_type.ziq_depth != 8 && baseband_type.ziq_depth != 16 && baseband_type.ziq_depth != 32)
    {
        logger->error("Invalid ziq_depth %d! It must be 8, 16 or 32", baseband_type.ziq_depth);
        return 1;
    }
#endif

    // Get the sources of the requested type
    dsp::registerAllSources();
    std::vector<dsp::SourceDescriptor> source_tr = dsp::getAvailableSourcesOfType(handler_id);
    dsp::SourceDescriptor selected_src;

    // Try to find it and check it's usable
    bool src_found = false;
    for (dsp::SourceDescriptor src : source_tr)
    {
        logger->debug("Device %s", src.name.c_str());
        if (handler_id == src.source_type)
        {
            if (parameters.contains("source_id"))
            {
                if (hdl_dev_id == src.unique_id)
                {
                    selected_src = src;
                    src_found = true;
                }
            }
            else
            {
                selected_src = src;
                src_found = true;
            }
        }
    }

    if (!src_found)
    {
        logger->error("Could not find a handler for source type : %s!", handler_id.c_str());
        return 1;
    }

    // Init source
    std::shared_ptr<dsp::DSPSampleSource> source_ptr = getSourceFromDescriptor(selected_src);
    source_ptr->open();
    source_ptr->set_frequency(frequency);
    source_ptr->set_samplerate(samplerate);
    source_ptr->set_settings(parameters);

    std::unique_ptr<dsp::SmartResamplerBlock<complex_t>> decim;
    std::unique_ptr<dsp::SplitterBlock> splitter;
    // The FFT block writes its output on its own thread, so /api reads this copy
    std::mutex fft_values_mtx;
    std::vector<float> fft_values;
    std::unique_ptr<dsp::FFTPanBlock> fft;
    bool webserver_already_set = false;

    // Attempt to start the source
    try
    {
        source_ptr->start();
    }
    catch (std::exception &e)
    {
        logger->error("Fatal error starting device : %s", e.what());
        return 1;
    }

    // Decimation if requested
    if (decimation > 1)
    {
        decim = std::make_unique<dsp::SmartResamplerBlock<complex_t>>(source_ptr->output_stream, 1, decimation);
        decim->start();
        logger->info("Setting up resampler...");
    }

    // Optional FFT
    std::shared_ptr<dsp::stream<complex_t>> final_stream = decimation > 1 ? decim->output_stream : source_ptr->output_stream;

    if (parameters.contains("fft_enable"))
    {
        splitter = std::make_unique<dsp::SplitterBlock>(source_ptr->output_stream);
        splitter->add_output("fft");
        splitter->set_enabled("fft", true);
        final_stream = splitter->output_stream;
        fft = std::make_unique<dsp::FFTPanBlock>(splitter->get_output("fft"));
        fft->set_fft_settings(fft_size, samplerate / decimation, fft_rate);
        if (fft_avgn)
            fft->avg_num = *fft_avgn;
        fft_values.resize(fft_size, 0);
        fft->on_fft = [&fft_values_mtx, &fft_values](float *v)
        {
            std::lock_guard<std::mutex> lock(fft_values_mtx);
            std::copy(v, v + fft_values.size(), fft_values.begin());
        };
        splitter->start();
        fft->start();
    }

    // Setup file sink
    std::shared_ptr<dsp::FileSinkBlock> file_sink = std::make_shared<dsp::FileSinkBlock>(final_stream);

    if (parameters.contains("fft_enable"))
    {
        webserver::handle_callback = [&file_sink, &fft_values_mtx, &fft_values]()
        {
            nlohmann::json stats;
            stats["written"] = file_sink->get_written();
            stats["written_raw"] = file_sink->get_written_raw();
            {
                std::lock_guard<std::mutex> lock(fft_values_mtx);
                stats["fft_values"] = fft_values;
            }
            return stats.dump(4);
        };

        webserver_already_set = true;
    }

#if defined(BUILD_ZIQ) || defined(BUILD_ZIQ2)
    if (parameters["baseband_format"].get<std::string>() == "ziq")
        logger->info("Using ZIQ Depth %d", baseband_type.ziq_depth);
#endif

    // Create output dir, only once the source runs so that a failure leaves nothing behind
    if (std::filesystem::path(output_file).has_parent_path())
        if (!std::filesystem::exists(std::filesystem::path(output_file).parent_path().string()))
            std::filesystem::create_directories(std::filesystem::path(output_file).parent_path().string());

    file_sink->set_output_sample_type(baseband_type);
    file_sink->start();
    file_sink->start_recording(output_file, samplerate / decimation);

    // If requested, boot up webserver
    if (parameters.contains("http_server"))
    {
        if (!webserver_already_set)
            webserver::handle_callback = [&file_sink]()
            {
                nlohmann::json stats;
                stats["written"] = file_sink->get_written();
                stats["written_raw"] = file_sink->get_written_raw();
                return stats.dump(4);
            };
        logger->info("Start webserver on %s", http_addr.c_str());
        webserver::start(http_addr);
    }

    // Attach signal
    signal(SIGINT, sig_handler_rec);
    signal(SIGTERM, sig_handler_rec);

    // Now, we wait
    bool source_ended = false; // The recording ended because the source stopped delivering samples
    uint64_t start_time = time(0);
    while (1)
    {
        uint64_t elapsed_time = time(0) - start_time;

        if (timeout > 0)
        {
            if (elapsed_time >= timeout)
            {
                logger->warn("Timeout is over! (%llus >= %llus) Stopping.", (unsigned long long)elapsed_time, (unsigned long long)timeout);
                break;
            }
        }

        if (rec_should_exit)
        {
            logger->warn("Signal Received. Stopping.");
            break;
        }

        if (source_ptr->has_ended())
        {
            logger->error("The source stopped delivering samples. Stopping.");
            source_ended = true;
            break;
        }

        if (int(elapsed_time) % 2 == 0)
        {
            if (parameters["baseband_format"].get<std::string>() == "ziq")
                logger->info("Wrote %d MB, raw %d MB", int(file_sink->get_written() / 1e6), int(file_sink->get_written_raw() / 1e6));
            else
                logger->info("Wrote %d MB", int(file_sink->get_written() / 1e6));
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // Stop recording
    file_sink->stop_recording();

    // Stop cleanly
    source_ptr->stop();
    if (decimation > 1)
        decim->stop();
    if (parameters.contains("fft_enable"))
    {
        splitter->stop();
        fft->stop();
    }
    file_sink->stop();

    if (parameters.contains("http_server"))
        webserver::stop();

    return source_ended ? 1 : 0;
}
