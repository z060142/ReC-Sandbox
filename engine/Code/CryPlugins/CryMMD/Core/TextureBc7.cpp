// MmdCore - BC7 DDS files: block encoding (squish-ccr, SquishCcr.cpp) over worker threads, the loose-RC-asset file layout, and a
// reference BC7 decoder written from the Khronos BPTC specification (independent of the encoder; tests and diagnostics).
#include "MmdCore/Texture.h"

#include "SquishCcr.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace mmd
{

namespace
{

#include "Bc7Tables.inc"

template<class T>
void Put(std::vector<std::uint8_t>& out, const T& v)
{
	const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
	out.insert(out.end(), p, p + sizeof(T));
}

std::size_t BlocksOf(int width, int height)
{
	return static_cast<std::size_t>((width + 3) / 4) * static_cast<std::size_t>((height + 3) / 4);
}

//! The 16 texels of block (bx, by), RGBA; texels outside the image repeat the last row / column (only lower mips of sizes that
//! are not multiples of 4 have such blocks; D3D ignores the texels outside).
void GatherBlock(const Image& img, int bx, int by, std::uint8_t px[64])
{
	for (int i = 0; i < 16; ++i)
	{
		const int x = std::min(bx * 4 + (i & 3), img.width - 1);
		const int y = std::min(by * 4 + (i >> 2), img.height - 1);
		std::memcpy(px + i * 4, &img.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(img.width) + static_cast<std::size_t>(x)) * 4], 4);
	}
}

int ThreadCount(int requested, std::size_t work)
{
	int n = requested > 0 ? requested : static_cast<int>(std::thread::hardware_concurrency());
	n = std::max(1, std::min(n, 64));
	if (work < 64)
		n = 1;
	return n;
}

//! One block row of one level (of one output file).
struct SRow
{
	const Image*  img;
	int           by;  //!< block row
	std::uint8_t* dst; //!< first block of the row
};

//! Adds the block rows of `levels` (levels back to back, blocks row-major, starting at `dst`).
void AddRows(const std::vector<const Image*>& levels, std::uint8_t* dst, std::vector<SRow>& rows)
{
	for (const Image* img : levels)
	{
		const int bw = (img->width + 3) / 4, bh = (img->height + 3) / 4;
		for (int r = 0; r < bh; ++r)
			rows.push_back({ img, r, dst + static_cast<std::size_t>(r) * static_cast<std::size_t>(bw) * 16 });
		dst += BlocksOf(img->width, img->height) * 16;
	}
}

//! Encoded blocks by content, shared by the workers of one EncodeRows. squish's block is a pure function of the 16 texels,
//! so taking an earlier result for the same texels gives the same bytes as encoding them again. Only blocks of at most two
//! distinct texel values are kept: those repeat (flat areas of a texture atlas: e.g. a 4096^2 body atlas, 414 000 single-colour blocks
//! of 218 colours, which squish needs 40-70 us each for); blocks of three or more values hardly ever repeat.
class CBlockMemo
{
public:
	struct SKey
	{
		std::uint64_t w[8];
		bool operator==(const SKey& o) const { return std::memcmp(w, o.w, sizeof(w)) == 0; }
	};
	struct SHash
	{
		std::size_t operator()(const SKey& k) const
		{
			std::uint64_t h = 0xcbf29ce484222325ull;
			for (std::uint64_t v : k.w)
			{
				h ^= v;
				h *= 0x100000001b3ull;
				h ^= h >> 29;
			}
			return static_cast<std::size_t>(h);
		}
	};
	struct SBlock { std::uint8_t b[16]; };

