// MmdCore - the BC7 block encoder of the SDK's squish-ccr with RC's settings (SquishCcr.cpp). Internal to MmdCore.
#pragma once

#include <cstdint>

namespace mmd
{
namespace detail
{

//! Sets squish's (global) colour weights; call before encoding from several threads. Idempotent.
void SquishPrepare();
//! 16 texels RGBA (row-major in the block, 4 bytes each) -> one 16-byte BC7 block. Pure function of the input; thread-safe.
void SquishEncodeBc7(const std::uint8_t rgba[64], std::uint8_t block[16]);
//! squish's own BC7 decoder (cross-check of the reference decoder in the tests).
void SquishDecodeBc7(const std::uint8_t block[16], std::uint8_t rgba[64]);

} // namespace detail
} // namespace mmd
