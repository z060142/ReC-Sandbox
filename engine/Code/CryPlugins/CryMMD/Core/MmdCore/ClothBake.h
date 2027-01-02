// MmdCore - drape bake of a VCloth part.
//
// The engine's own VCloth simulation settles the part on the body (MMD Tool > Drape..., bind pose); its particle positions are
// read back (IAttachment::GetVClothParticles) and written as a capture file. The converter turns the capture into per-PMX-vertex
// offsets (<name>.drape.json next to <name>.physics.json) and, on every later conversion, moves those PMX vertices before the
// skins are built: the render skin, the sim skin (rest lengths, bend angles) and every other skin that shares a vertex then carry
// the settled shape as their bind shape. Deleting the file restores the authored shape. Nothing here knows a model or a part name.
//
// Render vertices follow the particles through the engine's own render -> sim mapping (CharacterManager.cpp
// WrapRenderVertexToSimMesh at load, CClothPiece::SkinByTriangle per frame): the bake moves each render vertex by the change of
// its wrapped point, so it lands where the engine drew it in the preview.
#pragma once

#include "Character.h"
#include "CoordSpace.h"
#include "Diagnostics.h"
#include "Pmx.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mmd
{

//! One moved PMX vertex: offset from the authored (PMX) position, PMX units.
struct DrapeVertexOffset
{
	std::uint32_t vertex = 0;
	Vec3          offset;
};

//! <name>.drape.json
struct DrapeFile
{
	static constexpr int kVersion = 1;
	std::uint32_t pmxVertices = 0;        //!< vertex count of the PMX the offsets belong to
	std::uint64_t fingerprint = 0;        //!< DrapeFingerprint of the authored PMX for these vertices
	std::vector<std::string> parts;       //!< VCloth attachments the offsets came from (information)
	std::vector<std::pair<std::string, double>> settings; //!< the preview's settings (information)
	std::vector<std::pair<std::string, double>> stats;    //!< bake statistics (information)
	std::vector<DrapeVertexOffset> offsets; //!< sorted by vertex, unique
};

Expected<DrapeFile> ParseDrapeFile(const std::string& text);
std::string         DrapeFileJson(const DrapeFile& file);

//! FNV-1a over the vertex count and the authored positions / normals of the listed vertices: a changed PMX is not draped with
//! offsets made for another shape.
std::uint64_t DrapeFingerprint(const PmxModel& authored, const std::vector<DrapeVertexOffset>& offsets);

//! Moves the listed vertices (position += offset) and turns their normals by the rotation that takes the vertex's area-weighted
//! face normal before the move to the one after it (keeps the authored shading detail). False with the reason (nothing changed)
//! when the file does not belong to this PMX.
bool ApplyDrape(PmxModel& model, const DrapeFile& file, std::string& why, float* pMaxMove = nullptr);

//! The engine's render -> sim mapping (iMap: the nearest particle within 1 mm (iTri -1), else the corner of iTri nearest to the
//! vertex; s, t: barycentric on that corner's edges; h: height along the triangle normal).
struct ClothWrapEntry
{
	int   iMap = -1;
	int   iTri = -1;
	float s = 0.0f, t = 0.0f, h = 0.0f;
};
std::vector<ClothWrapEntry> WrapToSimMesh(const std::vector<Vec3>& render, const std::vector<Vec3>& sim, const std::vector<std::uint32_t>& simIndices);
//! Positions of wrapped vertices on a sim mesh shape as the engine draws them (CClothPiece::SkinByTriangle: interpolated
//! area-weighted vertex normals for h).
std::vector<Vec3> EvaluateWrap(const std::vector<ClothWrapEntry>& wrap, const std::vector<Vec3>& sim, const std::vector<std::uint32_t>& simIndices);

struct DrapeBakeStats
{
	std::size_t renderVertices = 0;   //!< PMX vertices of the part's render skin
	std::size_t moved = 0;            //!< of those, moved by more than 0.1 mm
	float       meanMoveCm = 0.0f, maxMoveCm = 0.0f;
	float       pinnedMaxCm = 0.0f;   //!< largest move of a pinned particle (should be ~0)
	float       edgeP95Pct = 0.0f;    //!< |length change| of the sim mesh's edges against the shape it was captured from, 95th percentile
	float       edgeMaxStretchPct = 0.0f, edgeMaxCompressPct = 0.0f;
};

//! Offsets (against `authored`) of every PMX vertex of a VCloth part's render skin from a capture of its particles.
//! `current` is the model the skins were built from (authored + an earlier drape); `render` / `sim` the part's skins built from it;
//! `captured` the particle positions per sim-skin vertex in the character's model space (metres, CE axes).
Expected<std::vector<DrapeVertexOffset>> ComputeDrapeOffsets(const PmxModel& authored, const PmxModel& current, const CoordSpace& space,
                                                            const CeSkin& render, const CeSkin& sim, const std::vector<Vec3>& captured,
                                                            DrapeBakeStats& stats);

//! A capture file written by the runtime (CryMMD drape preview).
struct DrapeCapturePart
{
	std::string       attachment;   //!< e.g. mmdcloth_CapeCloth
	std::vector<Vec3> positions;    //!< per sim-skin vertex, model space, metres
};
struct DrapeCapture
{
	std::vector<DrapeCapturePart>                parts;
	std::vector<std::string>                     posedJoints;   //!< joints the preview turned away from the bind pose (Arms down)
	std::vector<std::pair<std::string, double>> settings;
};
Expected<DrapeCapture> ParseDrapeCapture(const std::string& text);

} // namespace mmd
