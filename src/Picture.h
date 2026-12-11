// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// What the camera sees, as a JPEG of at most maxSize bytes: the file given with --picture, or a test
// pattern with a moving square. Zoom is 1 or more. Empty if it doesn't fit.
std::vector<uint8_t> EncodePicture(int width, int height, uint32_t frame, double zoom, size_t maxSize);
