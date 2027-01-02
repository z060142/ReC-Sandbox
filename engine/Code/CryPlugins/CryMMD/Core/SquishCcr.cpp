// MmdCore - the SDK's squish-ccr (Code/SDKs/squish-ccr, MIT) compiled in place, the way the renderer and RC's CTsquish do it
// (RenderDll/Common/Renderer.cpp:3080-3094, Tools/RC/ResourceCompilerImage/Compressors/CryTextureSquisher/CryTextureSquisher.cpp:23-29):
// one translation unit including squish.inl. SDK code: compiled without our warning level (CMakeLists.txt).
#define squish squishccr
#define SQUISH_USE_CPP
#define SQUISH_USE_SSE  2
#define SQUISH_USE_XSSE 0
#define SQUISH_USE_CCR
#include <squish-ccr/squish.h>
#include <squish-ccr/squish.inl>

#include "SquishCcr.h"

#include <mutex>

namespace mmd
{
namespace detail
{

namespace
{

// RC's BC7 preset at the default quality (CryTextureSquisher.cpp P2P eCompressorPreset_BC7Ut, profile Medium = range fit, perceptual
// metric with the preset's rgbweights=ciexyz as custom weights), without kWeightColourByAlpha.
const int kBc7Flags = squishccr::kBtc7 + squishccr::kColourRangeFit + squishccr::kColourMetricCustom;

struct SBc7Codec
{
	squishccr::sqio io;
	SBc7Codec()
	{
		io = squishccr::GetSquishIO(4, 4, squishccr::sqio::DT_U8, kBc7Flags);
		// squish keeps the custom weights in a global table: set once, before any block is encoded, never changed afterwards
		const float weights[4] = { 0.2126f, 0.7152f, 0.0722f, 1.0f };
		squishccr::SetWeights(io.flags, weights);
	}
};

const SBc7Codec& Codec()
{
	static const SBc7Codec codec; // thread-safe initialisation (C++11 magic static)
	return codec;
}

} // namespace

void SquishPrepare()
{
	Codec();
}

void SquishEncodeBc7(const std::uint8_t rgba[64], std::uint8_t block[16])
{
	const SBc7Codec& c = Codec();
	c.io.encoder(rgba, 0xFFFF, block, c.io.flags);
}

void SquishDecodeBc7(const std::uint8_t block[16], std::uint8_t rgba[64])
{
	const SBc7Codec& c = Codec();
	c.io.decoder(rgba, block, c.io.flags);
}

} // namespace detail
} // namespace mmd
