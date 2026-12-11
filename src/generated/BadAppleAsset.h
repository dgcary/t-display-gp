#pragma once

#include <cstddef>
#include <cstdint>

#include "BadApplePlayback.h"

namespace BadAppleAsset {
extern const uint8_t FIRST_FRAME[BadApplePlayback::FRAME_BYTES];
extern const uint32_t DELTA_OFFSETS[BadApplePlayback::FRAME_COUNT];
extern const uint8_t DELTA_DATA[];
extern const size_t DELTA_DATA_SIZE;
}  // namespace BadAppleAsset
