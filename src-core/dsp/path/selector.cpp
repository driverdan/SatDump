#include "selector.h"
#include "dsp/block_helpers.h"
#include <cstdint>
#include <memory>
#include <mutex>

namespace satdump
{
    namespace ndsp
    {
        template <typename T>
        SelectorBlock<T>::SelectorBlock() : Block("selector_" + getShortTypeName<T>() + getShortTypeName<T>(), {{"in1", getTypeSampleType<T>()}}, {{"out1", getTypeSampleType<T>()}})
        {
            input_linked.assign(inputs.size(), false);
        }

        template <typename T>
        SelectorBlock<T>::~SelectorBlock()
        {
        }

        template <typename T>
        void SelectorBlock<T>::handle_buffer(DSPStream &fifo, DSPBuffer &iblk, int i, bool active)
        {
            if (iblk.isTerminator())
            {
                input_ended[i] = true;
                input_propagates[i] = iblk.terminatorShouldPropagate();
            }
            else if (active && !output_ended)
            {
                DSPBuffer oblk = outputs[0].fifo->newBufferSamples(iblk.max_size, sizeof(T));
                memcpy(oblk.getSamples<T>(), iblk.getSamples<T>(), iblk.size * sizeof(T));
                oblk.size = iblk.size;
                outputs[0].fifo->wait_enqueue(oblk);
            }

            fifo.free(iblk);
        }

        template <typename T>
        void SelectorBlock<T>::end_output(bool propagate)
        {
            if (propagate)
                outputs[0].fifo->wait_enqueue(outputs[0].fifo->newBufferTerminator());
            output_ended = true;
        }

        template <typename T>
        bool SelectorBlock<T>::work()
        {
            // in_mtx is only held to read the configuration, never while waiting on a stream,
            // so that set_cfg() (eg, changing the active input) never waits for the output
            std::vector<std::shared_ptr<DSPStream>> fifos;
            std::vector<bool> linked;
            int active;
            {
                std::scoped_lock l(in_mtx);
                for (auto &i : inputs)
                    fifos.push_back(i.fifo);
                linked = input_linked;
                active = active_id;
            }

            const int n = fifos.size();
            if (active < 0 || active >= n)
                active = -1;
            if ((int)input_ended.size() != n)
            {
                input_ended.assign(n, false);
                input_propagates.assign(n, false);
            }

            // The output ends with the active input, without waiting for the others
            if (!output_ended && active != -1 && input_ended[active])
                end_output(input_propagates[active]);

            // Asked to stop now : once the output ended, the other inputs are not waited for
            if (output_ended && work_should_exit)
                return true;

            // Wait on the active input or, once it ended, on any other linked input that did not.
            // The block only ends once all of them ended, so that it keeps draining them : an
            // upstream block could otherwise wait forever for room in its stream to send its
            // terminator, and never stop. Inputs nothing was linked to are not waited for, as
            // nothing would ever end them
            int wait_id = -1;
            for (int i = -1; i < n && wait_id == -1; i++)
            {
                int c = i == -1 ? active : i;
                if (c != -1 && linked[c] && fifos[c] && !input_ended[c])
                    wait_id = c;
            }

            if (wait_id == -1)
            {
                // Every linked input ended. If the active one was not linked, the output was not
                // ended yet : it gets a terminator if any input sent a propagating one
                if (!output_ended)
                {
                    bool propagate = n == 0;
                    for (int i = 0; i < n; i++)
                        propagate = propagate || (input_ended[i] && input_propagates[i]);
                    end_output(propagate);
                }
                return true;
            }

            // Bounded, so that a change of the active input, and data on the other inputs, are
            // picked up while this one stays idle
            DSPBuffer iblk;
            if (fifos[wait_id]->wait_dequeue_timed(iblk, 1000))
                handle_buffer(*fifos[wait_id], iblk, wait_id, wait_id == active);

            // Drain the other inputs, dropping their data unless active. At most one stream's
            // worth each time, so that a busy inactive input cannot hold up the active one
            for (int i = 0; i < n; i++)
            {
                if (i == wait_id || !fifos[i])
                    continue;
                size_t max = fifos[i]->max_capacity();
                for (size_t k = 0; k < max && !input_ended[i] && fifos[i]->try_dequeue(iblk); k++)
                    handle_buffer(*fifos[i], iblk, i, i == active);
            }

            return false;
        }

        template class SelectorBlock<complex_t>;
        template class SelectorBlock<float>;
        template class SelectorBlock<int16_t>;
        template class SelectorBlock<int8_t>;
        template class SelectorBlock<uint8_t>;
    } // namespace ndsp
} // namespace satdump