	//! True when the texels have at most two distinct values (the blocks kept here).
	static bool Kept(const std::uint8_t px[64])
	{
		std::uint32_t c[16];
		std::memcpy(c, px, 64);
		std::uint32_t other = c[0];
		bool          two = false;
		for (int i = 1; i < 16; ++i)
			if (c[i] != c[0])
			{
				if (!two)
				{
					other = c[i];
					two = true;
				}
				else if (c[i] != other)
					return false;
			}
		return true;
	}
	bool Find(const SKey& k, std::size_t h, std::uint8_t out[16])
	{
		SShard& s = m_shards[h % kShards];
		std::lock_guard<std::mutex> lock(s.mutex);
		auto it = s.map.find(k);
		if (it == s.map.end())
			return false;
		std::memcpy(out, it->second.b, 16);
		return true;
	}
	void Put(const SKey& k, std::size_t h, const std::uint8_t block[16])
	{
		SShard& s = m_shards[h % kShards];
		SBlock  v;
		std::memcpy(v.b, block, 16);
		std::lock_guard<std::mutex> lock(s.mutex);
		s.map.emplace(k, v);
	}

private:
	static constexpr std::size_t kShards = 64;
	struct SShard
	{
		std::mutex                                 mutex;
		std::unordered_map<SKey, SBlock, SHash>    map;
	};
	SShard m_shards[kShards];
};

//! Encodes the rows: workers take rows from a shared counter (the rows of every file of a conversion in one pool, so no
//! thread idles at the end of each file); every block is written to its own place, so the bytes do not depend on the schedule
//! or the thread count.
void EncodeRows(const std::vector<SRow>& rows, int threads)
{
	detail::SquishPrepare();
	std::atomic<std::size_t> next{ 0 };
	CBlockMemo               memo;
	auto work = [&]() {
		std::uint8_t px[64];
		for (;;)
		{
			const std::size_t k = next.fetch_add(1);
			if (k >= rows.size())
				return;
			const Image& img = *rows[k].img;
			const int    bw = (img.width + 3) / 4;
			for (int bx = 0; bx < bw; ++bx)
			{
				GatherBlock(img, bx, rows[k].by, px);
				std::uint8_t* dst = rows[k].dst + static_cast<std::size_t>(bx) * 16;
				if (!CBlockMemo::Kept(px))
				{
					detail::SquishEncodeBc7(px, dst);
					continue;
				}
				CBlockMemo::SKey key;
				std::memcpy(key.w, px, 64);
				const std::size_t h = CBlockMemo::SHash()(key);
				if (!memo.Find(key, h, dst))
				{
					detail::SquishEncodeBc7(px, dst);
					memo.Put(key, h, dst);
				}
			}
		}
	};
	const int n = ThreadCount(threads, rows.size());
	std::vector<std::thread> pool;
	for (int t = 1; t < n; ++t)
		pool.emplace_back(work);
	work();
	for (std::thread& t : pool)
		t.join();
}

// ---- reference decoder (ARB_texture_compression_bptc, section "BPTC Compressed Texture Image Formats")

struct SBits
{
	const std::uint8_t* p;
	int                 pos = 0;
	std::uint32_t Get(int n)
	{
		std::uint32_t v = 0;
		for (int i = 0; i < n; ++i, ++pos)
			v |= static_cast<std::uint32_t>((p[pos >> 3] >> (pos & 7)) & 1) << i;
		return v;
	}
};

struct SBc7Mode { int ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2; };
const SBc7Mode kModes[8] = {
	{ 3, 4, 0, 0, 4, 0, 1, 0, 3, 0 }, { 2, 6, 0, 0, 6, 0, 0, 1, 3, 0 }, { 3, 6, 0, 0, 5, 0, 0, 0, 2, 0 }, { 2, 6, 0, 0, 7, 0, 1, 0, 2, 0 },
	{ 1, 0, 2, 1, 5, 6, 0, 0, 2, 3 }, { 1, 0, 2, 0, 7, 8, 0, 0, 2, 2 }, { 1, 0, 0, 0, 7, 7, 1, 0, 4, 0 }, { 2, 6, 0, 0, 5, 5, 1, 0, 2, 0 },
};
const int kWeights2[4] = { 0, 21, 43, 64 };
const int kWeights3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
const int kWeights4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

