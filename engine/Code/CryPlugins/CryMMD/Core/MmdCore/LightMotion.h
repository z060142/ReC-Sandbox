// MmdCore - MMD light motion (the light keys of a VMD): the baked asset `.mmdlight` and its evaluation.
//
// Header only and without dependencies, so the converter, the unit tests and the CryMMD runtime plugin share one evaluator.
//
// MMD has one directional light. A VMD light key is: u32 frame, f32 colour RGB (0..1), f32 direction XYZ (MMD space). The
// direction is the direction the light TRAVELS (MMD's shaders light with dot(N, -LightDirection)); MMD's default light is colour
// (154, 154, 154) / 255 and direction (-0.5, -1.0, 0.5). Between keys MMD interpolates linearly (light keys carry no curve).
//
// .mmdlight (little endian):
//   header 32 bytes: magic "MMDLGT01", u32 version (1), u32 key count, u32 last frame, 16 bytes zero
//   keys, 32 bytes each, sorted by frame, one per frame: u32 frame, f32 colour[3] (as in the VMD), f32 direction[3] (CE space:
//                    the VMD direction through the model's axis map, CoordSpace.h Direction: (x, y, z) -> (-x, -z, y); not
//                    normalised, no scale - a direction), 4 bytes zero
//
// Evaluation: before the first key the first key, after the last key the last; in between colour and direction are lerped
// linearly (direction normalised afterwards; a direction that lerps through zero keeps the left key's).
// The CE sun direction (I3DEngine::GetSunDir: from the scene TOWARDS the sun) is the negated travel direction.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace mmd
{
namespace light
{

constexpr std::size_t   kHeaderSize = 32;
constexpr std::size_t   kRecordSize = 32;
constexpr std::uint32_t kVersion = 1;
constexpr const char*   kMagic = "MMDLGT01"; //!< 8 bytes, no terminator in the file

//! MMD's default light (a new scene, and what a light track scales the level's sun colour against).
constexpr float kDefaultColor = 154.0f / 255.0f;
constexpr float kDefaultDirMmd[3] = { -0.5f, -1.0f, 0.5f };

//! The model's axis map for directions (CoordSpace::Direction): MMD (x, y, z) -> CE (-x, -z, y).
inline void MmdToCeDir(const float* mmd, float* ce)
{
	ce[0] = -mmd[0];
	ce[1] = -mmd[2];
	ce[2] = mmd[1];
}

struct Key
{
	std::uint32_t frame = 0;
	float         color[3] = { kDefaultColor, kDefaultColor, kDefaultColor };
	float         dirCe[3] = { 0.5f, -0.5f, -1.0f }; //!< travel direction, CE space (default = MmdToCeDir(kDefaultDirMmd))
};

struct Motion
{
	std::vector<Key> keys; //!< sorted by frame, unique frames

	std::uint32_t LastFrame() const { return keys.empty() ? 0u : keys.back().frame; }
};

//! The light at a (fractional) frame.
struct State
{
	double color[3] = { kDefaultColor, kDefaultColor, kDefaultColor };
	double dirCe[3] = { 0.40824829046386301, -0.40824829046386301, -0.81649658092772603 }; //!< travel direction, CE, unit length
	int    left = -1; //!< index of the segment's left key (-1: no keys)

	//! Direction from the scene towards the light (the CE sun direction), unit length.
	void SunDir(double out[3]) const
	{
		for (int i = 0; i < 3; ++i)
			out[i] = -dirCe[i];
	}
	//! Colour relative to MMD's default light (1 = the default 154 / 255).
	void ColorScale(double out[3]) const
	{
		for (int i = 0; i < 3; ++i)
			out[i] = color[i] / double(kDefaultColor);
	}
};

namespace detail
{
inline bool Normalize(double* v)
{
	const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (!(l > 1e-9))
		return false;
	for (int i = 0; i < 3; ++i)
		v[i] /= l;
	return true;
}
inline State FromKey(const Key& k, int index)
{
	State s;
	double d[3] = { k.dirCe[0], k.dirCe[1], k.dirCe[2] };
	if (Normalize(d))
		for (int i = 0; i < 3; ++i)
			s.dirCe[i] = d[i];
	for (int i = 0; i < 3; ++i)
		s.color[i] = k.color[i];
	s.left = index;
	return s;
}
} // namespace detail

inline State Evaluate(const Motion& m, double frame)
{
	if (m.keys.empty())
		return State();
	const std::vector<Key>& k = m.keys;
	if (frame <= double(k.front().frame))
		return detail::FromKey(k.front(), 0);
	if (frame >= double(k.back().frame))
		return detail::FromKey(k.back(), int(k.size()) - 1);
	const auto it = std::upper_bound(k.begin(), k.end(), frame, [](double f, const Key& key) { return f < double(key.frame); });
	const int  i = int(it - k.begin()) - 1;
	const Key& a = k[std::size_t(i)];
	const Key& b = k[std::size_t(i) + 1];
	State      s = detail::FromKey(a, i);
	const double u = (frame - double(a.frame)) / double(b.frame - a.frame);
	double d[3];
	for (int c = 0; c < 3; ++c)
	{
		s.color[c] = double(a.color[c]) + (double(b.color[c]) - double(a.color[c])) * u;
		d[c] = double(a.dirCe[c]) + (double(b.dirCe[c]) - double(a.dirCe[c])) * u;
	}
	if (detail::Normalize(d))
		for (int c = 0; c < 3; ++c)
			s.dirCe[c] = d[c];
	return s;
}

// ---------------------------------------------------------------- file

namespace detail
{
inline void PutU32(std::vector<std::uint8_t>& o, std::uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		o.push_back(std::uint8_t((v >> (8 * i)) & 0xffu));
}
inline void PutF32(std::vector<std::uint8_t>& o, float f)
{
	std::uint32_t v;
	std::memcpy(&v, &f, 4);
	PutU32(o, v);
}
inline std::uint32_t GetU32(const std::uint8_t* p)
{
	return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}
inline float GetF32(const std::uint8_t* p)
{
	const std::uint32_t v = GetU32(p);
	float               f;
	std::memcpy(&f, &v, 4);
	return f;
}
} // namespace detail

inline std::vector<std::uint8_t> Write(const Motion& m)
{
	std::vector<std::uint8_t> o;
	o.reserve(kHeaderSize + kRecordSize * m.keys.size());
	o.insert(o.end(), kMagic, kMagic + 8);
	detail::PutU32(o, kVersion);
	detail::PutU32(o, std::uint32_t(m.keys.size()));
	detail::PutU32(o, m.LastFrame());
	o.resize(kHeaderSize, 0);
	for (const Key& k : m.keys)
	{
		detail::PutU32(o, k.frame);
		for (float v : k.color)
			detail::PutF32(o, v);
		for (float v : k.dirCe)
			detail::PutF32(o, v);
		detail::PutU32(o, 0);
	}
	return o;
}

//! Parses a .mmdlight; false with `error` set when the bytes are not one (keys must be sorted and unique).
inline bool Read(const std::uint8_t* d, std::size_t n, Motion& out, std::string& error)
{
	out = Motion();
	if (n < kHeaderSize || std::memcmp(d, kMagic, 8) != 0)
	{
		error = "not an MMD light motion (.mmdlight header missing)";
		return false;
	}
	const std::uint32_t version = detail::GetU32(d + 8);
	const std::uint32_t count = detail::GetU32(d + 12);
	if (version != kVersion)
	{
		error = "unsupported .mmdlight version " + std::to_string(version);
		return false;
	}
	if ((n - kHeaderSize) / kRecordSize < count || n != kHeaderSize + kRecordSize * std::size_t(count))
	{
		error = "the .mmdlight is truncated or has trailing bytes";
		return false;
	}
	out.keys.resize(count);
	for (std::uint32_t i = 0; i < count; ++i)
	{
		const std::uint8_t* p = d + kHeaderSize + kRecordSize * std::size_t(i);
		Key&                k = out.keys[i];
		k.frame = detail::GetU32(p);
		for (int c = 0; c < 3; ++c)
		{
			k.color[c] = detail::GetF32(p + 4 + 4 * c);
			k.dirCe[c] = detail::GetF32(p + 16 + 4 * c);
		}
		if (i > 0 && k.frame <= out.keys[i - 1].frame)
		{
			error = "the .mmdlight keys are not sorted by frame";
			return false;
		}
	}
	return true;
}

} // namespace light
} // namespace mmd
