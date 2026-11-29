#pragma once

/**
 * @file jpeg_utils.h
 * @brief Utilities specific to JPEG manipulation (from memory)
 */

#include "image.h"
#include <cstdint>
#include <vector>

namespace satdump
{
    namespace image
    {
        /**
         * @brief Decompress 8-bit JPEG Data from memory
         * @param data input buffer
         * @param length buffer size
         * @param ignore_errors if true, recover what can be recovered from
         * damaged data (used for satellites sending slightly malformed
         * JPEGs): bytes before the SOI marker and repeated SOI markers are
         * skipped, and on a fatal error the image decoded before it is
         * returned instead of an empty one (the lines not decoded are 0). A
         * progressive JPEG is decoded again after each scan for this, so an
         * error in a later scan keeps the image of the previous ones. A fatal
         * error before any line is decoded, such as a bad header, gives an
         * empty image either way. Recoverable problems, such as corrupt or
         * missing entropy-coded data, are decoded the same way in both modes
         * @return the image
         */
        Image decompress_jpeg(uint8_t *data, int length, bool ignore_errors = false);

        /**
         * @brief Decompress JPEG Data of any precision from memory, without
         * scaling the samples. Lossless JPEGs can have 2 to 16 bits of
         * precision, lossy ones 8 or 12. Lossy colour images are converted
         * to grayscale. Lossless colour images are not supported (libjpeg
         * cannot convert their colours) and give an empty image. Used by
         * decompress_jpeg and decompress_jpeg12.
         * @param data input buffer
         * @param length buffer size
         * @param ignore_errors if true, recover what can be recovered from
         * damaged data (used for satellites sending slightly malformed
         * JPEGs): bytes before the SOI marker and repeated SOI markers are
         * skipped, and on a fatal error the image decoded before it is
         * returned instead of an empty one (the lines not decoded are 0). A
         * progressive JPEG is decoded again after each scan for this, so an
         * error in a later scan keeps the image of the previous ones. A fatal
         * error before any line is decoded, such as a bad header, gives an
         * empty image either way. Recoverable problems, such as corrupt or
         * missing entropy-coded data, are decoded the same way in both modes
         * @param precision set to the data precision of the JPEG, 0 on error
         * @return a 16-bit image holding the decoded samples, empty on error
         */
        Image decompress_jpeg_samples(uint8_t *data, int length, bool ignore_errors, int &precision);

        /**
         * @brief Compress JPEG to memory
         * @param img the image to compress (8-bit)
         * @return vector containing the JPEG stream
         */
        std::vector<uint8_t> save_jpeg_mem(Image &img);

        // Decompress J2K Data from memory with OpenJP2
        // Image<uint16_t> decompress_j2k_openjp2(uint8_t *data, int length);
    } // namespace image
} // namespace satdump