int Interpolate(int e0, int e1, int index, int bits)
{
	const int w = bits == 2 ? kWeights2[index] : bits == 3 ? kWeights3[index] : kWeights4[index];
	return ((64 - w) * e0 + w * e1 + 32) >> 6;
}

int Expand(int v, int bits)
{
	v <<= 8 - bits;
	return v | (v >> bits);
}

} // namespace

const char* TextureFormatName(TextureFormat f)
{
	return f == TextureFormat::Bc7 ? "BC7" : "BGRA8";
}

bool CanBlockCompress(int width, int height)
{
	return width > 0 && height > 0 && width % 4 == 0 && height % 4 == 0;
}

int BlockMipCount(int width, int height)
{
	int w = 0, h = 0;
	for (int s = width; s >= 4; s >>= 1)
		++w;
	for (int s = height; s >= 4; s >>= 1)
		++h;
	return std::max(1, std::min(w, h));
}

std::vector<std::uint8_t> EncodeBc7(const Image& img, int threads)
{
	std::vector<std::uint8_t> out(BlocksOf(img.width, img.height) * 16);
	std::vector<SRow>         rows;
	AddRows({ &img }, out.data(), rows);
	EncodeRows(rows, threads);
	return out;
}

namespace
{

//! The file of WriteDdsBc7 without the block data: header (148 bytes), room for the levels (zeros), CExt/CEnd. `dataStart` = 148.
std::vector<std::uint8_t> Bc7FileShell(const std::vector<Image>& mips, bool srgb, int& levels)
{
	const Image& top = mips.front();
	levels = std::min(static_cast<int>(mips.size()), BlockMipCount(top.width, top.height));
	std::size_t dataSize = 0;
	for (int l = 0; l < levels; ++l)
		dataSize += BlocksOf(mips[static_cast<std::size_t>(l)].width, mips[static_cast<std::size_t>(l)].height) * 16;

	// header as a loose RC asset (as RC writes it): DX10 FourCC, mips down to 4x4, 'CRYF' flags, empty CExt/CEnd
	// block at the end - except the persistent mips: all levels (not streamed, every mip resident, as the BGRA8 files before). With
	// RC's 0 the streamer kept MMD skins one mip below what the GPU picks with every mip resident (coat zipper softened at
	// mid distance, also after 15 s). The converter streams by default again (SetBc7Streaming sets RC's 0)
	std::vector<std::uint8_t> out;
	out.reserve(148 + dataSize + 8);
	out.insert(out.end(), { 'D', 'D', 'S', ' ' });
	const bool          mipped = levels > 1;
	const std::uint32_t u32[] = {
		124u,                                          // dwSize
		mipped ? 0x21007u : 0x1007u,                   // CAPS | HEIGHT | WIDTH | PIXELFORMAT (| MIPMAPCOUNT)
		static_cast<std::uint32_t>(top.height),
		static_cast<std::uint32_t>(top.width),
		0u,                                            // pitch / linear size: 0 as RC writes it
		0u,                                            // depth
		mipped ? static_cast<std::uint32_t>(levels) : 0u,
		0u,                                            // alpha bit depth
		srgb ? 0x800u : 0u,                            // dwReserved1 = CryEngine image flags (EIF_SRGBRead)
	};
	for (std::uint32_t v : u32)
		Put(out, v);
	double            lum = 0.0;
	const std::size_t texels = static_cast<std::size_t>(top.width) * static_cast<std::size_t>(top.height);
	for (std::size_t i = 0; i < texels; ++i)
		lum += (0.2126 * top.rgba[i * 4] + 0.7152 * top.rgba[i * 4 + 1] + 0.0722 * top.rgba[i * 4 + 2]) / 255.0;
	Put(out, static_cast<float>(texels ? lum / static_cast<double>(texels) : 0.0));
	for (float v : { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f })
		Put(out, v);
	for (std::uint32_t v : { 32u, 0x4u, 0x30315844u /* 'DX10' */, 0u, 0u, 0u, 0u, 0u })
		Put(out, v);
	Put(out, static_cast<std::uint32_t>(mipped ? 0x401008u : 0x1000u)); // surface: TEXTURE (| COMPLEX | MIPMAP)
	Put(out, static_cast<std::uint32_t>(0u));                           // cubemap flags
	out.push_back(static_cast<std::uint8_t>(levels));                  // persistent mips: all (not streamed)
	out.push_back(0);                                                   // tile mode
	out.push_back(4);                                                   // block width
	out.push_back(4);                                                   // block height
	for (int i = 0; i < 4; ++i)
		out.push_back(0);
	out.insert(out.end(), { 'F', 'Y', 'R', 'C' });                      // dwTextureStage = 'CRYF'
	// DDS_HEADER_DXT10: BC7_UNORM(_SRGB), TEXTURE2D, misc 0, array 1
	for (std::uint32_t v : { srgb ? 99u : 98u, 3u, 0u, 1u, 0u })
		Put(out, v);
	out.resize(out.size() + dataSize);
	out.insert(out.end(), { 'C', 'E', 'x', 't', 'C', 'E', 'n', 'd' });
	return out;
}

} // namespace

