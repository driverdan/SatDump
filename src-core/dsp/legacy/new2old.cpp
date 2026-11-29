#include "new2old.h"
#include "dsp/block_helpers.h"
#include "logger.h"
#include <algorithm>
#include <cstring>

namespace satdump
{
    namespace ndsp
    {
        template <typename T>
        New2OldBlock<T>::New2OldBlock()
            : Block("new2old_" + getShortTypeName<T>(), //
                    {{"out", getTypeSampleType<T>()}}, {})
        {
        }

        template <typename T>
        New2OldBlock<T>::~New2OldBlock()
        {
        }

        template <typename T>
        bool New2OldBlock<T>::work()
        {
            DSPBuffer iblk = inputs[0].fifo->wait_dequeue();

            if (iblk.isTerminator())
            {
                inputs[0].fifo->free(iblk);
                return true;
            }

            // The legacy stream buffers only hold getBufferSize() samples, larger
            // input buffers are forwarded in several chunks
            const int buffer_size = old_stream->getBufferSize();
            if (buffer_size <= 0)
            {
                logger->error("New2OldBlock: legacy stream buffer size is %d, dropping %d samples", buffer_size, (int)iblk.size);
                inputs[0].fifo->free(iblk);
                return false;
            }

            const uint32_t max_chunk = buffer_size;
            for (uint32_t off = 0; off < iblk.size;)
            {
                uint32_t n = std::min<uint32_t>(iblk.size - off, max_chunk);
                memcpy(old_stream->writeBuf, iblk.getSamples<T>() + off, n * sizeof(T));
                if (!old_stream->swap(n))
                    break;
                off += n;
            }

            inputs[0].fifo->free(iblk);

            return false;
        }

        template class New2OldBlock<complex_t>;
        template class New2OldBlock<float>;
        template class New2OldBlock<int16_t>;
        template class New2OldBlock<int8_t>;
        template class New2OldBlock<uint8_t>;
    } // namespace ndsp
} // namespace satdump