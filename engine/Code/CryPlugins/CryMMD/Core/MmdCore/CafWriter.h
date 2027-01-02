// MmdCore - writes a compiled CRYENGINE 5.7 animation (.caf, chunk file 0x746) losslessly.
//
// Chunks: MotionParameters 0x0925, Timing 0x0919 (30 fps, start 0) and one Controller 0x0832 per
// track with the lossless storage formats: rotation eNoCompressQuat (16 B),
// position eNoCompressVec3 (12 B, metres), key times eUINT16 (frame number). A track is either dense
// (one key per frame 0..lastFrame) or constant (one key at frame 0: the engine holds a single key for
// the whole clip). Each value / time array is padded to 4 bytes except the last array of the chunk,
// as RC writes it.
#pragma once

#include "Diagnostics.h"
#include "Math.h"

#include <cstdint>
#include <vector>

namespace mmd
{

struct CafTrack
{
	std::uint32_t     controllerId = 0;
	std::vector<Quat> rotation; //!< 1 (constant) or lastFrame + 1 keys; empty is not allowed
	std::vector<Vec3> position; //!< 1 (constant) or lastFrame + 1 keys (metres); empty = no position channel
};

struct CafOptions
{
	bool loop = false; //!< CA_ASSET_CYCLE in MotionParameters
};

//! Validates key counts (max 65535 keys, frames <= 65535) and builds the file.
Expected<std::vector<std::uint8_t>> WriteCafFile(const std::vector<CafTrack>& tracks, int lastFrame, const CafOptions& options);

//! Collapses a dense channel to one key when every key is bit-identical to the first.
template<class T>
bool CollapseIfConstant(std::vector<T>& keys);

} // namespace mmd
