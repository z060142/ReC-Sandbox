// MmdCore - double precision rigid-transform math for the MMD skeleton solver.
//
// Conventions (the same as glm, which the reference implementation saba uses):
//   - column vectors: v' = M v; a quaternion rotates v as q v q*;
//   - quaternion product a * b applies b first, then a;
//   - DMat3::m[row][col].
// Bone transforms in MMD never carry scale, so a global transform is a rotation plus a translation
// (RigidTransform), which is exactly equivalent to saba's translate * rotate * scale(1) matrices.
#pragma once

#include <cmath>

namespace mmd
{

struct DVec3
{
	double x = 0.0, y = 0.0, z = 0.0;

	DVec3() = default;
	DVec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}

	DVec3  operator+(const DVec3& o) const { return { x + o.x, y + o.y, z + o.z }; }
	DVec3  operator-(const DVec3& o) const { return { x - o.x, y - o.y, z - o.z }; }
	DVec3  operator*(double s) const       { return { x * s, y * s, z * s }; }
	DVec3  operator-() const               { return { -x, -y, -z }; }
	DVec3& operator+=(const DVec3& o)      { x += o.x; y += o.y; z += o.z; return *this; }
	double operator[](int i) const         { return i == 0 ? x : (i == 1 ? y : z); }
	double& operator[](int i)              { return i == 0 ? x : (i == 1 ? y : z); }
	double Dot(const DVec3& o) const       { return x * o.x + y * o.y + z * o.z; }
	DVec3  Cross(const DVec3& o) const     { return { y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x }; }
	double Length() const                  { return std::sqrt(x * x + y * y + z * z); }
	DVec3  Normalized() const
	{
		const double l = Length();
		return l > 0.0 ? DVec3(x / l, y / l, z / l) : DVec3(0.0, 0.0, 0.0);
	}
};

struct DQuat
{
	double x = 0.0, y = 0.0, z = 0.0, w = 1.0;

	DQuat() = default;
	DQuat(double x_, double y_, double z_, double w_) : x(x_), y(y_), z(z_), w(w_) {}

	static DQuat Identity() { return DQuat(); }

	DQuat operator*(const DQuat& b) const
	{
		return { w * b.x + x * b.w + y * b.z - z * b.y,
		         w * b.y - x * b.z + y * b.w + z * b.x,
		         w * b.z + x * b.y - y * b.x + z * b.w,
		         w * b.w - x * b.x - y * b.y - z * b.z };
	}
	DQuat  operator-() const { return { -x, -y, -z, -w }; }
	double Dot(const DQuat& b) const { return x * b.x + y * b.y + z * b.z + w * b.w; }
	double Length() const { return std::sqrt(Dot(*this)); }
	DQuat  Conjugate() const { return { -x, -y, -z, w }; }
	//! Inverse of a unit quaternion (the conjugate), as glm::inverse does for normalised input.
	DQuat  Inverse() const
	{
		const double n = Dot(*this);
		return n > 0.0 ? DQuat(-x / n, -y / n, -z / n, w / n) : DQuat();
	}
	DQuat Normalized() const
	{
		const double l = Length();
		return l > 0.0 ? DQuat(x / l, y / l, z / l, w / l) : DQuat();
	}
	DVec3 Rotate(const DVec3& v) const
	{
		// v' = v + 2 w (u x v) + 2 u x (u x v), u = (x, y, z); valid for unit quaternions.
		const DVec3 u(x, y, z);
		const DVec3 t = u.Cross(v) * 2.0;
		return v + t * w + u.Cross(t);
	}

	//! Rotation by angle (radians) about axis (normalised here), as glm::angleAxis / glm::rotate(I,...).
	static DQuat AngleAxis(double angle, const DVec3& axis)
	{
		const DVec3  a = axis.Normalized();
		const double s = std::sin(angle * 0.5);
		return { a.x * s, a.y * s, a.z * s, std::cos(angle * 0.5) };
	}
};

