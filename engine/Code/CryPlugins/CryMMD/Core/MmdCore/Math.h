// MmdCore - small value types used by the converter (no engine dependency).
#pragma once

#include <cmath>
#include <cstdint>

namespace mmd
{

struct Vec2
{
	float x = 0.0f, y = 0.0f;
};

struct Vec3
{
	float x = 0.0f, y = 0.0f, z = 0.0f;

	Vec3() = default;
	Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

	Vec3  operator+(const Vec3& o) const { return { x + o.x, y + o.y, z + o.z }; }
	Vec3  operator-(const Vec3& o) const { return { x - o.x, y - o.y, z - o.z }; }
	Vec3  operator*(float s) const       { return { x * s, y * s, z * s }; }
	Vec3  operator-() const              { return { -x, -y, -z }; }
	bool  operator==(const Vec3& o) const { return x == o.x && y == o.y && z == o.z; }
	bool  operator!=(const Vec3& o) const { return !(*this == o); }
	float Dot(const Vec3& o) const       { return x * o.x + y * o.y + z * o.z; }
	Vec3  Cross(const Vec3& o) const     { return { y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x }; }
	float Length() const                 { return std::sqrt(x * x + y * y + z * z); }
	float LengthSq() const               { return x * x + y * y + z * z; }
	Vec3  Normalized() const
	{
		const float l = Length();
		return l > 1e-20f ? Vec3(x / l, y / l, z / l) : Vec3(0.0f, 0.0f, 1.0f);
	}
};

struct Vec4
{
	float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
};

//! Unit quaternion, (x, y, z) vector part, w scalar part. Same component order as CryEngine's Quat.
struct Quat
{
	float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

//! Row-major 3x3 matrix: m[row][col], column vectors (v' = M * v).
struct Mat33
{
	float m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };

	Vec3 operator*(const Vec3& v) const
	{
		return { m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
		         m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
		         m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z };
	}
	Mat33 operator*(const Mat33& o) const
	{
		Mat33 r;
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j)
				r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
		return r;
	}
	Mat33 Transposed() const
	{
		Mat33 r;
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j)
				r.m[i][j] = m[j][i];
		return r;
	}
	float Determinant() const
	{
		return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
		       - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
		       + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
	}
};

inline Mat33 QuatToMatrix(const Quat& q)
{
	Mat33 r;
	const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
	const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
	const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
	r.m[0][0] = 1 - 2 * (yy + zz); r.m[0][1] = 2 * (xy - wz);     r.m[0][2] = 2 * (xz + wy);
	r.m[1][0] = 2 * (xy + wz);     r.m[1][1] = 1 - 2 * (xx + zz); r.m[1][2] = 2 * (yz - wx);
	r.m[2][0] = 2 * (xz - wy);     r.m[2][1] = 2 * (yz + wx);     r.m[2][2] = 1 - 2 * (xx + yy);
	return r;
}

} // namespace mmd
