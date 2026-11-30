#pragma once

/**
 * @file writer_utils.h
 * @brief Helpers shared by the image writers, for formats that only store some
 * sample depths and channel layouts. Internal, not installed with the public headers.
 */

#include "core/exception.h"
#include <cstdint>
#include <string>

namespace satdump
{
    namespace image
    {
        /**
         * @brief Depth a file holding only 8- or 16-bit samples gets for an image.
         * @param depth image depth
         * @return 8 for depths up to 8, 16 above
         */
        inline int writer_file_depth(int depth) { return depth > 8 ? 16 : 8; }

        /**
         * @brief Scale a sample from one depth to another, the full range of one onto the full range of the other.
         * Image does not keep samples within its depth, so v is clamped to it first.
         * @param v sample value, at depth from
         * @param from depth of v
         * @param to depth to scale to
         * @return scaled sample
         */
        inline int writer_scale_sample(int v, int from, int to)
        {
            int maxv = (1 << from) - 1;
            if (v > maxv)
                v = maxv;
            else if (v < 0)
                v = 0;
            if (from == to)
                return v;
            if (from > to)
                return v >> (from - to);
            return (int)(((int64_t)v * ((1 << to) - 1)) / ((1 << from) - 1));
        }

        /**
         * @brief Throw if a writer cannot store this many channels.
         * @param channels image channel count
         * @param format name of the format, for the error
         * @param file file that was to be written, for the error
         */
        inline void writer_check_channels(int channels, std::string format, std::string file)
        {
            if (channels < 1 || channels > 4)
                throw satdump_exception("cannot save a " + std::to_string(channels) + "-channel image as " + format + ": " + file);
        }
    } // namespace image
} // namespace satdump
