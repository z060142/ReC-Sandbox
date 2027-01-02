// MmdCore - texture decode, alpha coverage analysis and DDS writing (BC7 by default, BGRA8 + full mip chain before).
#pragma once

#include "Diagnostics.h"
#include "Math.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mmd
{

struct Image
{
	int                       width = 0;
	int                       height = 0;
	std::vector<std::uint8_t> rgba; //!< top row first, 8-bit RGBA, straight alpha
};

//! Decodes TGA / BMP / PNG / JPG (stb_image), plus uncompressed or BC DDS is not supported here.
//! Format is detected from the content, so MMD sphere files (.spa/.sph = BMP) work too.
Expected<Image> DecodeImage(const std::vector<std::uint8_t>& fileBytes);

struct AlphaCoverage
{
	std::size_t   texelsTested = 0;
	std::size_t   texelsBelowHalf = 0;   //!< alpha < 128
	std::size_t   texelsTranslucent = 0; //!< alpha < 255
	std::uint8_t  minAlpha = 255;
	std::size_t   histogram[256] = {};   //!< texel count per alpha value
	bool          fullyOpaque() const { return minAlpha == 255; }
};

//! How a material's texture alpha is rendered (MMD itself alpha-blends every material in PMX order).
enum class AlphaMode
{
	Opaque,      //!< every used texel has alpha 255 and the PMX diffuse alpha is 1
	Cutout,      //!< alpha test at 0.5: the used texels are (nearly) binary, so the test keeps the shape
	Translucent  //!< alpha blend: Opacity = PMX diffuse alpha (kept just below 1), times the texture alpha
};

struct AlphaDecision
{
	AlphaMode   mode = AlphaMode::Opaque;
	double      testError = 0.0;   //!< |coverage after alpha test - coverage of the texture alpha| / texture coverage
	double      partialShare = 0.0; //!< share of the visible texels (alpha >= 8) that are partial (8 <= alpha < 248)
	std::string reason;
};

const char* AlphaModeName(AlphaMode m); // "opaque", "alphatest", "blend"

//! Classifies a material from the alpha histogram over the texels it uses and its PMX diffuse alpha.
//! Cut-out when alpha testing at testRef reproduces the coverage the texture describes to within
//! maxTestError (the visible error of a cut-out is its coverage error); translucent otherwise, or when the
//! PMX diffuse alpha is below 1.
AlphaDecision ClassifyAlpha(const AlphaCoverage& cov, float pmxDiffuseAlpha, float testRef = 0.5f, double maxTestError = 0.05);

//! Inspects the alpha channel over the texels the given UV triangles cover (texel centres inside a
//! triangle, plus the texel under each corner; UVs wrap). uvTriangles holds 3 UVs per triangle.
AlphaCoverage AnalyseAlphaCoverage(const Image& img, const std::vector<Vec2>& uvTriangles);

//! Full mip chain, box filter; colour averaged in linear light when srgb, weighted by alpha.
std::vector<Image> BuildMipChain(const Image& top, bool srgb);
//! The same chain, taking the top level over instead of copying it.
std::vector<Image> BuildMipChain(Image&& top, bool srgb);

//! Writes a DDS: legacy header, A8R8G8B8 (B,G,R,A bytes), all mips, CryEngine 'CRYF' header flags
//! (EIF_SRGBRead when srgb) and the empty "CExt"/"CEnd" extension block RC writes.
std::vector<std::uint8_t> WriteDdsBgra8(const std::vector<Image>& mips, bool srgb);

// ---- block compression

enum class TextureFormat
{
	Bgra8, //!< WriteDdsBgra8: uncompressed, every mip resident (the converter's output)
	Bc7,   //!< WriteDdsBc7
};

const char* TextureFormatName(TextureFormat f); // "BGRA8", "BC7"

//! D3D11 needs the top level of a block-compressed texture to be a multiple of 4 in both axes (power of two is not needed).
bool CanBlockCompress(int width, int height);

//! Levels a block-compressed file keeps (RC's rule, PixelFormats.cpp ComputeMaxMipCount): per axis the number of levels with
//! size >= 4, the smaller of the two; at least 1. 4096^2 -> 11 (4096 .. 4).
int BlockMipCount(int width, int height);

//! One level -> BC7 blocks (row-major, 16 bytes each) with the SDK's squish-ccr and RC's BC7 settings (range fit, ciexyz
//! weights). threads 0 = one per hardware thread. Same bytes for any thread count.
std::vector<std::uint8_t> EncodeBc7(const Image& img, int threads = 0);

//! Writes a BC7 DDS laid out like a loose RC asset: DX10 header (BC7_UNORM_SRGB when srgb), 'CRYF' flags (EIF_SRGBRead),
//! every mip persistent (not streamed, as the BGRA8 files), the first BlockMipCount levels of `mips` (a BuildMipChain chain), no split, CExt/CEnd.
std::vector<std::uint8_t> WriteDdsBc7(const std::vector<Image>& mips, bool srgb, int threads = 0);

//! Several WriteDdsBc7 at once: out[i] holds exactly the bytes WriteDdsBc7(*chains[i], srgb[i] != 0) writes; the blocks of
//! every file are encoded by one worker pool, so no thread idles at the end of each file.
std::vector<std::vector<std::uint8_t>> WriteDdsBc7Many(const std::vector<const std::vector<Image>*>& chains, const std::vector<char>& srgb,
                                                       int threads = 0);

//! streaming of a BC7 file written by WriteDdsBc7 (its first 148 bytes at `header`): streamed = bNumPersistentMips 0 as RC's
//! loose assets (the engine keeps its last 3 mips resident and streams the others by distance), else every mip persistent.
//! The block data does not change. True when the byte was changed; false when it already matched or the file is not one
//! of ours (BGRA8 files are left alone).
bool SetBc7Streaming(std::uint8_t* header, std::size_t size, bool streamed);

//! Runs fn(0 .. n-1) on up to `threads` workers (0 = one per hardware thread); items are taken from a shared counter.
void ParallelFor(std::size_t n, int threads, const std::function<void(std::size_t)>& fn);

//! Reference BC7 decoder written from the Khronos BPTC specification (not squish's decoder): tests and diagnostics.
void  DecodeBc7Block(const std::uint8_t block[16], std::uint8_t rgba[64]);
Image DecodeBc7(const std::uint8_t* blocks, int width, int height);

struct DdsInfo
{
	TextureFormat format = TextureFormat::Bgra8;
	int           width = 0, height = 0, mips = 0;
	std::uint32_t flags = 0;          //!< CryEngine image flags (dwReserved1 when 'CRYF')
	bool          srgb = false;
	int           persistentMips = 0; //!< bNumPersistentMips as stored
	std::uint32_t dxgiFormat = 0;     //!< DX10 header only
	std::size_t   dataEnd = 0;        //!< offset after the last mip (the CExt block follows)
};

//! Reads a DDS this converter writes (BC7 or A8R8G8B8); with pMips, decodes every level (BC7 through DecodeBc7).
Expected<DdsInfo> ReadDds(const std::vector<std::uint8_t>& file, std::vector<Image>* pMips = nullptr);

} // namespace mmd