//! Exact spherical interpolation on the shortest arc (no linear fallback near
//! identity). Extrapolates for a outside [0, 1] (negative append ratios). Inputs must be unit
//! quaternions; the result is normalised. The half-angle is computed as 2 atan2(|x - z|, |x + z|),
//! which stays accurate for nearly equal inputs where acos(dot) loses all precision.
inline DQuat Slerp(const DQuat& x, const DQuat& y, double a)
{
	DQuat z = y;
	if (x.Dot(y) < 0.0)
		z = -y;
	const DQuat  dm(x.x - z.x, x.y - z.y, x.z - z.z, x.w - z.w);
	const DQuat  dp(x.x + z.x, x.y + z.y, x.z + z.z, x.w + z.w);
	const double theta = 2.0 * std::atan2(dm.Length(), dp.Length()); // angle between x and z in 4D
	if (theta == 0.0)
		return x.Normalized();
	const double d = std::sin(theta);
	const double s0 = std::sin((1.0 - a) * theta) / d, s1 = std::sin(a * theta) / d;
	return DQuat(s0 * x.x + s1 * z.x, s0 * x.y + s1 * z.y, s0 * x.z + s1 * z.z, s0 * x.w + s1 * z.w).Normalized();
}

struct DMat3
{
	double m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };

	static DMat3 FromQuat(const DQuat& q)
	{
		DMat3        r;
		const double xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
		const double xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
		const double wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
		r.m[0][0] = 1 - 2 * (yy + zz); r.m[0][1] = 2 * (xy - wz);     r.m[0][2] = 2 * (xz + wy);
		r.m[1][0] = 2 * (xy + wz);     r.m[1][1] = 1 - 2 * (xx + zz); r.m[1][2] = 2 * (yz - wx);
		r.m[2][0] = 2 * (xz - wy);     r.m[2][1] = 2 * (yz + wx);     r.m[2][2] = 1 - 2 * (xx + yy);
		return r;
	}

	//! Rotation matrix -> unit quaternion (largest-component method, as glm::quat_cast).
	DQuat ToQuat() const
	{
		const double fourX = m[0][0] - m[1][1] - m[2][2];
		const double fourY = m[1][1] - m[0][0] - m[2][2];
		const double fourZ = m[2][2] - m[0][0] - m[1][1];
		const double fourW = m[0][0] + m[1][1] + m[2][2];
		int          biggest = 0;
		double       big = fourW;
		if (fourX > big) { big = fourX; biggest = 1; }
		if (fourY > big) { big = fourY; biggest = 2; }
		if (fourZ > big) { big = fourZ; biggest = 3; }
		const double v = std::sqrt(big + 1.0) * 0.5;
		const double k = 0.25 / v;
		switch (biggest)
		{
		case 0:  return DQuat((m[2][1] - m[1][2]) * k, (m[0][2] - m[2][0]) * k, (m[1][0] - m[0][1]) * k, v);
		case 1:  return DQuat(v, (m[1][0] + m[0][1]) * k, (m[0][2] + m[2][0]) * k, (m[2][1] - m[1][2]) * k);
		case 2:  return DQuat((m[1][0] + m[0][1]) * k, v, (m[2][1] + m[1][2]) * k, (m[0][2] - m[2][0]) * k);
		default: return DQuat((m[0][2] + m[2][0]) * k, (m[2][1] + m[1][2]) * k, v, (m[1][0] - m[0][1]) * k);
		}
	}
};

//! Rotation followed by translation: p' = r p + t. Compose(a, b) applies b first.
struct RigidTransform
{
	DQuat r;
	DVec3 t;

	RigidTransform() = default;
	RigidTransform(const DQuat& r_, const DVec3& t_) : r(r_), t(t_) {}

	RigidTransform operator*(const RigidTransform& b) const { return { r * b.r, t + r.Rotate(b.t) }; }
	DVec3          TransformPoint(const DVec3& p) const     { return t + r.Rotate(p); }
	RigidTransform Inverse() const
	{
		const DQuat ri = r.Conjugate();
		return { ri, -ri.Rotate(t) };
	}
};

//! Angle in degrees between two rotations (sign-independent).
inline double RotationDifferenceDegrees(const DQuat& a, const DQuat& b)
{
	double d = std::fabs(a.Normalized().Dot(b.Normalized()));
	if (d > 1.0)
		d = 1.0;
	return 2.0 * std::acos(d) * 57.29577951308232;
}

} // namespace mmd
