// Minimal stand-in for Cry3DEngine's StdAfx.h, so that the engine's tangent-space source
// Code/CryEngine/Cry3DEngine/MeshCompiler/TangentSpaceCalculation.cpp compiles unchanged inside
// MmdCore without CryCommon/CrySystem.
//
// Only what that translation unit uses is provided, with the same semantics as CryCommon:
//   Vec3 (len, len2, Dot, cross, normalize -> Vec3&, IsZero(e=0)), Vec2, uint32, string::Format,
//   acos_tpl, fsgnf (sign with 0 -> 0), _isnan.
// The engine source is referenced in place; nothing under Code/CryEngine is copied or modified.
#pragma once

#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

typedef std::uint32_t uint32;

namespace mmd_engine_shim
{

struct Vec2
{
	float x, y;
	Vec2() : x(0.0f), y(0.0f) {}
	Vec2(float x_, float y_) : x(x_), y(y_) {}
};

struct Vec3
{
	float x, y, z;
	Vec3() : x(0.0f), y(0.0f), z(0.0f) {}
	Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

	Vec3  operator+(const Vec3& o) const { return Vec3(x + o.x, y + o.y, z + o.z); }
	Vec3  operator-(const Vec3& o) const { return Vec3(x - o.x, y - o.y, z - o.z); }
	Vec3  operator*(float s) const       { return Vec3(x * s, y * s, z * s); }
	float operator*(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; } // CryCommon: dot product
	bool  operator==(const Vec3& o) const { return x == o.x && y == o.y && z == o.z; }
	float Dot(const Vec3& o) const       { return x * o.x + y * o.y + z * o.z; }
	Vec3  cross(const Vec3& o) const     { return Vec3(y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x); }
	Vec3  Cross(const Vec3& o) const     { return cross(o); }
	float len() const                    { return std::sqrt(x * x + y * y + z * z); }
	float len2() const                   { return x * x + y * y + z * z; }
	bool  IsZero(float e = 0.0f) const   { return x * x <= e * e && y * y <= e * e && z * z <= e * e; }

	//! Same as CryCommon Vec3_tpl::normalize(): in place, (0,0,1) for a null vector.
	Vec3& normalize()
	{
		const float l2 = x * x + y * y + z * z;
		if (l2 > 1e-20f)
		{
			const float rlen = 1.0f / std::sqrt(l2);
			x *= rlen;
			y *= rlen;
			z *= rlen;
		}
		else
		{
			x = 0.0f;
			y = 0.0f;
			z = 1.0f;
		}
		return *this;
	}
};

class string : public std::string
{
public:
	using std::string::string;
	string() = default;
	string(const std::string& s) : std::string(s) {}

	void Format(const char* fmt, ...)
	{
		char    buf[1024];
		va_list args;
		va_start(args, fmt);
		std::vsnprintf(buf, sizeof(buf), fmt, args);
		va_end(args);
		assign(buf);
	}
};

inline double acos_tpl(double v)
{
	return std::acos(v < -1.0 ? -1.0 : (v > 1.0 ? 1.0 : v));
}

inline float fsgnf(float f)
{
	return f > 0.0f ? 1.0f : (f < 0.0f ? -1.0f : 0.0f);
}

} // namespace mmd_engine_shim

using mmd_engine_shim::Vec2;
using mmd_engine_shim::Vec3;
using mmd_engine_shim::string;
using mmd_engine_shim::acos_tpl;
using mmd_engine_shim::fsgnf;
