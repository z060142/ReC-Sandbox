// MmdCore - MMD camera motion (camera VMD): the baked asset `.mmdcam` and its evaluation.
//
// Header only and without dependencies, so the converter, the unit tests and the CryMMD runtime plugin share one evaluator.
//
// .mmdcam (little endian):
//   header 32 bytes: magic "MMDCAM01", u32 version (1), u32 key count, f32 scale (metres per MMD unit, the target model's),
//                    u32 last frame, 8 bytes zero
//   keys, 64 bytes each, sorted by frame, one per frame: u32 frame, f32 distance, f32 target[3], f32 rotation[3] (radians, as
//                    in the VMD), f32 view angle (degrees, vertical), u8 interpolation[24] (as in the VMD), u8 perspective
//                    (1 = perspective, 0 = orthographic; the VMD stores the inverse), 3 bytes zero
// Values are the VMD's, unconverted: the MMD -> CE mapping is applied at evaluation (ToCe), with the same axis map as the model
// (CoordSpace.h: ce = s * (-x, -z, y)).
//
// Evaluation:
//   - the curve of a segment is the later key's; per channel the bytes x1, x2, y1, y2 (/127) at 0 target x, 4 y, 8 z,
//     12 rotation (all three angles), 16 distance, 20 view angle; the weight is y(t) with x(t) = u solved by bisection;
//   - a segment of one frame (keys on adjacent frames) is a cut: the left key holds until the right key's frame;
//   - before the first key the first key, after the last key the last; the perspective flag is the left key's;
//   - MMD space pose: R = Ry(-ry) Rx(-rx) Rz(-rz) (column vectors, right-hand-rule matrices), eye = target + R (0, 0, distance),
//     forward = R (0, 0, 1), up = R (0, 1, 0) (mmd_tools' camera rig, round-tripped with MMD).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace mmd
{
namespace camera
{

constexpr std::size_t   kHeaderSize = 32;
constexpr std::size_t   kRecordSize = 64;
constexpr std::uint32_t kVersion = 1;
constexpr const char*   kMagic = "MMDCAM01"; //!< 8 bytes, no terminator in the file

//! Channel byte offsets inside a key's interpolation[24].
enum Channel : int { kTargetX = 0, kTargetY = 4, kTargetZ = 8, kRotation = 12, kDistance = 16, kFov = 20 };

struct Key
{
	std::uint32_t frame = 0;
	float         distance = -45.0f;
	float         target[3] = { 0.0f, 0.0f, 0.0f };
	float         rotation[3] = { 0.0f, 0.0f, 0.0f }; //!< radians, rx ry rz as stored in the VMD
	float         fovDeg = 30.0f;                      //!< vertical, degrees
	std::uint8_t  interp[24] = { 20, 107, 20, 107, 20, 107, 20, 107, 20, 107, 20, 107,
	                             20, 107, 20, 107, 20, 107, 20, 107, 20, 107, 20, 107 };
	bool          perspective = true;
};

struct Motion
{
	float            scale = 0.08f; //!< metres per MMD unit (the target model's)
	std::vector<Key> keys;          //!< sorted by frame, unique frames

	std::uint32_t LastFrame() const { return keys.empty() ? 0u : keys.back().frame; }
};

//! The value of one MMD bezier curve (control points in bytes / 127) at u in [0, 1].
inline double BezierWeight(const std::uint8_t* c, double u)
{
	// c = x1, x2, y1, y2
	const double x1 = c[0] / 127.0, x2 = c[1] / 127.0, y1 = c[2] / 127.0, y2 = c[3] / 127.0;
	auto cubic = [](double t, double p1, double p2) {
		const double it = 1.0 - t;
		return 3.0 * it * it * t * p1 + 3.0 * it * t * t * p2 + t * t * t;
	};
	if (u <= 0.0)
		return 0.0;
	if (u >= 1.0)
		return 1.0;
	double lo = 0.0, hi = 1.0;
	for (int i = 0; i < 60; ++i)
	{
		const double mid = 0.5 * (lo + hi);
		if (cubic(mid, x1, x2) < u)
			lo = mid;
		else
			hi = mid;
	}
	return cubic(0.5 * (lo + hi), y1, y2);
}

//! The camera's parameters at a (fractional) frame, MMD space and units.
struct State
{
	double target[3] = { 0.0, 0.0, 0.0 };
	double rotation[3] = { 0.0, 0.0, 0.0 };
	double distance = -45.0;
	double fovDeg = 30.0;
	bool   perspective = true;
	int    left = -1;      //!< index of the segment's left key (-1: no keys)
	bool   cut = false;    //!< the frame lies inside a one-frame segment (held at the left key)
};

inline State FromKey(const Key& k, int index)
{
	State s;
	for (int i = 0; i < 3; ++i)
	{
		s.target[i] = k.target[i];
		s.rotation[i] = k.rotation[i];
	}
	s.distance = k.distance;
	s.fovDeg = k.fovDeg;
	s.perspective = k.perspective;
	s.left = index;
	return s;
}

inline State Evaluate(const Motion& m, double frame)
{
	if (m.keys.empty())
		return State();
	const std::vector<Key>& k = m.keys;
	if (frame <= double(k.front().frame))
		return FromKey(k.front(), 0);
	if (frame >= double(k.back().frame))
		return FromKey(k.back(), int(k.size()) - 1);
	// last key with frame <= `frame`
	const auto it = std::upper_bound(k.begin(), k.end(), frame, [](double f, const Key& key) { return f < double(key.frame); });
	const int  i = int(it - k.begin()) - 1;
	const Key& a = k[std::size_t(i)];
	const Key& b = k[std::size_t(i) + 1];
	State      s = FromKey(a, i);
	if (b.frame - a.frame <= 1u)
	{
		s.cut = true;   // MMD's cut: adjacent keys, no blend between them
		return s;
	}
	const double u = (frame - double(a.frame)) / double(b.frame - a.frame);
	auto lerp = [](double x, double y, double w) { return x + (y - x) * w; };
	const double wx = BezierWeight(b.interp + kTargetX, u), wy = BezierWeight(b.interp + kTargetY, u), wz = BezierWeight(b.interp + kTargetZ, u);
	const double wr = BezierWeight(b.interp + kRotation, u), wd = BezierWeight(b.interp + kDistance, u), wf = BezierWeight(b.interp + kFov, u);
	s.target[0] = lerp(a.target[0], b.target[0], wx);
	s.target[1] = lerp(a.target[1], b.target[1], wy);
	s.target[2] = lerp(a.target[2], b.target[2], wz);
	for (int c = 0; c < 3; ++c)
		s.rotation[c] = lerp(a.rotation[c], b.rotation[c], wr);
	s.distance = lerp(a.distance, b.distance, wd);
	s.fovDeg = lerp(a.fovDeg, b.fovDeg, wf);
	return s;
}

//! Camera frame of a state in MMD space (units): eye, forward (view direction), up.
inline void MmdFrame(const State& s, double eye[3], double fwd[3], double up[3])
{
	const double cx = std::cos(-s.rotation[0]), sx = std::sin(-s.rotation[0]);
	const double cy = std::cos(-s.rotation[1]), sy = std::sin(-s.rotation[1]);
	const double cz = std::cos(-s.rotation[2]), sz = std::sin(-s.rotation[2]);
	// R = Ry * Rx * Rz
	const double rz[3][3] = { { cz, -sz, 0 }, { sz, cz, 0 }, { 0, 0, 1 } };
	const double rx[3][3] = { { 1, 0, 0 }, { 0, cx, -sx }, { 0, sx, cx } };
	const double ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
	double       t[3][3], r[3][3];
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			t[i][j] = rx[i][0] * rz[0][j] + rx[i][1] * rz[1][j] + rx[i][2] * rz[2][j];
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			r[i][j] = ry[i][0] * t[0][j] + ry[i][1] * t[1][j] + ry[i][2] * t[2][j];
	for (int i = 0; i < 3; ++i)
	{
		fwd[i] = r[i][2];
		up[i] = r[i][1];
		eye[i] = s.target[i] + r[i][2] * s.distance;
	}
}

//! The camera in CE space relative to the model's origin (metres): position, view direction (+Y of a CE camera), up (+Z) and
//! right (+X) = forward x up; vertical FOV in radians.
struct Pose
{
	double position[3] = { 0, 0, 0 };
	double forward[3] = { 0, 1, 0 };
	double up[3] = { 0, 0, 1 };
	double right[3] = { 1, 0, 0 };
	double fovRad = 0.5235987755982988;
	bool   perspective = true;
};

inline Pose ToCe(const State& s, double scale)
{
	double eye[3], fwd[3], up[3];
	MmdFrame(s, eye, fwd, up);
	auto map = [](const double* v, double* o) { o[0] = -v[0]; o[1] = -v[2]; o[2] = v[1]; };
	Pose p;
	map(eye, p.position);
	for (double& v : p.position)
		v *= scale;
	map(fwd, p.forward);
	map(up, p.up);
	// the axis map is a reflection: derive right so that (right, forward, up) is a right-handed CE camera frame
	p.right[0] = p.forward[1] * p.up[2] - p.forward[2] * p.up[1];
	p.right[1] = p.forward[2] * p.up[0] - p.forward[0] * p.up[2];
	p.right[2] = p.forward[0] * p.up[1] - p.forward[1] * p.up[0];
	p.fovRad = s.fovDeg * 3.14159265358979323846 / 180.0;
	p.perspective = s.perspective;
	return p;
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
	detail::PutF32(o, m.scale);
	detail::PutU32(o, m.LastFrame());
	o.resize(kHeaderSize, 0);
	for (const Key& k : m.keys)
	{
		detail::PutU32(o, k.frame);
		detail::PutF32(o, k.distance);
		for (float v : k.target)
			detail::PutF32(o, v);
		for (float v : k.rotation)
			detail::PutF32(o, v);
		detail::PutF32(o, k.fovDeg);
		o.insert(o.end(), k.interp, k.interp + 24);
		o.push_back(k.perspective ? 1 : 0);
		o.push_back(0);
		o.push_back(0);
		o.push_back(0);
	}
	return o;
}

//! Parses a .mmdcam; false with `error` set when the bytes are not one (keys must be sorted and unique).
inline bool Read(const std::uint8_t* d, std::size_t n, Motion& out, std::string& error)
{
	out = Motion();
	if (n < kHeaderSize || std::memcmp(d, kMagic, 8) != 0)
	{
		error = "not an MMD camera motion (.mmdcam header missing)";
		return false;
	}
	const std::uint32_t version = detail::GetU32(d + 8);
	const std::uint32_t count = detail::GetU32(d + 12);
	if (version != kVersion)
	{
		error = "unsupported .mmdcam version " + std::to_string(version);
		return false;
	}
	if ((n - kHeaderSize) / kRecordSize < count || n != kHeaderSize + kRecordSize * std::size_t(count))
	{
		error = "the .mmdcam is truncated or has trailing bytes";
		return false;
	}
	out.scale = detail::GetF32(d + 16);
	if (!(out.scale > 0.0f))
	{
		error = "the .mmdcam has no valid scale";
		return false;
	}
	out.keys.resize(count);
	for (std::uint32_t i = 0; i < count; ++i)
	{
		const std::uint8_t* p = d + kHeaderSize + kRecordSize * std::size_t(i);
		Key&                k = out.keys[i];
		k.frame = detail::GetU32(p);
		k.distance = detail::GetF32(p + 4);
		for (int c = 0; c < 3; ++c)
		{
			k.target[c] = detail::GetF32(p + 8 + 4 * c);
			k.rotation[c] = detail::GetF32(p + 20 + 4 * c);
		}
		k.fovDeg = detail::GetF32(p + 32);
		std::memcpy(k.interp, p + 36, 24);
		k.perspective = p[60] != 0;
		if (i > 0 && k.frame <= out.keys[i - 1].frame)
		{
			error = "the .mmdcam keys are not sorted by frame";
			return false;
		}
	}
	return true;
}

} // namespace camera
} // namespace mmd
