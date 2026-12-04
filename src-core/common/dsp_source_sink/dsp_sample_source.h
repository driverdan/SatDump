#pragma once

#include "common/dsp/complex.h"
#include "nlohmann/json.hpp"
#include "common/dsp/buffer.h"
#include <atomic>
#include <functional>
#include <memory>
#include "nlohmann/json_utils.h"
#include "format_notated.h"
#include "core/exception.h"

namespace dsp
{
    struct SourceDescriptor
    {
        std::string source_type;
        std::string name;
        std::string unique_id;

        bool remote_ok = true;

        NLOHMANN_DEFINE_TYPE_INTRUSIVE(SourceDescriptor,
                                       source_type, name, unique_id)
    };

    class DSPSampleSource
    {
    public:
        std::shared_ptr<dsp::stream<complex_t>> output_stream;
        nlohmann::json d_settings;
        // Atomic as it is set and read from other threads than the one running the source
        // (eg, the autotrack scheduler and its web API)
        std::atomic<uint64_t> d_frequency{0};
        std::string d_sdr_id;

    protected:
        // Set by a source that stopped delivering samples for good while started, see has_ended()
        std::atomic<bool> d_ended{false};

        inline int calculate_buffer_size_from_samplerate(int samplerate, int buffer_per_sec = 60, int blocksize = 512)
        {
            return std::min<int>(ceil((double)samplerate / double(buffer_per_sec * blocksize)) * blocksize, dsp::STREAM_BUFFER_SIZE);
        }

    public:
        virtual void open() = 0;                                                              // Open the device, source, etc, but don't start the stream yet
        virtual void start() // Start streaming samples
        {
            d_ended = false;
            output_stream = std::make_shared<dsp::stream<complex_t>>();
        }
        virtual void stop() = 0;                                                              // Stop streaming samples
        virtual void close() = 0;                                                             // Close the device, source etc

        // True once the source, while started, stopped delivering samples and will not deliver
        // any again until it is stopped and started again (eg, its connection was lost and could
        // not be recovered). The output stream is left as it is: its readers would otherwise
        // spin on read() returning -1, so callers waiting on the source poll this instead.
        virtual bool has_ended() { return d_ended; }

        virtual void drawControlUI() = 0; // Draw the source control UI, eg, gain settings etc

        virtual void set_settings(nlohmann::json settings) { d_settings = settings; }
        virtual nlohmann::json get_settings() { return d_settings; }

        virtual void set_frequency(uint64_t frequency) { d_frequency = frequency; }
        virtual uint64_t get_frequency() { return d_frequency; }

        virtual void set_samplerate(uint64_t samplerate) = 0; // This should set the samplerate of the device
        virtual uint64_t get_samplerate() = 0;                // This should return the current samplerate of the device

        DSPSampleSource(SourceDescriptor source)
        {
            d_sdr_id = source.unique_id;
        }

    public:
        static std::string getID();
        static std::shared_ptr<DSPSampleSource> getInstance(SourceDescriptor source);
        static std::vector<SourceDescriptor> getAvailableSources();
    };

    struct RegisteredSource
    {
        std::function<std::shared_ptr<DSPSampleSource>(SourceDescriptor)> getInstance;
        std::function<std::vector<SourceDescriptor>()> getSources;
    };

    struct RegisterDSPSampleSourcesEvent
    {
        std::map<std::string, RegisteredSource> &dsp_sources_registry;
    };

    SATDUMP_DLL extern std::map<std::string, RegisteredSource> dsp_sources_registry;
    void registerAllSources();
    std::vector<SourceDescriptor> getAllAvailableSources(bool remote = false);
    // Only lists the sources of one type, so that the others (hardware, network discovery...) are not probed
    std::vector<SourceDescriptor> getAvailableSourcesOfType(std::string type);
    std::shared_ptr<DSPSampleSource> getSourceFromDescriptor(SourceDescriptor descriptor);
}