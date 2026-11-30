#include "splitter_vfo.h"

namespace dsp
{
    VFOSplitterBlock::VFOSplitterBlock(std::shared_ptr<dsp::stream<complex_t>> input)
        : Block(input)
    {
    }

    void VFOSplitterBlock::add_vfo(std::string id, double samplerate, double freq)
    {
        state_mutex.lock();
        if (outputs.count(id) == 0)
        {
            auto o = std::make_shared<dsp::stream<complex_t>>();
            outputs.insert({id, {o, false, std::make_shared<FreqShiftBlock>(o, samplerate, freq), samplerate, freq}});
            outputs[id].freq_shiter->start();
        }
        state_mutex.unlock();
    }

    void VFOSplitterBlock::del_vfo(std::string id)
    {
        state_mutex.lock();
        if (outputs.count(id) > 0)
        {
            outputs[id].freq_shiter->stop();
            outputs.erase(id);
        }
        state_mutex.unlock();
    }

    std::shared_ptr<dsp::stream<complex_t>> VFOSplitterBlock::get_vfo_output(std::string id)
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (outputs.count(id) > 0)
            return outputs[id].freq_shiter->output_stream;
        else
            return nullptr;
    }

    void VFOSplitterBlock::set_vfo_enabled(std::string id, bool enable)
    {
        state_mutex.lock();
        if (outputs.count(id) > 0)
            outputs[id].enabled = enable;
        state_mutex.unlock();
    }

    void VFOSplitterBlock::reset_vfo(std::string id)
    {
        state_mutex.lock();
        if (outputs.count(id) > 0)
        {
            // The frequency shifter reads the VFO stream, so it has to be
            // rebuilt on the new one. Its output stream is new as well.
            VfoCFG &cfg = outputs[id];
            cfg.freq_shiter->stop();
            cfg.output_stream = std::make_shared<dsp::stream<complex_t>>();
            cfg.freq_shiter = std::make_shared<FreqShiftBlock>(cfg.output_stream, cfg.samplerate, cfg.freq);
            cfg.freq_shiter->start();
            cfg.enabled = false;
        }
        state_mutex.unlock();
    }

    void VFOSplitterBlock::set_main_enabled(bool enable)
    {
        state_mutex.lock();
        enable_main = enable;
        state_mutex.unlock();
    }

    void VFOSplitterBlock::work()
    {
        int nsamples = input_stream->read();
        if (nsamples <= 0)
        {
            input_stream->flush();
            return;
        }

        state_mutex.lock();

        if (enable_main)
            memcpy(output_stream->writeBuf, input_stream->readBuf, nsamples * sizeof(complex_t));

        for (auto &o : outputs)
            if (o.second.enabled)
                memcpy(o.second.output_stream->writeBuf, input_stream->readBuf, nsamples * sizeof(complex_t));

        input_stream->flush();

        if (enable_main)
            output_stream->swap(nsamples);

        for (auto &o : outputs)
            if (o.second.enabled)
                o.second.output_stream->swap(nsamples);

        state_mutex.unlock();
    }
}