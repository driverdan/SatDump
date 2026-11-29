#pragma once

/**
 * @file jpeg12_utils.h
 * @brief Utilities specific to 12-bit JPEG manipulation (from memory)
 */

#include "image.h"
#include <cstdint>

namespace satdump
{
    namespace image
    {
        /**
         * @brief Decompress 12-bit JPEG Data from memory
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
        Image decompress_jpeg12(uint8_t *data, int length, bool ignore_errors = false);
    } // namespace image
} // namespace satdump