// MmdCore - PMX -> CRYENGINE character assets (static skinned character).
//
// Library entry point used by mmdconv.exe and, later, by the Sandbox plugin. No global state,
// no exit(), no exceptions across the API; progress and diagnostics go to IConvertListener.
#pragma once

#include "Diagnostics.h"
#include "Texture.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

struct ConvertOptions
{
	std::string inputPmx;          //!< UTF-8 path
	std::string outputDir;         //!< UTF-8 path; created if missing
	std::string assetName;         //!< ASCII file stem; empty = derived from the PMX file name
	std::string assetDir;          //!< game-relative folder the output will live in (paths inside cdf/mtl);
	                               //!< empty = detected from outputDir (an "Assets" folder below a
	                               //!< *.cryproject), else "objects/mmd/<assetName>"
	float       scale = 0.08f;     //!< metres per MMD unit
	bool        flipV = false;     //!< UV V flip; PMX UVs are top-left origin like D3D, so no flip by default
	bool        writeTextures = true;
	TextureFormat textureFormat = TextureFormat::Bc7; //!< colour textures; toon ramps and sizes that are not multiples of 4
	                                                   //!< stay BGRA8
	bool        mmdFlat = false;   //!< materials with the MmdFlat shader + the PMX edge as outline params;
	                               //!< false = stock Illum, the default output (unchanged)
	bool        mmdShade = false;  //!< with mmdFlat: the shaded variant MmdShade instead of MmdFlat, same params
	bool        materialsOnly = false; //!< write only <name>.mtl (+ .cryasset) into outputDir, as a full conversion with these options
	                                   //!< would (the MMD Tool pane's material type switch); an existing .mtl is kept as
	                                   //!< <name>.mtl.bak. Textures are read (alpha decision) but not written; no mesh, physics or
	                                   //!< sidecar. Fails without writing when a used texture cannot be read (the .mtl would lose it).
	int         textureThreads = 0;                    //!< BC7 encoder threads, 0 = one per hardware thread (same bytes for any count)
	std::string reuseTexturesDir;  //!< optional folder with an earlier conversion of this model (its <name>.mmd.json and textures/):
	                               //!< a texture whose recorded encode key (source bytes, format, sRGB, alpha use, encoder version)
	                               //!< matches is copied from there instead of encoded again; may equal outputDir
	bool        streamTextures = true; //!< BC7 files stream (bNumPersistentMips 0, RC's loose assets); false = every mip resident.
	                                   //!< Only the header byte differs; reused / cached files are rewritten when it differs
	std::string textureCacheDir;   //!< optional folder of encoded textures shared by every conversion (keyed by the encode key,
	                               //!< checked by size and content hash): a texture encoded once for any folder is not encoded again
	std::uint64_t textureCacheMaxBytes = 8ull << 30; //!< least recently used entries beyond this are removed after a conversion
	float       alphaTestRef = 0.5f;
	float       bboxMargin = 0.1f; //!< metres added to the measured BBoxExtension on every side
	std::string reportPath;        //!< optional extra copy of the report JSON (UTF-8 path)
	bool        timings = false;   //!< wall time per phase as MMD-TIME info diagnostics to the listener (not in the report)
	bool        stage = false;     //!< a stage (static scenery): <name>.cgf (one static mesh of every material, bind pose) + .mtl +
	                               //!< textures + sidecar + report; no .chr / .skin / .cdf, no physics, no morphs
	std::string drapeCapture;      //!< a drape capture of the runtime (VCloth particles of the settled preview): the conversion
	                               //!< builds the skins as usual (with an existing <name>.drape.json applied), turns the capture into
	                               //!< per-PMX-vertex offsets, writes <name>.drape.json into outputDir and nothing else
};

struct OutputFile
{
	std::string path;      //!< UTF-8, absolute
	std::string assetType; //!< Skeleton, SkinnedMesh, Character, Material, Texture, or "" for sidecars
};

struct ConvertResult
{
	bool                    ok = false;     //!< all files written
	bool                    hasErrors = false; //!< error diagnostics were raised (e.g. missing texture)
	std::vector<OutputFile> files;
	std::string             reportJson;
};

ConvertResult ConvertModel(const ConvertOptions& options, IConvertListener& listener);

struct PmxModel;
//! The asset name ConvertModel uses when ConvertOptions::assetName is empty: the ASCII file stem, else the stem through
//! the Japanese -> ASCII name table, else the PMX English model name, else "mmd_model". `mmdconv info` prints it, so a
//! caller (the editor importer) knows the folder / file names before it converts.
std::string DefaultAssetName(const std::string& inputPmx, const PmxModel& model);

} // namespace mmd
