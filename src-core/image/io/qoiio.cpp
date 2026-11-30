#include "../io.h"
#include "writer_utils.h"
#include <cerrno>
#include <cstring>
#define QOI_IMPLEMENTATION 1
#include "core/exception.h"
#include "libs/qoi.h"
#include "logger.h"
#include <filesystem>
#include <fstream>

namespace satdump
{
    namespace image
    {
        void save_qoi(Image &img, std::string file)
        {
            auto d_depth = img.depth();
            auto d_channels = img.channels();
            auto d_height = img.height();
            auto d_width = img.width();

            if (img.size() == 0 || d_height == 0) // Make sure we aren't just gonna crash
            {
                logger->trace("Tried to save empty QOI!");
                return;
            }

            writer_check_channels(d_channels, "QOI", file);

            // QOI only stores RGB or RGBA: gray is written as RGB, gray+alpha as RGBA
            int final_channels = (d_channels == 2 || d_channels == 4) ? 4 : 3;

            uint8_t *qoi_buffer = new uint8_t[d_width * d_height * final_channels];

            if (d_channels == 1)
            {
                for (size_t i = 0; i < d_width * d_height; i++)
                    for (int c = 0; c < final_channels; c++)
                        qoi_buffer[i * final_channels + c] = writer_scale_sample(img.get(i), d_depth, 8);
            }
            else if (d_channels == 2)
            {
                for (size_t i = 0; i < d_width * d_height; i++)
                {
                    uint8_t gray = writer_scale_sample(img.get(0, i), d_depth, 8);
                    qoi_buffer[i * final_channels + 0] = gray;
                    qoi_buffer[i * final_channels + 1] = gray;
                    qoi_buffer[i * final_channels + 2] = gray;
                    qoi_buffer[i * final_channels + 3] = writer_scale_sample(img.get(1, i), d_depth, 8);
                }
            }
            else
            {
                for (size_t i = 0; i < d_width * d_height; i++)
                    for (int c = 0; c < final_channels; c++)
                        qoi_buffer[i * final_channels + c] = writer_scale_sample(img.get(c, i), d_depth, 8);
            }

            qoi_desc desc;
            desc.width = d_width;
            desc.height = d_height;
            desc.channels = final_channels;
            desc.colorspace = QOI_LINEAR;
            int qoi_size = 0;
            void *encoded = qoi_encode(qoi_buffer, &desc, &qoi_size);
            delete[] qoi_buffer;
            if (!encoded)
                throw satdump_exception("cannot encode " + file);

            // Written here rather than with qoi_write(), so that a failed write is seen
            std::ofstream fileo(file, std::ios::binary);
            if (!fileo)
            {
                QOI_FREE(encoded);
                throw satdump_exception("cannot open " + file + ": " + strerror(errno));
            }
            fileo.write((char *)encoded, qoi_size);
            QOI_FREE(encoded);

            // Custom marker for single-channel files
            if (d_channels == 1)
            {
                uint8_t v = 0xAA;
                fileo.write((char *)&v, 1);
            }

            fileo.close();
            if (!fileo)
                throw satdump_exception("cannot write " + file + ": " + strerror(errno));
        }

        void load_qoi(Image &img, std::string file)
        {
            if (!std::filesystem::exists(file))
                return;

            // Custom marker for single-channel files
            bool is_single_channel = false;
            {
                FILE *fin = fopen(file.c_str(), "r");
                if (fin != nullptr)
                {
                    fseek(fin, -1, SEEK_END);
                    uint8_t lastByte;
                    if (fread(&lastByte, 1, 1, fin) != 0)
                    {
                        fclose(fin);
                        is_single_channel = lastByte == 0xAA;
                        // logger->info("TRAILER");
                    }
                }
            }

            // logger->critical("isSingle %d", (int)is_single_channel);

            qoi_desc desc;
            uint8_t *qoi_buffer = (uint8_t *)qoi_read(file.c_str(), &desc, 4);

            int d_channels = is_single_channel ? 1 : (desc.channels == 3 ? 3 : 4);
            size_t d_width = desc.width;
            size_t d_height = desc.height;
            int d_depth = 8;

            img.init(d_depth, d_width, d_height, d_channels);

            if (d_channels == 1)
            {
                for (size_t i = 0; i < d_width * d_height; i++)
                    img.set(i, qoi_buffer[i * 4 + 0]);
            }
            else if (d_channels >= 3)
            {
                for (size_t i = 0; i < d_width * d_height; i++)
                    for (int c = 0; c < d_channels; c++)
                        img.set(c, i, qoi_buffer[i * 4 + c]);
            }

            if (qoi_buffer != nullptr)
                QOI_FREE(qoi_buffer);
        }
    } // namespace image
} // namespace satdump