std::vector<std::uint8_t> WriteDdsBc7(const std::vector<Image>& mips, bool srgb, int threads)
{
	std::vector<std::vector<std::uint8_t>> out = WriteDdsBc7Many({ &mips }, { srgb ? '\1' : '\0' }, threads);
	return std::move(out.front());
}

std::vector<std::vector<std::uint8_t>> WriteDdsBc7Many(const std::vector<const std::vector<Image>*>& chains, const std::vector<char>& srgb, int threads)
{
	std::vector<std::vector<std::uint8_t>> out(chains.size());
	std::vector<int>                       levels(chains.size(), 0);
	ParallelFor(chains.size(), threads, [&](std::size_t i) { out[i] = Bc7FileShell(*chains[i], srgb[i] != 0, levels[i]); });
	std::vector<SRow> rows;
	for (std::size_t i = 0; i < chains.size(); ++i)
	{
		std::vector<const Image*> lv;
		for (int l = 0; l < levels[i]; ++l)
			lv.push_back(&(*chains[i])[static_cast<std::size_t>(l)]);
		AddRows(lv, out[i].data() + 148, rows);
	}
	EncodeRows(rows, threads);
	return out;
}

bool SetBc7Streaming(std::uint8_t* header, std::size_t size, bool streamed)
{
	auto u32 = [&](std::size_t at) {
		std::uint32_t v = 0;
		std::memcpy(&v, header + at, 4);
		return v;
	};
	if (size < 148 || std::memcmp(header, "DDS ", 4) != 0 || std::memcmp(header + 124, "FYRC", 4) != 0 || u32(84) != 0x30315844u ||
	    (u32(128) != 98 && u32(128) != 99))
		return false;
	const std::uint32_t mips = std::max(1u, u32(28));
	const std::uint8_t  want = streamed && mips > 1 ? 0 : static_cast<std::uint8_t>(std::min(mips, 255u));
	if (header[116] == want)
		return false;
	header[116] = want;
	return true;
}

void ParallelFor(std::size_t n, int threads, const std::function<void(std::size_t)>& fn)
{
	int t = threads > 0 ? threads : static_cast<int>(std::thread::hardware_concurrency());
	t = std::max(1, std::min({ t, 64, static_cast<int>(std::min<std::size_t>(n, 64)) }));
	std::atomic<std::size_t> next{ 0 };
	auto work = [&]() {
		for (std::size_t k; (k = next.fetch_add(1)) < n;)
			fn(k);
	};
	std::vector<std::thread> pool;
	for (int i = 1; i < t; ++i)
		pool.emplace_back(work);
	work();
	for (std::thread& th : pool)
		th.join();
}

