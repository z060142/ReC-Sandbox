#include "MmdCore/Texture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_TGA
#define STBI_ONLY_BMP
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(_MSC_VER)
	#pragma warning(push, 0)
	#pragma warning(disable : 4244 4245 4456 4457 4701 4702 4703)
#endif
#include "stb_image.h"
#if defined(_MSC_VER)
	#pragma warning(pop)
#endif

namespace mmd
{

namespace
{

float SrgbToLinear(float c)
{
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float LinearToSrgb(float c)
{
	c = std::min(std::max(c, 0.0f), 1.0f);
	return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

struct SSrgbTable
{
	float v[256];
	SSrgbTable()
	{
		for (int i = 0; i < 256; ++i)
			v[i] = SrgbToLinear(static_cast<float>(i) / 255.0f);
	}
};

const float* SrgbTable()
{
	static const SSrgbTable table; // thread-safe initialisation (mip chains are built in parallel)
	return table.v;
}

std::uint8_t ToByte(float v)
{
	const float s = std::min(std::max(v, 0.0f), 1.0f) * 255.0f + 0.5f;
	return static_cast<std::uint8_t>(s);
}

int Wrap(long long v, int n)
{
	long long r = v % n;
	if (r < 0)
		r += n;
	return static_cast<int>(r);
}

template<class T>
void Put(std::vector<std::uint8_t>& out, const T& v)
{
	const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
	out.insert(out.end(), p, p + sizeof(T));
}

} // namespace

Expected<Image> DecodeImage(const std::vector<std::uint8_t>& fileBytes)
{
	if (fileBytes.empty())
		return Error{ "MMD-TEX-DECODE", "empty image file" };
	int  w = 0, h = 0, comp = 0;
	auto pixels = stbi_load_from_memory(fileBytes.data(), static_cast<int>(fileBytes.size()), &w, &h, &comp, 4);
	if (!pixels)
		return Error{ "MMD-TEX-DECODE", std::string("cannot decode image: ") + stbi_failure_reason() };
	Image img;
	img.width = w;
	img.height = h;
	img.rgba.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
	stbi_image_free(pixels);
	return img;
}

AlphaCoverage AnalyseAlphaCoverage(const Image& img, const std::vector<Vec2>& uvTriangles)
{
	AlphaCoverage cov;
	if (img.width <= 0 || img.height <= 0)
		return cov;
	const int W = img.width, H = img.height;
	std::vector<std::uint8_t> visited(static_cast<std::size_t>(W) * static_cast<std::size_t>(H), 0);
	auto test = [&](int x, int y) {
		const std::size_t i = static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x);
		if (visited[i])
			return;
		visited[i] = 1;
		const std::uint8_t a = img.rgba[i * 4 + 3];
		++cov.texelsTested;
		if (a < 255) ++cov.texelsTranslucent;
		if (a < 128) ++cov.texelsBelowHalf;
		cov.minAlpha = std::min(cov.minAlpha, a);
		++cov.histogram[a];
	};
	const long long maxArea = 4LL * W * H;
	for (std::size_t t = 0; t + 2 < uvTriangles.size(); t += 3)
	{
		double px[3], py[3];
		for (int k = 0; k < 3; ++k)
		{
			px[k] = static_cast<double>(uvTriangles[t + static_cast<std::size_t>(k)].x) * W;
			py[k] = static_cast<double>(uvTriangles[t + static_cast<std::size_t>(k)].y) * H;
			if (!std::isfinite(px[k]) || !std::isfinite(py[k]))
				return cov;
			test(Wrap(static_cast<long long>(std::floor(px[k])), W), Wrap(static_cast<long long>(std::floor(py[k])), H));
		}
		const long long x0 = static_cast<long long>(std::floor(std::min({ px[0], px[1], px[2] })));
		const long long x1 = static_cast<long long>(std::ceil(std::max({ px[0], px[1], px[2] })));
		const long long y0 = static_cast<long long>(std::floor(std::min({ py[0], py[1], py[2] })));
		const long long y1 = static_cast<long long>(std::ceil(std::max({ py[0], py[1], py[2] })));
		if ((x1 - x0 + 1) * (y1 - y0 + 1) > maxArea)
			continue;
		const double area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
		if (area == 0.0)
			continue;
		for (long long y = y0; y <= y1; ++y)
			for (long long x = x0; x <= x1; ++x)
			{
				const double cx = static_cast<double>(x) + 0.5, cy = static_cast<double>(y) + 0.5;
				const double w0 = (px[1] - cx) * (py[2] - cy) - (px[2] - cx) * (py[1] - cy);
				const double w1 = (px[2] - cx) * (py[0] - cy) - (px[0] - cx) * (py[2] - cy);
				const double w2 = (px[0] - cx) * (py[1] - cy) - (px[1] - cx) * (py[0] - cy);
				const bool inside = (area > 0) ? (w0 >= 0 && w1 >= 0 && w2 >= 0) : (w0 <= 0 && w1 <= 0 && w2 <= 0);
				if (inside)
					test(Wrap(x, W), Wrap(y, H));
			}
	}
	return cov;
}

const char* AlphaModeName(AlphaMode m)
{
	switch (m)
	{
	case AlphaMode::Cutout:      return "alphatest";
	case AlphaMode::Translucent: return "blend";
	default:                     return "opaque";
	}
}

AlphaDecision ClassifyAlpha(const AlphaCoverage& cov, float pmxDiffuseAlpha, float testRef, double maxTestError)
{
	AlphaDecision d;
	// Coverage the texture describes (sum of alpha) versus what an alpha test keeps (texels >= ref count
	// fully, the rest vanish). Their difference, relative to the described coverage, is how far a cut-out
	// is from the texture: soft shadows and glass lose most of it, anti-aliased edges only a little.
	const int    ref = static_cast<int>(std::ceil(static_cast<double>(testRef) * 255.0));
	double       described = 0.0, lost = 0.0, gained = 0.0;
	std::size_t  visible = 0, partial = 0;
	for (int a = 0; a < 256; ++a)
	{
		const double n = static_cast<double>(cov.histogram[a]);
		described += n * a;
		if (a < ref)
			lost += n * a;
		else
			gained += n * (255 - a);
		if (a >= 8)
		{
			visible += cov.histogram[a];
			if (a < 248)
				partial += cov.histogram[a];
		}
	}
	d.testError = described > 0.0 ? (lost + gained) / described : 0.0;
	d.partialShare = visible ? static_cast<double>(partial) / static_cast<double>(visible) : 0.0;
	char buf[256];
	if (pmxDiffuseAlpha < 1.0f)
	{
		d.mode = AlphaMode::Translucent;
		std::snprintf(buf, sizeof(buf), "PMX diffuse alpha %.3f < 1", static_cast<double>(pmxDiffuseAlpha));
	}
	else if (cov.texelsTested == 0 || cov.fullyOpaque())
	{
		d.mode = AlphaMode::Opaque;
		std::snprintf(buf, sizeof(buf), cov.texelsTested ? "every used texel has alpha 255" : "no texel tested");
	}
	else if (described <= 0.0)
	{
		d.mode = AlphaMode::Translucent;
		std::snprintf(buf, sizeof(buf), "every used texel has alpha 0 (invisible in MMD as well)");
	}
	else if (d.testError <= maxTestError)
	{
		d.mode = AlphaMode::Cutout;
		std::snprintf(buf, sizeof(buf), "alpha test at %.2f changes the described coverage by %.1f %% (<= %.0f %%); %.1f %% of visible texels partial",
		              static_cast<double>(testRef), d.testError * 100.0, maxTestError * 100.0, d.partialShare * 100.0);
	}
	else
	{
		d.mode = AlphaMode::Translucent;
		std::snprintf(buf, sizeof(buf), "alpha test at %.2f would change the described coverage by %.1f %% (> %.0f %%); %.1f %% of visible texels partial",
		              static_cast<double>(testRef), d.testError * 100.0, maxTestError * 100.0, d.partialShare * 100.0);
	}
	d.reason = buf;
	return d;
}

std::vector<Image> BuildMipChain(const Image& top, bool srgb)
{
	return BuildMipChain(Image(top), srgb);
}

std::vector<Image> BuildMipChain(Image&& top, bool srgb)
{
	std::vector<Image> mips;
	mips.push_back(std::move(top));
	const float* lut = SrgbTable();
	while (mips.back().width > 1 || mips.back().height > 1)
	{
		const Image& src = mips.back();
		Image        dst;
		dst.width = std::max(1, src.width / 2);
		dst.height = std::max(1, src.height / 2);
		dst.rgba.resize(static_cast<std::size_t>(dst.width) * static_cast<std::size_t>(dst.height) * 4);
		for (int y = 0; y < dst.height; ++y)
			for (int x = 0; x < dst.width; ++x)
			{
				float sum[3] = { 0, 0, 0 }, sumW[3] = { 0, 0, 0 }, alpha = 0;
				float plain[3] = { 0, 0, 0 };
				int   n = 0;
				for (int dy = 0; dy < 2; ++dy)
					for (int dx = 0; dx < 2; ++dx)
					{
						const int         sx = std::min(2 * x + dx, src.width - 1);
						const int         sy = std::min(2 * y + dy, src.height - 1);
						const std::size_t i = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(src.width) + static_cast<std::size_t>(sx)) * 4;
						const float       a = static_cast<float>(src.rgba[i + 3]) / 255.0f;
						for (int c = 0; c < 3; ++c)
						{
							const float v = srgb ? lut[src.rgba[i + static_cast<std::size_t>(c)]] : static_cast<float>(src.rgba[i + static_cast<std::size_t>(c)]) / 255.0f;
							sum[c] += v * a;
							sumW[c] += a;
							plain[c] += v;
						}
						alpha += a;
						++n;
					}
				const std::size_t o = (static_cast<std::size_t>(y) * static_cast<std::size_t>(dst.width) + static_cast<std::size_t>(x)) * 4;
				for (int c = 0; c < 3; ++c)
				{
					const float v = sumW[c] > 0.0f ? sum[c] / sumW[c] : plain[c] / static_cast<float>(n);
					dst.rgba[o + static_cast<std::size_t>(c)] = ToByte(srgb ? LinearToSrgb(v) : v);
				}
				dst.rgba[o + 3] = ToByte(alpha / static_cast<float>(n));
			}
		mips.push_back(std::move(dst));
	}
	return mips;
}

std::vector<std::uint8_t> WriteDdsBgra8(const std::vector<Image>& mips, bool srgb)
{
	std::vector<std::uint8_t> out;
	const Image&              top = mips.front();
	const std::uint32_t       u32[] = {
        124u,                                  // dwSize
        0x1007u | 0x20000u | 0x8u,             // CAPS|HEIGHT|WIDTH|PIXELFORMAT | MIPMAPCOUNT | PITCH
        static_cast<std::uint32_t>(top.height),
        static_cast<std::uint32_t>(top.width),
        static_cast<std::uint32_t>(top.width) * 4u, // pitch
        0u,                                     // depth
        static_cast<std::uint32_t>(mips.size()),
        0u,                                     // alpha bit depth
        srgb ? 0x800u : 0u,                     // dwReserved1 = CryEngine image flags (EIF_SRGBRead)
	};
	out.insert(out.end(), { 'D', 'D', 'S', ' ' });
	for (std::uint32_t v : u32)
		Put(out, v);
	// Average brightness of the top mip (as RC stores it, informational) and min/max colour 0..1.
	double lum = 0.0;
	const std::size_t texels = static_cast<std::size_t>(top.width) * static_cast<std::size_t>(top.height);
	for (std::size_t i = 0; i < texels; ++i)
		lum += (0.2126 * top.rgba[i * 4] + 0.7152 * top.rgba[i * 4 + 1] + 0.0722 * top.rgba[i * 4 + 2]) / 255.0;
	Put(out, static_cast<float>(texels ? lum / static_cast<double>(texels) : 0.0));
	for (float v : { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f })
		Put(out, v);
	// DDS_PIXELFORMAT: DDS_RGBA, 32 bit, A8R8G8B8 masks -> eTF_B8G8R8A8.
	for (std::uint32_t v : { 32u, 0x41u, 0u, 32u, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u })
		Put(out, v);
	Put(out, static_cast<std::uint32_t>(0x1000u | 0x400008u)); // surface: TEXTURE | COMPLEX | MIPMAP
	Put(out, static_cast<std::uint32_t>(0u));                  // cubemap flags
	// All mips persistent: the file is not split, so the engine must not try to stream it in parts.
	out.push_back(static_cast<std::uint8_t>(std::min<std::size_t>(mips.size(), 255)));
	out.push_back(0); // tile mode
	out.push_back(0); // block width
	out.push_back(0); // block height
	for (int i = 0; i < 4; ++i)
		out.push_back(0);
	out.insert(out.end(), { 'F', 'Y', 'R', 'C' }); // dwTextureStage = 'CRYF' (little-endian multi-char)
	for (const Image& m : mips)
	{
		const std::size_t n = static_cast<std::size_t>(m.width) * static_cast<std::size_t>(m.height);
		for (std::size_t i = 0; i < n; ++i)
		{
			out.push_back(m.rgba[i * 4 + 2]);
			out.push_back(m.rgba[i * 4 + 1]);
			out.push_back(m.rgba[i * 4 + 0]);
			out.push_back(m.rgba[i * 4 + 3]);
		}
	}
	out.insert(out.end(), { 'C', 'E', 'x', 't', 'C', 'E', 'n', 'd' });
	return out;
}

} // namespace mmd
