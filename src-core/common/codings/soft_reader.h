#pragma once

#include "pipeline/module.h"
#include <algorithm>

namespace satdump
{
    class SoftSymbolReader
    {
    private:
        std::istream &data_in;
        std::shared_ptr<dsp::RingBuffer<uint8_t>> &input_fifo;
        pipeline::ModuleDataType &input_data_type;
        bool convert_from_hard = false;

        // Starts at the end of the (still empty) buffer so the first read fills it
        int tmp_hard_buff_pos = 1024 * 8;
        // Number of valid bits in the buffer. Less than 1024 * 8 for a short last block of a file
        int tmp_hard_buff_bits = 1024 * 8;
        uint8_t *tmp_hard_buff;

        void readMore()
        {
            if (input_data_type == pipeline::DATA_FILE)
            {
                data_in.read((char *)tmp_hard_buff, 1024);
                tmp_hard_buff_bits = data_in.gcount() * 8;
                // A short last block sets EOF here, before its bits are handed out. Callers stop
                // on EOF, so clear it: the look-ahead in readSoftSymbols() sets it again once the
                // last of these bits is handed out.
                if (tmp_hard_buff_bits < 1024 * 8 && !data_in.bad())
                    data_in.clear();
            }
            else
            {
                input_fifo->read((uint8_t *)tmp_hard_buff, 1024);
                tmp_hard_buff_bits = 1024 * 8;
            }
            tmp_hard_buff_pos = 0;
        }

    public:
        SoftSymbolReader(std::istream &data_in, std::shared_ptr<dsp::RingBuffer<uint8_t>> &input_fifo, pipeline::ModuleDataType &input_data_type, const nlohmann::json &params)
            : data_in(data_in), input_fifo(input_fifo), input_data_type(input_data_type)
        {
            if (params.contains("hard_symbols"))
                convert_from_hard = params["hard_symbols"];

            if (convert_from_hard)
                tmp_hard_buff = new uint8_t[1024];
        }

        ~SoftSymbolReader()
        {
            if (convert_from_hard)
                delete[] tmp_hard_buff;
        }

        inline void readSoftSymbols(int8_t *buffer, int length)
        {
            if (convert_from_hard)
            {
                for (int i = 0; i < length; i++)
                {
                    if (tmp_hard_buff_pos == tmp_hard_buff_bits)
                    {
                        readMore();
                        if (tmp_hard_buff_bits == 0)
                        {
                            // Nothing left in the file: fill the rest with erasures
                            std::fill(buffer + i, buffer + length, 0);
                            break;
                        }
                    }
                    uint8_t bit = (tmp_hard_buff[tmp_hard_buff_pos / 8] >> (7 - (tmp_hard_buff_pos % 8))) & 1;
                    buffer[i] = bit ? 70 : -70;
                    tmp_hard_buff_pos++;
                }

                // Once every bit read so far has been handed out, look ahead so EOF is set
                // if the file has nothing more (see below). Not earlier, as the callers stop
                // on EOF and the bits still in the buffer would be lost.
                if (input_data_type == pipeline::DATA_FILE && tmp_hard_buff_pos == tmp_hard_buff_bits)
                    data_in.peek();
            }
            else
            {
                if (input_data_type == pipeline::DATA_FILE)
                {
                    data_in.read((char *)buffer, length);
                    // Look ahead so EOF is set right after the last byte is read. Callers loop
                    // on !eof(), so otherwise they would run once more, get nothing from the
                    // read and process the previous buffer a second time.
                    data_in.peek();
                }
                else
                    input_fifo->read((uint8_t *)buffer, length);
            }
        }
    };
} // namespace satdump