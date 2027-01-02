// MmdCore - MMD <-> CRYENGINE coordinate conversion.
//
// MMD: left-handed, Y up, the model faces -Z, the model's left side is at +X, 1 unit = 0.08 m (default).
// CE : right-handed, Z up, the character faces +Y, its left side is at -X, metres.
//
// Position map:  ce = scale * R * mmd,  R = [[-1,0,0],[0,0,-1],[0,1,0]]  i.e. (x,y,z) -> (-x,-z,y).
// det(R) = -1: the map is a reflection. Consequences, all handled here and nowhere else:
//   - triangle winding flips (a,b,c) -> (a,c,b);
//   - normals use the same R (R is orthogonal, so R^-T = R);
//   - rotations are conjugated: A_ce = R * A_mmd * R^T. For a quaternion that is
//     axis_ce = det(R) * R * axis_mmd = -R * axis_mmd, same angle.
#pragma once

#include "Math.h"

namespace mmd
{

struct CoordSpace
{
	float scale = 0.08f; //!< metres per MMD unit

	static Mat33 AxisMatrix()
	{
		Mat33 r;
		r.m[0][0] = -1; r.m[0][1] = 0; r.m[0][2] = 0;
		r.m[1][0] = 0;  r.m[1][1] = 0; r.m[1][2] = -1;
		r.m[2][0] = 0;  r.m[2][1] = 1; r.m[2][2] = 0;
		return r;
	}

	//! Direction (no scale), also used for normals.
	static Vec3 Direction(const Vec3& v) { return { -v.x, -v.z, v.y }; }

	//! Position / offset in metres.
	Vec3 Position(const Vec3& v) const { return Direction(v) * scale; }

	//! Rotation conjugated by the reflection.
	static Quat Rotation(const Quat& q)
	{
		const Vec3 axis = Direction(Vec3(q.x, q.y, q.z));
		return { -axis.x, -axis.y, -axis.z, q.w };
	}
};

} // namespace mmd