void DecodeBc7Block(const std::uint8_t block[16], std::uint8_t rgba[64])
{
	int mode = 0;
	while (mode < 8 && !((block[0] >> mode) & 1))
		++mode;
	if (mode == 8)
	{
		std::memset(rgba, 0, 64); // reserved encoding: transparent black
		return;
	}
	const SBc7Mode& m = kModes[mode];
	SBits           b{ block };
	b.Get(mode + 1);
	const int partition = static_cast<int>(b.Get(m.pb));
	const int rotation = static_cast<int>(b.Get(m.rb));
	const int indexSel = static_cast<int>(b.Get(m.isb));
	int       ep[6][4] = {}; // endpoint (subset * 2 + 0/1), channel
	const int numEp = m.ns * 2;
	for (int c = 0; c < 3; ++c)
		for (int e = 0; e < numEp; ++e)
			ep[e][c] = static_cast<int>(b.Get(m.cb));
	for (int e = 0; e < numEp; ++e)
		ep[e][3] = m.ab ? static_cast<int>(b.Get(m.ab)) : 255;
	int pbits[6] = {};
	if (m.epb)
		for (int e = 0; e < numEp; ++e)
			pbits[e] = static_cast<int>(b.Get(1));
	if (m.spb)
		for (int s = 0; s < m.ns; ++s)
			pbits[s * 2] = pbits[s * 2 + 1] = static_cast<int>(b.Get(1));
	const bool hasP = m.epb || m.spb;
	for (int e = 0; e < numEp; ++e)
	{
		for (int c = 0; c < 3; ++c)
			ep[e][c] = hasP ? Expand((ep[e][c] << 1) | pbits[e], m.cb + 1) : Expand(ep[e][c], m.cb);
		if (m.ab)
			ep[e][3] = hasP ? Expand((ep[e][3] << 1) | pbits[e], m.ab + 1) : Expand(ep[e][3], m.ab);
	}
	auto subsetOf = [&](int i) { return m.ns == 1 ? 0 : m.ns == 2 ? kBc7Partition2[partition][i] : kBc7Partition3[partition][i]; };
	auto isAnchor = [&](int i) {
		if (i == 0)
			return true;
		if (m.ns == 2)
			return i == kBc7Anchor2[partition];
		if (m.ns == 3)
			return i == kBc7Anchor3a[partition] || i == kBc7Anchor3b[partition];
		return false;
	};
	int idx1[16], idx2[16] = {};
	for (int i = 0; i < 16; ++i)
		idx1[i] = static_cast<int>(b.Get(isAnchor(i) ? m.ib - 1 : m.ib));
	if (m.ib2)
		for (int i = 0; i < 16; ++i)
			idx2[i] = static_cast<int>(b.Get(i == 0 ? m.ib2 - 1 : m.ib2));
	for (int i = 0; i < 16; ++i)
	{
		const int s = subsetOf(i);
		const int* e0 = ep[s * 2];
		const int* e1 = ep[s * 2 + 1];
		int        px[4];
		if (m.ib2)
		{
			const int ci = indexSel ? idx2[i] : idx1[i], cbits = indexSel ? m.ib2 : m.ib;
			const int ai = indexSel ? idx1[i] : idx2[i], abits = indexSel ? m.ib : m.ib2;
			for (int c = 0; c < 3; ++c)
				px[c] = Interpolate(e0[c], e1[c], ci, cbits);
			px[3] = Interpolate(e0[3], e1[3], ai, abits);
		}
		else
		{
			for (int c = 0; c < 4; ++c)
				px[c] = Interpolate(e0[c], e1[c], idx1[i], m.ib);
		}
		if (rotation)
			std::swap(px[3], px[rotation - 1]);
		for (int c = 0; c < 4; ++c)
			rgba[i * 4 + c] = static_cast<std::uint8_t>(px[c]);
	}
}

Image DecodeBc7(const std::uint8_t* blocks, int width, int height)
{
	Image img;
	img.width = width;
	img.height = height;
	img.rgba.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
	const int bw = (width + 3) / 4, bh = (height + 3) / 4;
	std::uint8_t px[64];
	for (int by = 0; by < bh; ++by)
		for (int bx = 0; bx < bw; ++bx)
		{
			DecodeBc7Block(blocks + (static_cast<std::size_t>(by) * static_cast<std::size_t>(bw) + static_cast<std::size_t>(bx)) * 16, px);
			for (int i = 0; i < 16; ++i)
			{
				const int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
				if (x < width && y < height)
					std::memcpy(&img.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4], px + i * 4, 4);
			}
		}
	return img;
}

Expected<DdsInfo> ReadDds(const std::vector<std::uint8_t>& file, std::vector<Image>* pMips)
{
	auto u32 = [&](std::size_t at) {
		std::uint32_t v = 0;
		std::memcpy(&v, file.data() + at, 4);
		return v;
	};
	if (file.size() < 128 || std::memcmp(file.data(), "DDS ", 4) != 0 || u32(4) != 124)
		return Error{ "MMD-TEX-DDS", "not a DDS file" };
	DdsInfo info;
	info.height = static_cast<int>(u32(12));
	info.width = static_cast<int>(u32(16));
	info.mips = static_cast<int>(std::max(1u, u32(28)));
	const bool cry = std::memcmp(file.data() + 124, "FYRC", 4) == 0;
	info.flags = cry ? u32(36) : 0u; // dwReserved1
	info.srgb = (info.flags & 0x800u) != 0;
	info.persistentMips = cry ? file[116] : 0;
	std::size_t data = 128;
	const std::uint32_t pfFlags = u32(80), fourCC = u32(84);
	if ((pfFlags & 0x4u) && fourCC == 0x30315844u)
	{
		if (file.size() < 148)
			return Error{ "MMD-TEX-DDS", "truncated DX10 header" };
		info.dxgiFormat = u32(128);
		if (info.dxgiFormat != 98 && info.dxgiFormat != 99)
			return Error{ "MMD-TEX-DDS", "DX10 format " + std::to_string(info.dxgiFormat) + " is not BC7" };
		info.format = TextureFormat::Bc7;
		data = 148;
	}
	else if (pfFlags == 0x41u && u32(88) == 32 && u32(92) == 0x00FF0000u && u32(104) == 0xFF000000u)
		info.format = TextureFormat::Bgra8;
	else
		return Error{ "MMD-TEX-DDS", "pixel format not written by mmdconv (only BC7 and A8R8G8B8 are read)" };
	std::size_t at = data;
	for (int l = 0; l < info.mips; ++l)
	{
		const int         w = std::max(1, info.width >> l), h = std::max(1, info.height >> l);
		const std::size_t bytes = info.format == TextureFormat::Bc7 ? BlocksOf(w, h) * 16 : static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4;
		if (at + bytes > file.size())
			return Error{ "MMD-TEX-DDS", "mip " + std::to_string(l) + " runs past the end of the file" };
		if (pMips)
		{
			if (info.format == TextureFormat::Bc7)
				pMips->push_back(DecodeBc7(file.data() + at, w, h));
			else
			{
				Image img;
				img.width = w;
				img.height = h;
				img.rgba.resize(bytes);
				for (std::size_t i = 0; i < bytes; i += 4)
				{
					img.rgba[i + 0] = file[at + i + 2];
					img.rgba[i + 1] = file[at + i + 1];
					img.rgba[i + 2] = file[at + i + 0];
					img.rgba[i + 3] = file[at + i + 3];
				}
				pMips->push_back(std::move(img));
			}
		}
		at += bytes;
	}
	info.dataEnd = at;
	return info;
}

} // namespace mmd
