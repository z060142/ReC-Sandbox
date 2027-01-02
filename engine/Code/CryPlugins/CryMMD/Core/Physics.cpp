// MmdCore - physics plan (see MmdCore/Physics.h for the classification rules).
#include "MmdCore/Physics.h"
#include "MmdCore/CoordSpace.h"
#include "MmdCore/Json.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>
#include <set>

namespace mmd
{

namespace
{

constexpr float kPi = 3.14159265358979f;
constexpr float kDeg = 180.0f / kPi;
//! Rope collider bits: geom_colltype7..12 (physinterface.h geom_flags). 0..5 have engine meanings
//! (player, explosion, vehicle, foliage, debris), 6 marks cloth proxies, 13..15 foliage proxy, obstruct, ray.
constexpr int kFirstColliderBit = 7;
constexpr int kColliderBitCount = 6;

void Diag(IConvertListener* l, Severity s, const char* code, const std::string& msg, const std::string& where = std::string())
{
	if (l)
		l->OnDiagnostic(Diagnostic{ s, code, msg, where });
}

Mat33 RotX(float a) { Mat33 m; const float c = std::cos(a), s = std::sin(a); m.m[1][1] = c; m.m[1][2] = -s; m.m[2][1] = s; m.m[2][2] = c; return m; }
Mat33 RotY(float a) { Mat33 m; const float c = std::cos(a), s = std::sin(a); m.m[0][0] = c; m.m[0][2] = s; m.m[2][0] = -s; m.m[2][2] = c; return m; }
Mat33 RotZ(float a) { Mat33 m; const float c = std::cos(a), s = std::sin(a); m.m[0][0] = c; m.m[0][1] = -s; m.m[1][0] = s; m.m[1][1] = c; return m; }

//! PMX rigid body / joint rotation: Euler angles as stored, applied Y * X * Z (MMD's yaw-pitch-roll,
//! as saba's MMDPhysics builds the body and joint frames).
Mat33 PmxEuler(const Vec3& r) { return RotY(r.y) * RotX(r.x) * RotZ(r.z); }

Vec3 Column(const Mat33& m, int c) { return { m.m[0][c], m.m[1][c], m.m[2][c] }; }

bool Locked(const PmxJoint& j)
{
	const float e = 1e-6f;
	auto zero = [e](const Vec3& a, const Vec3& b) { return std::fabs(b.x - a.x) <= e && std::fabs(b.y - a.y) <= e && std::fabs(b.z - a.z) <= e; };
	return zero(j.rotationMin, j.rotationMax) && zero(j.positionMin, j.positionMax);
}

}   // namespace

//! a joint that constrains nothing. Bullet's 6DOF constraint (MMD) leaves an axis
//! free when its lower limit is above its upper one; a translation range beyond 10 MMD units (~1 m) each way is never reached by
//! bodies a few centimetres apart; and no spring pulls on any axis. "錘" (weight) rings join the strands of
//! hair and ribbons this way on some models (lower 1 deg > upper 0 deg, translation +-50): such a joint is not a structural link, so it neither
//! makes a sheet (lateral joint) nor links a chain.
bool InertJoint(const PmxJoint& j)
{
	const float minV[6] = { j.rotationMin.x, j.rotationMin.y, j.rotationMin.z, j.positionMin.x, j.positionMin.y, j.positionMin.z };
	const float maxV[6] = { j.rotationMax.x, j.rotationMax.y, j.rotationMax.z, j.positionMax.x, j.positionMax.y, j.positionMax.z };
	for (int a = 0; a < 6; ++a)
	{
		if (minV[a] > maxV[a])
			continue;   // free (Bullet: lower > upper)
		const bool rot = a < 3;
		if (rot && maxV[a] - minV[a] >= 2.0f * kPi - 1e-3f)
			continue;   // a full turn
		if (!rot && minV[a] <= -10.0f && maxV[a] >= 10.0f)
			continue;   // out of reach
		return false;
	}
	const float sp[6] = { j.springPosition.x, j.springPosition.y, j.springPosition.z, j.springRotation.x, j.springRotation.y, j.springRotation.z };
	for (float s : sp)
		if (s != 0.0f)
			return false;
	return true;
}

namespace
{

//! an open strip's cone runs (the capelet, MMD's free-cone joints) are one VCloth
//! part - rows collide only their rod axes and project once per frame, so the capelet panels folded through the arms and showed
//! their lining; the hinge runs (the rear mantle, MMD's single-axis joints) stay rows.
//! the hinge runs too - on rows the rear mantle tore and flipped its panels (f429, f2024, f1357); as
//! part of the same VCloth (one cloth for the whole strip: no seam) with its top half pinned to the skinning and a weak pull
//! toward its animated shape below (FinalizeSheets defaults) it drapes without turning inside out.
std::string DefaultRunSystem(bool /*mmdHinge*/) { return "vcloth"; }

bool Collides(const PmxRigidBody& a, const PmxRigidBody& b)
{
	// Bullet as MMD uses it: the PMX field holds the groups a body collides WITH.
	return ((1 << b.group) & a.noCollisionMask) != 0 && ((1 << a.group) & b.noCollisionMask) != 0;
}

std::string Camel(const std::string& ascii)
{
	std::string out;
	bool        up = true;
	for (char c : ascii)
	{
		if (c == '_' || c == ' ')
		{
			up = true;
			continue;
		}
		if (up && c >= 'a' && c <= 'z')
			c = static_cast<char>(c - 'a' + 'A');
		up = false;
		out.push_back(c);
	}
	return out.empty() ? std::string("Rope") : out;
}

bool StartsWithNoCase(const std::string& s, const char* p)
{
	for (std::size_t i = 0; p[i]; ++i)
		if (i >= s.size() || std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(p[i])))
			return false;
	return true;
}

std::string Hex(std::uint32_t v)
{
	char b[16];
	std::snprintf(b, sizeof(b), "0x%X", v);
	return b;
}

std::string Num(double v) { return JsonWriter::FormatFloat(static_cast<float>(v)); }

std::string FamilyLabel(const std::string& ascii)
{
	// "Hair_front_A" -> "Hair_front", "Stethoscope_L1" -> "Stethoscope", "Cape_belt_A_L1" -> "Cape_belt_A"
	std::string out;
	std::size_t start = 0;
	while (start <= ascii.size())
	{
		const std::size_t e = ascii.find('_', start);
		const std::string t = ascii.substr(start, e == std::string::npos ? std::string::npos : e - start);
		const bool side = t == "L" || t == "R" || (t.size() <= 3 && (t[0] == 'L' || t[0] == 'R') && t.size() > 1 && std::isdigit(static_cast<unsigned char>(t[1])));
		if (!out.empty() && (t.empty() || std::isdigit(static_cast<unsigned char>(t[0])) || side || (t.size() == 1 && std::isupper(static_cast<unsigned char>(t[0])))))
			break;
		out += (out.empty() ? "" : "_") + t;
		if (e == std::string::npos)
			break;
		start = e + 1;
	}
	return out.empty() ? ascii : out;
}

Quat MatrixToQuat(const Mat33& m)
{
	Quat        q;
	const float tr = m.m[0][0] + m.m[1][1] + m.m[2][2];
	if (tr > 0.0f)
	{
		const float s = std::sqrt(tr + 1.0f) * 2.0f;
		q.w = 0.25f * s; q.x = (m.m[2][1] - m.m[1][2]) / s; q.y = (m.m[0][2] - m.m[2][0]) / s; q.z = (m.m[1][0] - m.m[0][1]) / s;
	}
	else if (m.m[0][0] > m.m[1][1] && m.m[0][0] > m.m[2][2])
	{
		const float s = std::sqrt(1.0f + m.m[0][0] - m.m[1][1] - m.m[2][2]) * 2.0f;
		q.w = (m.m[2][1] - m.m[1][2]) / s; q.x = 0.25f * s; q.y = (m.m[0][1] + m.m[1][0]) / s; q.z = (m.m[0][2] + m.m[2][0]) / s;
	}
	else if (m.m[1][1] > m.m[2][2])
	{
		const float s = std::sqrt(1.0f + m.m[1][1] - m.m[0][0] - m.m[2][2]) * 2.0f;
		q.w = (m.m[0][2] - m.m[2][0]) / s; q.x = (m.m[0][1] + m.m[1][0]) / s; q.y = 0.25f * s; q.z = (m.m[1][2] + m.m[2][1]) / s;
	}
	else
	{
		const float s = std::sqrt(1.0f + m.m[2][2] - m.m[0][0] - m.m[1][1]) * 2.0f;
		q.w = (m.m[1][0] - m.m[0][1]) / s; q.x = (m.m[0][2] + m.m[2][0]) / s; q.y = (m.m[1][2] + m.m[2][1]) / s; q.z = 0.25f * s;
	}
	return q;
}

//! CryEngine's Vec3::GetOrthogonal (Cry_Vector3.h), so the converter can aim PA_HRotation.
Vec3 CryOrthogonal(const Vec3& v)
{
	return 0.81f * (v.x * v.x + v.y * v.y + v.z * v.z) - v.x * v.x < 0 ? Vec3(-v.z, 0, v.x) : Vec3(0, v.z, -v.y);
}

//! v rotated by the unit quaternion q
Vec3 QRot(const Quat& q, const Vec3& v)
{
	const Vec3 u(q.x, q.y, q.z);
	const Vec3 t = u.Cross(v) * 2.0f;
	return v + t * q.w + u.Cross(t);
}

Vec3 RotateAbout(const Vec3& v, const Vec3& axis, float a)
{
	return v * std::cos(a) + axis.Cross(v) * std::sin(a) + axis * (axis.Dot(v) * (1.0f - std::cos(a)));
}

//! Clamp of a CryAnimation pendulum (SocketSimulation.cpp UpdatePendulumSimulation) whose rod is axisN, from one
//! PMX joint limit as written to MMD_Limits ("rx,ry,rz,minx,miny,minz,maxx,maxy,maxz,twist,aIsChild", radians):
//! hinge (type 2) when one swing axis allows at most 5 degrees and the other more than 15, half cone (3) when one
//! side of a swing axis is closed, else cone (1). hn is the hinge axis or the blocked side's normal (perpendicular
//! to the rod); maxAngle in degrees.
void PendulumClamp(const float f[11], const Vec3& axisN, int& type, Vec3& hn, float& maxAngle)
{
	type = 1;
	maxAngle = 30.0f;
	hn = CryOrthogonal(axisN).Normalized();
	const Mat33 J = PmxEuler(Vec3(f[0], f[1], f[2]));
	const int   twist = static_cast<int>(f[9]);
	// MMD-sense rotation axis of each frame axis in CE (x, y change sign in Bullet's mirrored numbers)
	Vec3  axEff[3];
	float lo[3], hi[3], width[3];
	for (int q = 0; q < 3; ++q)
	{
		const Vec3 d = CoordSpace::Direction(Column(J, q)).Normalized();
		axEff[q] = q < 2 ? d : -d;
		lo[q] = f[3 + q] * kDeg;
		hi[q] = f[6 + q] * kDeg;
		width[q] = std::max(std::fabs(lo[q]), std::fabs(hi[q]));
	}
	int sw[2], ns = 0;
	for (int q = 0; q < 3 && ns < 2; ++q)
		if (q != twist)
			sw[ns++] = q;
	maxAngle = std::max(1.0f, std::max(width[sw[0]], width[sw[1]]));
	const int big = width[sw[0]] >= width[sw[1]] ? sw[0] : sw[1], small = big == sw[0] ? sw[1] : sw[0];
	if (width[small] <= 5.0f && width[big] > 15.0f)
	{
		type = 2; // hinge: the rod turns about the big axis only
		hn = (axEff[big] - axisN * axEff[big].Dot(axisN)).Normalized();
		return;
	}
	for (int q : sw)
		if (width[q] > 1.0f && (hi[q] <= 1e-3f || lo[q] >= -1e-3f))
		{
			type = 3; // half cone: the side the MMD limit does not allow is blocked
			const Vec3 m = axEff[q].Cross(axisN); // tip motion for a positive MMD angle
			hn = (hi[q] <= 1e-3f ? m : -m);
			hn = (hn - axisN * hn.Dot(axisN)).Normalized();
			return;
		}
}

//! PA_HRotation (degrees) that makes the engine build the plane normal hn for a rod along axisN: the engine
//! turns axisN.GetOrthogonal() about the rod by this angle.
float PendulumHRotation(const Vec3& axisN, const Vec3& hn)
{
	const Vec3 o = CryOrthogonal(axisN).Normalized();
	float      phi = std::atan2(o.Cross(hn).Dot(axisN), o.Dot(hn)) * kDeg;
	if (phi < 0.0f)
		phi += 360.0f;
	return phi;
}

//! damping ratio of a closed ring's rows (relative damping, per row from the rod length).
constexpr float kSkirtDampingRatio = 0.7f;

//! jiggle: the attachment's stiffness and damping for a natural frequency and damping ratio. The
//! pendulum's stiffness is an acceleration of the bob towards the rest axis (SocketSimulation.cpp UpdatePendulumSimulation:
//! restoring term k sin(angle), angular frequency sqrt(k / L)); the spring's a 1/s^2 constant per unit mass (UpdateSpringSimulation).
//! Both damp the bob's absolute velocity.
float JiggleStiffness(const PhysJiggle& jg, float rodLength)
{
	const float w = 2.0f * kPi * std::max(0.1f, jg.frequencyHz);
	return jg.system == "spring" ? w * w : w * w * rodLength;
}
float JiggleDamping(const PhysJiggle& jg)
{
	return 2.0f * std::max(0.0f, jg.dampingRatio) * 2.0f * kPi * std::max(0.1f, jg.frequencyHz);
}

} // namespace

//! A collider the rope must not see: IgnoreColliders, the cover rule (unless KeepColliders) and, while the chain is
//! a rigid pendulum, the colliders other than the body it lies on (unless KeepColliders).
bool Excluded(const PhysRope& r, const std::string& body)
{
	auto has = [&](const std::vector<std::string>& v) { return std::find(v.begin(), v.end(), body) != v.end(); };
	if (has(r.ignoreColliders))
		return true;
	if (has(r.keepColliders))
		return false;
	return has(r.autoIgnored) || (r.system == "rigid-pendulum" && has(r.rigidIgnored));
}

//! Colliders hit by the same set of ropes share one geom_colltype bit (MMD masks, minus the rope's
//! IgnoreColliders); recomputed after the parameter file is applied.
void AssignColliderBits(PhysicsPlan& plan, const PmxModel& model, IConvertListener* listener)
{
	const auto& rbs = model.rigidBodies;
	plan.groupBits.clear();
	for (PhysRope& r : plan.ropes)
		r.params.collideBits = 0;

	std::map<std::vector<int>, std::vector<int>> patterns; // rope indices -> collider indices
	for (std::size_t ci = 0; ci < plan.colliders.size(); ++ci)
	{
		std::vector<int> hit;
		for (std::size_t ri = 0; ri < plan.ropes.size(); ++ri)
		{
			const PhysRope& rope = plan.ropes[ri];
			const std::string& body = plan.colliders[ci].bodyName;
			if (!rope.enabled || !plan.colliders[ci].enabled || Excluded(rope, body))
				continue;
			bool any = false;
			for (int b : plan.ropes[ri].pmxBodies)
				any |= Collides(rbs[static_cast<std::size_t>(b)], rbs[static_cast<std::size_t>(plan.colliders[ci].pmxBody)]);
			if (any)
				hit.push_back(static_cast<int>(ri));
		}
		if (!hit.empty())
			patterns[hit].push_back(static_cast<int>(ci));
	}
	std::vector<std::pair<std::vector<int>, std::vector<int>>> list(patterns.begin(), patterns.end());
	std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.second.size() > b.second.size(); });
	if (list.size() > static_cast<std::size_t>(kColliderBitCount))
	{
		Diag(listener, Severity::Warning, "MMD-PHYS-MASKS", std::to_string(list.size()) + " distinct collision patterns, " +
		     std::to_string(kColliderBitCount) + " bits available; patterns are merged where the fewest ropes see extra colliders");
		// A merged pattern is seen by the union of both rope sets. Cost = rope-collider pairs added; a merge that
		// would give a rope a collider it excludes on purpose (IgnoreColliders, cover rule) is not allowed.
		auto excluded = [&](int ri, int ci) {
			return Excluded(plan.ropes[static_cast<std::size_t>(ri)], plan.colliders[static_cast<std::size_t>(ci)].bodyName);
		};
		while (list.size() > static_cast<std::size_t>(kColliderBitCount))
		{
			std::size_t bi = 0, bj = 1;
			double      best = 1e30;
			for (std::size_t i = 0; i < list.size(); ++i)
				for (std::size_t j = i + 1; j < list.size(); ++j)
				{
					double cost = 0.0;
					for (int pass = 0; pass < 2; ++pass)
					{
						const auto& from = pass ? list[j] : list[i];
						const auto& to = pass ? list[i] : list[j];
						for (int ri : to.first)
							if (std::find(from.first.begin(), from.first.end(), ri) == from.first.end())
								for (int ci : from.second)
									cost += excluded(ri, ci) ? 1e9 : 1.0;
					}
					if (cost < best)
						best = cost, bi = i, bj = j;
				}
			std::set<int> u(list[bi].first.begin(), list[bi].first.end());
			u.insert(list[bj].first.begin(), list[bj].first.end());
			list[bi].first.assign(u.begin(), u.end());
			list[bi].second.insert(list[bi].second.end(), list[bj].second.begin(), list[bj].second.end());
			list.erase(list.begin() + static_cast<std::ptrdiff_t>(bj));
			if (best >= 1e9)
				Diag(listener, Severity::Warning, "MMD-PHYS-MASKS", "a merge had to give a rope a collider it excludes");
		}
	}
	for (std::size_t k = 0; k < list.size(); ++k)
	{
		const std::uint32_t bit = 1u << (kFirstColliderBit + static_cast<int>(k));
		for (int ci : list[k].second)
			plan.groupBits[ci] = static_cast<int>(bit);
		for (int ri : list[k].first)
			plan.ropes[static_cast<std::size_t>(ri)].params.collideBits |= bit;
	}
}

//! Cover rule. A rope's root vertex is pinned to its tied part; a
//! collider that comes to lie over it cannot be left by rotating the first segment about the root, the engine
//! then pushes the rope apart vertex by vertex. A collider is excluded for a rope when it sits
//! on a bone below the rope's tied bone (it moves relative to the root) and, rotating about one of the bones
//! between it and the tied bone, it can reach the root: the root lies within the collider's distance range from
//! that pivot and within kCoverAngle of the direction from the pivot to the collider's centre (a limb does not
//! fold back onto its own branch), and it lies next to the root already in the bind pose (surface distance at
//! most the collider's own radius - a limb that hangs beside the root). Excluded colliders are listed with the reason in the parameter file; a
//! "KeepColliders" entry there overrides the rule.
void ApplyCoverRule(PhysicsPlan& plan, const PmxModel& model, const CoordSpace& space, IConvertListener* listener)
{
	constexpr float kCoverAngleDeg = 120.0f;
	const auto&     bones = model.bones;
	const int       nBones = static_cast<int>(bones.size());
	auto ceBone = [&](int b) { return space.Position(bones[static_cast<std::size_t>(b)].position); };
	auto parentOf = [&](int b) { return (b >= 0 && b < nBones) ? bones[static_cast<std::size_t>(b)].parent : -1; };
	for (PhysRope& r : plan.ropes)
	{
		r.autoIgnored.clear();
		r.autoIgnoredWhy.clear();
		if (!r.enabled || r.pmxBones.empty())
			continue;
		const int root = r.pmxBones.front();
		// the engine ties the rope to the nearest ancestor joint that carries a proxy
		int tied = parentOf(root);
		for (; tied >= 0; tied = parentOf(tied))
		{
			bool has = false;
			for (const PhysCollider& c : plan.colliders)
				has |= c.enabled && !c.syntheticJoint && c.pmxBone == tied;
			if (has)
				break;
		}
		if (tied < 0)
			continue;
		const Vec3 rootPos = ceBone(root);
		for (const PhysCollider& c : plan.colliders)
		{
			if (!c.enabled || c.pmxBone == tied)
				continue;
			bool hit = false;
			for (int b : r.pmxBodies)
				hit |= Collides(model.rigidBodies[static_cast<std::size_t>(b)], model.rigidBodies[static_cast<std::size_t>(c.pmxBody)]);
			if (!hit)
				continue;
			std::vector<int> pivots; // bones from the collider's bone up to (not including) the tied bone
			int b = c.pmxBone;
			for (; b >= 0 && b != tied; b = parentOf(b))
				pivots.push_back(b);
			if (b != tied)
				continue; // not below the tied bone: moves with an ancestor of the root
			const Vec3 centre = ceBone(c.pmxBone) + c.center;
			std::vector<Vec3> samples;
			float             radius = c.size.x;
			if (c.shape == 2)
				for (int i = 0; i <= 10; ++i)
					samples.push_back(centre + Column(c.basis, 1) * (c.size.y * (static_cast<float>(i) / 5.0f - 1.0f)));
			else if (c.shape == 1)
			{
				radius = 0.0f;
				for (int sx = -1; sx <= 1; sx += 2)
					for (int sy = -1; sy <= 1; sy += 2)
						for (int sz = -1; sz <= 1; sz += 2)
							samples.push_back(centre + Column(c.basis, 0) * (c.size.x * static_cast<float>(sx)) + Column(c.basis, 1) * (c.size.y * static_cast<float>(sy)) +
							                  Column(c.basis, 2) * (c.size.z * static_cast<float>(sz)));
				samples.push_back(centre);
			}
			else
				samples.push_back(centre);
			// (3) the collider is next to the root already in the bind pose: within its own radius of it
			float bindDist = 1e9f, ownRadius = radius;
			if (c.shape == 1)
			{
				const Vec3 l = rootPos - centre;
				const float q[3] = { std::fabs(l.Dot(Column(c.basis, 0))) - c.size.x, std::fabs(l.Dot(Column(c.basis, 1))) - c.size.y,
				                     std::fabs(l.Dot(Column(c.basis, 2))) - c.size.z };
				const Vec3 o(std::max(q[0], 0.0f), std::max(q[1], 0.0f), std::max(q[2], 0.0f));
				bindDist = o.Length() + std::min(std::max(q[0], std::max(q[1], q[2])), 0.0f);
				ownRadius = std::min(c.size.x, std::min(c.size.y, c.size.z));
			}
			else
				for (const Vec3& p : samples)
					bindDist = std::min(bindDist, (rootPos - p).Length() - radius);
			if (bindDist > ownRadius)
				continue;
			for (int pv : pivots)
			{
				const Vec3 piv = ceBone(pv);
				float      dmin = 1e9f, dmax = 0.0f;
				for (const Vec3& p : samples)
				{
					dmin = std::min(dmin, (p - piv).Length() - radius);
					dmax = std::max(dmax, (p - piv).Length() + radius);
				}
				dmin = std::max(0.0f, dmin);
				const float d = (rootPos - piv).Length();
				const Vec3  toC = centre - piv, toR = rootPos - piv;
				const float cosA = toC.Length() > 1e-6f && d > 1e-6f ? toC.Dot(toR) / (toC.Length() * d) : 1.0f;
				const float angle = std::acos(std::max(-1.0f, std::min(1.0f, cosA))) * kDeg;
				if (d < dmin || d > dmax || angle > kCoverAngleDeg)
					continue;
				char why[256];
				std::snprintf(why, sizeof(why), "%.3f m from the pinned root in the bind pose (radius %.3f m) and, rotating about bone %s, it reaches it "
				              "(root %.3f m from the pivot, reach %.3f..%.3f m, %.0f deg off its axis)",
				              bindDist, ownRadius, bones[static_cast<std::size_t>(pv)].name.c_str(), d, dmin, dmax, angle);
				r.autoIgnored.push_back(c.bodyName);
				r.autoIgnoredWhy.push_back(why);
				Diag(listener, Severity::Info, "MMD-PHYS-COVER", "rope '" + r.key + "' does not collide with '" + c.bodyName + "': " + why);
				break;
			}
		}
	}
}

bool CompoundPendulum(const PmxModel& model, const std::vector<int>& bodies, const Vec3& pivot, float scale, float minLength,
                      Vec3& rodDir, float& rodLength)
{
	// Bullet moves a body and the bodies locked to it as one compound body; with the counterweights its centre of
	// mass hangs below the joint in the authored pose. Its small swings about the pivot are those of a
	// pendulum of length I_pivot / (m d) (physical pendulum), d = pivot -> centre of mass.
	float m = 0.0f;
	Vec3  c(0, 0, 0);
	for (int b : bodies)
	{
		const PmxRigidBody& rb = model.rigidBodies[static_cast<std::size_t>(b)];
		m += rb.mass;
		c = c + CoordSpace::Direction(rb.position) * (scale * rb.mass);
	}
	if (m <= 1e-6f)
		return false;
	c = c * (1.0f / m);
	const Vec3  lever = c - pivot;
	const float d = lever.Length();
	if (d < kBalanceMinLever)
		return false;
	float inertia = 0.0f;   // about the pivot, perpendicular to the rod (body own inertia: the largest transverse one)
	for (int b : bodies)
	{
		const PmxRigidBody& rb = model.rigidBodies[static_cast<std::size_t>(b)];
		const Vec3          s = rb.size * scale;
		float               own = 0.0f;
		if (rb.shape == 0)
			own = 0.4f * rb.mass * s.x * s.x;
		else if (rb.shape == 1)
		{
			float e[3] = { 2.0f * s.x, 2.0f * s.y, 2.0f * s.z };
			std::sort(e, e + 3);
			own = rb.mass * (e[1] * e[1] + e[2] * e[2]) / 12.0f;
		}
		else
		{
			const float len = s.y + 2.0f * s.x;   // capsule as a rod over its full length
			own = rb.mass * (len * len / 12.0f + s.x * s.x / 4.0f);
		}
		const Vec3 p = CoordSpace::Direction(rb.position) * scale - pivot;
		inertia += own + rb.mass * p.Dot(p);
	}
	rodDir = lever * (1.0f / d);
	rodLength = std::min(kBalanceMaxRod, std::max(minLength, inertia / (m * d)));
	return true;
}

Expected<PhysicsPlan> BuildPhysicsPlan(const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space,
                                       IConvertListener* listener)
{
	PhysicsPlan plan;
	plan.gravity = 9.8f * 10.0f * space.scale; // saba / MMD: 9.8 * 10 units/s^2
	const auto& rbs = model.rigidBodies;
	const auto& bones = model.bones;
	const int   nb = static_cast<int>(rbs.size());
	const int   nBones = static_cast<int>(bones.size());
	if (nb == 0)
		return plan;

	auto boneName = [&](int b) -> const std::string& { return natural.joints[static_cast<std::size_t>(natural.pmxBoneToJoint[static_cast<std::size_t>(b)])].name; };
	auto ceBone = [&](int b) { return space.Position(bones[static_cast<std::size_t>(b)].position); };

	std::vector<std::vector<int>> bodiesOfBone(static_cast<std::size_t>(nBones));
	for (int i = 0; i < nb; ++i)
		if (rbs[static_cast<std::size_t>(i)].bone >= 0 && rbs[static_cast<std::size_t>(i)].bone < nBones)
			bodiesOfBone[static_cast<std::size_t>(rbs[static_cast<std::size_t>(i)].bone)].push_back(i);
	std::vector<std::vector<int>> jointsOf(static_cast<std::size_t>(nb));
	for (int j = 0; j < static_cast<int>(model.joints.size()); ++j)
	{
		const PmxJoint& pj = model.joints[static_cast<std::size_t>(j)];
		if (pj.rigidBodyA < 0 || pj.rigidBodyA >= nb || pj.rigidBodyB < 0 || pj.rigidBodyB >= nb)
			continue;
		if (InertJoint(pj))
		{
			plan.inertJoints.push_back(j);   // constrains nothing, links nothing
			continue;
		}
		jointsOf[static_cast<std::size_t>(pj.rigidBodyA)].push_back(j);
		jointsOf[static_cast<std::size_t>(pj.rigidBodyB)].push_back(j);
	}
	auto other = [&](int j, int b) { const PmxJoint& pj = model.joints[static_cast<std::size_t>(j)]; return pj.rigidBodyA == b ? pj.rigidBodyB : pj.rigidBodyA; };

	// ---- effectively kinematic: mode 0, or locked (zero range) to an effectively kinematic body
	std::vector<char> kin(static_cast<std::size_t>(nb), 0);
	for (int i = 0; i < nb; ++i)
		kin[static_cast<std::size_t>(i)] = rbs[static_cast<std::size_t>(i)].mode == 0;
	for (bool changed = true; changed;)
	{
		changed = false;
		for (int i = 0; i < nb; ++i)
			if (!kin[static_cast<std::size_t>(i)])
				for (int j : jointsOf[static_cast<std::size_t>(i)])
					if (Locked(model.joints[static_cast<std::size_t>(j)]) && kin[static_cast<std::size_t>(other(j, i))])
					{
						kin[static_cast<std::size_t>(i)] = 1;
						plan.lockedBodies.push_back(i);
						changed = true;
						break;
					}
	}
	std::sort(plan.lockedBodies.begin(), plan.lockedBodies.end());
	if (!plan.inertJoints.empty())
		Diag(listener, Severity::Info, "MMD-PHYS-INERT", std::to_string(plan.inertJoints.size()) +
		     " joints constrain nothing (every axis free or out of reach, no spring; e.g. '" + model.joints[static_cast<std::size_t>(plan.inertJoints.front())].name +
		     "'): ignored - they neither make a sheet nor link a chain");

	// ---- riders: dynamic bodies joined by a locked joint move as one rigid body in MMD. Per group the host is the body
	// whose bone is nearest the skeleton root (then the heaviest, then the lowest index); the others ride on it. A rider is no
	// segment of its own: its bone follows the host's joint through the skeleton when it descends from the host's bone; otherwise
	// it keeps its animated pose (diagnostic). Its free joints count as the host's.
	std::vector<int> weighted(static_cast<std::size_t>(nBones), 0);   // bones that move a vertex
	for (const PmxVertex& v : model.vertices)
		for (int q = 0; q < 4; ++q)
			if (v.bones[q] >= 0 && v.bones[q] < nBones && v.weights[q] > 0.0f)
				weighted[static_cast<std::size_t>(v.bones[q])] = 1;
	std::vector<int> rider(static_cast<std::size_t>(nb), -1);
	{
		auto depth = [&](int bone) { int d = 0; for (int p = bone; p >= 0 && p < nBones && d <= nBones; p = bones[static_cast<std::size_t>(p)].parent) ++d; return d; };
		std::vector<char> seen(static_cast<std::size_t>(nb), 0);
		for (int i = 0; i < nb; ++i)
		{
			if (kin[static_cast<std::size_t>(i)] || seen[static_cast<std::size_t>(i)])
				continue;
			std::vector<int> group, stack = { i };
			seen[static_cast<std::size_t>(i)] = 1;
			while (!stack.empty())
			{
				const int b = stack.back();
				stack.pop_back();
				group.push_back(b);
				for (int j : jointsOf[static_cast<std::size_t>(b)])
				{
					const int o = other(j, b);
					if (!kin[static_cast<std::size_t>(o)] && !seen[static_cast<std::size_t>(o)] && Locked(model.joints[static_cast<std::size_t>(j)]))
					{
						seen[static_cast<std::size_t>(o)] = 1;
						stack.push_back(o);
					}
				}
			}
			if (group.size() < 2)
				continue;
			int h = group.front();
			for (int b : group)
			{
				const int db = depth(rbs[static_cast<std::size_t>(b)].bone), dh = depth(rbs[static_cast<std::size_t>(h)].bone);
				const float mb = rbs[static_cast<std::size_t>(b)].mass, mh = rbs[static_cast<std::size_t>(h)].mass;
				if (db < dh || (db == dh && (mb > mh || (mb == mh && b < h))))
					h = b;
			}
			for (int b : group)
			{
				if (b == h)
					continue;
				rider[static_cast<std::size_t>(b)] = h;
				plan.riderBodies[b] = h;
				const int rb = rbs[static_cast<std::size_t>(b)].bone, hb = rbs[static_cast<std::size_t>(h)].bone;
				bool below = false;
				for (int p = rb; p >= 0 && p < nBones && !below; p = bones[static_cast<std::size_t>(p)].parent)
					below = p == hb;
				if (!below && rb >= 0 && rb < nBones)
					Diag(listener, weighted[static_cast<std::size_t>(rb)] ? Severity::Warning : Severity::Info, "MMD-PHYS-RIDER",
					     "body '" + rbs[static_cast<std::size_t>(b)].name + "' is locked to '" + rbs[static_cast<std::size_t>(h)].name + "' (MMD moves them as one), but its bone " +
					     boneName(rb) + " does not descend from " + boneName(hb) + ": it keeps its animated pose" +
					     (weighted[static_cast<std::size_t>(rb)] ? "" : " (it moves no vertex)"));
			}
		}
		if (!plan.riderBodies.empty())
			Diag(listener, Severity::Info, "MMD-PHYS-RIDER", std::to_string(plan.riderBodies.size()) +
			     " dynamic bodies are locked to another dynamic body and move rigidly with it (no segment of their own)");
	}
	auto excluded = [&](int b) { return kin[static_cast<std::size_t>(b)] || rider[static_cast<std::size_t>(b)] >= 0; };

	// ---- vertical parent among dynamic bodies: the body on the nearest ancestor bone that has a body
	auto ancestorWithBody = [&](int bone) {
		int p = bones[static_cast<std::size_t>(bone)].parent;
		while (p >= 0 && p < nBones && bodiesOfBone[static_cast<std::size_t>(p)].empty())
			p = bones[static_cast<std::size_t>(p)].parent;
		return (p >= 0 && p < nBones) ? p : -1;
	};
	std::vector<int> vparent(static_cast<std::size_t>(nb), -1);
	std::vector<std::vector<int>> vchildren(static_cast<std::size_t>(nb));
	std::vector<char> hasLateral(static_cast<std::size_t>(nb), 0);
	for (int i = 0; i < nb; ++i)
	{
		if (kin[static_cast<std::size_t>(i)])
			continue;
		if (rider[static_cast<std::size_t>(i)] >= 0)
		{
			// a rider's free joints to other dynamic bodies are its host's lateral joints
			const int h = rider[static_cast<std::size_t>(i)];
			for (int j : jointsOf[static_cast<std::size_t>(i)])
			{
				const int o = other(j, i);
				if (!kin[static_cast<std::size_t>(o)] && o != h && rider[static_cast<std::size_t>(o)] != h && !Locked(model.joints[static_cast<std::size_t>(j)]))
					hasLateral[static_cast<std::size_t>(h)] = 1;
			}
			continue;
		}
		const int pb = ancestorWithBody(rbs[static_cast<std::size_t>(i)].bone);
		for (int j : jointsOf[static_cast<std::size_t>(i)])
		{
			const int o = other(j, i);
			if (kin[static_cast<std::size_t>(o)] || rider[static_cast<std::size_t>(o)] == i)
				continue;
			if (rbs[static_cast<std::size_t>(o)].bone == pb)
				vparent[static_cast<std::size_t>(i)] = o;
			else if (ancestorWithBody(rbs[static_cast<std::size_t>(o)].bone) != rbs[static_cast<std::size_t>(i)].bone && !Locked(model.joints[static_cast<std::size_t>(j)]))
				hasLateral[static_cast<std::size_t>(i)] = 1;
		}
	}
	for (int i = 0; i < nb; ++i)
		if (vparent[static_cast<std::size_t>(i)] >= 0)
			vchildren[static_cast<std::size_t>(vparent[static_cast<std::size_t>(i)])].push_back(i);
	// sheet: the vertical subtree holds a body with a free lateral joint
	std::vector<char> sheet(static_cast<std::size_t>(nb), 0);
	std::function<bool(int)> subtreeLateral = [&](int b) {
		bool r = hasLateral[static_cast<std::size_t>(b)] != 0;
		for (int c : vchildren[static_cast<std::size_t>(b)])
			r = subtreeLateral(c) || r;
		sheet[static_cast<std::size_t>(b)] = r;
		return r;
	};
	for (int i = 0; i < nb; ++i)
		if (!excluded(i) && vparent[static_cast<std::size_t>(i)] < 0)
			subtreeLateral(i);
	// A column that continues a sheet column below its last lateral row (the parent sheet body has this
	// body as its only dynamic child) is part of the sheet; a chain that branches off a sheet body next to
	// the sheet's own continuation (belts hanging from a cape bone) stays a rope.
	std::function<void(int)> markSheet = [&](int b) {
		sheet[static_cast<std::size_t>(b)] = 1;
		for (int c : vchildren[static_cast<std::size_t>(b)])
			markSheet(c);
	};
	for (int i = 0; i < nb; ++i)
	{
		const int p = vparent[static_cast<std::size_t>(i)];
		if (!excluded(i) && !sheet[static_cast<std::size_t>(i)] && p >= 0 && sheet[static_cast<std::size_t>(p)] &&
		    vchildren[static_cast<std::size_t>(p)].size() == 1)
			markSheet(i);
	}

	// sheets: connected components of sheet bodies (over any joint between sheet bodies)
	{
		std::vector<int> comp(static_cast<std::size_t>(nb), -1);
		for (int i = 0; i < nb; ++i)
		{
			if (!sheet[static_cast<std::size_t>(i)] || comp[static_cast<std::size_t>(i)] >= 0)
				continue;
			PhysSheet s;
			std::vector<int> stack = { i };
			comp[static_cast<std::size_t>(i)] = static_cast<int>(plan.sheets.size());
			while (!stack.empty())
			{
				const int b = stack.back();
				stack.pop_back();
				s.pmxBodies.push_back(b);
				s.pmxBones.push_back(rbs[static_cast<std::size_t>(b)].bone);
				for (int j : jointsOf[static_cast<std::size_t>(b)])
				{
					const int o = other(j, b);
					if (sheet[static_cast<std::size_t>(o)] && comp[static_cast<std::size_t>(o)] < 0)
					{
						comp[static_cast<std::size_t>(o)] = comp[static_cast<std::size_t>(i)];
						stack.push_back(o);
					}
				}
			}
			std::sort(s.pmxBodies.begin(), s.pmxBodies.end());
			std::sort(s.pmxBones.begin(), s.pmxBones.end());
			std::set<std::string> labels;
			for (int b : s.pmxBones)
				labels.insert(FamilyLabel(boneName(b)));
			for (const std::string& l : labels)
				s.label += (s.label.empty() ? "" : "+") + l;
			plan.sheets.push_back(std::move(s));
		}
	}

	// ---- chains: non-sheet dynamic bodies, linked parent -> child (first child by bone index continues)
	std::vector<char> inChain(static_cast<std::size_t>(nb), 0);
	auto isRopeBody = [&](int b) { return !excluded(b) && !sheet[static_cast<std::size_t>(b)]; };
	std::vector<int> roots;
	for (int i = 0; i < nb; ++i)
		if (isRopeBody(i) && (vparent[static_cast<std::size_t>(i)] < 0 || !isRopeBody(vparent[static_cast<std::size_t>(i)])))
			roots.push_back(i);
	// locked chains are listed too (disabled), so the parameter file can switch them on
	std::vector<int> lockedRoots;
	for (int b : plan.lockedBodies)
		if (rbs[static_cast<std::size_t>(b)].mode != 0)
			lockedRoots.push_back(b);
	std::sort(roots.begin(), roots.end(), [&](int a, int b) { return rbs[static_cast<std::size_t>(a)].bone < rbs[static_cast<std::size_t>(b)].bone; });

	auto build = [&](int root, bool locked) {
		PhysRope r;
		r.enabled = !locked;
		int b = root;
		while (b >= 0)
		{
			if (bodiesOfBone[static_cast<std::size_t>(rbs[static_cast<std::size_t>(b)].bone)].size() > 1)
				Diag(listener, Severity::Warning, "MMD-PHYS-MULTIBODY", "bone " + boneName(rbs[static_cast<std::size_t>(b)].bone) +
				     " carries several rigid bodies; the rope uses '" + rbs[static_cast<std::size_t>(b)].name + "'");
			r.pmxBodies.push_back(b);
			r.pmxBones.push_back(rbs[static_cast<std::size_t>(b)].bone);
			inChain[static_cast<std::size_t>(b)] = 1;
			int next = -1;
			if (!locked)
			{
				std::vector<int> kids;
				for (int c : vchildren[static_cast<std::size_t>(b)])
					if (isRopeBody(c) && !inChain[static_cast<std::size_t>(c)])
						kids.push_back(c);
				std::sort(kids.begin(), kids.end(), [&](int x, int y) { return rbs[static_cast<std::size_t>(x)].bone < rbs[static_cast<std::size_t>(y)].bone; });
				if (!kids.empty())
				{
					next = kids.front();
					if (kids.size() > 1)
						r.tree = true;
				}
			}
			b = next;
		}
		return r;
	};
	for (int root : roots)
		plan.ropes.push_back(build(root, false));
	// a branching tree of dynamic bodies. The first child (by bone index) continues the chain; every other child
	// starts a chain of its own hanging from the branch body (in older versions those bodies were left unsimulated). Every chain of such a
	// tree is a set of CryAnimation pendulums (one per segment, below): a pendulum's redirect moves all descendants of its joint,
	// while a CryPhysics rope writes back only its own first-child path (Job_Physics_SynchronizeFromAux) and would leave a side
	// branch behind.
	{
		std::vector<int> topOf;   // per rope: the root chain of its tree
		for (std::size_t k = 0; k < plan.ropes.size(); ++k)
			topOf.push_back(static_cast<int>(k));
		for (bool added = true; added;)
		{
			added = false;
			std::vector<int> branchRoots;
			for (int i = 0; i < nb; ++i)
				if (isRopeBody(i) && !inChain[static_cast<std::size_t>(i)] && vparent[static_cast<std::size_t>(i)] >= 0 &&
				    inChain[static_cast<std::size_t>(vparent[static_cast<std::size_t>(i)])])
					branchRoots.push_back(i);
			std::sort(branchRoots.begin(), branchRoots.end(), [&](int a, int b) { return rbs[static_cast<std::size_t>(a)].bone < rbs[static_cast<std::size_t>(b)].bone; });
			for (int br : branchRoots)
			{
				if (inChain[static_cast<std::size_t>(br)])
					continue;
				int top = -1;
				for (std::size_t k = 0; k < plan.ropes.size() && top < 0; ++k)
					if (std::find(plan.ropes[k].pmxBodies.begin(), plan.ropes[k].pmxBodies.end(), vparent[static_cast<std::size_t>(br)]) != plan.ropes[k].pmxBodies.end())
						top = topOf[k];
				PhysRope r = build(br, false);
				r.tree = true;
				r.hangsFromChain = true;
				if (top >= 0)
					plan.ropes[static_cast<std::size_t>(top)].tree = true;
				plan.ropes.push_back(std::move(r));
				topOf.push_back(top >= 0 ? top : static_cast<int>(plan.ropes.size() - 1));
				added = true;
			}
		}
		for (std::size_t k = 0; k < plan.ropes.size(); ++k)
			if (plan.ropes[static_cast<std::size_t>(topOf[k])].tree)
				plan.ropes[k].tree = true;
		std::map<int, int> treeChains;
		for (std::size_t k = 0; k < plan.ropes.size(); ++k)
			if (plan.ropes[k].tree)
				++treeChains[topOf[k]];
		for (const auto& kv : treeChains)
			Diag(listener, Severity::Info, "MMD-PHYS-BRANCH", "chain from " + boneName(plan.ropes[static_cast<std::size_t>(kv.first)].pmxBones.front()) + " branches: " +
			     std::to_string(kv.second) + " chains, simulated as CryAnimation pendulums per segment (a rope moves only its first-child path)");
	}
	for (int root : lockedRoots)
		plan.ropes.push_back(build(root, true));
	for (int i = 0; i < nb; ++i)
		if (!excluded(i) && !sheet[static_cast<std::size_t>(i)] && !inChain[static_cast<std::size_t>(i)])
			plan.unhandledBodies.push_back(i);

	// ---- colliders: every mode-0 body. First body of a bone on the bone's joint, others on child joints.
	std::set<std::string> takenNames;
	for (const CeJoint& j : natural.joints)
		takenNames.insert(j.name);
	std::set<int> ropeBones;
	for (const PhysRope& r : plan.ropes)
		if (r.enabled)
			ropeBones.insert(r.pmxBones.begin(), r.pmxBones.end());
	int proxyId = kProxyIdBase;
	for (int i = 0; i < nb; ++i)
	{
		const PmxRigidBody& rb = rbs[static_cast<std::size_t>(i)];
		if (rb.mode != 0 || rb.bone < 0 || rb.bone >= nBones)
			continue;
		if (ropeBones.count(rb.bone))
		{
			Diag(listener, Severity::Warning, "MMD-PHYS-COLLIDER-ON-ROPE", "kinematic body '" + rb.name + "' sits on a rope bone; not used as a collider");
			continue;
		}
		PhysCollider c;
		c.pmxBody = i;
		c.pmxBone = rb.bone;
		c.bodyName = rb.name;
		c.shape = rb.shape;
		c.group = rb.group;
		c.mask = rb.noCollisionMask;
		const auto& onBone = bodiesOfBone[static_cast<std::size_t>(rb.bone)];
		int         firstKin = -1, kinIndex = 0;
		for (int b : onBone)
			if (rbs[static_cast<std::size_t>(b)].mode == 0)
			{
				if (firstKin < 0)
					firstKin = b;
				if (b == i)
					break;
				++kinIndex;
			}
		if (firstKin == i)
			c.joint = boneName(rb.bone);
		else
		{
			c.syntheticJoint = true;
			std::string n = Camel(boneName(rb.bone)) + "_Col" + std::to_string(kinIndex + 1);
			while (takenNames.count(n))
				n += "x";
			takenNames.insert(n);
			c.joint = n;
		}
		const float s = space.scale;
		if (rb.shape == 0)
			c.size = Vec3(rb.size.x * s, 0, 0);
		else if (rb.shape == 1)
			c.size = Vec3(rb.size.x * s, rb.size.y * s, rb.size.z * s);
		else
			c.size = Vec3(rb.size.x * s, rb.size.y * 0.5f * s, 0);
		c.center = space.Position(rb.position) - ceBone(rb.bone);
		c.jointPos = ceBone(rb.bone);
		// Body axes: the columns of the MMD frame (Y X Z Euler), each mapped as a direction to CE. (Not the
		// conjugated matrix R A R^T, whose columns are the images of R^T e_k, i.e. relabelled axes.)
		// Right-handed: Z = X x Y; only the capsule axis (Y) and the symmetric box extents matter.
		const Mat33 a = PmxEuler(rb.rotation);
		const Vec3 bx = CoordSpace::Direction(Column(a, 0)), by = CoordSpace::Direction(Column(a, 1)), bz = bx.Cross(by);
		for (int r = 0; r < 3; ++r)
		{
			c.basis.m[r][0] = (&bx.x)[r];
			c.basis.m[r][1] = (&by.x)[r];
			c.basis.m[r][2] = (&bz.x)[r];
		}
		c.proxyId = proxyId++;
		plan.colliders.push_back(c);
	}
	if (proxyId > 0x400)
		return Error{ "MMD-PHYS-PROXIES", "too many colliders for the engine's proxy id range" };

	// ---- rope names, tips, parameters
	// Names: the engine groups CDF ropes by the root name up to the first '_' or ' ' and then takes every
	// joint with children whose name starts with that prefix (SkeletonPhysics.cpp:1135-1149, 1233), and
	// any joint named rope* with children becomes a named rope (1133). Rope joints get CamelCase names
	// (no '_'), and the prefix must not start another joint with children.
	std::set<int> chainBoneSet;
	for (const PhysRope& r : plan.ropes)
		chainBoneSet.insert(r.pmxBones.begin(), r.pmxBones.end());
	std::vector<int> childCount(static_cast<std::size_t>(nBones), 0);
	for (const PmxBone& b : bones)
		if (b.parent >= 0 && b.parent < nBones)
			++childCount[static_cast<std::size_t>(b.parent)];
	std::vector<std::vector<int>> pmxChildren(static_cast<std::size_t>(nBones));   // PMX index order = the skeleton's sibling order
	for (int b = 0; b < nBones; ++b)
		if (bones[static_cast<std::size_t>(b)].parent >= 0 && bones[static_cast<std::size_t>(b)].parent < nBones)
			pmxChildren[static_cast<std::size_t>(bones[static_cast<std::size_t>(b)].parent)].push_back(b);

	for (PhysRope& r : plan.ropes)
	{
		const int root = r.pmxBones.front(), last = r.pmxBones.back();
		r.key = boneName(root);
		r.label = FamilyLabel(r.key);
		for (int b : r.pmxBones)
		{
			std::string n = Camel(boneName(b));
			if (StartsWithNoCase(n, "rope"))
				n = "Rp" + n;
			while (n != boneName(b) && takenNames.count(n))
				n += "x";
			takenNames.insert(n);
			r.jointNames.push_back(n);
		}
		// tip: first PMX child of the last bone without a dynamic body, else a synthetic joint at the tail
		int existing = -1;
		for (int c = 0; c < nBones && existing < 0; ++c)
			if (bones[static_cast<std::size_t>(c)].parent == last)
			{
				bool dyn = false;
				for (int b2 : bodiesOfBone[static_cast<std::size_t>(c)])
					dyn |= rbs[static_cast<std::size_t>(b2)].mode != 0;
				if (!dyn)
					existing = c;
				break; // only the first child can be the rope's next vertex
			}
		const PmxBone& lb = bones[static_cast<std::size_t>(last)];
		if (existing >= 0)
		{
			r.syntheticTip = false;
			r.tipJoint = boneName(existing);
			r.tipPosition = ceBone(existing);
		}
		else
		{
			Vec3 tail = lb.position;
			if ((lb.flags & PMX_BONE_TAIL_IS_BONE) && lb.tailBone >= 0 && lb.tailBone < nBones)
				tail = bones[static_cast<std::size_t>(lb.tailBone)].position;
			else
				tail = lb.position + lb.tailOffset;
			if ((tail - lb.position).Length() < 1e-4f)
			{
				const PmxRigidBody& body = rbs[static_cast<std::size_t>(r.pmxBodies.back())];
				tail = lb.position + (body.position - lb.position) * 2.0f;
			}
			r.tipPosition = space.Position(tail);
			std::string n = r.jointNames.back() + "_Tip";
			while (takenNames.count(n))
				n += "x";
			takenNames.insert(n);
			r.tipJoint = n;
		}
	}
	// prefix check against every joint that has children (after renaming)
	for (PhysRope& r : plan.ropes)
	{
		std::set<std::string> own(r.jointNames.begin(), r.jointNames.end());
		auto clash = [&](const std::string& prefix) {
			for (int b = 0; b < nBones; ++b)
			{
				if (childCount[static_cast<std::size_t>(b)] == 0)
					continue;
				std::string n = boneName(b);
				for (const PhysRope& o : plan.ropes)
					for (std::size_t k = 0; k < o.pmxBones.size(); ++k)
						if (o.pmxBones[k] == b)
							n = o.jointNames[k];
				if (own.count(n))
					continue;
				if (n.compare(0, prefix.size(), prefix) == 0)
					return true;
			}
			for (const PhysRope& o : plan.ropes) // synthetic tips have no children; other ropes' roots do
				if (&o != &r && o.jointNames.front().compare(0, prefix.size(), prefix) == 0)
					return true;
			return false;
		};
		while (clash(r.jointNames.front()))
		{
			own.erase(r.jointNames.front());
			r.jointNames.front() += "x";
			own.insert(r.jointNames.front());
		}
	}

	ApplyCoverRule(plan, model, space, listener);
	AssignColliderBits(plan, model, listener);

	for (PhysRope& r : plan.ropes)
	{
		RopeParams&   p = r.params;
		RopeSource&   src = r.source;
		const int     rootBody = r.pmxBodies.front();
		const PmxRigidBody& rb = rbs[static_cast<std::size_t>(rootBody)];
		p.gravity = plan.gravity;
		src.group = rb.group;
		src.mask = rb.noCollisionMask;
		src.linearDamping = rb.linearDamping;
		src.angularDamping = rb.angularDamping;
		for (int b : r.pmxBodies)
			src.mass += rbs[static_cast<std::size_t>(b)].mass;
		p.mass = std::max(0.01f, src.mass);

		// driving joints: root -> anchor (vertical parent, else a kinematic/locked body), then chain links
		std::vector<int> drive;
		int              anchorJoint = -1;
		for (int j : jointsOf[static_cast<std::size_t>(rootBody)])
		{
			const int o = other(j, rootBody);
			if (std::find(r.pmxBodies.begin(), r.pmxBodies.end(), o) != r.pmxBodies.end())
				continue;
			if (Locked(model.joints[static_cast<std::size_t>(j)]) && r.enabled)
				continue;
			if (anchorJoint < 0 || o == vparent[static_cast<std::size_t>(rootBody)])
			{
				anchorJoint = j;
				r.anchorBody = o;
			}
		}
		float springSum = 0.0f;
		if (anchorJoint >= 0)
			drive.push_back(anchorJoint);
		for (std::size_t k = 1; k < r.pmxBodies.size(); ++k)
			for (int j : jointsOf[static_cast<std::size_t>(r.pmxBodies[k])])
				if (other(j, r.pmxBodies[k]) == r.pmxBodies[k - 1])
				{
					drive.push_back(j);
					break;
				}

		// per-segment joints for the runtime limit clamp (Bullet 6DOF: Euler XYZ of body B relative to body A
		// in the joint frame, each angle clamped to [min, max]; see the runtime's ClampLimit)
		r.limitsAttr.clear();
		float rootLimit[11] = {};
		bool  hasRootLimit = false;
		for (std::size_t k = 0; k < r.pmxBodies.size(); ++k)
		{
			const int body = r.pmxBodies[k];
			const int parentBody = k == 0 ? r.anchorBody : r.pmxBodies[k - 1];
			int       jsel = k == 0 ? anchorJoint : -1;
			if (k > 0)
				for (int j : jointsOf[static_cast<std::size_t>(body)])
					if (other(j, body) == parentBody)
					{
						jsel = j;
						break;
					}
			if (k > 0)
				r.limitsAttr += ";";
			if (jsel < 0 || parentBody < 0)
			{
				r.limitsAttr += "-";
				continue;
			}
			const PmxJoint& pj = model.joints[static_cast<std::size_t>(jsel)];
			const Vec3      a = bones[static_cast<std::size_t>(r.pmxBones[k])].position;
			const Vec3      b = k + 1 < r.pmxBones.size() ? bones[static_cast<std::size_t>(r.pmxBones[k + 1])].position
			                                              : Vec3(-r.tipPosition.x / space.scale, r.tipPosition.z / space.scale, -r.tipPosition.y / space.scale);
			const Vec3      segDir = (b - a).Normalized();
			const Mat33     f = PmxEuler(pj.rotation);
			int             twist = 0;
			float           best = -1.0f;
			for (int ax = 0; ax < 3; ++ax)
			{
				const float d = std::fabs(Column(f, ax).Dot(segDir));
				if (d > best)
					best = d, twist = ax;
			}
			float v[11] = { pj.rotation.x, pj.rotation.y, pj.rotation.z, pj.rotationMin.x, pj.rotationMin.y, pj.rotationMin.z,
			                pj.rotationMax.x, pj.rotationMax.y, pj.rotationMax.z, static_cast<float>(twist), pj.rigidBodyA == body ? 1.0f : 0.0f };
			if (k == 0)
				std::copy(v, v + 11, rootLimit), hasRootLimit = true; // as authored, before the look floor
			if (r.pmxBodies.size() > 1) // same look floor as the rope's JointLimit below: at least 15 degrees each free side
				for (int ax = 0; ax < 3; ++ax)
				{
					const float floorRad = 15.0f / kDeg;
					if (v[3 + ax] < 0.0f)
						v[3 + ax] = std::min(v[3 + ax], -floorRad);
					if (v[6 + ax] > 0.0f)
						v[6 + ax] = std::max(v[6 + ax], floorRad);
				}
			for (int q = 0; q < 11; ++q)
				r.limitsAttr += (q ? "," : "") + Num(v[q]);
		}
		// pendulum alternative (CryAnimation SimulationParams, SocketSimulation.cpp UpdatePendulumSimulation):
		// per segment the clamp type and the plane normal hn the engine builds from PA_HRotation
		// System per group: a one-segment chain is a CryAnimation
		// pendulum (fixed length, one-sided limits and proxy collision built in); a longer chain is a CryPhysics
		// rope (chained pendulums only push the child out of a collider, never the parent: 1100-1900 penetrating
		// samples on the clock and stethoscope against 0 / 174 for the rope).
		r.system = r.pmxBodies.size() == 1 ? "pendulum" : "rope";
		// a chain of a branching tree, or one a CryPhysics rope cannot carry, is a set of pendulums
		r.ropeVeto.clear();
		if (r.pmxBodies.size() > 1 && r.enabled && !r.tree)
		{
			auto firstChild = [&](int b) { for (int c : pmxChildren[static_cast<std::size_t>(b)]) return c; return -1; };
			std::function<int(int)> skinnedBelow = [&](int b) -> int {
				if (weighted[static_cast<std::size_t>(b)])
					return b;
				for (int c : pmxChildren[static_cast<std::size_t>(b)])
					if (const int w = skinnedBelow(c); w >= 0)
						return w;
				return -1;
			};
			// the write-back path: the chain, then first children below its last bone
			std::vector<int> path = r.pmxBones;
			for (int c = firstChild(path.back()); c >= 0 && path.size() <= static_cast<std::size_t>(nBones); c = firstChild(c))
				path.push_back(c);
			for (std::size_t k = 0; k + 1 < path.size() && r.ropeVeto.empty(); ++k)
			{
				const int b = path[k];
				const int next = path[k + 1];
				if (firstChild(b) != next)
				{
					r.ropeVeto = "the rope's next bone " + boneName(next) + " is not the first child of " + boneName(b) + " (the engine walks first children)";
					break;
				}
				for (int c : pmxChildren[static_cast<std::size_t>(b)])
					if (c != next)
						if (const int w = skinnedBelow(c); w >= 0)
						{
							r.ropeVeto = "bone " + boneName(w) + " (below " + boneName(b) + ", off the rope's path) moves vertices; a rope's write-back leaves it behind";
							break;
						}
			}
			if (!r.ropeVeto.empty())
			{
				r.system = "pendulum";
				r.systemNote = "CryAnimation pendulums per segment, not a CryPhysics rope: " + r.ropeVeto;
				r.systemRule = "rope-veto";
			}
		}
		if (r.tree && r.enabled)
		{
			r.system = "pendulum";
			r.systemNote = "part of a branching tree of dynamic bodies: CryAnimation pendulums per segment (a pendulum's redirect moves every descendant, a "
			               "rope only its first-child path)";
			r.systemRule = "branching-tree";
		}
		r.pendulumAttrs.clear();
		r.segPoints.clear();
		for (int b : r.pmxBones)
			r.segPoints.push_back(ceBone(b));
		r.segPoints.push_back(r.tipPosition);
		{
			const std::vector<std::string> segLim = [&]() {
				std::vector<std::string> out;
				std::size_t st = 0;
				for (;;)
				{
					const std::size_t e = r.limitsAttr.find(';', st);
					out.push_back(r.limitsAttr.substr(st, e == std::string::npos ? std::string::npos : e - st));
					if (e == std::string::npos)
						break;
					st = e + 1;
				}
				return out;
			}();
			r.pendulumRod.clear();
			for (std::size_t k = 0; k < r.pmxBones.size(); ++k)
			{
				const Vec3 a = ceBone(r.pmxBones[k]);
				const Vec3 b = k + 1 < r.pmxBones.size() ? ceBone(r.pmxBones[k + 1]) : r.tipPosition;
				Vec3       seg = b - a;
				// a segment whose subtree carries counterweights (riders) is a compound pendulum: its
				// rod points at the subtree's centre of mass (riders included), with the physical pendulum's length. The authored pose is
				// then the gravity equilibrium again, as in MMD. No lever (the weights balance the subtree on the pivot): no pendulum,
				// the segment follows its parent.
				float rodLength = 0.0f;
				{
					std::vector<int> sub;
					std::function<void(int)> collect = [&](int body) {
						sub.push_back(body);
						for (int c : vchildren[static_cast<std::size_t>(body)])
							collect(c);
					};
					collect(r.pmxBodies[k]);
					const std::size_t own = sub.size();
					for (const auto& rh : plan.riderBodies)
						if (std::find(sub.begin(), sub.begin() + static_cast<std::ptrdiff_t>(own), rh.second) != sub.begin() + static_cast<std::ptrdiff_t>(own))
							sub.push_back(rh.first);
					Vec3 dir;
					if (sub.size() > own && r.enabled)
					{
						if (!CompoundPendulum(model, sub, a, space.scale, seg.Length(), dir, rodLength))
						{
							r.pendulumAttrs.push_back(std::string());
							r.pendulumRod.push_back(0.0f);
							continue;
						}
						seg = dir * rodLength;
					}
				}
				const Vec3 axisN = seg.Normalized();
				int        type = 1;          // cone
				float      maxAngle = 30.0f;
				Vec3       hn = CryOrthogonal(axisN).Normalized();
				if (k < segLim.size() && segLim[k] != "-")
				{
					float f[11] = {};
					std::size_t st = 0;
					for (int q = 0; q < 11; ++q)
					{
						const std::size_t e = segLim[k].find(',', st);
						f[q] = std::stof(segLim[k].substr(st, e == std::string::npos ? std::string::npos : e - st));
						st = e == std::string::npos ? segLim[k].size() : e + 1;
					}
					PendulumClamp(f, axisN, type, hn, maxAngle);
				}
				const float phi = PendulumHRotation(axisN, hn);
				std::string at = "PA_PendulumType=\"" + std::to_string(type) + "\" PA_HRotation=\"" + Num(phi) + "\" PA_MaxAngle=\"" + Num(maxAngle) +
				                 "\" PA_SimulationAxis=\"" + Num(seg.x) + "," + Num(seg.y) + "," + Num(seg.z) + "\"";
				r.pendulumAttrs.push_back(at);
				r.pendulumRod.push_back(rodLength);
			}
		}
		// a counterweighted chain (riders locked to its segments) holds its authored shape as a gravity
		// equilibrium; a CryPhysics rope has equal-mass segments and no notion of the weights, so it hangs plumb. Where the authored
		// chain bends far from the plumb line (a curl), the rope visibly loses the shape and the chain is compound pendulums by default
		// (fix A above keeps that equilibrium). A chain that hangs close to plumb anyway (a lace lying on the dress) keeps the rope: it
		// loses little shape and the rope's collision is better than chained pendulums'. ce.System in the parameter file wins.
		if (r.system == "rope" && r.enabled && r.pmxBodies.size() > 1)
		{
			bool counterweighted = false;
			for (std::size_t k = 0; k < r.pendulumAttrs.size(); ++k)
				counterweighted |= r.pendulumAttrs[k].empty() || (k < r.pendulumRod.size() && r.pendulumRod[k] > 0.0f);
			float offPlumb = 0.0f;   // largest angle of a segment (root .. tip) from straight down, bind pose
			for (std::size_t k = 0; k + 1 < r.segPoints.size(); ++k)
			{
				const Vec3  seg = r.segPoints[k + 1] - r.segPoints[k];
				const float len = seg.Length();
				if (len > 1e-6f)
					offPlumb = std::max(offPlumb, std::acos(std::max(-1.0f, std::min(1.0f, -seg.z / len))) * kDeg);
			}
			if (counterweighted && offPlumb >= kCurledChainDeg)
			{
				char note[320];
				std::snprintf(note, sizeof(note), "counterweighted chain (bodies locked to its segments) curled %.0f deg off plumb: its authored shape is a "
				              "gravity equilibrium a rope cannot hold; CryAnimation compound pendulums per segment, aimed at the centre of mass below "
				              "each joint", offPlumb);
				r.system = "pendulum";
				r.systemNote = note;
				r.systemRule = "counterweighted-curl";
			}
		}

		// swing axes of a joint: the two frame axes least parallel to the bone direction
		const PmxBone& rootBone = bones[static_cast<std::size_t>(r.pmxBones.front())];
		const Vec3     tipMmd = r.pmxBones.size() > 1 ? bones[static_cast<std::size_t>(r.pmxBones[1])].position
		                                             : Vec3(-r.tipPosition.x / space.scale, r.tipPosition.z / space.scale, -r.tipPosition.y / space.scale);
		const Vec3     boneDir = (tipMmd - rootBone.position).Normalized();
		src.segmentLength = (tipMmd - rootBone.position).Length();
		float limitMax = 0.0f;
		int   hinge = 0;
		bool  first = true;
		for (int j : drive)
		{
			const PmxJoint& pj = model.joints[static_cast<std::size_t>(j)];
			const Mat33     f = PmxEuler(pj.rotation);
			int             twist = 0;
			float           best = -1.0f;
			for (int a = 0; a < 3; ++a)
			{
				const float d = std::fabs(Column(f, a).Dot(boneDir));
				if (d > best)
					best = d, twist = a;
			}
			const float mn[3] = { pj.rotationMin.x, pj.rotationMin.y, pj.rotationMin.z };
			const float mx[3] = { pj.rotationMax.x, pj.rotationMax.y, pj.rotationMax.z };
			const float sp[3] = { pj.springRotation.x, pj.springRotation.y, pj.springRotation.z };
			int   freeAxes = 0, freeAxis = -1;
			float spring = 0.0f;
			int   springAxes = 0;
			for (int a = 0; a < 3; ++a)
			{
				if (a == twist)
					continue;
				const float lim = std::max(std::fabs(mn[a]), std::fabs(mx[a]));
				if (mx[a] - mn[a] > 1e-4f)
				{
					++freeAxes;
					freeAxis = a;
					limitMax = std::max(limitMax, lim);
				}
				spring += sp[a];
				++springAxes;
			}
			if (first)
			{
				first = false;
				// doubled joints between the same two bodies add their springs (Bullet solves both)
				float doubled = 0.0f;
				for (int j2 : jointsOf[static_cast<std::size_t>(rootBody)])
					if (j2 != j && other(j2, rootBody) == other(j, rootBody))
					{
						const PmxJoint& p2 = model.joints[static_cast<std::size_t>(j2)];
						const float s2[3] = { p2.springRotation.x, p2.springRotation.y, p2.springRotation.z };
						for (int a = 0; a < 3; ++a)
							if (a != twist)
								doubled += s2[a];
					}
				springSum = (spring + doubled) / static_cast<float>(std::max(1, springAxes));
				src.rotationMinDeg = pj.rotationMin * kDeg;
				src.rotationMaxDeg = pj.rotationMax * kDeg;
				if (freeAxes == 1)
				{
					// one free swing axis: a hinge. HingeY / HingeZ exist in the tied part's frame (CE, identity bind).
					const Vec3 axisCe = CoordSpace::Direction(Column(f, freeAxis)).Normalized();
					const float cosTol = std::cos(10.0f / kDeg);
					if (std::fabs(axisCe.y) >= cosTol)
						hinge = 1;
					else if (std::fabs(axisCe.z) >= cosTol)
						hinge = 2;
					char buf[160];
					std::snprintf(buf, sizeof(buf), "one free swing axis, CE (%.2f %.2f %.2f): %s", axisCe.x, axisCe.y, axisCe.z,
					              hinge == 1 ? "HingeY" : hinge == 2 ? "HingeZ" : "not Y or Z of the parent, cone limit only");
					src.hingeNote = buf;
				}
			}
		}
		src.springRotation = springSum;
		src.rotationLimitDeg = limitMax * kDeg;
		p.jointLimit = src.rotationLimitDeg >= 179.0f ? 0.0f : src.rotationLimitDeg;
		p.hinge = hinge;

		// stiffness: the rope's target-pose mode 2 gives the free vertex a tangential acceleration
		// k * angle * L (ropeentity.cpp ApplyStiffness; measured in step 0). MMD's spring gives a torque
		// k_mmd * angle against gravity m * g * d. Matching the static sag: k = k_mmd / (m * d * L), MMD units.
		const Vec3  pivot = anchorJoint >= 0 ? model.joints[static_cast<std::size_t>(anchorJoint)].position : rootBone.position;
		src.pivotDistance = std::max(1e-3f, (rb.position - pivot).Length());
		const float L = std::max(1e-3f, src.segmentLength);
		p.stiffness = springSum > 0.0f ? springSum / (std::max(1e-3f, rb.mass) * src.pivotDistance * L) : 0.001f;
		p.stiffness = std::max(0.001f, p.stiffness);
		if (r.pmxBodies.size() > 1)
		{
			// Look, not MMD parity (different is fine, it must not look odd). In MMD a strap
			// or tube hangs from bodies that are themselves simulated; here its root and rest shape are held by
			// the animated parent, so MMD's tight per-joint limits and stiff springs (tiny masses) make a rigid
			// rod. A multi-segment rope gets at most the spring that holds a segment level against gravity
			// (k L <= g) and at least a 15 degree bend per joint.
			const float segLenM = std::max(1e-3f, src.segmentLength * space.scale);
			p.stiffness = std::min(p.stiffness, std::max(0.001f, plan.gravity / segLenM));
			if (p.jointLimit > 0.0f)
				p.jointLimit = std::max(p.jointLimit, 15.0f);
		}
		p.damping = 2.0f * std::sqrt(p.stiffness); // critical damping of the angular spring
		// MMD (Bullet) damping d: v *= (1 - d)^dt -> rate -ln(1 - d) per second
		const float d = std::min(0.99999f, std::max(rb.linearDamping, rb.angularDamping));
		p.simDamping = std::min(20.0f, std::max(0.2f, -std::log(1.0f - d)));
		float radius = rb.shape == 1 ? std::min(rb.size.x, rb.size.z) : rb.size.x;
		p.thickness = std::max(0.005f, radius * space.scale);
		p.maxTimestep = 1.0f / 120.0f;
		p.bodyCollisions = p.collideBits != 0;
		p.envCollisions = false;

		// rigid-pendulum: one CryAnimation pendulum with redirect on the chain's root,
		// rod = root -> chain tip, clamp from the root's MMD joint; the redirect turns the root joint and the rest of
		// the chain follows it rigidly. Default for a multi-segment chain whose root joint is a near hinge (one swing
		// axis <= 5 deg, the other > 15 deg - MMD lets it rock about one axis only): a rope adds the per-joint limits
		// up (3 x 15 deg sideways on the stethoscope) and is dragged out sideways by its damping in fast turns, and
		// an arm sweeping over the chain near its root flips it; a hinge pendulum cannot leave its
		// plane. Its rest pose is the animated one, its spring the MMD root spring against the chain's gravity torque.
		r.rigidAttrs.clear();
		r.rigidRodLength = 0.0f;
		if (r.pmxBodies.size() > 1 && r.segPoints.size() > 1)
		{
			const Vec3 rod = r.segPoints.back() - r.segPoints.front();
			r.rigidRodLength = rod.Length();
			const Vec3 axisN = rod.Normalized();
			int        type = 1;
			Vec3       hn = CryOrthogonal(axisN).Normalized();
			float      maxAngle = 30.0f;
			if (hasRootLimit)
				PendulumClamp(rootLimit, axisN, type, hn, maxAngle);
			// the body the chain lies on: the nearest collider it may touch (MMD mask, cover rule) in the bind pose
			const Vec3               mid = (r.segPoints.front() + r.segPoints.back()) * 0.5f;
			float                    best = 1e9f;
			const PhysCollider*      body = nullptr;
			std::vector<const PhysCollider*> touchable;
			for (const PhysCollider& c : plan.colliders)
			{
				bool hit = false;
				for (int b : r.pmxBodies)
					hit |= Collides(rbs[static_cast<std::size_t>(b)], rbs[static_cast<std::size_t>(c.pmxBody)]);
				if (!c.enabled || !hit || std::find(r.autoIgnored.begin(), r.autoIgnored.end(), c.bodyName) != r.autoIgnored.end())
					continue;
				touchable.push_back(&c);
				const float dist = ((c.jointPos + c.center) - mid).Length() - c.size.Length();
				if (dist < best)
					best = dist, body = &c;
			}
			// The hinge's directed projection (PA_ProjectionType 2, AttachmentProxy.cpp DirectedRotationalProjection)
			// turns the rod one way only: the tip moves along hn x rod. Aim it away from that body.
			if (type == 2 && body && hn.Cross(axisN).Dot(mid - (body->jointPos + body->center)) < 0.0f)
				hn = -hn;
			r.rigidAttrs ="PA_PendulumType=\"" + std::to_string(type) + "\" PA_HRotation=\"" + Num(PendulumHRotation(axisN, hn)) + "\" PA_MaxAngle=\"" +
			               Num(maxAngle) + "\" PA_SimulationAxis=\"" + Num(rod.x) + "," + Num(rod.y) + "," + Num(rod.z) + "\"";
			if (type == 2 && hasRootLimit && !r.tree)
			{
				r.system = "rigid-pendulum";
				char note[400];
				std::snprintf(note, sizeof(note),
				              "root joint is a near hinge (MMD rotation limits x %.0f..%.0f, y %.0f..%.0f, z %.0f..%.0f deg): the chain rocks about one axis. "
				              "One hinge pendulum on the root, the chain follows it rigidly; a rope sums the per-joint limits and swings out "
				              "sideways",
				              rootLimit[3] * kDeg, rootLimit[6] * kDeg, rootLimit[4] * kDeg, rootLimit[7] * kDeg, rootLimit[5] * kDeg, rootLimit[8] * kDeg);
				r.systemNote = note;
				r.systemRule = "near-hinge";
				// A hinge pendulum resolves a collider only by turning in its plane. A limb that comes to lie over the chain
				// (a hand on the chest) leaves no clear angle in the plane: the short-arc projection then holds the chain
				// out of its plane, the directed one snaps it to its limit (both measured). Only the body the chain
				// lies on is a collider; limbs pass over it as over the animated chain.
				r.rigidIgnored.clear();
				r.rigidIgnoredWhy.clear();
				for (const PhysCollider* c : touchable)
					if (c != body)
					{
						r.rigidIgnored.push_back(c->bodyName);
						r.rigidIgnoredWhy.push_back("rigid pendulum: collides only with the body the chain lies on ('" + body->bodyName +
						                            "'); a limb over the chain leaves no clear angle in the hinge plane.");
					}
				// The pendulum's stiffness is a constant acceleration towards the rest axis (SocketSimulation.cpp: restoring
				// term ~ sin(angle)); MMD's root spring k holds k / (g * sum(m_i d_i)) of the chain's gravity torque per radian.
				// That fraction of gravity is the pendulum acceleration; ce.Stiffness keeps the rope unit (PA_Stiffness = k * rod).
				float md = 0.0f;
				for (int b : r.pmxBodies)
					md += rbs[static_cast<std::size_t>(b)].mass * (rbs[static_cast<std::size_t>(b)].position - pivot).Length();
				const float accel = springSum > 0.0f && md > 1e-6f ? springSum / md * space.scale : 0.001f; // m/s^2
				p.stiffness = std::max(0.001f, accel / std::max(1e-3f, r.rigidRodLength));
				p.damping = 2.0f * std::sqrt(p.stiffness);
				p.jointLimit = maxAngle;
			}
		}
	}
	// the rigid pendulums' collider sets are known only now
	bool anyRigid = false;
	for (const PhysRope& r : plan.ropes)
		anyRigid |= r.system == "rigid-pendulum";
	if (anyRigid)
	{
		AssignColliderBits(plan, model, listener);
		for (PhysRope& r : plan.ropes)
			r.params.bodyCollisions = r.params.collideBits != 0;
	}
	BuildSheetStructure(plan, model, natural, space, listener);
	return plan;
}

SkeletonExtras MakeSkeletonExtras(const PhysicsPlan& plan, const PmxModel& model, const CoordSpace& space)
{
	SkeletonExtras e;
	for (const PhysRope& r : plan.ropes)
	{
		if (!r.enabled)
			continue;
		for (std::size_t k = 0; k < r.pmxBones.size(); ++k)
			e.renames.emplace_back(r.pmxBones[k], r.jointNames[k]);
		if (r.syntheticTip)
			e.joints.push_back(ExtraJoint{ r.tipJoint, "tip", r.pmxBones.back(), r.tipPosition, -1, Quat() });
	}
	for (const PhysCollider& c : plan.colliders)
		if (c.syntheticJoint)
			e.joints.push_back(ExtraJoint{ c.joint, "collider", c.pmxBone, space.Position(model.bones[static_cast<std::size_t>(c.pmxBone)].position), c.pmxBody, Quat() });
	// sheets: CA_PROW rows (renames, X-along-bone frames, tips) and bone grids (renames, anchors, tips)
	for (const PhysSheet& sh : plan.sheets)
	{
		if (!sh.enabled || (sh.system != "prow" && sh.system != "grid"))
			continue;
		for (const auto& jn : sh.jointNames)
			e.renames.emplace_back(jn.first, jn.second);
		for (const auto& br : sh.bindRotations)
			e.rotations.emplace_back(br.first, br.second);
		for (std::size_t k = 0; k < sh.columns.size(); ++k)
		{
			const auto& col = sh.columns[k];
			if (sh.tipNames[k].empty())
				continue;   // a column of the sheet's VCloth part: no rows, no tip joint
			// a row updates only its joint's first child; a column's next row must be that child (accessories may
			// hang from a skirt column's top bone and come first in PMX order)
			if (sh.system == "prow")
				for (std::size_t r = 0; r + 1 < col.size(); ++r)
				{
					int first = -1;
					for (int b = 0; b < static_cast<int>(model.bones.size()) && first < 0; ++b)
						if (model.bones[static_cast<std::size_t>(b)].parent == col[r])
							first = b;
					if (first != col[r + 1])
						e.leadChildren.push_back(col[r + 1]);
				}
			e.joints.push_back(ExtraJoint{ sh.tipNames[k], "tip", col.back(), sh.columnTips[k], -1, k < sh.tipRotations.size() ? sh.tipRotations[k] : Quat() });
			if (k < sh.anchorNames.size())
			{
				e.joints.push_back(ExtraJoint{ sh.anchorNames[k], "anchor", sh.rootParentBone, space.Position(model.bones[static_cast<std::size_t>(col.front())].position), -1, Quat() });
				e.reparent.emplace_back(col.front(), sh.anchorNames[k]);
			}
		}
	}
	return e;
}

std::string PhysicsParamsJson(const PhysicsPlan& plan, const PmxModel& model)
{
	JsonWriter j;
	j.BeginObject();
	j.Key("schema").String("mmd-physics-params");
	j.Key("version").Int(1);
	j.Key("note").String("Per-model secondary-motion parameters. Written once by mmdconv with defaults derived from the PMX; "
	                     "never overwritten. Edit the 'ce' values; 'mmd' values are for reference. Re-run mmdconv model to apply.");
	j.Key("gravity").Float(plan.gravity);
	j.Key("ropes").BeginArray();
	for (const PhysRope& r : plan.ropes)
	{
		const RopeParams& p = r.params;
		const RopeSource& s = r.source;
		j.BeginObject();
		j.Key("key").String(r.key);
		j.Key("label").String(r.label);
		j.Key("enabled").Bool(r.enabled);
		if (!r.enabled)
			j.Key("disabledReason").String("locked in MMD (zero-range joints to a kinematic body): rigid there");
		j.Key("ce").BeginObject();
		j.Key("Gravity").Float(p.gravity);
		j.Key("Stiffness").Float(p.stiffness);
		j.Key("StiffnessDecay").Float(p.stiffnessDecay);
		j.Key("Damping").Float(p.damping);
		j.Key("SimDamping").Float(p.simDamping);
		j.Key("JointLimit").Float(p.jointLimit);
		j.Key("JointLimitIncrease").Float(p.jointLimitIncrease);
		j.Key("Mass").Float(p.mass);
		j.Key("Thickness").Float(p.thickness);
		j.Key("MaxTimestep").Float(p.maxTimestep);
		j.Key("BodyCollisions").Bool(p.bodyCollisions);
		j.Key("EnvCollisions").Bool(p.envCollisions);
		j.Key("Hinge").String(p.hinge == 1 ? "Y" : p.hinge == 2 ? "Z" : "");
		j.Key("System").String(r.system);
		j.Key("IgnoreColliders").BeginArray();
		for (const std::string& n : r.ignoreColliders)
			j.String(n);
		j.EndArray();
		j.Key("KeepColliders").BeginArray();
		for (const std::string& n : r.keepColliders)
			j.String(n);
		j.EndArray();
		j.EndObject();
		if (!r.systemNote.empty())
			j.Key("systemReason").String(r.systemNote);
		if (!r.systemRule.empty())
			j.Key("systemRule").String(r.systemRule);
		j.Key("autoIgnoredColliders").BeginArray();
		for (std::size_t k = 0; k < r.autoIgnored.size(); ++k)
		{
			j.BeginObject();
			j.Key("body").String(r.autoIgnored[k]);
			j.Key("reason").String(r.autoIgnoredWhy[k] + "; a collider over the pinned root cannot be left by the rope. "
			                       "Put the body into ce.KeepColliders to collide with it anyway.");
			j.EndObject();
		}
		for (std::size_t k = 0; k < r.rigidIgnored.size(); ++k)
		{
			j.BeginObject();
			j.Key("body").String(r.rigidIgnored[k]);
			j.Key("reason").String(r.rigidIgnoredWhy[k] + " Applies while ce.System is rigid-pendulum; put the body into ce.KeepColliders to collide with it anyway.");
			j.EndObject();
		}
		j.EndArray();
		j.Key("mmd").BeginObject();
		std::string bodies;
		for (int b : r.pmxBodies)
			bodies += (bodies.empty() ? "" : ",") + model.rigidBodies[static_cast<std::size_t>(b)].name;
		j.Key("bodies").String(bodies);
		j.Key("mass").Float(s.mass);
		j.Key("linearDamping").Float(s.linearDamping);
		j.Key("angularDamping").Float(s.angularDamping);
		j.Key("springRotation").Float(s.springRotation);
		j.Key("rotationLimitDeg").Float(s.rotationLimitDeg);
		j.Key("rotationMinDeg").Vec(&s.rotationMinDeg.x, 3);
		j.Key("rotationMaxDeg").Vec(&s.rotationMaxDeg.x, 3);
		j.Key("pivotDistance").Float(s.pivotDistance);
		j.Key("segmentLength").Float(s.segmentLength);
		j.Key("group").Int(s.group);
		j.Key("mask").String(Hex(static_cast<std::uint32_t>(s.mask)));
		j.Key("hinge").String(s.hingeNote);
		j.EndObject();
		j.EndObject();
	}
	j.EndArray();
	j.Key("colliders").BeginArray();
	for (const PhysCollider& c : plan.colliders)
	{
		j.BeginObject();
		j.Key("body").String(c.bodyName);
		j.Key("enabled").Bool(c.enabled);
		j.EndObject();
	}
	j.EndArray();
	j.Key("sheets").BeginArray();
	for (const PhysSheet& sh : plan.sheets)
	{
		if (sh.partOf >= 0)
			continue;   // a VCloth part of a sheet: its settings are the parent's Runs[].System and ce.VCloth
		j.BeginObject();
		j.Key("key").String(sh.key);
		j.Key("label").String(sh.label);
		j.Key("enabled").Bool(sh.enabled);
		j.Key("ce").BeginObject();
		j.Key("System").String(sh.system);
		j.Key("IgnoreColliders").BeginArray();
		for (const std::string& n : sh.ignoreColliders)
			j.String(n);
		j.EndArray();
		const SheetVCloth& v = sh.vcloth;
		j.Key("VCloth").BeginObject();
		j.Key("simWeld").Float(v.simWeld);
		j.Key("animFollow").Float(v.animFollow);
		j.Key("pinThreshold").Float(v.pinThreshold);
		j.Key("timeStep").Float(v.timeStep); j.Key("timeStepMax").Int(v.timeStepMax); j.Key("numIterations").Int(v.numIterations);
		j.Key("collideEveryNthStep").Int(v.collideEveryNthStep); j.Key("collisionMultipleShiftFactor").Float(v.collisionMultipleShiftFactor);
		j.Key("gravityFactor").Float(v.gravityFactor); j.Key("stretchStiffness").Float(v.stretchStiffness); j.Key("shearStiffness").Float(v.shearStiffness);
		j.Key("bendStiffness").Float(v.bendStiffness); j.Key("bendStiffnessByTrianglesAngle").Float(v.bendStiffnessByTrianglesAngle);
		j.Key("pullStiffness").Float(v.pullStiffness); j.Key("friction").Float(v.friction); j.Key("rigidDamping").Float(v.rigidDamping);
		j.Key("maxAnimDistance").Float(v.maxAnimDistance); j.Key("wrapOuterLayers").Bool(v.wrapOuterLayers);
		j.Key("simMesh").String(v.simMesh); j.Key("cageColumns").Int(v.cageColumns); j.Key("cageRowSpacing").Float(v.cageRowSpacing);
		j.Key("cageSurface").Float(v.cageSurface);
		j.Key("nearestNeighborDistanceConstraints").Bool(v.nndc);
		j.Key("nndcAllowedExtension").Float(v.nndcAllowedExtension); j.Key("nndcMaximumShiftFactor").Float(v.nndcMaximumShiftFactor);
		j.EndObject();
		const SheetPRow& r = sh.prow;
		j.Key("PRow").BeginObject();
		j.Key("ConeAngle").Float(r.coneAngle); j.Key("Mass").Float(r.mass); j.Key("Gravity").Float(r.gravity); j.Key("Damping").Float(r.damping);
		j.Key("JointSpring").Float(r.jointSpring); j.Key("Stretch").Float(r.stretch); j.Key("RelaxLoops").Int(r.relaxLoops); j.Key("FPS").Int(r.fps);
		j.Key("CapsuleRadius").Float(r.capsuleRadius); j.Key("MaxVelocity").Float(r.maxVelocity);
		j.Key("HalfCone").Bool(r.halfCone); j.Key("LastRowFullCone").Bool(r.lastRowFullCone); j.Key("TranslationalRows").Bool(r.translationalRows);
		j.Key("TranslationalMargin").Float(r.translationalMargin);
		j.Key("RopeColliders").Bool(r.ropeColliders);
		j.Key("RelativeDamping").Bool(r.relativeDamping); j.Key("DampingRatio").Float(r.dampingRatio); j.Key("OneStepPerFrame").Bool(r.oneStepPerFrame);
		// open strips: runs of columns, one row attachment per run and row; From / To = PMX bone names of the
		// first / last column's root; Clamp "cone", "hinge" or "halfcone"; the MMD values beside. System "prow" or "vcloth"
		// (the vcloth runs' columns are one VCloth part with the sheet's ce.VCloth parameters)
		j.Key("Runs").BeginArray();
		for (const SheetRowRun& run : r.runs)
		{
			j.BeginObject();
			j.Key("Name").String(run.name);
			j.Key("System").String(run.system);
			j.Key("From").String(model.bones[static_cast<std::size_t>(sh.columns[static_cast<std::size_t>(run.first)].front())].name);
			j.Key("To").String(model.bones[static_cast<std::size_t>(sh.columns[static_cast<std::size_t>(run.last)].front())].name);
			j.Key("Clamp").String(run.clamp);
			j.Key("ConeAngle").Float(run.coneAngle);
			j.Key("JointSpring").Float(run.jointSpring);
			j.Key("Damping").Float(run.damping);
			j.Key("RestDroop").Float(run.restDroop);
			j.Key("AnimFollow").Float(run.animFollow);
			j.Key("PinRows").Int(run.pinRows);
			j.Key("mmd").BeginObject();
			j.Key("Hinge").Bool(run.mmdHinge);
			j.Key("Spring").Float(run.mmdSpring);
			j.Key("LimitDeg").Float(run.mmdLimitDeg);
			j.EndObject();
			j.EndObject();
		}
		j.EndArray();
		const SheetRowLegs& lg = r.legs;
		j.Key("RowProxies").BeginObject();
		j.Key("Enabled").Bool(lg.enabled);
		j.Key("Segments").Vec(lg.segments.data(), static_cast<int>(lg.segments.size()));
		j.Key("PadFront").Float(lg.padFront); j.Key("PadBack").Float(lg.padBack); j.Key("PadOuter").Float(lg.padOuter);
		j.Key("PadInner").Float(lg.padInner); j.Key("PadKnee").Float(lg.padKnee);
		j.Key("ArmPadUp").Float(lg.armPadUp); j.Key("ArmPadSide").Float(lg.armPadSide);
		j.Key("BustPad").Float(lg.bustPad);
		j.Key("Proxies").BeginArray();
		for (const SheetRowProxy& p : lg.proxies)
		{
			j.BeginObject();
			j.Key("Name").String(p.name); j.Key("Joint").String(p.joint); j.Key("Segment").String(p.segment);
			const float pos[3] = { p.position.x, p.position.y, p.position.z };
			const float rot[4] = { p.rotation.w, p.rotation.x, p.rotation.y, p.rotation.z };
			const float prm[4] = { p.params.x, p.params.y, p.params.z, p.params.w };
			j.Key("Position").Vec(pos, 3);
			j.Key("Rotation").Vec(rot, 4);
			j.Key("Params").Vec(prm, 4);
			j.EndObject();
		}
		j.EndArray();
		j.EndObject();
		j.EndObject();
		const SheetGrid& g = sh.grid;
		j.Key("Grid").BeginObject();
		j.Key("MaxTimestep").Float(g.maxTimestep); j.Key("MaxStretch").Float(g.maxStretch); j.Key("Stiffness").Float(g.stiffness);
		j.Key("Thickness").Float(g.thickness); j.Key("Friction").Float(g.friction); j.Key("StiffnessNorm").Float(g.stiffnessNorm);
		j.Key("StiffnessTang").Float(g.stiffnessTang); j.Key("Damping").Float(g.damping); j.Key("StiffnessAnim").Float(g.stiffnessAnim);
		j.Key("StiffnessDecayAnim").Float(g.stiffnessDecayAnim); j.Key("DampingAnim").Float(g.dampingAnim); j.Key("MaxDistAnim").Float(g.maxDistAnim);
		j.Key("MaxIters").Int(g.maxIters); j.Key("EnvCollisions").Bool(g.envCollisions); j.Key("BodyCollisions").Bool(g.bodyCollisions);
		j.EndObject();
		if (!sh.closed)
		{
			// drape pre-bake: settle the strip's VCloth part under gravity at conversion, fit the cape joints to it
			const DrapeParams& d = sh.drape;
			j.Key("Drape").BeginObject();
			j.Key("Enabled").Bool(d.enabled);
			j.Key("Regions").String(d.regions);
			j.Key("Pose").String(d.pose);
			j.Key("ArmsDownDeg").Float(d.armsDownDeg);
			j.Key("Gravity").Float(d.gravity);
			j.Key("Seconds").Float(d.seconds);
			j.Key("Substep").Float(d.substep);
			j.Key("BendCompliance").Float(d.bendCompliance);
			j.Key("SelfThickness").Float(d.selfThickness);
			j.Key("Margin").Float(d.margin);
			j.Key("EdgeWeight").Float(d.edgeWeight);
			j.Key("StretchOnly").Bool(d.stretchOnly);
			j.Key("KeepPinRows").Bool(d.keepPinRows);
			j.Key("Apply").String(d.apply);
			j.EndObject();
		}
		j.EndObject();
		j.Key("systemReason").String(sh.systemNote);
		const SheetSource& s = sh.source;
		j.Key("mmd").BeginObject();
		j.Key("bodies").Int(static_cast<std::int64_t>(sh.pmxBodies.size()));
		j.Key("columns").Int(static_cast<std::int64_t>(sh.columns.size()));
		j.Key("closedRing").Bool(sh.closed);
		j.Key("mass").Float(s.mass); j.Key("linearDamping").Float(s.linearDamping); j.Key("angularDamping").Float(s.angularDamping);
		j.Key("springRotation").Float(s.springRotation); j.Key("rotationLimitDeg").Float(s.rotationLimitDeg);
		j.Key("lateralJoints").Int(s.lateralJoints); j.Key("lateralPositionLimit").Float(s.positionLimit);
		j.Key("pivotDistance").Float(s.pivotDistance); j.Key("group").Int(s.group); j.Key("mask").String(Hex(static_cast<std::uint32_t>(s.mask)));
		j.EndObject();
		j.EndObject();
	}
	j.EndArray();
	// jiggle bones
	{
		const PhysJiggle& jg = plan.jiggle;
		j.Key("jiggle").BeginObject();
		j.Key("ce").BeginObject();
		j.Key("Enabled").Bool(jg.enabled);
		j.Key("System").String(jg.system);
		j.Key("Clamp").String(jg.clamp);
		j.Key("FrequencyHz").Float(jg.frequencyHz);
		j.Key("DampingRatio").Float(jg.dampingRatio);
		j.Key("MaxAngle").Float(jg.maxAngle);
		j.Key("Gravity").Float(jg.gravity);
		j.Key("SpringRadius").Float(jg.springRadius);
		j.Key("SpringScaleUp").Float(jg.springScaleUp);
		j.Key("SpringScaleDown").Float(jg.springScaleDown);
		j.Key("Bones").BeginArray();
		for (const std::string& n : jg.bonesOverride)
			j.String(n);
		j.EndArray();
		j.EndObject();
		j.Key("rule").String("Soft secondary motion for bones MMD leaves animated. Trigger: the breast convention names (Breast_L / Breast_R / Breast; "
		                     "PMX 胸 / 乳) unless ce.Bones lists PMX or CE bone names. One CA_BONE attachment with redirect per bone, rest pose = the "
		                     "animated pose, no collision proxies (MMD's breast bodies collide with nothing). System 'pendulum' (Clamp 'hinge': swings "
		                     "in the vertical plane through the bone's tail, 'cone'), 'spring' (translation inside an ellipsoid: SpringRadius horizontally, "
		                     "x SpringScaleUp / SpringScaleDown vertically), 'off'. Gravity 0 keeps the rest pose exactly the animated pose.");
		j.Key("bones").BeginArray();
		for (const JiggleBone& b : jg.bones)
		{
			j.BeginObject();
			j.Key("bone").String(model.bones[static_cast<std::size_t>(b.pmxBone)].name);
			j.Key("joint").String(b.joint);
			j.Key("trigger").String(b.trigger);
			j.Key("weightedVertices").Int(b.weightedVertices);
			j.Key("rodLength").Float(b.rod.Length());
			j.Key("engineStiffness").Float(JiggleStiffness(jg, b.rod.Length()));
			j.Key("engineDamping").Float(JiggleDamping(jg));
			j.EndObject();
		}
		j.EndArray();
		j.Key("skipped").BeginArray();
		for (const std::string& n : jg.skipped)
			j.String(n);
		j.EndArray();
		j.EndObject();
	}
	j.EndObject();
	return j.Str() + "\n";
}

void ApplyPhysicsParams(const JsonValue& file, const PmxModel& model, PhysicsPlan& plan, IConvertListener* listener)
{
	if (file.Get("schema").AsString() != "mmd-physics-params")
	{
		Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "parameter file has no 'mmd-physics-params' schema; ignored");
		return;
	}
	if (file.Has("gravity"))
		plan.gravity = file.Get("gravity").AsFloat(plan.gravity);
	std::set<std::string> seen;
	for (const JsonValue& e : file.Get("ropes").Items())
	{
		const std::string key = e.Get("key").AsString();
		auto it = std::find_if(plan.ropes.begin(), plan.ropes.end(), [&](const PhysRope& r) { return r.key == key; });
		if (it == plan.ropes.end())
		{
			Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "parameter file rope '" + key + "' does not exist in the model; ignored");
			continue;
		}
		seen.insert(key);
		it->enabled = e.Get("enabled").AsBool(it->enabled);
		const JsonValue& c = e.Get("ce");
		RopeParams&      p = it->params;
		p.gravity = c.Get("Gravity").AsFloat(p.gravity);
		p.stiffness = c.Get("Stiffness").AsFloat(p.stiffness);
		p.stiffnessDecay = c.Get("StiffnessDecay").AsFloat(p.stiffnessDecay);
		p.damping = c.Get("Damping").AsFloat(p.damping);
		p.simDamping = c.Get("SimDamping").AsFloat(p.simDamping);
		p.jointLimit = c.Get("JointLimit").AsFloat(p.jointLimit);
		p.jointLimitIncrease = c.Get("JointLimitIncrease").AsFloat(p.jointLimitIncrease);
		p.mass = c.Get("Mass").AsFloat(p.mass);
		p.thickness = c.Get("Thickness").AsFloat(p.thickness);
		p.maxTimestep = c.Get("MaxTimestep").AsFloat(p.maxTimestep);
		p.bodyCollisions = c.Get("BodyCollisions").AsBool(p.bodyCollisions);
		p.envCollisions = c.Get("EnvCollisions").AsBool(p.envCollisions);
		it->ignoreColliders.clear();
		for (const JsonValue& n : c.Get("IgnoreColliders").Items())
			it->ignoreColliders.push_back(n.AsString());
		it->keepColliders.clear();
		for (const JsonValue& n : c.Get("KeepColliders").Items())
			it->keepColliders.push_back(n.AsString());
		if (c.Has("System"))
		{
			const std::string sys = c.Get("System").AsString();
			const bool  ropeOk = !it->tree && it->ropeVeto.empty();   // the tree / rope-veto rules hold for an override too
			const std::string fallback = ropeOk ? "rope" : it->system;
			if (sys == "rope" && !ropeOk)
				Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "rope '" + key + "': System 'rope' cannot carry this chain (" +
				     (it->tree ? std::string("part of a branching tree") : it->ropeVeto) + "); '" + fallback + "' used");
			if (sys == "rigid-pendulum" && it->rigidAttrs.empty())
				Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "rope '" + key + "': System 'rigid-pendulum' needs a chain of two or more segments; '" + fallback + "' used");
			it->system = sys == "pendulum" ? "pendulum" : (sys == "rigid-pendulum" && !it->rigidAttrs.empty()) ? "rigid-pendulum" : fallback;
		}
		if (c.Has("Hinge"))
		{
			const std::string h = c.Get("Hinge").AsString();
			p.hinge = h == "Y" ? 1 : h == "Z" ? 2 : 0;
		}
	}
	for (const PhysRope& r : plan.ropes)
		if (!seen.count(r.key))
			Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "rope '" + r.key + "' is not in the parameter file; defaults used");
	for (const JsonValue& e : file.Get("colliders").Items())
		for (PhysCollider& c : plan.colliders)
			if (c.bodyName == e.Get("body").AsString())
				c.enabled = e.Get("enabled").AsBool(true);
	plan.sheetsMissingInFile = 0;
	for (PhysSheet& sh : plan.sheets)
	{
		const JsonValue* found = nullptr;
		for (const JsonValue& e : file.Get("sheets").Items())
			if (e.Get("key").AsString() == sh.key)
				found = &e;
		if (!found)
		{
			++plan.sheetsMissingInFile;
			continue;
		}
		sh.enabled = found->Get("enabled").AsBool(sh.enabled);
		const JsonValue& c = found->Get("ce");
		if (c.Has("System"))
		{
			sh.system = c.Get("System").AsString();
			if (found->Has("systemReason"))
				sh.systemNote = found->Get("systemReason").AsString();
		}
		sh.ignoreColliders.clear();
		for (const JsonValue& n : c.Get("IgnoreColliders").Items())
			sh.ignoreColliders.push_back(n.AsString());
		const JsonValue& v = c.Get("VCloth");
		SheetVCloth&     vc = sh.vcloth;
		vc.simWeld = v.Get("simWeld").AsFloat(vc.simWeld);
		vc.animFollow = v.Get("animFollow").AsFloat(vc.animFollow);
			vc.pinThreshold = v.Get("pinThreshold").AsFloat(vc.pinThreshold);
		vc.timeStep = v.Get("timeStep").AsFloat(vc.timeStep);
		vc.timeStepMax = static_cast<int>(v.Get("timeStepMax").AsInt(vc.timeStepMax));
		vc.numIterations = static_cast<int>(v.Get("numIterations").AsInt(vc.numIterations));
		vc.collideEveryNthStep = static_cast<int>(v.Get("collideEveryNthStep").AsInt(vc.collideEveryNthStep));
		vc.collisionMultipleShiftFactor = v.Get("collisionMultipleShiftFactor").AsFloat(vc.collisionMultipleShiftFactor);
		vc.gravityFactor = v.Get("gravityFactor").AsFloat(vc.gravityFactor);
		vc.stretchStiffness = v.Get("stretchStiffness").AsFloat(vc.stretchStiffness);
		vc.shearStiffness = v.Get("shearStiffness").AsFloat(vc.shearStiffness);
		vc.bendStiffness = v.Get("bendStiffness").AsFloat(vc.bendStiffness);
		vc.bendStiffnessByTrianglesAngle = v.Get("bendStiffnessByTrianglesAngle").AsFloat(vc.bendStiffnessByTrianglesAngle);
		vc.pullStiffness = v.Get("pullStiffness").AsFloat(vc.pullStiffness);
		vc.friction = v.Get("friction").AsFloat(vc.friction);
		vc.rigidDamping = v.Get("rigidDamping").AsFloat(vc.rigidDamping);
		vc.maxAnimDistance = v.Get("maxAnimDistance").AsFloat(vc.maxAnimDistance);
		vc.wrapOuterLayers = v.Get("wrapOuterLayers").AsBool(vc.wrapOuterLayers);
		if (v.Get("simMesh").IsString())
			vc.simMesh = v.Get("simMesh").AsString();
		vc.cageColumns = static_cast<int>(v.Get("cageColumns").AsInt(vc.cageColumns));
		vc.cageRowSpacing = v.Get("cageRowSpacing").AsFloat(vc.cageRowSpacing);
		vc.cageSurface = v.Get("cageSurface").AsFloat(vc.cageSurface);
		vc.nndc = v.Get("nearestNeighborDistanceConstraints").AsBool(vc.nndc);
		vc.nndcAllowedExtension = v.Get("nndcAllowedExtension").AsFloat(vc.nndcAllowedExtension);
		vc.nndcMaximumShiftFactor = v.Get("nndcMaximumShiftFactor").AsFloat(vc.nndcMaximumShiftFactor);
		const JsonValue& r = c.Get("PRow");
		SheetPRow&       pr = sh.prow;
		pr.coneAngle = r.Get("ConeAngle").AsFloat(pr.coneAngle);
		pr.mass = r.Get("Mass").AsFloat(pr.mass);
		pr.gravity = r.Get("Gravity").AsFloat(pr.gravity);
		pr.damping = r.Get("Damping").AsFloat(pr.damping);
		pr.jointSpring = r.Get("JointSpring").AsFloat(pr.jointSpring);
		pr.stretch = r.Get("Stretch").AsFloat(pr.stretch);
		pr.relaxLoops = static_cast<int>(r.Get("RelaxLoops").AsInt(pr.relaxLoops));
		pr.fps = static_cast<int>(r.Get("FPS").AsInt(pr.fps));
		pr.capsuleRadius = r.Get("CapsuleRadius").AsFloat(pr.capsuleRadius);
		pr.maxVelocity = r.Get("MaxVelocity").AsFloat(pr.maxVelocity);
		pr.halfCone = r.Get("HalfCone").AsBool(pr.halfCone);
		pr.lastRowFullCone = r.Get("LastRowFullCone").AsBool(pr.lastRowFullCone);
		pr.translationalRows = r.Get("TranslationalRows").AsBool(pr.translationalRows);
		pr.translationalMargin = r.Get("TranslationalMargin").AsFloat(pr.translationalMargin);
		pr.ropeColliders = r.Get("RopeColliders").AsBool(pr.ropeColliders);
		pr.relativeDamping = r.Get("RelativeDamping").AsBool(pr.relativeDamping);
		pr.dampingRatio = r.Get("DampingRatio").AsFloat(pr.dampingRatio);
		pr.oneStepPerFrame = r.Get("OneStepPerFrame").AsBool(pr.oneStepPerFrame);
		if (r.Get("Runs").IsArray() && !pr.runs.empty())
		{
			// runs as written (edited values, or another split of the strip); a run whose From / To does not name a column root
			// keeps the defaults
			std::vector<SheetRowRun> runs;
			bool ok = r.Get("Runs").Size() > 0;
			for (const JsonValue& e : r.Get("Runs").Items())
			{
				SheetRowRun run;
				run.first = run.last = -1;
				for (std::size_t k = 0; k < sh.columns.size(); ++k)
				{
					const std::string& nm = model.bones[static_cast<std::size_t>(sh.columns[k].front())].name;
					if (nm == e.Get("From").AsString())
						run.first = static_cast<int>(k);
					if (nm == e.Get("To").AsString())
						run.last = static_cast<int>(k);
				}
				const std::string name = e.Get("Name").AsString();
				ok = ok && run.first >= 0 && run.last >= run.first && !name.empty() &&
				     std::all_of(name.begin(), name.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) != 0; });
				run.name = name;
				run.clamp = e.Get("Clamp").AsString();
				ok = ok && (run.clamp == "cone" || run.clamp == "hinge" || run.clamp == "halfcone" || run.clamp == "halfout");
				run.coneAngle = e.Get("ConeAngle").AsFloat(60.0f);
				run.jointSpring = e.Get("JointSpring").AsFloat(pr.jointSpring);
				run.damping = e.Get("Damping").AsFloat(pr.damping);
				run.restDroop = e.Get("RestDroop").AsFloat(0.0f);
				run.animFollow = e.Get("AnimFollow").AsFloat(-1.0f);
				run.pinRows = std::max(0, static_cast<int>(e.Get("PinRows").AsInt(0)));
				const JsonValue& mm = e.Get("mmd");
				run.mmdHinge = mm.Get("Hinge").AsBool(false);
				// an older file has no System: the default rule (DefaultRunSystem)
				run.system = e.Get("System").IsString() ? e.Get("System").AsString() : DefaultRunSystem(run.mmdHinge);
				run.systemFromFile = e.Get("System").IsString();
				ok = ok && (run.system == "prow" || run.system == "vcloth");
				run.mmdSpring = mm.Get("Spring").AsFloat(0.0f);
				run.mmdLimitDeg = mm.Get("LimitDeg").AsFloat(0.0f);
				runs.push_back(run);
			}
			for (std::size_t q = 1; ok && q < runs.size(); ++q)
				ok = runs[q].first == runs[q - 1].last + 1;
			ok = ok && runs.front().first == 0 && runs.back().last + 1 == static_cast<int>(sh.columns.size());
			if (ok)
				pr.runs = runs;
			else
				Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "sheet '" + sh.key + "': PRow.Runs must cover the columns in order (From / To = column root bone names, Clamp cone / hinge / halfcone / halfout, System prow / vcloth, Name [A-Za-z0-9]); the default runs are used");
		}
		const JsonValue& rl = r.Get("RowProxies");
		if (rl.IsObject())
		{
			SheetRowLegs& lg = pr.legs;
			lg.enabled = rl.Get("Enabled").AsBool(lg.enabled);
			if (rl.Get("Segments").IsArray())
			{
				lg.segments.clear();
				for (const JsonValue& sv : rl.Get("Segments").Items())
					lg.segments.push_back(sv.AsFloat());
			}
			lg.padFront = rl.Get("PadFront").AsFloat(lg.padFront);
			lg.padBack = rl.Get("PadBack").AsFloat(lg.padBack);
			lg.padOuter = rl.Get("PadOuter").AsFloat(lg.padOuter);
			lg.padInner = rl.Get("PadInner").AsFloat(lg.padInner);
			lg.padKnee = rl.Get("PadKnee").AsFloat(lg.padKnee);
			lg.armPadUp = rl.Get("ArmPadUp").AsFloat(lg.armPadUp);
			lg.armPadSide = rl.Get("ArmPadSide").AsFloat(lg.armPadSide);
			lg.bustPad = rl.Get("BustPad").AsFloat(lg.bustPad);
			lg.proxies.clear();
			for (const JsonValue& e : rl.Get("Proxies").Items())
			{
				const JsonValue& ps = e.Get("Position");
				const JsonValue& rs = e.Get("Rotation");
				const JsonValue& pm = e.Get("Params");
				if (!e.Get("Name").IsString() || !e.Get("Joint").IsString() || ps.Size() != 3 || rs.Size() != 4 || pm.Size() != 4)
				{
					Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "sheet '" + sh.key + "': a RowProxies entry needs Name, Joint, Position[3], Rotation[4], Params[4]; ignored");
					continue;
				}
				SheetRowProxy p;
				p.name = e.Get("Name").AsString();
				p.joint = e.Get("Joint").AsString();
				p.segment = e.Get("Segment").AsString();
				p.position = Vec3(ps.Items()[0].AsFloat(), ps.Items()[1].AsFloat(), ps.Items()[2].AsFloat());
				p.rotation = Quat{ rs.Items()[1].AsFloat(), rs.Items()[2].AsFloat(), rs.Items()[3].AsFloat(), rs.Items()[0].AsFloat() };
				p.params = Vec4{ pm.Items()[0].AsFloat(), pm.Items()[1].AsFloat(), pm.Items()[2].AsFloat(), pm.Items()[3].AsFloat() };
				lg.proxies.push_back(p);
			}
		}
		else
			++plan.sheetsMissingInFile;   // an older file: rewritten with its values kept and the row proxies added
		if (!sh.closed)
		{
			const JsonValue& dr = c.Get("Drape");
			if (dr.IsObject())
			{
				DrapeParams& d = sh.drape;
				d.enabled = dr.Get("Enabled").AsBool(d.enabled);
				if (dr.Get("Regions").IsString())
					d.regions = dr.Get("Regions").AsString();
				if (dr.Get("Pose").IsString())
					d.pose = dr.Get("Pose").AsString();
				d.armsDownDeg = dr.Get("ArmsDownDeg").AsFloat(d.armsDownDeg);
				d.gravity = dr.Get("Gravity").AsFloat(d.gravity);
				d.seconds = dr.Get("Seconds").AsFloat(d.seconds);
				d.substep = dr.Get("Substep").AsFloat(d.substep);
				d.bendCompliance = dr.Get("BendCompliance").AsFloat(d.bendCompliance);
				d.selfThickness = dr.Get("SelfThickness").AsFloat(d.selfThickness);
				d.margin = dr.Get("Margin").AsFloat(d.margin);
				d.edgeWeight = dr.Get("EdgeWeight").AsFloat(d.edgeWeight);
				d.stretchOnly = dr.Get("StretchOnly").AsBool(d.stretchOnly);
				d.keepPinRows = dr.Get("KeepPinRows").AsBool(d.keepPinRows);
				if (dr.Get("Apply").IsString())
					d.apply = dr.Get("Apply").AsString();
				if ((d.regions != "mantle" && d.regions != "all") || (d.pose != "bind" && d.pose != "armsdown") || d.apply != "runtime" ||
				    !(d.substep > 0.0f) || !(d.seconds >= 0.0f) || d.seconds / d.substep > 1e6f)
				{
					Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "sheet '" + sh.key + "': ce.Drape needs Regions mantle / all, Pose bind / armsdown, "
					     "Apply runtime (caf is not built), Substep > 0, Seconds / Substep <= 1e6; the drape is switched off");
					d.enabled = false;
				}
			}
			else
				++plan.sheetsMissingInFile;   // a file from before the drape: rewritten with its values kept and the Drape block added
		}
		const JsonValue& g = c.Get("Grid");
		SheetGrid&       gr = sh.grid;
		gr.maxTimestep = g.Get("MaxTimestep").AsFloat(gr.maxTimestep);
		gr.maxStretch = g.Get("MaxStretch").AsFloat(gr.maxStretch);
		gr.stiffness = g.Get("Stiffness").AsFloat(gr.stiffness);
		gr.thickness = g.Get("Thickness").AsFloat(gr.thickness);
		gr.friction = g.Get("Friction").AsFloat(gr.friction);
		gr.stiffnessNorm = g.Get("StiffnessNorm").AsFloat(gr.stiffnessNorm);
		gr.stiffnessTang = g.Get("StiffnessTang").AsFloat(gr.stiffnessTang);
		gr.damping = g.Get("Damping").AsFloat(gr.damping);
		gr.stiffnessAnim = g.Get("StiffnessAnim").AsFloat(gr.stiffnessAnim);
		gr.stiffnessDecayAnim = g.Get("StiffnessDecayAnim").AsFloat(gr.stiffnessDecayAnim);
		gr.dampingAnim = g.Get("DampingAnim").AsFloat(gr.dampingAnim);
		gr.maxDistAnim = g.Get("MaxDistAnim").AsFloat(gr.maxDistAnim);
		gr.maxIters = static_cast<int>(g.Get("MaxIters").AsInt(gr.maxIters));
		gr.envCollisions = g.Get("EnvCollisions").AsBool(gr.envCollisions);
		gr.bodyCollisions = g.Get("BodyCollisions").AsBool(gr.bodyCollisions);
	}
	for (const JsonValue& e : file.Get("sheets").Items())
		if (std::none_of(plan.sheets.begin(), plan.sheets.end(), [&](const PhysSheet& s) { return s.key == e.Get("key").AsString(); }))
			Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "parameter file sheet '" + e.Get("key").AsString() + "' does not exist in the model; ignored");
	// jiggle group: defaults are written only when the group is absent (the file is then rewritten with its values kept)
	plan.jiggle.missingInFile = !file.Has("jiggle");
	if (!plan.jiggle.missingInFile)
	{
		PhysJiggle&      jg = plan.jiggle;
		const JsonValue& c = file.Get("jiggle").Get("ce");
		jg.enabled = c.Get("Enabled").AsBool(jg.enabled);
		if (c.Get("System").IsString())
			jg.system = c.Get("System").AsString();
		if (c.Get("Clamp").IsString())
			jg.clamp = c.Get("Clamp").AsString();
		if (jg.system != "pendulum" && jg.system != "spring" && jg.system != "off")
		{
			Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "jiggle: System '" + jg.system + "' is not pendulum / spring / off; 'pendulum' used");
			jg.system = "pendulum";
		}
		if (jg.clamp != "hinge" && jg.clamp != "cone" && jg.clamp != "halfcone")
		{
			Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "jiggle: Clamp '" + jg.clamp + "' is not hinge / cone / halfcone; 'hinge' used");
			jg.clamp = "hinge";
		}
		jg.frequencyHz = c.Get("FrequencyHz").AsFloat(jg.frequencyHz);
		jg.dampingRatio = c.Get("DampingRatio").AsFloat(jg.dampingRatio);
		jg.maxAngle = c.Get("MaxAngle").AsFloat(jg.maxAngle);
		jg.gravity = c.Get("Gravity").AsFloat(jg.gravity);
		jg.springRadius = c.Get("SpringRadius").AsFloat(jg.springRadius);
		jg.springScaleUp = c.Get("SpringScaleUp").AsFloat(jg.springScaleUp);
		jg.springScaleDown = c.Get("SpringScaleDown").AsFloat(jg.springScaleDown);
		jg.bonesOverride.clear();
		for (const JsonValue& n : c.Get("Bones").Items())
			jg.bonesOverride.push_back(n.AsString());
	}
	std::vector<char> userBody;
	for (const PhysRope& r : plan.ropes)
		userBody.push_back(r.params.bodyCollisions ? 1 : 0);
	AssignColliderBits(plan, model, listener);
	for (std::size_t i = 0; i < plan.ropes.size(); ++i)
		plan.ropes[i].params.bodyCollisions = userBody[i] && plan.ropes[i].params.collideBits != 0;
}

namespace
{

//! Signed distance of a CE bind-pose point to a collider's PMX primitive (collider joints have identity bind frames).
//! The row runs of a sheet; a closed ring (no runs) is one run with the sheet's own values.
std::vector<SheetRowRun> EffectiveRuns(const PhysSheet& sh)
{
	if (!sh.prow.runs.empty())
		return sh.prow.runs;
	SheetRowRun r;
	r.name = sh.name;
	r.first = 0;
	r.last = static_cast<int>(sh.columns.size()) - 1;
	r.clamp = sh.prow.halfCone ? "halfcone" : "cone";
	r.coneAngle = sh.prow.coneAngle;
	r.jointSpring = sh.prow.jointSpring;
	r.damping = sh.prow.damping;
	return { r };
}

//! Per column: 1 = the column belongs to a vcloth run (simulated by the sheet's VCloth part, not by rows).
std::vector<char> ClothColumns(const PhysSheet& sh)
{
	std::vector<char> c(sh.columns.size(), 0);
	if (sh.system != "prow" || sh.closed)
		return c;
	for (const SheetRowRun& run : sh.prow.runs)
		if (run.system == "vcloth")
			for (int k = run.first; k <= run.last && k < static_cast<int>(c.size()); ++k)
				c[static_cast<std::size_t>(k)] = 1;
	return c;
}

float ColliderBindDistance(const PhysCollider& c, const Vec3& p)
{
	const Vec3 d = p - (c.jointPos + c.center);
	const Vec3 l(d.Dot(Column(c.basis, 0)), d.Dot(Column(c.basis, 1)), d.Dot(Column(c.basis, 2)));
	if (c.shape == 0)
		return l.Length() - c.size.x;
	if (c.shape == 2)
	{
		const float y = std::max(-c.size.y, std::min(c.size.y, l.y));
		return Vec3(l.x, l.y - y, l.z).Length() - c.size.x;
	}
	const Vec3 q(std::fabs(l.x) - c.size.x, std::fabs(l.y) - c.size.y, std::fabs(l.z) - c.size.z);
	return Vec3(std::max(q.x, 0.0f), std::max(q.y, 0.0f), std::max(q.z, 0.0f)).Length() + std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f);
}

//! a pendulum's pivot sphere (radius = PA_CapsuleY) lies in the collider's lozenge at bind. The engine tests exactly
//! this every substep (SocketSimulation.cpp: GetDistance(pivot, CapsuleY) < 0.001 -> "Capsule ... starts inside of proxy", proxy
//! skipped); 2 mm margin. Such a collider is the body the pendulum is rooted in: it is left out of the pendulum's proxy list.
bool PendulumStartsInside(const PhysCollider& c, const Vec3& pivot, float radius)
{
	return !c.sheetBody && ColliderBindDistance(c, pivot) - radius < 0.002f;
}

//! Signed distance of a CE bind-pose point to a row proxy lozenge (AttachmentProxy.cpp GetDistance).
float RowProxyBindDistance(const SheetRowProxy& lp, const Vec3& p)
{
	const Mat33 m = QuatToMatrix(lp.rotation);
	const Vec3  d = p - lp.position;
	const Vec3  l(d.Dot(Column(m, 0)), d.Dot(Column(m, 1)), d.Dot(Column(m, 2)));
	const Vec3  q(std::max(0.0f, std::fabs(l.x) - lp.params.x), std::max(0.0f, std::fabs(l.y) - lp.params.y), std::max(0.0f, std::fabs(l.z) - lp.params.z));
	return q.Length() - lp.params.w;
}

//! The sheet CDF entries per system. Positions come from
//! the plan (PMX bones via the sheet's columns, scale = the plan's unit scale).
template<class ProxyName>
std::string SheetsCdfFragment(const PhysicsPlan& plan, const SheetSkinPaths& skins, ProxyName proxyName)
{
	std::string x;
	for (const PhysSheet& sh : plan.sheets)
	{
		if (!sh.enabled || sh.system == "animated")
			continue;
		auto nearest = [&](const Vec3& at, std::size_t maxN) {
			std::vector<std::pair<float, std::string>> near;
			for (int ci : sh.colliders)
			{
				const PhysCollider& c = plan.colliders[static_cast<std::size_t>(ci)];
				near.emplace_back(((c.jointPos + c.center) - at).Length() - c.size.Length(), proxyName(c));
			}
			std::sort(near.begin(), near.end());
			if (near.size() > maxN)
				near.resize(maxN);
			return near;
		};
		if (sh.system == "prow")
		{
			// One CA_PROW per row, top row first (rows run in attachment order; a lower row starts from the upper
			// row's result). Rest axis = the joint's X axis (oriented in FinalizeSheets).
			const SheetPRow& p = sh.prow;
			std::size_t rows = 0;
			for (const auto& c : sh.columns)
				rows = std::max(rows, c.size());
			// Row capsule radii. The engine skips a proxy for a particle whose pivot lies
			// within CapsuleY (+0.7 mm) of it; a lower row's pivot is the upper row's rod tip, which the upper row's
			// projection leaves at its own radius from the proxy, so the radii decrease down the rows (2 mm a row). A row's
			// radius also stays below the bind clearance of its pivots from every collider that moves relative to the
			// sheet's root (legs, arms): such a proxy must never be left out (leaving the thighs out of a row lets the legs through).
			// The rows' own leg proxies replace MMD's leg colliders
			// in the rows; a translational row (ClampMode 3) before every pendulum row moves that row's pivots out of its
			// proxies (radius + translationalMargin), so a pendulum row never starts inside one; the half cone keeps the
			// panels from swinging toward the body. The bind clearances below use the translational radius.
			const std::vector<SheetRowProxy>& legs = p.legs.proxies;
			const float tm = p.translationalRows ? p.translationalMargin : 0.0f;
			std::set<int> legBones;   // PMX bones whose MMD colliders the leg proxies replace
			for (const SheetRowProxy& lp : legs)
				for (int ci : sh.colliders)
					if (plan.colliders[static_cast<std::size_t>(ci)].joint == lp.joint)
						legBones.insert(plan.colliders[static_cast<std::size_t>(ci)].pmxBone);
			legBones.insert(p.armBones.begin(), p.armBones.end());   // open strips: the arm lozenges replace MMD's arm colliders
			auto isLegCollider = [&](const PhysCollider& c) { return legBones.count(c.pmxBone) > 0; };
			std::vector<float> radius(rows, p.capsuleRadius);
			const std::vector<char> clothCol = ClothColumns(sh);   // columns of the sheet's VCloth part have no rows
			for (std::size_t r = 0; r < rows; ++r)
			{
				float rr = r ? radius[r - 1] - 0.002f : p.capsuleRadius;
				for (int ci : sh.colliders)
				{
					const PhysCollider& c = plan.colliders[static_cast<std::size_t>(ci)];
					if (c.pmxBone == sh.rootParentBone || isLegCollider(c))
						continue;
					for (std::size_t k = 0; k < sh.columns.size(); ++k)
						if (!clothCol[k] && r < sh.columns[k].size())
							rr = std::min(rr, ColliderBindDistance(c, sh.rowPositions.at(sh.columns[k][r])) - 0.0017f - tm);
				}
				radius[r] = std::max(0.005f, rr);   // the leg proxies hug the hips: one a pivot is too close to is left out below
			}
			// hip joint per leg (bind), for the reach rule below
			std::map<std::string, Vec3> hipOf;   // side suffix -> hip joint bind position
			for (const SheetRowProxy& lp : legs)
				if (lp.segment != "Knee")
					for (int ci : sh.colliders)
						if (plan.colliders[static_cast<std::size_t>(ci)].joint == lp.joint)
							hipOf[lp.name.substr(lp.name.size() - 1)] = plan.colliders[static_cast<std::size_t>(ci)].jointPos;
			const std::vector<SheetRowRun> runs = EffectiveRuns(sh);
			for (std::size_t r = 0; r < rows; ++r)
			for (const SheetRowRun& run : runs)
			{
				if (run.system == "vcloth")
					continue;   // the sheet's VCloth part (its own CA_VCLOTH below)
				std::string first;
				Vec3        centre;
				float       len = 0.0f;
				int         n = 0;
				for (std::size_t k = static_cast<std::size_t>(run.first); k <= static_cast<std::size_t>(run.last); ++k)
				{
					const auto& c = sh.columns[k];
					if (r >= c.size())
						continue;
					if (first.empty())
						first = sh.jointNames.at(c[r]);
					const Vec3 a = sh.rowPositions.at(c[r]);
					const Vec3 b = r + 1 < c.size() ? sh.rowPositions.at(c[r + 1]) : sh.columnTips[k];
					centre = centre + (a + b) * 0.5f;
					len += (b - a).Length();
					++n;
				}
				if (!n)
					continue;
				centre = centre * (1.0f / n);
				len /= static_cast<float>(n);
				// A proxy that contains a row joint in the bind pose is skipped by the engine for that particle ("capsule starts
				// inside", AttachmentPRow.cpp:333-344) and only draws a debug label, and a translational row would move the joint
				// at rest: such proxies are left out of the row (tested with the translational radius).
				const float rt = radius[r] + tm;
				float       topZ = -1e9f;   // highest pivot of this row (bind)
				for (std::size_t k = static_cast<std::size_t>(run.first); k <= static_cast<std::size_t>(run.last); ++k)
					if (r < sh.columns[k].size())
						topZ = std::max(topZ, sh.rowPositions.at(sh.columns[k][r]).z);
				auto near = nearest(centre, 32);
				near.erase(std::remove_if(near.begin(), near.end(), [&](const std::pair<float, std::string>& e) {
					for (int ci : sh.colliders)
					{
						const PhysCollider& pc = plan.colliders[static_cast<std::size_t>(ci)];
						if (proxyName(pc) != e.second)
							continue;
						if (isLegCollider(pc))
							return true;
						// Row 1 hangs from the sheet's root: a collider on that bone never moves relative to its pivots, and with the
						// half cone its rods cannot swing toward the body anyway. Listing it only lets it fight a raised thigh over a
						// pivot squeezed between them (translational row: one pushes into the other; measured at a 101 deg kick).
						if (r == 0 && p.halfCone && pc.pmxBone == sh.rootParentBone)
							return true;
						// Row 1 also leaves out what lies above the waist at bind (chest, upper arms): a waist pivot squeezed
						// between a bending torso and a thigh raised to the belly is pushed by one into the other (measured at
						// the 101 deg kick, frames 945-951); row 1's rods hang below the waist and cannot swing inward.
						if (r == 0 && p.halfCone && (pc.jointPos + pc.center).z > topZ)
							return true;
						for (std::size_t k = static_cast<std::size_t>(run.first); k <= static_cast<std::size_t>(run.last); ++k)
							if (r < sh.columns[k].size() && ColliderBindDistance(pc, sh.rowPositions.at(sh.columns[k][r])) < rt + 0.0007f)
								return true;
					}
					return false;
				}), near.end());
				std::vector<std::string> list;
				if (!sh.closed)
				{
					// An open strip: the colliders (and leg proxies) nearest to the run's rods at
					// bind, measured at the rods' start, middle and end - the capelet lies on the shoulders and arms, the rear mantle on
					// the hip hull and the thighs. A proxy that contains a pivot at bind is left out (it would be skipped anyway).
					std::vector<std::pair<float, std::string>> cand;
					auto rodDist = [&](auto dist) {
						bool  inside = false;
						float best = 1e9f;
						for (std::size_t k = static_cast<std::size_t>(run.first); k <= static_cast<std::size_t>(run.last); ++k)
						{
							const auto& c = sh.columns[k];
							if (r >= c.size())
								continue;
							const Vec3 a = sh.rowPositions.at(c[r]);
							const Vec3 b = r + 1 < c.size() ? sh.rowPositions.at(c[r + 1]) : sh.columnTips[k];
							inside |= dist(a) < rt + 0.0007f;
							best = std::min(best, std::min(dist(a), std::min(dist((a + b) * 0.5f), dist(b))));
						}
						return inside ? 1e9f : best;
					};
					// A hinge run swings only front / back: a limb that comes from the side (the arms, every branch of the sheet's root
					// bone) cannot be avoided in that plane, the directed projection about the hinge knocks the rod over in one frame
					// (measured: 547 frames > 100 m/s^2 on the mantle's side panels with the arms listed). Such a run lists the
					// torso, the lower body and the legs only.
					const std::set<int> branches(sh.rootBranches.begin(), sh.rootBranches.end());
					for (int ci : sh.colliders)
					{
						const PhysCollider& pc = plan.colliders[static_cast<std::size_t>(ci)];
						if (run.clamp == "hinge" && branches.count(pc.pmxBone))
							continue;
						if (!isLegCollider(pc))
							cand.emplace_back(rodDist([&](const Vec3& q) { return ColliderBindDistance(pc, q); }), proxyName(pc));
					}
					for (const SheetRowProxy& lp : legs)
					{
						const bool armProxy = lp.segment.rfind("Shoulder", 0) == 0 || lp.segment.rfind("UpperArm", 0) == 0 || lp.segment.rfind("Forearm", 0) == 0;
						if (run.clamp == "hinge" && armProxy)   // the arm lozenges are arms too (same reason as above)
							continue;
						cand.emplace_back(rodDist([&](const Vec3& q) { return RowProxyBindDistance(lp, q); }), lp.name);
					}
					std::stable_sort(cand.begin(), cand.end(), [](const std::pair<float, std::string>& x, const std::pair<float, std::string>& y) { return x.first < y.first; });
					for (const auto& e : cand)
						if (e.first < 1e8f && list.size() < 10)
							list.push_back(e.second);
				}
				else
				// Leg proxies first. A leg proxy is listed if the row's rods can reach it when the thigh turns about the hip:
				// its nearest point to the hip joint lies within (pivot distance + rod length + radius) of it for some column.
				for (const SheetRowProxy& lp : legs)
				{
					bool inside = false, reach = true;
					const auto hit = hipOf.find(lp.name.substr(lp.name.size() - 1));
					float reachMax = 0.0f;
					for (std::size_t k = static_cast<std::size_t>(run.first); k <= static_cast<std::size_t>(run.last); ++k)
					{
						const auto& c = sh.columns[k];
						if (r >= c.size())
							continue;
						const Vec3 a = sh.rowPositions.at(c[r]);
						inside |= RowProxyBindDistance(lp, a) < rt + 0.0007f;
						if (hit != hipOf.end())
						{
							const Vec3 b = r + 1 < c.size() ? sh.rowPositions.at(c[r + 1]) : sh.columnTips[k];
							reachMax = std::max(reachMax, (a - hit->second).Length() + (b - a).Length() + rt);
						}
					}
					if (hit != hipOf.end())
						reach = std::max(0.0f, RowProxyBindDistance(lp, hit->second)) <= reachMax;
					if (!inside && reach)
						list.push_back(lp.name);
				}
				if (sh.closed)
					for (const auto& e : near)
						list.push_back(e.second);
				if (list.size() > 10)
					list.resize(10);
				std::string proxies;
				for (std::size_t q = 0; q < list.size(); ++q)
					proxies += " ROW_Proxy0" + std::to_string(q) + "=\"" + list[q] + "\"";
				// damping ratio floor per row - the rod's natural frequency sqrt((spring + gravity) / length); relative
				// damping (FLAGS_ATTACH_ROW_RELATIVE_DAMPING = 1024) and one step per frame (FLAGS_ATTACH_ROW_SKIP_HELD = 2048) on the
				// pendulum rows only (a translational row has no bob)
				const float rowDamping = p.dampingRatio > 0.0f && len > 1e-4f
				                         ? std::max(run.damping, 2.0f * p.dampingRatio * std::sqrt(std::max(0.0f, run.jointSpring + p.gravity) / len))
				                         : run.damping;
				auto row = [&](const char* prefix, int clamp, const char* coneRot, float capX, float capY) {
					const int  rowFlags = clamp == 3 ? 0 : (p.relativeDamping ? 1024 : 0) | (p.oneStepPerFrame ? 2048 : 0);
					return "  <Attachment Type=\"CA_PROW\" AName=\"" + std::string(prefix) + run.name + "_" + std::to_string(r + 1) + "\" RowJointName=\"" + first +
					       "\" Flags=\"" + std::to_string(rowFlags) + "\" ROW_ClampMode=\"" + std::to_string(clamp) + "\" ROW_FPS=\"" + std::to_string(p.fps) + "\" ROW_ConeAngle=\"" + Num(run.coneAngle) +
					       "\" ROW_ConeRotation=\"" + coneRot + "\" ROW_Mass=\"" + Num(p.mass) + "\" ROW_Gravity=\"" + Num(p.gravity) + "\" ROW_Damping=\"" + Num(clamp == 3 ? run.damping : rowDamping) +
					       "\" ROW_JointSpring=\"" + Num(run.jointSpring) + "\" ROW_RodLength=\"" + Num(len) + "\" ROW_StiffnessTarget=\"0,0\" ROW_Turbulence=\"0,0\"" +
					       " ROW_MaxVelocity=\"" + Num(p.maxVelocity) + "\" ROW_Cycle=\"" + (sh.closed ? "1" : "0") + "\" ROW_RelaxLoops=\"" + std::to_string(p.relaxLoops) +
					       "\" ROW_Stretch=\"" + Num(p.stretch) + "\" ROW_CapsuleX=\"" + Num(capX) + "\" ROW_CapsuleY=\"" + Num(capY) +
					       "\" ROW_ProjectionType=\"" + (list.empty() ? "0" : "1") + "\"" + proxies + " MMD_Sheet=\"" + sh.key + "\"/>\n";
				};
				// translational row: ClampMode 3, shortvec (ProjectionType 1) sphere of radius rt at each pivot
				if (p.translationalRows && !list.empty())
					x += row("mmdrowt_", 3, "0,0,0", 0.0f, rt);
				// clamp per run: half cone (closed ring; the hem row keeps a full cone), hinge (front / back swing about the joint's
				// Y: ConeRotation 90 turns hn = Z into Y, AttachmentPRow.cpp:267, 315) or cone
				// open strip: no swing outward past the rest plane on any row. A full-cone last row (the skirt-hem fix)
				// cut the >100 m/s^2 frames 313 -> 252 but let the panel tips fold in and show the lining across the chest (f2010)
				const bool halfOut = run.clamp == "halfout";
				const bool half = (run.clamp == "halfcone" && !(p.lastRowFullCone && r + 1 == rows)) || halfOut;
				const bool hinge = run.clamp == "hinge";
				// cone run: ConeRotation y turns the rest axis (cone centre and spring target) down about the joint's Y
				// (AttachmentPRow.cpp:268, 294: qyz)
				const std::string coneRot = halfOut ? "0," + Num(run.restDroop) + ",0" : half ? "180,0,0" : (hinge ? "90,0,0" : "0," + Num(run.restDroop) + ",0");
				x += row("mmdrow_", half ? 2 : (hinge ? 1 : 0), coneRot.c_str(), 0.5f * len, radius[r]);
			}
		}
		else if (sh.system == "grid")
		{
			// Bone-grid soft body: PhysPropType Cloth on every strand root (one anchor per strand).
			const SheetGrid& g = sh.grid;
			for (const auto& c : sh.columns)
				x += "  <Attachment Type=\"CA_BONE\" AName=\"mmdgrid_" + sh.jointNames.at(c.front()) + "\" BoneName=\"" + sh.jointNames.at(c.front()) +
				     "\" Flags=\"0\" PhysPropType=\"Cloth\" lod0_MaxTimestep=\"" + Num(g.maxTimestep) + "\" lod0_MaxStretch=\"" + Num(g.maxStretch) +
				     "\" lod0_Stiffness=\"" + Num(g.stiffness) + "\" lod0_Thickness=\"" + Num(g.thickness) + "\" lod0_Friction=\"" + Num(g.friction) +
				     "\" lod0_StiffnessNorm=\"" + Num(g.stiffnessNorm) + "\" lod0_StiffnessTang=\"" + Num(g.stiffnessTang) + "\" lod0_Damping=\"" + Num(g.damping) +
				     "\" lod0_AirResistance=\"0\" lod0_StiffnessAnim=\"" + Num(g.stiffnessAnim) + "\" lod0_StiffnessDecayAnim=\"" + Num(g.stiffnessDecayAnim) +
				     "\" lod0_DampingAnim=\"" + Num(g.dampingAnim) + "\" lod0_MaxIters=\"" + std::to_string(g.maxIters) + "\" lod0_MaxDistAnim=\"" + Num(g.maxDistAnim) +
				     "\" lod0_CharacterSpace=\"0\" lod0_EnvCollisions=\"" + (g.envCollisions ? "1" : "0") + "\" lod0_BodyCollisions=\"" + (g.bodyCollisions ? "1" : "0") +
				     "\" MMD_Sheet=\"" + sh.key + "\"/>\n";
		}
		else if (sh.system == "vcloth")
		{
			const auto it = skins.skins.find(sh.key);
			if (it == skins.skins.end())
				continue;
			const SheetVCloth& v = sh.vcloth;
			// Capture-safe animation control: no fps / camera-distance / screen-size fallback to skinning,
			// main character (always visible), no wind (random), rewind check on (seek back resets).
			x += "  <Attachment Type=\"CA_VCLOTH\" AName=\"mmdcloth_" + sh.name + "\" Binding=\"" + it->second.first + "\" simBinding=\"" + it->second.second +
			     "\" Material=\"" + skins.material + "\" Flags=\"0\" hide=\"0\" forceSkinning=\"0\" forceSkinningFpsThreshold=\"0\" forceSkinningTranslateThreshold=\"1\"" +
			     " checkAnimationRewind=\"1\" disableSimulationAtDistance=\"1000\" disableSimulationTimeRange=\"0.5\" enableSimulationSSaxisSizePerc=\"0\"" +
			     " timeStep=\"" + Num(v.timeStep) + "\" timeStepMax=\"" + std::to_string(v.timeStepMax) + "\" numIterations=\"" + std::to_string(v.numIterations) +
			     "\" collideEveryNthStep=\"" + std::to_string(v.collideEveryNthStep) + "\" collisionMultipleShiftFactor=\"" + Num(v.collisionMultipleShiftFactor) +
			     "\" gravityFactor=\"" + Num(v.gravityFactor) + "\" airResistance=\"0\" stretchStiffness=\"" + Num(v.stretchStiffness) +
			     "\" shearStiffness=\"" + Num(v.shearStiffness) + "\" bendStiffness=\"" + Num(v.bendStiffness) + "\" bendStiffnessByTrianglesAngle=\"" +
			     Num(v.bendStiffnessByTrianglesAngle) + "\" pullStiffness=\"" + Num(v.pullStiffness) + "\" Friction=\"" + Num(v.friction) +
			     "\" rigidDamping=\"" + Num(v.rigidDamping) + "\" springDamping=\"0\" springDampingPerSubstep=\"0\" collisionDampingTangential=\"0\"" +
			     " nearestNeighborDistanceConstraints=\"" + (v.nndc ? "1" : "0") + "\" nndcAllowedExtension=\"" + Num(v.nndcAllowedExtension) +
			     "\" nndcMaximumShiftFactor=\"" + Num(v.nndcMaximumShiftFactor) + "\" nndcShiftCollisionFactor=\"1\" translationBlend=\"0\" rotationBlend=\"0\"" +
			     " externalBlend=\"0\" maxAnimDistance=\"" + Num(v.maxAnimDistance) + "\" filterLaplace=\"0\" isMainCharacter=\"1\" MMD_Sheet=\"" + sh.key + "\"/>\n";
		}
	}
	return x;
}
} // namespace

namespace
{
//! The CA_PROX purpose-1 sets (what every VCloth of the character collides with): plan collider indices and row proxy names.
void ClothProxySets(const PhysicsPlan& plan, std::set<int>& clothProxies, std::set<std::string>& clothRowProxies)
{
	// VCloth sees every CA_PROX with ProxyPurpose 1, for every cloth of the character (AttachmentVCloth.cpp:1116-1147);
	// pendulums and rows take proxies by name and ignore the purpose. Rule: purpose 1 = the
	// collider is in the collider set of a VCloth sheet (its MMD mask and the parameter file).
	for (const PhysSheet& sh : plan.sheets)
		if (sh.enabled && sh.system == "vcloth")
			clothProxies.insert(sh.colliders.begin(), sh.colliders.end());
	// Two identical bodies on one bone (e.g. two skirt capsules on one lower-body bone) give every contact twice, and VCloth
	// leaves a particle with two simultaneous contacts unresolved unless collisionMultipleShiftFactor is set
	// (AttachmentVCloth.cpp:1639-1641): only the first of identical colliders is a cloth proxy.
	for (auto it = clothProxies.begin(); it != clothProxies.end();)
	{
		const PhysCollider& c = plan.colliders[static_cast<std::size_t>(*it)];
		bool dup = false;
		for (int o : clothProxies)
		{
			if (o >= *it)
				break;
			const PhysCollider& d = plan.colliders[static_cast<std::size_t>(o)];
			dup |= d.pmxBone == c.pmxBone && (d.jointPos - c.jointPos).Length() < 1e-5f && d.shape == c.shape && (d.size - c.size).Length() < 1e-5f && (d.center - c.center).Length() < 1e-5f &&
			       std::fabs(Column(d.basis, 1).Dot(Column(c.basis, 1))) > 0.9999f;
		}
		it = dup ? clothProxies.erase(it) : std::next(it);
	}
	// a sheet's VCloth part sees the row proxies it names (the arm lozenges, the bust) - those get purpose 1.
	for (const PhysSheet& sh : plan.sheets)
		if (sh.enabled && sh.system == "vcloth")
			clothRowProxies.insert(sh.clothRowProxies.begin(), sh.clothRowProxies.end());
}

//! CA_PROX lozenge of a collider: lozenge = box half extents (x, y, z) rounded by w. Sphere (0,0,0,r); capsule (hh,0,0,r) with
//! the proxy X along the body's Y axis; box (hx,hy,hz,0) - all three PMX shapes are exact lozenges.
void ColliderLozenge(const PhysCollider& c, Mat33& rot, Vec3& prm, float& w)
{
	rot = Mat33();
	w = 0.0f;
	if (c.shape == 0)
		prm = Vec3(0, 0, 0), w = c.size.x;
	else if (c.shape == 2)
	{
		prm = Vec3(c.size.y, 0, 0), w = c.size.x;
		const Vec3 cols[3] = { Column(c.basis, 1), Column(c.basis, 2), Column(c.basis, 0) };
		for (int rr = 0; rr < 3; ++rr)
			for (int cc = 0; cc < 3; ++cc)
				rot.m[rr][cc] = (&cols[cc].x)[rr];
	}
	else
	{
		prm = c.size;
		rot = c.basis;
	}
}
} // namespace

std::vector<ClothProxy> ClothProxies(const PhysicsPlan& plan)
{
	std::set<int>         clothProxies;
	std::set<std::string> clothRowProxies;
	ClothProxySets(plan, clothProxies, clothRowProxies);
	std::vector<ClothProxy> out;
	for (std::size_t cidx = 0; cidx < plan.colliders.size(); ++cidx)
	{
		const PhysCollider& c = plan.colliders[cidx];
		if (!c.enabled || c.sheetBody || !clothProxies.count(static_cast<int>(cidx)))
			continue;
		Mat33 rot;
		Vec3  prm;
		float w = 0.0f;
		ColliderLozenge(c, rot, prm, w);
		out.push_back({ "mmdprox_" + c.joint, c.joint, c.jointPos + c.center, MatrixToQuat(rot), Vec4{ prm.x, prm.y, prm.z, w } });
	}
	for (const PhysSheet& sh : plan.sheets)
		if (sh.enabled && sh.system == "prow")
			for (const SheetRowProxy& lp : sh.prow.legs.proxies)
				if (clothRowProxies.count(lp.name))
					out.push_back({ lp.name, lp.joint, lp.position, lp.rotation, lp.params });
	return out;
}

std::string PhysicsCdfFragment(const PhysicsPlan& plan, const SheetSkinPaths& sheetSkins)
{
	std::string x;
	std::set<int>         clothProxies;
	std::set<std::string> clothRowProxies;
	ClothProxySets(plan, clothProxies, clothRowProxies);
	// CA_PROX lozenges for every collider (CryAnimation attachment simulation, VCloth), ColliderLozenge.
	auto proxyName = [](const PhysCollider& c) { return "mmdprox_" + c.joint; };
	for (std::size_t cidx = 0; cidx < plan.colliders.size(); ++cidx)
	{
		const PhysCollider& c = plan.colliders[cidx];
		if (!c.enabled || c.sheetBody)   // a sheet body is a physical proxy for the ropes only (FinalizeSheets)
			continue;
		Mat33 rot;
		Vec3  prm;
		float w = 0.0f;
		ColliderLozenge(c, rot, prm, w);
		const Quat q = MatrixToQuat(rot);
		const Vec3 pos = c.jointPos + c.center;
		x += "  <Attachment Type=\"CA_PROX\" AName=\"" + proxyName(c) + "\" BoneName=\"" + c.joint + "\" Flags=\"0\" Position=\"" + Num(pos.x) + "," +
		     Num(pos.y) + "," + Num(pos.z) + "\" Rotation=\"" + Num(q.w) + "," + Num(q.x) + "," + Num(q.y) + "," + Num(q.z) + "\" ProxyParams=\"" +
		     Num(prm.x) + "," + Num(prm.y) + "," + Num(prm.z) + "," + Num(w) + "\" ProxyPurpose=\"" + (clothProxies.count(static_cast<int>(cidx)) ? "1" : "0") + "\"/>\n";
	}
	// The rows' own leg proxies: purpose 0 (no VCloth sees them), listed only by that sheet's rows; not
	// physical proxies of the .chr, so CryPhysics ropes do not see them either.
	// a sheet's VCloth part sees the row proxies it names (the arm lozenges, the bust) - those get purpose 1.
	for (const PhysSheet& sh : plan.sheets)
		if (sh.enabled && sh.system == "prow")
			for (const SheetRowProxy& lp : sh.prow.legs.proxies)
				x += "  <Attachment Type=\"CA_PROX\" AName=\"" + lp.name + "\" BoneName=\"" + lp.joint + "\" Flags=\"0\" Position=\"" + Num(lp.position.x) + "," +
				     Num(lp.position.y) + "," + Num(lp.position.z) + "\" Rotation=\"" + Num(lp.rotation.w) + "," + Num(lp.rotation.x) + "," + Num(lp.rotation.y) + "," +
				     Num(lp.rotation.z) + "\" ProxyParams=\"" + Num(lp.params.x) + "," + Num(lp.params.y) + "," + Num(lp.params.z) + "," + Num(lp.params.w) +
				     "\" ProxyPurpose=\"" + (clothRowProxies.count(lp.name) ? "1" : "0") + "\"/>\n";
	for (const PhysRope& r : plan.ropes)
	{
		if (!r.enabled || r.system != "pendulum")
			continue;
		// One CA_BONE pendulum with redirect per segment (SocketSimulation.cpp); the collision proxies are the
		// rope's MMD-mask colliders nearest to each segment (at most 10 per attachment).
		const RopeParams& p = r.params;
		for (std::size_t k = 0; k < r.jointNames.size() && k < r.pendulumAttrs.size(); ++k)
		{
			if (r.pendulumAttrs[k].empty())
				continue;   // no lever, the segment follows its parent
			const Vec3  a = r.segPoints[k], b = r.segPoints[k + 1];
			const float L = (b - a).Length();
			// a re-aimed (counterweighted) rod has its own length; the collision capsule keeps the segment's length
			const float rod = k < r.pendulumRod.size() && r.pendulumRod[k] > 0.0f ? r.pendulumRod[k] : L;
			const float damping = k < r.pendulumDamping.size() && r.pendulumDamping[k] > 0.0f ? r.pendulumDamping[k] : p.simDamping;
			// in a chain the converter made pendulums (a tree, or a vetoed rope) only the root segment of the tree collides. A pendulum
			// rotates about its pivot and cannot resolve a contact there; a pivot riding on a simulated parent dips into the bodies the
			// strand lies on (hair on the back and shoulders: 15-22 % of the dance frames on a measured model), where the engine skips the
			// proxy and prints a setup label every frame. The segments below swing inside their MMD cone around the parent's pose.
			const bool collides = (k == 0 && !r.hangsFromChain) || !(r.tree || !r.ropeVeto.empty());
			std::vector<std::pair<float, std::string>> near;
			for (std::size_t ci = 0; ci < plan.colliders.size() && collides; ++ci)
			{
				const auto it = plan.groupBits.find(static_cast<int>(ci));
				if (!plan.colliders[ci].enabled || plan.colliders[ci].sheetBody || it == plan.groupBits.end() || !(static_cast<std::uint32_t>(it->second) & p.collideBits) || !p.bodyCollisions)
					continue;
				const PhysCollider& c = plan.colliders[ci];
				if (PendulumStartsInside(c, a, p.thickness))
					continue;   // the engine skips it every frame and prints a setup error
				const float d = ((c.jointPos + c.center) - (a + b) * 0.5f).Length() - c.size.Length();
				near.emplace_back(d, proxyName(c));
			}
			std::sort(near.begin(), near.end());
			x += "  <Attachment Type=\"CA_BONE\" AName=\"mmdpend_" + r.jointNames[k] + "\" BoneName=\"" + r.jointNames[k] + "\" Flags=\"0\" Position=\"" +
			     Num(a.x) + "," + Num(a.y) + "," + Num(a.z) + "\" Rotation=\"1,0,0,0\" " + r.pendulumAttrs[k] +
			     " PA_Redirect=\"1\" PA_FPS=\"120\" PA_Mass=\"1\" PA_Gravity=\"" + Num(p.gravity) + "\" PA_Damping=\"" + Num(damping) +
			     "\" PA_Stiffness=\"" + Num(p.stiffness * rod) + "\" PA_StiffnessTarget=\"0,0\" PA_PivotOffset=\"0,0,0\" PA_CapsuleX=\"" + Num(0.5f * L) +
			     "\" PA_CapsuleY=\"" + Num(p.thickness) + "\" PA_ProjectionType=\"" + (near.empty() ? "0" : "1") + "\"";
			for (std::size_t q = 0; q < near.size() && q < 10; ++q)
				x += " PA_Proxy0" + std::to_string(q) + "=\"" + near[q].second + "\"";
			// a rod re-aimed at a centre of mass is up to ~55 deg off the drawn bone; the stock capsule lies along the rod,
			// so the strand's collision shape was not where the strand is drawn (it dug into the chest while the drawn bone hung free, and
			// the reverse). The capsule follows the drawn segment instead (CryAnimation PA_CapsuleAxis, joint frame = model axes at bind).
			if (!near.empty() && k < r.pendulumRod.size() && r.pendulumRod[k] > 0.0f)
			{
				const Vec3 s = b - a;
				x += " PA_CapsuleAxis=\"" + Num(s.x) + "," + Num(s.y) + "," + Num(s.z) + "\"";
			}
			x += " MMD_Key=\"" + r.key + "\"/>\n";
		}
	}
	for (const PhysRope& r : plan.ropes)
	{
		if (!r.enabled || r.system != "rigid-pendulum")
			continue;
		// One CA_BONE pendulum with redirect on the root: rod = root -> chain tip, collision capsule along
		// it. Proxies: the colliders the chain may touch (for a hinge only the body it lies on), at most 10, nearest to the
		// rod last - the engine projects them in list order, so the body the chain lies on has the last word. A hinge uses
		// the directed projection (type 2: turns the rod in its plane, away from that body - hn is aimed for it in
		// BuildPhysicsPlan); other clamps the short-arc rotation (type 1).
		const RopeParams& p = r.params;
		const Vec3        a = r.segPoints.front(), b = r.segPoints.back();
		std::vector<std::pair<float, std::string>> near;
		for (std::size_t ci = 0; ci < plan.colliders.size(); ++ci)
		{
			const auto it = plan.groupBits.find(static_cast<int>(ci));
			if (!plan.colliders[ci].enabled || plan.colliders[ci].sheetBody || it == plan.groupBits.end() || !(static_cast<std::uint32_t>(it->second) & p.collideBits) || !p.bodyCollisions)
				continue;
			const PhysCollider& c = plan.colliders[ci];
			if (PendulumStartsInside(c, a, p.thickness))
				continue;
			near.emplace_back(((c.jointPos + c.center) - (a + b) * 0.5f).Length() - c.size.Length(), proxyName(c));
		}
		std::sort(near.begin(), near.end());
		if (near.size() > 10)
			near.resize(10);
		std::reverse(near.begin(), near.end());
		x += "  <Attachment Type=\"CA_BONE\" AName=\"mmdpend_" + r.jointNames.front() + "\" BoneName=\"" + r.jointNames.front() + "\" Flags=\"0\" Position=\"" +
		     Num(a.x) + "," + Num(a.y) + "," + Num(a.z) + "\" Rotation=\"1,0,0,0\" " + r.rigidAttrs + " PA_Redirect=\"1\" PA_FPS=\"120\" PA_Mass=\"1\" PA_Gravity=\"" +
		     Num(p.gravity) + "\" PA_Damping=\"" + Num(p.simDamping) + "\" PA_Stiffness=\"" + Num(p.stiffness * r.rigidRodLength) +
		     "\" PA_StiffnessTarget=\"0,0\" PA_PivotOffset=\"0,0,0\" PA_CapsuleX=\"" + Num(0.5f * r.rigidRodLength) + "\" PA_CapsuleY=\"" + Num(p.thickness) +
		     "\" PA_ProjectionType=\"" + (near.empty() ? "0" : r.rigidAttrs.find("PA_PendulumType=\"2\"") != std::string::npos ? "2" : "1") + "\"";
		for (std::size_t q = 0; q < near.size(); ++q)
			x += " PA_Proxy0" + std::to_string(q) + "=\"" + near[q].second + "\"";
		x += " MMD_Key=\"" + r.key + "\"/>\n";
	}
	for (const PhysRope& r : plan.ropes)
	{
		if (!r.enabled || r.system != "rope")
			continue;
		const RopeParams& p = r.params;
		// Every key the runtime parses is written (AttachmentManager.cpp:261-291 passes all of them to
		// ParsePhysInfoProperties_ROPE, a missing Gravity would be 0). SimpleBlending 0 = target-pose mode 2:
		// a spring toward the creation (bind) pose in the tied part's frame, independent of animation keys.
		x += "  <Attachment Type=\"CA_BONE\" AName=\"mmdrope_" + r.jointNames.front() + "\" BoneName=\"" + r.jointNames.front() +
		     "\" Flags=\"0\" PhysPropType=\"Rope\"";
		x += " lod0_Gravity=\"" + Num(p.gravity) + "\" lod0_JointLimit=\"" + Num(p.jointLimit) + "\" lod0_JointLimitIncrease=\"" + Num(p.jointLimitIncrease) +
		     "\" lod0_MaxTimestep=\"" + Num(p.maxTimestep) + "\" lod0_Stiffness=\"" + Num(p.stiffness) + "\" lod0_StiffnessDecay=\"" + Num(p.stiffnessDecay) +
		     "\" lod0_Damping=\"" + Num(p.damping) + "\" lod0_Friction=\"0\" lod0_SimpleBlending=\"0\" lod0_Mass=\"" + Num(p.mass) +
		     "\" lod0_Thickness=\"" + Num(p.thickness) + "\" lod0_SleepSpeed=\"0\" lod0_HingeY=\"" + (p.hinge == 1 ? "1" : "0") +
		     "\" lod0_HingeZ=\"" + (p.hinge == 2 ? "1" : "0") + "\" lod0_EnvCollisions=\"" + (p.envCollisions ? "1" : "0") +
		     "\" lod0_BodyCollisions=\"" + (p.bodyCollisions ? "1" : "0") + "\"";
		// CryMMD runtime extras (ignored by the engine's parser)
		x += " MMD_Key=\"" + r.key + "\" MMD_SimDamping=\"" + Num(p.simDamping) + "\" MMD_CollideBits=\"" + Hex(p.collideBits) +
		     "\" MMD_Limits=\"" + r.limitsAttr + "\"/>\n";
	}
	// jiggle bones: one CA_BONE with redirect on the bone's own joint, at its bind position, identity
	// rotation (every joint but row joints has identity bind rotation, so the attachment frame is the model axes at bind). No proxies.
	if (plan.jiggle.enabled)
		for (const JiggleBone& b : plan.jiggle.bones)
		{
			const PhysJiggle& jg = plan.jiggle;
			const float       L = b.rod.Length();
			x += "  <Attachment Type=\"CA_BONE\" AName=\"mmdjig_" + b.joint + "\" BoneName=\"" + b.joint + "\" Flags=\"0\" Position=\"" + Num(b.pivot.x) + "," +
			     Num(b.pivot.y) + "," + Num(b.pivot.z) + "\" Rotation=\"1,0,0,0\"";
			if (jg.system == "spring")
				x += " SA_SpringType=\"1\" SA_FPS=\"120\" SA_Radius=\"" + Num(jg.springRadius) + "\" SA_ScaleZP=\"" + Num(jg.springScaleUp) + "\" SA_ScaleZN=\"" +
				     Num(jg.springScaleDown) + "\" SA_DiskRotX=\"0\" SA_DiskRotZ=\"0\" SA_Redirect=\"1\" SA_Mass=\"1\" SA_Gravity=\"" + Num(jg.gravity) +
				     "\" SA_Damping=\"" + Num(JiggleDamping(jg)) + "\" SA_Stiffness=\"" + Num(JiggleStiffness(jg, L)) +
				     "\" SA_PivotOffset=\"0,0,0\" SA_StiffnessTarget=\"0,0,0\" SA_CapsuleY=\"0\" SA_ProjectionType=\"0\"";
			else
			{
				// halfcone: PA_PendulumType 3 removes the bob's component along hn when positive (SocketSimulation.cpp): hn = model down
				// (made perpendicular to the rod) - the rod swings up and sideways, never below its rest axis
				const bool hinge = jg.clamp == "hinge", half = jg.clamp == "halfcone";
				const Vec3 rodN = b.rod.Normalized();
				Vec3       down = Vec3(0, 0, -1) - rodN * rodN.Dot(Vec3(0, 0, -1));
				down = down.Length() > 1e-4f ? down.Normalized() : b.hingeNormal;
				x += " PA_PendulumType=\"" + std::string(hinge ? "2" : half ? "3" : "1") + "\" PA_HRotation=\"" +
				     Num(hinge ? PendulumHRotation(rodN, b.hingeNormal) : half ? PendulumHRotation(rodN, down) : 0.0f) +
				     "\" PA_MaxAngle=\"" + Num(jg.maxAngle) + "\" PA_SimulationAxis=\"" + Num(b.rod.x) + "," + Num(b.rod.y) + "," + Num(b.rod.z) +
				     "\" PA_Redirect=\"1\" PA_FPS=\"120\" PA_Mass=\"1\" PA_Gravity=\"" + Num(jg.gravity) + "\" PA_Damping=\"" + Num(JiggleDamping(jg)) +
				     "\" PA_Stiffness=\"" + Num(JiggleStiffness(jg, L)) + "\" PA_StiffnessTarget=\"0,0\" PA_PivotOffset=\"0,0,0\" PA_CapsuleX=\"0\" PA_CapsuleY=\"0\" PA_ProjectionType=\"0\"";
			}
			x += " MMD_Key=\"jiggle\"/>\n";
		}
	x += SheetsCdfFragment(plan, sheetSkins, proxyName);
	for (std::size_t ci = 0; ci < plan.colliders.size(); ++ci)
	{
		const PhysCollider& c = plan.colliders[ci];
		const auto it = plan.groupBits.find(static_cast<int>(ci));
		const std::uint32_t bit = (it != plan.groupBits.end() && c.enabled) ? static_cast<std::uint32_t>(it->second) : 0u;
		// Not an <Attachment>: skipped by the engine's attachment parser (AttachmentManager.cpp:65-66).
		x += "  <MMDCollider Joint=\"" + c.joint + "\" Bit=\"" + Hex(bit) + "\" Group=\"" + std::to_string(c.group) +
		     "\" Mask=\"" + Hex(static_cast<std::uint32_t>(c.mask)) + "\"/>\n";
	}
	return x;
}

std::vector<ChrProxy> BuildChrProxies(const PhysicsPlan& plan, const CeSkeleton& skel)
{
	std::vector<ChrProxy> out;
	for (const PhysCollider& c : plan.colliders)
	{
		if (!c.enabled)
			continue;
		ChrProxy p;
		for (std::size_t ji = 0; ji < skel.joints.size(); ++ji)
			if (skel.joints[ji].name == c.joint)
				p.joint = static_cast<int>(ji);
		if (p.joint < 0)
			continue;
		p.proxyId = c.proxyId;
		const Vec3 ax = Column(c.basis, 0), ay = Column(c.basis, 1), az = Column(c.basis, 2);
		auto put = [&](float x, float y, float z) { p.points.push_back(c.center + ax * x + ay * y + az * z); };
		auto tri = [&](int a, int b, int d) { p.indices.push_back(static_cast<std::uint16_t>(a)); p.indices.push_back(static_cast<std::uint16_t>(b)); p.indices.push_back(static_cast<std::uint16_t>(d)); };
		const int seg = 16;
		if (c.shape == 1)
		{
			p.prop = "box";
			for (int sx = -1; sx <= 1; sx += 2)
				for (int sy = -1; sy <= 1; sy += 2)
					for (int sz = -1; sz <= 1; sz += 2)
						put(sx * c.size.x, sy * c.size.y, sz * c.size.z);
			const int f[12][3] = { { 0, 1, 3 }, { 0, 3, 2 }, { 4, 6, 7 }, { 4, 7, 5 }, { 0, 4, 5 }, { 0, 5, 1 }, { 2, 3, 7 }, { 2, 7, 6 }, { 0, 2, 6 }, { 0, 6, 4 }, { 1, 5, 7 }, { 1, 7, 3 } };
			for (const auto& t : f)
				tri(t[0], t[1], t[2]);
		}
		else
		{
			// sphere: hh = 0; capsule along the body's Y axis
			const bool  caps = c.shape == 2;
			p.prop = caps ? "capsule" : "sphere";
			const float r = c.size.x, hh = caps ? c.size.y : 0.0f;
			const int   rings = 6;
			// local frame: (u, v) around, w along the axis (capsule: body Y)
			auto putL = [&](float u, float v, float w) {
				if (caps)
					put(u, w, v);   // axis = Y
				else
					put(u, v, w);
			};
			putL(0, 0, hh + r);
			std::vector<std::pair<float, float>> rows;
			for (int k = 1; k <= rings; ++k)
			{
				const float a = (kPi / 2) * k / rings;
				rows.emplace_back(r * std::sin(a), hh + r * std::cos(a));
			}
			for (int k = caps ? 0 : 1; k < rings; ++k)
			{
				const float a = (kPi / 2) * k / rings;
				rows.emplace_back(r * std::cos(a), -hh - r * std::sin(a));
			}
			for (const auto& rw : rows)
				for (int s = 0; s < seg; ++s)
				{
					const float t = 2 * kPi * s / seg;
					putL(rw.first * std::cos(t), rw.first * std::sin(t), rw.second);
				}
			putL(0, 0, -hh - r);
			for (int s = 0; s < seg; ++s)
				tri(0, 1 + s, 1 + (s + 1) % seg);
			for (int k = 0; k + 1 < static_cast<int>(rows.size()); ++k)
			{
				const int b0 = 1 + k * seg, b1 = 1 + (k + 1) * seg;
				for (int s = 0; s < seg; ++s)
				{
					const int s1 = (s + 1) % seg;
					tri(b0 + s, b1 + s, b1 + s1);
					tri(b0 + s, b1 + s1, b0 + s1);
				}
			}
			const int last = static_cast<int>(p.points.size()) - 1, b = 1 + (static_cast<int>(rows.size()) - 1) * seg;
			for (int s = 0; s < seg; ++s)
				tri(last, b + (s + 1) % seg, b + s);
		}
		out.push_back(std::move(p));
	}
	return out;
}

// =====================================================================================================================
// sheets (skirt, cape): structure, system-dependent joints and parameters.
// =====================================================================================================================

namespace
{
Quat QuatFromColumns(const Vec3& x, const Vec3& y, const Vec3& z)
{
	Mat33 m;
	for (int r = 0; r < 3; ++r)
	{
		m.m[r][0] = (&x.x)[r];
		m.m[r][1] = (&y.x)[r];
		m.m[r][2] = (&z.x)[r];
	}
	return MatrixToQuat(m);
}

std::string Pad2(int v)
{
	char b[8];
	std::snprintf(b, sizeof(b), "%02d", v);
	return b;
}

Vec3 BoneTail(const PmxModel& model, int bone)
{
	const PmxBone& b = model.bones[static_cast<std::size_t>(bone)];
	if ((b.flags & PMX_BONE_TAIL_IS_BONE) && b.tailBone >= 0 && b.tailBone < static_cast<int>(model.bones.size()))
		return model.bones[static_cast<std::size_t>(b.tailBone)].position;
	return b.position + b.tailOffset;
}

const char* kSheetSystems[] = { "vcloth", "prow", "grid", "animated" };


//! A sheet's columns: chains from the roots (parent not a sheet bone) down the lowest-index sheet child.
std::vector<std::vector<int>> SheetColumns(const std::vector<int>& sheetBones, const PmxModel& model)
{
	const auto&         bones = model.bones;
	const std::set<int> boneSet(sheetBones.begin(), sheetBones.end());
	std::vector<std::vector<int>> cols;
	for (int b : sheetBones)
	{
		if (boneSet.count(bones[static_cast<std::size_t>(b)].parent))
			continue;
		std::vector<int> col;
		for (int cur = b; cur >= 0;)
		{
			col.push_back(cur);
			int next = -1;
			for (int c : sheetBones)
				if (bones[static_cast<std::size_t>(c)].parent == cur && (next < 0 || c < next))
					next = c;
			cur = next;
		}
		cols.push_back(col);
	}
	return cols;
}

//! Mesh adjacency of columns: every vertex belongs to the column carrying most of its weight (if any), and
//! two columns are adjacent by the number of triangles that hold vertices of both.
std::vector<std::vector<int>> ColumnAdjacency(const PmxModel& model, const std::vector<std::vector<int>>& cols)
{
	std::map<int, int> colOfBone;
	for (std::size_t i = 0; i < cols.size(); ++i)
		for (int b : cols[i])
			colOfBone[b] = static_cast<int>(i);
	std::vector<int> owner(model.vertices.size(), -1);
	for (std::size_t v = 0; v < model.vertices.size(); ++v)
	{
		const PmxVertex& pv = model.vertices[v];
		std::map<int, float> sum;
		for (int q = 0; q < 4; ++q)
		{
			const auto it = colOfBone.find(pv.bones[q]);
			if (it != colOfBone.end() && pv.weights[q] > 0.0f)
				sum[it->second] += pv.weights[q];
		}
		float best = 0.0f;
		for (const auto& kv : sum)
			if (kv.second > best)
				best = kv.second, owner[v] = kv.first;
	}
	std::vector<std::vector<int>> adj(cols.size(), std::vector<int>(cols.size(), 0));
	for (std::size_t t = 0; t + 2 < model.indices.size(); t += 3)
	{
		std::set<int> o;
		for (int k = 0; k < 3; ++k)
			if (owner[model.indices[t + static_cast<std::size_t>(k)]] >= 0)
				o.insert(owner[model.indices[t + static_cast<std::size_t>(k)]]);
		for (int a : o)
			for (int b : o)
				if (a != b)
					++adj[static_cast<std::size_t>(a)][static_cast<std::size_t>(b)];
	}
	return adj;
}

//! The columns as one path through the adjacency graph (edges: >= minTris shared triangles), or empty if the graph is not a
//! single simple path covering every column.
std::vector<std::size_t> AdjacencyPath(const std::vector<std::vector<int>>& adj, int minTris)
{
	const std::size_t n = adj.size();
	if (n < 2)
		return n ? std::vector<std::size_t>{ 0 } : std::vector<std::size_t>{};
	std::vector<std::vector<std::size_t>> nb(n);
	for (std::size_t a = 0; a < n; ++a)
		for (std::size_t b = 0; b < n; ++b)
			if (a != b && adj[a][b] >= minTris)
				nb[a].push_back(b);
	std::size_t start = n;
	for (std::size_t a = 0; a < n; ++a)
	{
		if (nb[a].size() > 2 || nb[a].empty())
			return {};
		if (nb[a].size() == 1 && start == n)
			start = a;
	}
	if (start == n)
		return {};   // a ring
	std::vector<std::size_t> path{ start };
	std::vector<char>        used(n, 0);
	used[start] = 1;
	while (true)
	{
		std::size_t next = n;
		for (std::size_t b : nb[path.back()])
			if (!used[b])
				next = b;
		if (next == n)
			break;
		used[next] = 1;
		path.push_back(next);
	}
	return path.size() == n ? path : std::vector<std::size_t>{};
}

//! Open sheets that hang (in part) from the same bone and whose meshes continue into each other are one garment: MMD may split a garment
//! into components without joints between them (e.g. a cape: left capelet + side-back panels, right likewise, rear
//! mantle; one mesh strip around the body).
void MergeContinuousSheets(PhysicsPlan& plan, const PmxModel& model, IConvertListener* listener)
{
	const std::size_t ns = plan.sheets.size();
	if (ns < 2)
		return;
	std::vector<std::vector<int>> allCols;
	std::vector<std::size_t>      sheetOf;
	std::vector<std::set<int>>    rootParents(ns);   // bones the sheet's column roots hang from (UpperBody2, the shoulders)
	for (std::size_t s = 0; s < ns; ++s)
	{
		for (const auto& c : SheetColumns(plan.sheets[s].pmxBones, model))
		{
			rootParents[s].insert(model.bones[static_cast<std::size_t>(c.front())].parent);
			allCols.push_back(c);
			sheetOf.push_back(s);
		}
	}
	const auto adj = ColumnAdjacency(model, allCols);
	std::vector<std::size_t> root(ns);
	for (std::size_t s = 0; s < ns; ++s)
		root[s] = s;
	std::function<std::size_t(std::size_t)> find = [&](std::size_t s) { return root[s] == s ? s : root[s] = find(root[s]); };
	for (std::size_t a = 0; a < ns; ++a)
		for (std::size_t b = a + 1; b < ns; ++b)
		{
			if (std::none_of(rootParents[a].begin(), rootParents[a].end(), [&](int p) { return p >= 0 && rootParents[b].count(p) > 0; }))
				continue;
			int shared = 0;
			for (std::size_t i = 0; i < allCols.size(); ++i)
				for (std::size_t k = 0; k < allCols.size(); ++k)
					if (sheetOf[i] == a && sheetOf[k] == b)
						shared += adj[i][k];
			if (shared >= 4)
				root[find(b)] = find(a);
		}
	std::vector<PhysSheet> merged;
	std::map<std::size_t, std::size_t> slot;
	for (std::size_t s = 0; s < ns; ++s)
	{
		const std::size_t r = find(s);
		if (!slot.count(r))
		{
			slot[r] = merged.size();
			merged.push_back(plan.sheets[s]);
			continue;
		}
		PhysSheet& m = merged[slot[r]];
		const PhysSheet& o = plan.sheets[s];
		m.pmxBodies.insert(m.pmxBodies.end(), o.pmxBodies.begin(), o.pmxBodies.end());
		m.pmxBones.insert(m.pmxBones.end(), o.pmxBones.begin(), o.pmxBones.end());
		std::sort(m.pmxBodies.begin(), m.pmxBodies.end());
		std::sort(m.pmxBones.begin(), m.pmxBones.end());
		std::set<std::string> labels;
		const std::string* lbls[2] = { &m.label, &o.label };
		for (const std::string* l : lbls)
			for (std::size_t p = 0; p <= l->size();)
			{
				const std::size_t e = l->find('+', p);
				labels.insert(l->substr(p, e == std::string::npos ? std::string::npos : e - p));
				if (e == std::string::npos)
					break;
				p = e + 1;
			}
		m.label.clear();
		for (const std::string& l : labels)
			m.label += (m.label.empty() ? "" : "+") + l;
		Diag(listener, Severity::Info, "MMD-SHEET-MERGED", "sheets joined into one (mesh continues across them, same root bone): " + m.label);
	}
	plan.sheets = std::move(merged);
}

//! The rows' own leg proxies. Per leg (PMX 左足/右足 -> 左ひざ/右ひざ) the leg
//! mesh (vertices weighted >= 0.5 on the hip and knee bones and on none of the sheet's bones) as a polar profile around the
//! bone axis: 3 cm bins from 3 cm above the hip to 6 cm below the knee, 24 sectors, the largest radius per cell. Each
//! segment [a, b] (fractions of hip -> knee) is a lozenge whose faces lie at the largest front / back / outer / inner
//! extent of its bins plus the pads (Top unpadded), centred where those faces put it; the knee a sphere enclosing the
//! knee bins plus padKnee. Frame: X along hip -> knee, Y = world forward (+Y) made orthogonal, Z = X x Y.
std::vector<SheetRowProxy> BuildRowLegProxies(const PhysSheet& sh, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space)
{
	std::vector<SheetRowProxy> out;
	const SheetRowLegs&        lg = sh.prow.legs;
	if (lg.segments.size() < 2)
		return out;
	auto boneByName = [&](const char* n) {
		for (std::size_t i = 0; i < model.bones.size(); ++i)
			if (model.bones[i].name == n)
				return static_cast<int>(i);
		return -1;
	};
	auto jointOf = [&](int bone) -> std::string {
		for (const CeJoint& j : natural.joints)
			if (j.pmxBone == bone)
				return j.name;
		return std::string();
	};
	const std::set<int> sheetBones(sh.pmxBones.begin(), sh.pmxBones.end());
	constexpr int   kSectors = 24;
	constexpr float kBin = 0.03f;
	const char*     legNames[2][3] = { { "\xE5\xB7\xA6\xE8\xB6\xB3", "\xE5\xB7\xA6\xE3\x81\xB2\xE3\x81\x96", "L" },   // 左足, 左ひざ
		                               { "\xE5\x8F\xB3\xE8\xB6\xB3", "\xE5\x8F\xB3\xE3\x81\xB2\xE3\x81\x96", "R" } }; // 右足, 右ひざ
	for (const auto& ln : legNames)
	{
		const int hip = boneByName(ln[0]), knee = boneByName(ln[1]);
		if (hip < 0 || knee < 0)
			continue;
		const std::string hipJoint = jointOf(hip), kneeJoint = jointOf(knee);
		if (hipJoint.empty() || kneeJoint.empty())
			continue;
		const Vec3  a = space.Position(model.bones[static_cast<std::size_t>(hip)].position);
		const Vec3  k = space.Position(model.bones[static_cast<std::size_t>(knee)].position);
		const float L = (k - a).Length();
		if (L < 1e-4f)
			continue;
		const Vec3 ax = (k - a) * (1.0f / L);
		Vec3       e1 = Vec3(0, 1, 0) - ax * ax.y;
		if (e1.Length() < 1e-3f)
			continue;
		e1 = e1.Normalized();
		const Vec3  e2 = ax.Cross(e1);
		const float t0 = -kBin;
		const int   nb = static_cast<int>((L + 3.0f * kBin) / kBin) + 1;
		std::vector<std::array<float, kSectors>> cells(static_cast<std::size_t>(nb));
		for (auto& c : cells)
			c.fill(0.0f);
		for (const PmxVertex& v : model.vertices)
		{
			float wLeg = 0.0f;
			bool  onSheet = false;
			for (int q = 0; q < 4; ++q)
			{
				if (v.bones[q] < 0 || v.weights[q] <= 0.0f)
					continue;
				wLeg += (v.bones[q] == hip || v.bones[q] == knee) ? v.weights[q] : 0.0f;
				onSheet |= sheetBones.count(v.bones[q]) > 0;
			}
			if (wLeg < 0.5f || onSheet)
				continue;
			const Vec3  d = space.Position(v.position) - a;
			const float t = d.Dot(ax);
			const int   bi = static_cast<int>(std::floor((t - t0) / kBin));
			if (bi < 0 || bi >= nb)
				continue;
			const float x = d.Dot(e1), y = d.Dot(e2);
			const int   s = static_cast<int>((std::atan2(y, x) + kPi) / (2.0f * kPi) * kSectors) % kSectors;
			float&      cell = cells[static_cast<std::size_t>(bi)][static_cast<std::size_t>(s)];
			cell = std::max(cell, std::sqrt(x * x + y * y));
		}
		for (auto& row : cells)   // empty sectors take their neighbours' radius
			for (int it = 0; it < kSectors; ++it)
			{
				bool hole = false, any = false;
				for (float r : row)
					hole |= r <= 0.0f, any |= r > 0.0f;
				if (!hole || !any)
					break;
				std::array<float, kSectors> nx = row;
				for (int s = 0; s < kSectors; ++s)
					if (row[static_cast<std::size_t>(s)] <= 0.0f)
						nx[static_cast<std::size_t>(s)] = std::max(row[static_cast<std::size_t>((s + kSectors - 1) % kSectors)], row[static_cast<std::size_t>((s + 1) % kSectors)]);
				row = nx;
			}
		// outward = the side away from the body's midline (the plane x = x of the sheet's root bone)
		const float midX = sh.rootParentBone >= 0 ? space.Position(model.bones[static_cast<std::size_t>(sh.rootParentBone)].position).x : 0.0f;
		const float outSign = e2.x * (a.x < midX ? -1.0f : 1.0f) >= 0.0f ? 1.0f : -1.0f;
		const float midline = std::max(0.0f, std::fabs(a.x - midX) - 0.002f);
		struct Ext { float f = 0, b = 0, o = 0, i = 0; bool any = false; };
		auto extents = [&](float ta, float tb) {
			Ext e;
			for (int bi = 0; bi < nb; ++bi)
			{
				const float lo = t0 + bi * kBin, hi = lo + kBin;
				if (hi <= ta || lo >= tb)
					continue;
				for (int s = 0; s < kSectors; ++s)
				{
					const float r = cells[static_cast<std::size_t>(bi)][static_cast<std::size_t>(s)];
					if (r <= 0.0f)
						continue;
					const float ang = (s + 0.5f) / kSectors * 2.0f * kPi - kPi;
					const float x = r * std::cos(ang), y = r * std::sin(ang) * outSign;
					e.f = std::max(e.f, x), e.b = std::max(e.b, -x), e.o = std::max(e.o, y), e.i = std::max(e.i, -y);
					e.any = true;
				}
			}
			return e;
		};
		const Quat        q = QuatFromColumns(ax, e1, e2);
		static const char* segNames[] = { "Top", "Upper", "Lower", "Seg4", "Seg5", "Seg6" };
		for (std::size_t sgi = 0; sgi + 1 < lg.segments.size() && sgi < 6; ++sgi)
		{
			const float ta = lg.segments[sgi] * L, tb = lg.segments[sgi + 1] * L;
			Ext e = extents(ta, tb);
			if (!e.any || tb <= ta)
				continue;
			e.i = std::min(e.i, midline);   // mesh weighted on the leg past the body's midline (crotch) is the other leg's side
			const bool  pad = sgi > 0;
			const float F = e.f + (pad ? lg.padFront : 0.0f), B = e.b + (pad ? lg.padBack : 0.0f);
			const float O = e.o + (pad ? lg.padOuter : 0.0f), I = e.i + (pad ? lg.padInner : 0.0f);
			const float D = 0.5f * (F + B), W = 0.5f * (O + I), w = std::min(D, W);
			SheetRowProxy p;
			p.segment = segNames[sgi];
			p.name = "mmdrowprox_" + sh.name + "_" + p.segment + "_" + ln[2];
			p.joint = hipJoint;
			p.position = a + ax * (0.5f * (ta + tb)) + e1 * (0.5f * (F - B)) + e2 * (0.5f * (O - I) * outSign);
			p.rotation = q;
			p.params = Vec4{ 0.5f * (tb - ta), D - w, W - w, w };
			out.push_back(p);
		}
		Ext ek = extents(L - kBin, L + kBin);
		ek.i = std::min(ek.i, midline);
		if (ek.any)
		{
			SheetRowProxy p;
			p.segment = "Knee";
			p.name = "mmdrowprox_" + sh.name + "_Knee_" + ln[2];
			p.joint = kneeJoint;
			p.position = k + e1 * (0.5f * (ek.f - ek.b));
			p.rotation = Quat{};
			p.params = Vec4{ 0.0f, 0.0f, 0.0f, 0.5f * std::max(ek.f + ek.b, ek.o + ek.i) + lg.padKnee };
			out.push_back(p);
		}
	}
	return out;
}
} // namespace

//! The capelet's arm lozenges: an open strip that lies on the arms gets, per arm, the
//! shoulder (肩 -> 腕, unpadded: the capelet's roots sit on it), the upper arm in two halves (腕 + 腕捩 -> ひじ) and the forearm
//! (ひじ + 手捩 -> 手首) as lozenges enclosing the mesh weighted >= 0.5 on those bones and on none of the sheet's (the sleeve),
//! padded on the outer side only (up by armPadUp, front / back by armPadSide, nothing below). Frame: X along the bone, Y = world
//! up made orthogonal, Z = X x Y. They replace MMD's arm capsules in the strip's rows, as the leg lozenges do for the skirt.
std::vector<SheetRowProxy> BuildRowArmProxies(const PhysSheet& sh, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space)
{
	std::vector<SheetRowProxy> out;
	const SheetRowLegs&        lg = sh.prow.legs;
	auto boneByName = [&](const std::string& n) {
		for (std::size_t i = 0; i < model.bones.size(); ++i)
			if (model.bones[i].name == n)
				return static_cast<int>(i);
		return -1;
	};
	auto jointOf = [&](int bone) -> std::string {
		for (const CeJoint& j : natural.joints)
			if (j.pmxBone == bone)
				return j.name;
		return std::string();
	};
	const std::set<int> sheetBones(sh.pmxBones.begin(), sh.pmxBones.end());
	const char*         sides[2][2] = { { "\xE5\xB7\xA6", "L" }, { "\xE5\x8F\xB3", "R" } };   // 左, 右
	// 肩, 腕, 腕捩, ひじ, 手捩, 手首
	const std::string kShoulder = "\xE8\x82\xA9", kArm = "\xE8\x85\x95", kArmTw = "\xE8\x85\x95\xE6\x8D\xA9", kElbow = "\xE3\x81\xB2\xE3\x81\x98",
	                  kWristTw = "\xE6\x89\x8B\xE6\x8D\xA9", kWrist = "\xE6\x89\x8B\xE9\xA6\x96";
	for (const auto& sd : sides)
	{
		const std::string pre = sd[0];
		struct Seg { const char* name; std::string b0, b1; std::vector<std::string> own; std::vector<std::pair<float, float>> parts; bool pad; };
		const Seg segs[] = { { "Shoulder", pre + kShoulder, pre + kArm, { pre + kShoulder }, { { 0.0f, 1.0f } }, false },
			                 { "UpperArm", pre + kArm, pre + kElbow, { pre + kArm, pre + kArmTw }, { { 0.0f, 0.5f }, { 0.5f, 1.0f } }, true },
			                 { "Forearm", pre + kElbow, pre + kWrist, { pre + kElbow, pre + kWristTw }, { { 0.0f, 1.0f } }, true } };
		for (const Seg& sg : segs)
		{
			const int b0 = boneByName(sg.b0), b1 = boneByName(sg.b1);
			if (b0 < 0 || b1 < 0)
				continue;
			std::set<int> own;
			for (const std::string& o : sg.own)
				if (boneByName(o) >= 0)
					own.insert(boneByName(o));
			const Vec3  a = space.Position(model.bones[static_cast<std::size_t>(b0)].position);
			const Vec3  k = space.Position(model.bones[static_cast<std::size_t>(b1)].position);
			const float L = (k - a).Length();
			if (L < 1e-4f)
				continue;
			const Vec3 ax = (k - a) * (1.0f / L);
			Vec3       e1 = Vec3(0, 0, 1) - ax * ax.z;
			if (e1.Length() < 1e-3f)
				continue;
			e1 = e1.Normalized();
			const Vec3 e2 = ax.Cross(e1);
			std::vector<Vec3> pts;
			for (const PmxVertex& v : model.vertices)
			{
				float w = 0.0f;
				bool  onSheet = false;
				for (int q = 0; q < 4; ++q)
				{
					if (v.bones[q] < 0 || v.weights[q] <= 0.0f)
						continue;
					w += own.count(v.bones[q]) ? v.weights[q] : 0.0f;
					onSheet |= sheetBones.count(v.bones[q]) > 0;
				}
				if (w < 0.5f || onSheet)
					continue;
				const Vec3 d = space.Position(v.position) - a;
				pts.push_back(Vec3(d.Dot(ax), d.Dot(e1), d.Dot(e2)));
			}
			for (std::size_t pi = 0; pi < sg.parts.size(); ++pi)
			{
				const float ta = sg.parts[pi].first * L, tb = sg.parts[pi].second * L;
				float       U = -1e9f, D = -1e9f, F = -1e9f, B = -1e9f;
				for (const Vec3& q : pts)
					if (q.x >= ta - 0.01f && q.x <= tb + 0.01f)
						U = std::max(U, q.y), D = std::max(D, -q.y), F = std::max(F, q.z), B = std::max(B, -q.z);
				if (U < -1e8f)
					continue;
				if (sg.pad)
					U += lg.armPadUp, F += lg.armPadSide, B += lg.armPadSide;
				const float hy = 0.5f * (U + D), hz = 0.5f * (F + B), w = std::min(hy, hz);
				SheetRowProxy p;
				p.segment = std::string(sg.name) + (sg.parts.size() > 1 ? std::string(1, static_cast<char>('A' + pi)) : std::string());
				p.name = "mmdrowprox_" + sh.name + "_" + p.segment + "_" + sd[1];
				p.joint = jointOf(b0);
				p.position = a + ax * (0.5f * (ta + tb)) + e1 * (0.5f * (U - D)) + e2 * (0.5f * (F - B));
				p.rotation = QuatFromColumns(ax, e1, e2);
				p.params = Vec4{ 0.5f * (tb - ta), hy - w, hz - w, w };
				if (!p.joint.empty())
					out.push_back(p);
			}
		}
	}
	return out;
}

//! one lozenge per breast joint (PMX 左胸 / 右胸) for a sheet's VCloth part - the mesh weighted >= 0.3 on the bone,
//! in a frame X = forward (horizontal, joint -> the points' centre), Y = up, Z = X x Y, padded forward by RowProxies.BustPad.
std::vector<SheetRowProxy> BuildRowBustProxies(const PhysSheet& sh, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space)
{
	std::vector<SheetRowProxy> out;
	if (sh.prow.legs.bustPad < 0.0f)
		return out;
	const std::set<int> sheetBones(sh.pmxBones.begin(), sh.pmxBones.end());
	const char*         sides[2][2] = { { "\xE5\xB7\xA6\xE8\x83\xB8", "L" }, { "\xE5\x8F\xB3\xE8\x83\xB8", "R" } };   // 左胸, 右胸
	for (const auto& sd : sides)
	{
		int bone = -1;
		for (std::size_t i = 0; i < model.bones.size(); ++i)
			if (model.bones[i].name == sd[0])
				bone = static_cast<int>(i);
		std::string joint;
		for (const CeJoint& j : natural.joints)
			if (j.pmxBone == bone)
				joint = j.name;
		if (bone < 0 || joint.empty())
			continue;
		const Vec3        a = space.Position(model.bones[static_cast<std::size_t>(bone)].position);
		std::vector<Vec3> pts;
		for (const PmxVertex& v : model.vertices)
		{
			float w = 0.0f;
			bool  onSheet = false;
			for (int q = 0; q < 4; ++q)
				if (v.bones[q] >= 0 && v.weights[q] > 0.0f)
				{
					w += v.bones[q] == bone ? v.weights[q] : 0.0f;
					onSheet |= sheetBones.count(v.bones[q]) > 0;
				}
			if (w >= 0.3f && !onSheet)
				pts.push_back(space.Position(v.position));
		}
		if (pts.size() < 8)
			continue;
		Vec3 c;
		for (const Vec3& p : pts)
			c = c + p;
		c = c * (1.0f / static_cast<float>(pts.size()));
		Vec3 ax = c - a;
		ax.z = 0.0f;
		if (ax.Length() < 1e-4f)
			continue;
		ax = ax.Normalized();
		const Vec3 up(0, 0, 1), z = ax.Cross(up);
		Vec3       lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
		for (const Vec3& p : pts)
		{
			const Vec3 d = p - a, l(d.Dot(ax), d.Dot(up), d.Dot(z));
			lo = Vec3(std::min(lo.x, l.x), std::min(lo.y, l.y), std::min(lo.z, l.z));
			hi = Vec3(std::max(hi.x, l.x), std::max(hi.y, l.y), std::max(hi.z, l.z));
		}
		hi.x += sh.prow.legs.bustPad;
		const Vec3  h = (hi - lo) * 0.5f, m = (hi + lo) * 0.5f;
		const float w = std::min(h.x, std::min(h.y, h.z));
		SheetRowProxy p;
		p.segment = "Bust";
		p.name = "mmdrowprox_" + sh.name + "_Bust_" + sd[1];
		p.joint = joint;
		p.position = a + ax * m.x + up * m.y + z * m.z;
		p.rotation = QuatFromColumns(ax, up, z);
		p.params = Vec4{ h.x - w, h.y - w, h.z - w, w };
		out.push_back(p);
	}
	return out;
}

void BuildSheetStructure(PhysicsPlan& plan, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space,
                         IConvertListener* listener)
{
	const auto& rbs = model.rigidBodies;
	const auto& bones = model.bones;
	auto boneName = [&](int b) -> const std::string& { return natural.joints[static_cast<std::size_t>(natural.pmxBoneToJoint[static_cast<std::size_t>(b)])].name; };
	std::set<std::string> usedNames;
	MergeContinuousSheets(plan, model, listener);
	for (PhysSheet& sh : plan.sheets)
	{
		// columns: chains from the roots (parent not a sheet bone) down the lowest-index sheet child
		std::vector<std::vector<int>> cols = SheetColumns(sh.pmxBones, model);
		if (cols.empty())
			continue;
		// the bone most column roots hang from (an open strip's capelet columns may hang from the shoulders)
		{
			std::map<int, int> cnt;
			for (const auto& c : cols)
				++cnt[bones[static_cast<std::size_t>(c.front())].parent];
			sh.rootParentBone = bones[static_cast<std::size_t>(cols.front().front())].parent;
			for (const auto& kv : cnt)
				if (kv.second > cnt[sh.rootParentBone])
					sh.rootParentBone = kv.first;
		}
		sh.rootChain.clear();
		for (int b = sh.rootParentBone; b >= 0; b = bones[static_cast<std::size_t>(b)].parent)
			sh.rootChain.push_back(b);
		sh.rootBranches.clear();
		{
			const std::set<int> own(sh.pmxBones.begin(), sh.pmxBones.end());
			for (int b = 0; b < static_cast<int>(bones.size()); ++b)
			{
				if (own.count(b) || b == sh.rootParentBone)
					continue;
				for (int a = bones[static_cast<std::size_t>(b)].parent; a >= 0; a = bones[static_cast<std::size_t>(a)].parent)
					if (a == sh.rootParentBone)
					{
						sh.rootBranches.push_back(b);
						break;
					}
			}
		}
		if (std::any_of(cols.begin(), cols.end(), [&](const std::vector<int>& c) { return bones[static_cast<std::size_t>(c.front())].parent != sh.rootParentBone; }))
			Diag(listener, sh.label.find('+') != std::string::npos ? Severity::Info : Severity::Warning, "MMD-SHEET-ROOTS",
			     "sheet '" + sh.label + "': column roots hang from different bones");
		// ring order: azimuth of the roots around their centroid (CE Z is up)
		Vec3 centroid;
		for (const auto& c : cols)
			centroid = centroid + space.Position(bones[static_cast<std::size_t>(c.front())].position);
		centroid = centroid * (1.0f / static_cast<float>(cols.size()));
		std::vector<std::pair<float, std::size_t>> az;
		for (std::size_t i = 0; i < cols.size(); ++i)
		{
			const Vec3 d = space.Position(bones[static_cast<std::size_t>(cols[i].front())].position) - centroid;
			az.emplace_back(std::atan2(d.y, d.x), i);
		}
		std::sort(az.begin(), az.end());
		const std::size_t n = az.size();
		float  maxGap = 0.0f;
		std::size_t gapAfter = 0;
		for (std::size_t i = 0; i < n; ++i)
		{
			const float a0 = az[i].first, a1 = i + 1 < n ? az[i + 1].first : az[0].first + 2.0f * kPi;
			if (a1 - a0 > maxGap)
				maxGap = a1 - a0, gapAfter = i;
		}
		sh.closed = n >= 3 && maxGap < 2.5f * (2.0f * kPi / static_cast<float>(n));
		std::size_t start = (gapAfter + 1) % n;
		if (sh.closed)
		{
			// a CA_PROW row ends at its first missing particle: start the ring right after the shortest column
			std::size_t shortest = 0;
			for (std::size_t i = 1; i < n; ++i)
				if (cols[az[i].second].size() < cols[az[shortest].second].size())
					shortest = i;
			start = (shortest + 1) % n;
		}
		// a ring only if MMD joins the last column to the first (an open strip is also spread in angle around its centroid)
		{
			std::set<int> firstBodies, lastBodies;
			const auto& c0 = cols[az[start % n].second];
			const auto& c1 = cols[az[(start + n - 1) % n].second];
			for (int b : sh.pmxBodies)
			{
				const int bone = rbs[static_cast<std::size_t>(b)].bone;
				if (std::find(c0.begin(), c0.end(), bone) != c0.end())
					firstBodies.insert(b);
				if (std::find(c1.begin(), c1.end(), bone) != c1.end())
					lastBodies.insert(b);
			}
			bool joined = false;
			for (const PmxJoint& pj : model.joints)
				joined |= (firstBodies.count(pj.rigidBodyA) && lastBodies.count(pj.rigidBodyB)) || (firstBodies.count(pj.rigidBodyB) && lastBodies.count(pj.rigidBodyA));
			sh.closed = sh.closed && joined;
			if (!sh.closed)
				start = (gapAfter + 1) % n;
		}
		std::vector<std::size_t> order;
		for (std::size_t k = 0; k < n; ++k)
			order.push_back(az[(start + k) % n].second);
		if (!sh.closed && n > 1)
		{
			// An open strip: the columns in the order the mesh continues from one to the next
			// (MMD's lateral joints are sparse or missing, and azimuth around the roots' centroid scrambles a strip whose roots lie
			// on a line); the path runs with growing azimuth around the root bone. Without a single path: azimuth around the root
			// bone.
			const Vec3 pivot = space.Position(bones[static_cast<std::size_t>(sh.rootParentBone >= 0 ? sh.rootParentBone : cols.front().front())].position);
			auto azim = [&](std::size_t i) {
				const Vec3 d = space.Position(bones[static_cast<std::size_t>(cols[i].front())].position) - pivot;
				return std::atan2(d.y, d.x);
			};
			std::vector<std::size_t> path = AdjacencyPath(ColumnAdjacency(model, cols), 2);
			if (path.size() == n)
			{
				float da = azim(path[1]) - azim(path[0]);
				da = std::remainder(da, 2.0f * kPi);
				if (da < 0.0f)
					std::reverse(path.begin(), path.end());
				order = path;
			}
			else
			{
				std::vector<std::pair<float, std::size_t>> az2;
				for (std::size_t i = 0; i < n; ++i)
					az2.emplace_back(azim(i), i);
				std::sort(az2.begin(), az2.end());
				std::size_t g = 0;
				float       gmax = -1.0f;
				for (std::size_t i = 0; i < n; ++i)
				{
					const float a0 = az2[i].first, a1 = i + 1 < n ? az2[i + 1].first : az2[0].first + 2.0f * kPi;
					if (a1 - a0 > gmax)
						gmax = a1 - a0, g = i;
				}
				for (std::size_t k = 0; k < n; ++k)
					order[k] = az2[(g + 1 + k) % n].second;
			}
		}
		sh.columns.clear();
		sh.columnTips.clear();
		for (std::size_t k = 0; k < n; ++k)
		{
			const std::vector<int>& c = cols[order[k]];
			sh.columns.push_back(c);
			for (int b : c)
				sh.rowPositions[b] = space.Position(bones[static_cast<std::size_t>(b)].position);
			Vec3 tail = BoneTail(model, c.back());
			if ((tail - bones[static_cast<std::size_t>(c.back())].position).Length() < 1e-4f)
				tail = bones[static_cast<std::size_t>(c.back())].position + (bones[static_cast<std::size_t>(c.back())].position - bones[static_cast<std::size_t>(c.size() > 1 ? c[c.size() - 2] : c.back())].position);
			sh.columnTips.push_back(space.Position(tail));
		}
		// names (a merged strip: the family labels' common start, "Cape_frontA" + "Cape_rearB" -> "Cape")
		std::string fam = FamilyLabel(boneName(sh.columns.front().front()));
		if (sh.label.find('+') != std::string::npos)
		{
			std::string common = fam;
			for (const auto& c : sh.columns)
			{
				const std::string f = FamilyLabel(boneName(c.front()));
				std::size_t       q = 0;
				while (q < common.size() && q < f.size() && common[q] == f[q])
					++q;
				common.resize(q);
			}
			while (!common.empty() && common.back() == '_')
				common.pop_back();
			if (!common.empty())
				fam = common;
		}
		std::string nm = Camel(fam);
		if (StartsWithNoCase(nm, "rope"))
			nm = "Sh" + nm;
		std::string unique = nm;
		for (int k = 2; usedNames.count(unique); ++k)
			unique = nm + std::to_string(k);
		usedNames.insert(unique);
		sh.name = unique;
		sh.key = unique;

		// MMD source values
		SheetSource& src = sh.source;
		const PmxRigidBody& rb0 = rbs[static_cast<std::size_t>(sh.pmxBodies.front())];
		src.linearDamping = rb0.linearDamping;
		src.angularDamping = rb0.angularDamping;
		src.group = rb0.group;
		src.mask = rb0.noCollisionMask;
		std::map<int, int> bodyOfBone;
		for (int b : sh.pmxBodies)
		{
			src.mass += rbs[static_cast<std::size_t>(b)].mass;
			bodyOfBone[rbs[static_cast<std::size_t>(b)].bone] = b;
		}
		const std::set<int> bodySet(sh.pmxBodies.begin(), sh.pmxBodies.end());
		float springSum = 0.0f, pivotSum = 0.0f, massDist = 0.0f;
		int   springN = 0, pivotN = 0;
		for (const PmxJoint& pj : model.joints)
		{
			const bool inA = bodySet.count(pj.rigidBodyA) != 0, inB = bodySet.count(pj.rigidBodyB) != 0;
			if (!inA && !inB)
				continue;
			const int a = pj.rigidBodyA, b = pj.rigidBodyB;
			const int boneA = a >= 0 ? rbs[static_cast<std::size_t>(a)].bone : -1, boneB = b >= 0 ? rbs[static_cast<std::size_t>(b)].bone : -1;
			const bool vertical = (boneA >= 0 && boneB >= 0) &&
			                      (bones[static_cast<std::size_t>(boneB)].parent == boneA || bones[static_cast<std::size_t>(boneA)].parent == boneB ||
			                       !inA || !inB);
			if (!vertical)
			{
				++src.lateralJoints;
				for (float v : { pj.positionMin.x, pj.positionMin.y, pj.positionMin.z, pj.positionMax.x, pj.positionMax.y, pj.positionMax.z })
					src.positionLimit = std::max(src.positionLimit, std::fabs(v));
				continue;
			}
			const float sp[3] = { pj.springRotation.x, pj.springRotation.y, pj.springRotation.z };
			const float mn[3] = { pj.rotationMin.x, pj.rotationMin.y, pj.rotationMin.z }, mx[3] = { pj.rotationMax.x, pj.rotationMax.y, pj.rotationMax.z };
			for (int q = 0; q < 3; ++q)
			{
				if (mx[q] - mn[q] > 1e-4f)
					src.rotationLimitDeg = std::max(src.rotationLimitDeg, std::max(std::fabs(mn[q]), std::fabs(mx[q])) * kDeg);
				springSum += sp[q];
				++springN;
			}
			const int child = inB && (!inA || bones[static_cast<std::size_t>(boneB)].parent == boneA) ? b : a;
			const float d = (rbs[static_cast<std::size_t>(child)].position - pj.position).Length();
			pivotSum += d;
			massDist += rbs[static_cast<std::size_t>(child)].mass * d;
			++pivotN;
		}
		src.springRotation = springN ? springSum / static_cast<float>(springN) : 0.0f;
		src.pivotDistance = pivotN ? pivotSum / static_cast<float>(pivotN) : 0.0f;
		const float md = pivotN ? massDist / static_cast<float>(pivotN) : 0.0f;

		// defaults (MMD value -> CE): damping rate -ln(1 - d); spring as an acceleration toward the rest
		// direction k / (m d) (same derivation as the rigid pendulum)
		const float d = std::min(0.99999f, std::max(src.linearDamping, src.angularDamping));
		const float rate = std::min(20.0f, std::max(0.2f, -std::log(1.0f - d)));
		sh.prow.gravity = plan.gravity;
		sh.prow.damping = rate;
		sh.prow.coneAngle = src.rotationLimitDeg > 0.0f ? std::min(60.0f, std::max(5.0f, src.rotationLimitDeg)) : 30.0f;
		// The row's spring is a constant acceleration toward the rest axis; against gravity a flared panel then hangs at
		// atan(s sin a / (s cos a + g)) from vertical instead of its rest angle a. MMD holds the flare with the lateral
		// joints (the ring cannot shrink); a row's neighbour constraints act along the ring and cannot. At least 5 g keeps
		// the flare within ~15 % (look floor, measured on the synthetic skirt).
		sh.prow.jointSpring = std::max(5.0f * plan.gravity, md > 1e-6f ? src.springRotation / md * space.scale : 0.0f);
		sh.vcloth.gravityFactor = 0.1f * plan.gravity / 9.8f;
		sh.vcloth.friction = 1.0f - std::exp(-rate * sh.vcloth.timeStep);
		sh.grid.damping = rate;
		if (sh.closed)
		{
			// the half cone (default on) forbids the half toward the body; the cone then only limits the outward
			// swing. 60 deg: at 90 the panels flipped out flat after the 101 deg kick (frame 956, stiff sheets standing out);
			// 60 keeps the legs out as well (thigh 316 vs 326 points) and they hang again
			sh.prow.coneAngle = std::max(sh.prow.coneAngle, 60.0f);
			// 3x MMD's damping rate for a closed ring's rows - with the half cone and the pre-rows the panels ride a
			// raised thigh and swing back; at 1x the hem overshot (frames > 100 m/s^2: 2 -> 1, leg-mesh tube 67 -> 51)
			sh.prow.damping = 3.0f * rate;
			// the 5 g spring on 7-8 cm rods rings at ~3.3 Hz; 3x MMD's rate is a damping
			// ratio of ~0.14 there (the skirt shook like jelly after every stop). Rows damp relative to their moving rest axis
			// (no drag behind the body, as stronger absolute damping gives) with at least this ratio per row.
			sh.prow.relativeDamping = true;
			sh.prow.dampingRatio = kSkirtDampingRatio;
			// OneStepPerFrame stays off: it halves the hem's frame-rate jitter (the second, held character update of mmd_ModelUpdates 1
			// no longer steps the rows) but the legs came through the skirt in more frames (leg-mesh frames 18 -> 29 with it, 10
			// without). A pane option.
			sh.vcloth.bendStiffness = 1.0f;  // the cage carries the pleated, lined skirt and the coat over it
			// rows stay the default - never worse than the animated skirt, the layers of the
			// sheet (e.g. coat panels over a skirt, same bones) stay in order and the seams closed. They collide only
			// their rods, so a thigh still passes the skinned surface between two columns. 'vcloth' (a cage with every layer
			// wrapped onto it) keeps the legs out but opens the coat at its seam band - worse than rigid there.
			sh.system = "prow";
			sh.systemNote = "closed ring (skirt): CA_PROW rows - never worse than the animated skirt, layers stay in order; legs still "
			                "pass between the rods. 'vcloth' keeps the legs out but opens holes in a layer over the sheet";
		}
		else
		{
			// CA_PROW rows - one mesh strip with its belts tied to it (sheet-body rope colliders), never
			// a hole in the layers; VCloth drapes better and collides as a surface but shows the lining through the outer layer and
			// cannot carry the belts; pendulum chains jitter.
			sh.system = "prow";
			sh.systemNote = "open sheet (cape): every run (capelet cones, rear-mantle hinges) is part of one VCloth following its animated shape "
			                "softly, the mantle's top half pinned (PRow.Runs System / AnimFollow / PinRows); rows folded the capelet through the "
			                "arms and tore / flipped the mantle";
			// 2x MMD's damping rate and a 3 m/s bob speed cap: at 1x the capelet and the mantle's side panels whipped over in the
			// fast turns (f2024) and flipped their lining out
			sh.prow.maxVelocity = 3.0f;
			// the VCloth part (the capelet) follows its animated (skinned) shape softly. Free it flipped its
			// panels inside out over the arms in every fast move; the collar band (75-94 % on the torso) was free and stretched up to
			// 7x. Weight outside the part >= 0.5 -> hard pin; every other particle keeps alpha >= 0.5 and is pulled toward its skinned
			// position: the substep moves it by pullStiffness * alpha * 100 * timeStep of the distance (AttachmentVCloth.cpp:1969, m_dt
			// normalized x100 at :2028) = 0.4 here - frames > 100 m/s^2: 295 -> 5 (30 fps) / 7 (60 fps), flipped panels 2 607 -> 0 frames.
			// A factor > 1 overshoots every substep (pullStiffness 100: bounded at 30 fps, exploded at 60 fps).
			sh.vcloth.pinThreshold = 0.5f;
			sh.vcloth.animFollow = 0.5f;
			sh.vcloth.pullStiffness = 2.0f;
			// Rows on an open strip: no half cone (a capelet lying on T-pose arms must fall onto
			// the lowered arms, i.e. toward the body), and runs of columns with equal MMD joint kind - one row attachment has one
			// clamp mode, cone and spring. A column is "hinge" when every vertical joint of it rotates about one axis only and that
			// axis lies along the strip (the row frame's Y = up x bone): a front / back swing (ROW_ClampMode 1, ConeRotation 90).
			sh.prow.halfCone = false;
			const std::size_t nc = sh.columns.size();
			std::vector<char>  hingeCol(nc, 1);
			std::vector<float> sprSum(nc, 0.0f), limMax(nc, 0.0f), mdSum(nc, 0.0f);
			std::vector<std::vector<float>> sprAll(nc);
			std::vector<int>   sprN(nc, 0), mdN(nc, 0);
			for (std::size_t k = 0; k < nc; ++k)
			{
				const auto&   col = sh.columns[k];
				std::set<int> colBodies;
				for (int b : sh.pmxBodies)
					if (std::find(col.begin(), col.end(), rbs[static_cast<std::size_t>(b)].bone) != col.end())
						colBodies.insert(b);
				bool any = false;
				for (const PmxJoint& pj : model.joints)
				{
					const bool inA = colBodies.count(pj.rigidBodyA) != 0, inB = colBodies.count(pj.rigidBodyB) != 0;
					if (!inA && !inB)
						continue;
					const int other = inA ? pj.rigidBodyB : pj.rigidBodyA;
					if (!(inA && inB) && bodySet.count(other))
						continue;   // lateral joint to another column
					if (!(inA && inB) && other >= 0 &&
					    std::find(col.begin(), col.end(), bones[static_cast<std::size_t>(rbs[static_cast<std::size_t>(other)].bone)].parent) != col.end())
						continue;   // a chain hanging from the column (the belts on Cape_rearA_1 / _2)
					any = true;
					const float mn[3] = { pj.rotationMin.x, pj.rotationMin.y, pj.rotationMin.z }, mx[3] = { pj.rotationMax.x, pj.rotationMax.y, pj.rotationMax.z };
					const float sp[3] = { pj.springRotation.x, pj.springRotation.y, pj.springRotation.z };
					int free = 0, axis = -1;
					for (int q = 0; q < 3; ++q)
						if (mx[q] - mn[q] > 1e-4f)
						{
							++free, axis = q;
							limMax[k] = std::max(limMax[k], std::max(std::fabs(mn[q]), std::fabs(mx[q])) * kDeg);
							if (sp[q] > 0.0f)
								sprSum[k] += sp[q], ++sprN[k], sprAll[k].push_back(sp[q]);
						}
					bool hinge = free == 1;
					const int child = inA && inB ? (bones[static_cast<std::size_t>(rbs[static_cast<std::size_t>(pj.rigidBodyB)].bone)].parent == rbs[static_cast<std::size_t>(pj.rigidBodyA)].bone ? pj.rigidBodyB : pj.rigidBodyA)
					                             : (inA ? pj.rigidBodyA : pj.rigidBodyB);
					if (hinge)
					{
						// the free axis in CE space; it becomes the joint frame's Y (FinalizeSheets), so it must not run along the bone
						const int  cb = rbs[static_cast<std::size_t>(child)].bone;
						const auto it = std::find(col.begin(), col.end(), cb);
						const Vec3 ax = CoordSpace::Direction(Column(PmxEuler(pj.rotation), axis)).Normalized();
						const Vec3 a = space.Position(bones[static_cast<std::size_t>(cb)].position);
						const Vec3 b = it != col.end() && it + 1 != col.end() ? space.Position(bones[static_cast<std::size_t>(*(it + 1))].position) : sh.columnTips[k];
						hinge = std::fabs(ax.Dot((b - a).Normalized())) < 0.7f;
						if (hinge && !sh.hingeAxes.count(cb))
							sh.hingeAxes[cb] = ax;
					}
					hingeCol[k] = hingeCol[k] && hinge;
					mdSum[k] += rbs[static_cast<std::size_t>(child)].mass * (rbs[static_cast<std::size_t>(child)].position - pj.position).Length();
					++mdN[k];
				}
				hingeCol[k] = hingeCol[k] && any;
			}
			for (std::size_t k = 0; k < nc; ++k)
				if (!hingeCol[k])
					for (int b : sh.columns[k])
						sh.hingeAxes.erase(b);
			const char* letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
			sh.prow.runs.clear();
			for (std::size_t k = 0; k < nc;)
			{
				std::size_t e = k;
				while (e + 1 < nc && hingeCol[e + 1] == hingeCol[k])
					++e;
				SheetRowRun run;
				run.name = sh.name + letters[sh.prow.runs.size() % 26];
				run.first = static_cast<int>(k);
				run.last = static_cast<int>(e);
				float s = 0.0f, mdRun = 0.0f;
				int   sn = 0, mn = 0;
				for (std::size_t q = k; q <= e; ++q)
				{
					s += sprSum[q], sn += sprN[q], mdRun += mdSum[q], mn += mdN[q];
					run.mmdLimitDeg = std::max(run.mmdLimitDeg, limMax[q]);
				}
				run.mmdHinge = hingeCol[k] != 0;
				// the median spring of the run's joints (a measured capelet run: 20 on the front / side joints, 200 on a rear top joint)
				std::vector<float> all;
				for (std::size_t q = k; q <= e; ++q)
					all.insert(all.end(), sprAll[q].begin(), sprAll[q].end());
				std::sort(all.begin(), all.end());
				run.mmdSpring = all.empty() ? (sn ? s / static_cast<float>(sn) : 0.0f) : all[all.size() / 2];
				run.clamp = run.mmdHinge ? "hinge" : "cone";
				run.coneAngle = std::min(90.0f, std::max(5.0f, run.mmdLimitDeg));
				// Spring: equal sag under gravity. MMD's angular spring k holds a body of mass m at pivot distance d at the angle
				// theta = m g d / k below its rest direction (small angles, MMD units, g = 98); a row's spring is a constant pull s toward
				// the rest axis, which leaves a horizontal rod at atan(g / s) below it - so s = g / tan(theta). (k / (m d) kept the
				// capelet's side panels standing out horizontally over lowered arms: 13 m/s^2 > g.)
				if (mn && run.mmdSpring > 1e-6f)
				{
					const float theta = std::min(85.0f / kDeg, (mdRun / static_cast<float>(mn)) * 98.0f / run.mmdSpring);
					run.jointSpring = plan.gravity / std::tan(std::max(1.0f / kDeg, theta));
					// A cone run (the capelet, lying on the T-pose arms at bind) gets its rest axis turned down by MMD's sag angle
					// (at most 40 deg) and a 45 deg cone around it: the panels hang over lowered arms and cannot flip up past the
					// bind plane showing their lining (a 90 / 60 deg cone around the bind direction did, frames 892 / 2010).
					// Cone runs (the capelet): a half cone that forbids the outward side (Z = the panel's outward normal,
					// FinalizeSheets) - an arm raised under a panel or a fast turn cannot lift it inside out past its rest plane
					// (lining band across the chest at f2010 / f960, inside-out fold at f2024); the panels lie on the arms'
					// own lozenges (RowProxies) and hang by gravity, no rest droop.
					if (!run.mmdHinge)
					{
						run.clamp = "halfout";
						run.restDroop = 0.0f;
						run.coneAngle = 90.0f;
					}
				}
				else
					run.jointSpring = sh.prow.jointSpring;
				run.damping = (run.mmdHinge ? 2.0f : 3.0f) * rate;   // capelet 3x as the skirt: tips stop bouncing off the limits
				run.system = DefaultRunSystem(run.mmdHinge);
				if (run.mmdHinge && run.system == "vcloth")
				{
					// the rear mantle's top half (MMD rear A_1 mass 2, springs 100-200) is hard-pinned to the
					// skinning - the belts hang from it and the centre flap lies over it -, the rows below follow their animated shape
					// weakly (alpha 0.1: pull factor 0.08 per substep). 0.2 is stiffer, 0.01 / 0 swing more but jitter (20 frames > 100
					// m/s^2) or ride up and crumple at f2024; PinRows 2 jitters (53 frames).
					std::size_t rows = 0;
					for (std::size_t q = k; q <= e; ++q)
						rows = std::max(rows, sh.columns[q].size());
					run.pinRows = static_cast<int>(rows / 2);
					run.animFollow = 0.1f;
				}
				sh.prow.runs.push_back(run);
				k = e + 1;
			}
		}
	}
}

void FinalizeSheets(PhysicsPlan& plan, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space, IConvertListener* listener)
{
	plan.colliders.erase(std::remove_if(plan.colliders.begin(), plan.colliders.end(), [](const PhysCollider& c) { return c.sheetBody; }), plan.colliders.end());
	std::set<std::string> taken;
	for (const CeJoint& j : natural.joints)
		taken.insert(j.name);
	for (const PhysRope& r : plan.ropes)
		for (const std::string& n : r.jointNames)
			taken.insert(n);
	for (const PhysCollider& c : plan.colliders)
		taken.insert(c.joint);
	auto take = [&](std::string n) {
		while (taken.count(n))
			n += "x";
		taken.insert(n);
		return n;
	};
	// the columns of an open strip's vcloth runs are split off into a VCloth part of
	// the sheet (one CA_VCLOTH, own render / sim skin, the sheet's ce.VCloth); the sheet keeps its prow runs as rows. The part's
	// border triangles hold vertices weighted on the rows' bones only: those particles are pinned to the skinned (row-driven) pose,
	// so the cloth meets the rows without a step.
	plan.sheets.erase(std::remove_if(plan.sheets.begin(), plan.sheets.end(), [](const PhysSheet& s) { return s.partOf >= 0; }), plan.sheets.end());
	{
		std::vector<PhysSheet> parts;
		for (std::size_t si = 0; si < plan.sheets.size(); ++si)
		{
			const PhysSheet& sh = plan.sheets[si];
			const std::vector<char> cc = ClothColumns(sh);
			if (!sh.enabled || std::none_of(cc.begin(), cc.end(), [](char c) { return c != 0; }))
				continue;
			PhysSheet p;
			p.partOf = static_cast<int>(si);
			p.label = sh.label + " (VCloth part)";
			p.key = sh.key + "Cloth";
			p.name = sh.name + "Cloth";
			p.system = "vcloth";
			p.systemNote = "VCloth part of sheet '" + sh.key + "' (PRow.Runs System vcloth)";
			p.closed = false;
			p.rootParentBone = sh.rootParentBone;
			p.rootChain = sh.rootChain;
			p.rootBranches = sh.rootBranches;
			p.vcloth = sh.vcloth;
			p.source = sh.source;
			p.ignoreColliders = sh.ignoreColliders;
			for (std::size_t k = 0; k < sh.columns.size(); ++k)
				if (cc[k])
				{
					p.columns.push_back(sh.columns[k]);
					p.columnTips.push_back(sh.columnTips[k]);
					for (int b : sh.columns[k])
					{
						p.pmxBones.push_back(b);
						if (sh.rowPositions.count(b))
							p.rowPositions[b] = sh.rowPositions.at(b);
					}
				}
			// per run pin floor and pinned top rows (PRow.Runs AnimFollow / PinRows)
			for (const SheetRowRun& run : sh.prow.runs)
				if (run.system == "vcloth")
					for (int k = run.first; k <= run.last && k < static_cast<int>(sh.columns.size()); ++k)
						for (std::size_t r = 0; r < sh.columns[static_cast<std::size_t>(k)].size(); ++r)
						{
							const int b = sh.columns[static_cast<std::size_t>(k)][r];
							if (run.animFollow >= 0.0f)
								p.boneAnimFollow[b] = run.animFollow;
							if (static_cast<int>(r) < run.pinRows)
								p.pinBones.insert(b);
						}
			const std::set<int> partBones(p.pmxBones.begin(), p.pmxBones.end());
			for (int b : sh.pmxBodies)
				if (partBones.count(model.rigidBodies[static_cast<std::size_t>(b)].bone))
					p.pmxBodies.push_back(b);
			// VCloth only where the engine can wrap the render mesh onto the sim mesh the converter will build
			// (MeasureVClothWrap) and no vertex morph moves it (a VCloth skin cannot carry morphs; the conversion would fail). A
			// run that took 'vcloth' by default falls back to rows; a run the parameter file sets keeps it (warning).
			{
				std::string why;
				std::vector<char> region(model.indices.size() / 3, 0), onPart(model.vertices.size(), 0);
				for (std::size_t v = 0; v < model.vertices.size(); ++v)
					for (int q = 0; q < 4; ++q)
						if (model.vertices[v].bones[q] >= 0 && model.vertices[v].weights[q] > 0.0f && partBones.count(model.vertices[v].bones[q]))
							onPart[v] = 1;
				std::map<int, std::vector<std::size_t>> trisOfMat;
				std::vector<char> renderVertex(model.vertices.size(), 0);
				std::size_t first = 0;
				for (std::size_t m = 0; m < model.materials.size(); ++m)
				{
					const std::size_t cnt = static_cast<std::size_t>(std::max(0, model.materials[m].indexCount));
					for (std::size_t i = first; i + 2 < first + cnt && i + 2 < model.indices.size(); i += 3)
						if (onPart[model.indices[i]] || onPart[model.indices[i + 1]] || onPart[model.indices[i + 2]])
						{
							trisOfMat[static_cast<int>(m)].push_back(i / 3);
							for (int k = 0; k < 3; ++k)
								renderVertex[model.indices[i + static_cast<std::size_t>(k)]] = 1;
						}
					first += cnt;
				}
				for (const PmxMorph& mo : model.morphs)
					if (mo.type == PmxMorphType::Vertex && why.empty())
						for (const PmxVertexOffset& o : mo.vertexOffsets)
							if (o.vertex >= 0 && static_cast<std::size_t>(o.vertex) < model.vertices.size() && renderVertex[static_cast<std::size_t>(o.vertex)] &&
							    (o.offset.x != 0.0f || o.offset.y != 0.0f || o.offset.z != 0.0f))
							{
								why = "vertex morph '" + mo.name + "' moves its mesh (a VCloth skin cannot carry morphs)";
								break;
							}
				// the converter puts a whole material in the morphing face skin when a vertex or UV morph moves any vertex of it
				// (Converter.cpp faceMaterial) and refuses a VCloth sheet over such a material; refuse the part here by the same rule
				// (seen on a cloak: the default VCloth part covered tops triangles of a morphed material; the import failed).
				if (why.empty() && !trisOfMat.empty())
				{
					std::vector<char> moved(model.vertices.size(), 0);
					std::vector<std::string> movedBy(model.vertices.size());
					for (const PmxMorph& mo : model.morphs)
					{
						if (mo.type == PmxMorphType::Vertex)
						{
							for (const PmxVertexOffset& o : mo.vertexOffsets)
								if (o.vertex >= 0 && static_cast<std::size_t>(o.vertex) < model.vertices.size() && !moved[static_cast<std::size_t>(o.vertex)] &&
								    (o.offset.x != 0.0f || o.offset.y != 0.0f || o.offset.z != 0.0f))
									moved[static_cast<std::size_t>(o.vertex)] = 1, movedBy[static_cast<std::size_t>(o.vertex)] = mo.name;
						}
						else if (mo.type == PmxMorphType::Uv)
						{
							for (const PmxUvOffset& o : mo.uvOffsets)
								if (o.vertex >= 0 && static_cast<std::size_t>(o.vertex) < model.vertices.size() && !moved[static_cast<std::size_t>(o.vertex)] &&
								    (o.offset.x != 0.0f || o.offset.y != 0.0f))
									moved[static_cast<std::size_t>(o.vertex)] = 1, movedBy[static_cast<std::size_t>(o.vertex)] = mo.name;
						}
					}
					std::size_t mfirst = 0;
					for (std::size_t m = 0; m < model.materials.size() && why.empty(); ++m)
					{
						const std::size_t cnt = static_cast<std::size_t>(std::max(0, model.materials[m].indexCount));
						if (trisOfMat.count(static_cast<int>(m)))
							for (std::size_t i = mfirst; i < mfirst + cnt && i < model.indices.size(); ++i)
								if (moved[model.indices[i]])
								{
									why = "its material '" + model.materials[m].name + "' is moved by morph '" + movedBy[model.indices[i]] +
									      "' elsewhere (the whole material goes to the morphing face skin; a VCloth skin cannot carry morphs)";
									break;
								}
						mfirst += cnt;
					}
				}
				if (why.empty() && !trisOfMat.empty())
				{
					int primary = trisOfMat.begin()->first;
					for (const auto& kv : trisOfMat)
						if (kv.second.size() > trisOfMat[primary].size())
							primary = kv.first;
					std::size_t sdef = 0, qdef = 0, unw = 0, bad = 0;
					const std::vector<VertexWeights> w = BuildVertexWeights(model, natural, nullptr, sdef, qdef, unw, bad);
					const auto sim = BuildSimSkin(model, w, space, trisOfMat[primary], primary, SheetPinWeights(p, model), false, "wrapcheck",
					                              p.vcloth.simWeld, p.vcloth.wrapOuterLayers, SimCageParams());
					std::vector<Vec3> render;
					for (std::size_t v = 0; v < model.vertices.size(); ++v)
						if (renderVertex[v])
							render.push_back(space.Position(model.vertices[v].position));
					if (!sim)
						why = "no sim mesh (" + sim.GetError().message + ")";
					else
					{
						const VClothWrapStats st = MeasureVClothWrap(render, sim.Value().positions, sim.Value().indices);
						if (!st.Safe())
						{
							char buf[320];
							std::snprintf(buf, sizeof(buf), "%zu of %zu render vertices wrap far from the %zu-particle sim mesh (extrapolated up to %.0fx a triangle, "
							              "up to %.0f cm off it) - they would spike when the cloth moves", st.far, st.render, st.sim, st.maxExtrap, 100.0f * st.maxHeight);
							why = buf;
						}
					}
				}
				if (!why.empty())
				{
					bool fromFile = false;
					for (const SheetRowRun& run : sh.prow.runs)
						fromFile |= run.system == "vcloth" && run.systemFromFile;
					if (fromFile)
						Diag(listener, Severity::Warning, "MMD-SHEET-VCLOTH-WRAP", "sheet '" + sh.key + "': the parameter file asks for a VCloth part, but " + why);
					else
					{
						PhysSheet& par = plan.sheets[si];
						for (SheetRowRun& run : par.prow.runs)
							if (run.system == "vcloth")
								run.system = "prow";
						par.systemNote = "open sheet: CA_PROW rows. The default VCloth part was refused: " + why;
						Diag(listener, Severity::Warning, "MMD-SHEET-VCLOTH-WRAP", "sheet '" + sh.key + "': rows instead of the default VCloth part: " + why);
						continue;
					}
				}
			}
			parts.push_back(std::move(p));
		}
		for (PhysSheet& p : parts)
			plan.sheets.push_back(std::move(p));
	}
	for (PhysSheet& sh : plan.sheets)
	{
		sh.jointNames.clear();
		sh.tipNames.clear();
		sh.anchorNames.clear();
		sh.bindRotations.clear();
		sh.tipRotations.clear();
		sh.colliders.clear();
		if (std::find(std::begin(kSheetSystems), std::end(kSheetSystems), sh.system) == std::end(kSheetSystems))
		{
			Diag(listener, Severity::Warning, "MMD-PHYS-PARAMS", "sheet '" + sh.key + "': unknown ce.System '" + sh.system + "'; 'vcloth' used");
			sh.system = "vcloth";
		}
		// collider set: the sheet's MMD mask, enabled colliders, minus ce.IgnoreColliders
		for (std::size_t ci = 0; ci < plan.colliders.size(); ++ci)
		{
			const PhysCollider& c = plan.colliders[ci];
			if (!c.enabled || c.sheetBody || std::find(sh.ignoreColliders.begin(), sh.ignoreColliders.end(), c.bodyName) != sh.ignoreColliders.end())
				continue;
			bool hit = false;
			for (int b : sh.pmxBodies)
				hit |= Collides(model.rigidBodies[static_cast<std::size_t>(b)], model.rigidBodies[static_cast<std::size_t>(c.pmxBody)]);
			if (hit)
				sh.colliders.push_back(static_cast<int>(ci));
		}
		if (!sh.enabled || sh.system == "vcloth" || sh.system == "animated")
			continue;
		const int nc = static_cast<int>(sh.columns.size());
		const std::vector<char> clothCol = ClothColumns(sh);   // these columns keep their bones (VCloth part)
		if (sh.system == "prow")
		{
			// CA_PROW: row r's particles are the columns that have a bone in row r, numbered in ring order (_xNN_);
			// the joint's X axis points to its child (AttachmentPRow.cpp:294-307).
			// An open strip's runs number their own particles (each run is its own row attachment).
			std::size_t rows = 0;
			for (const auto& c : sh.columns)
				rows = std::max(rows, c.size());
			for (const SheetRowRun& run : EffectiveRuns(sh))
				if (run.system != "vcloth")
				for (std::size_t r = 0; r < rows; ++r)
				{
					int k = 0;
					for (int ci = run.first; ci <= run.last; ++ci)
					{
						const auto& c = sh.columns[static_cast<std::size_t>(ci)];
						if (r < c.size())
							sh.jointNames[c[r]] = take(run.name + "_x" + Pad2(k++) + "_" + std::to_string(r + 1));
					}
				}
		}
		else
		{
			// grid: named rope strands rope<Name>[loop]_NN_R, one anchor joint per strand
			for (int k = 0; k < nc; ++k)
			{
				sh.anchorNames.push_back(take(sh.name + "Anc_" + Pad2(k)));
				const auto& c = sh.columns[static_cast<std::size_t>(k)];
				for (std::size_t r = 0; r < c.size(); ++r)
					sh.jointNames[c[r]] = take("rope" + sh.name + (sh.closed ? "loop" : "") + "_" + Pad2(k) + "_" + std::to_string(r));
			}
		}
		for (int k = 0; k < nc; ++k)
			sh.tipNames.push_back(clothCol[static_cast<std::size_t>(k)] ? std::string() : take(sh.jointNames[sh.columns[static_cast<std::size_t>(k)].back()] + "_Tip"));
		if (sh.system == "prow")
		{
			for (int k = 0; k < nc; ++k)
			{
				const auto& c = sh.columns[static_cast<std::size_t>(k)];
				Quat last;
				if (clothCol[static_cast<std::size_t>(k)])
				{
					sh.tipRotations.push_back(last);   // VCloth part column: identity frames, no tip
					continue;
				}
				for (std::size_t r = 0; r < c.size(); ++r)
				{
					const Vec3 a = space.Position(model.bones[static_cast<std::size_t>(c[r])].position);
					const Vec3 b = r + 1 < c.size() ? space.Position(model.bones[static_cast<std::size_t>(c[r + 1])].position) : sh.columnTips[static_cast<std::size_t>(k)];
					const Vec3 x = (b - a).Normalized();
					Vec3       y = Vec3(0, 0, 1).Cross(x);
					if (y.Length() < 1e-3f)
						y = Vec3(0, 1, 0).Cross(x);
					y = y.Normalized();
					// a hinge run: Y = MMD's free axis (made orthogonal to X, same side as up x X), so the hinge
					// clamp about the frame's Y (ConeRotation 90) is MMD's single-axis joint
					const auto hx = sh.hingeAxes.find(c[r]);
					if (hx != sh.hingeAxes.end())
					{
						Vec3 h = hx->second - x * hx->second.Dot(x);
						if (h.Length() > 1e-3f)
							y = h.Dot(y) < 0.0f ? h.Normalized() * -1.0f : h.Normalized();
					}
					else if (!sh.closed && sh.rootParentBone >= 0)
					{
						// open strip: Z = X x Y is the panel's outward normal - away from the root bone (the chest for
						// the front panels, up for the panels lying on the shoulders), so a half cone forbids the same side everywhere
						const Vec3 rel = a - space.Position(model.bones[static_cast<std::size_t>(sh.rootParentBone)].position);
						const Vec3 nOut = rel - x * rel.Dot(x);
						if (x.Cross(y).Dot(nOut) < 0.0f)
							y = y * -1.0f;
					}
					const Vec3 z = x.Cross(y).Normalized();
					last = QuatFromColumns(x, y, z);
					sh.bindRotations[c[r]] = last;
				}
				sh.tipRotations.push_back(last);
			}
			// the rows' own leg proxies, generated from the mesh unless the parameter file carries them
			if (sh.prow.legs.enabled && sh.prow.legs.proxies.empty())
			{
				sh.prow.legs.proxies = BuildRowLegProxies(sh, model, natural, space);
				if (!sh.closed)
				{
					const auto arms = BuildRowArmProxies(sh, model, natural, space);
					sh.prow.legs.proxies.insert(sh.prow.legs.proxies.end(), arms.begin(), arms.end());
				}
			}
			// the arm bones whose MMD colliders the arm lozenges replace (shoulder .. wrist, twist bones included)
			sh.prow.armBones.clear();
			if (!sh.closed)
				for (std::size_t b = 0; b < model.bones.size(); ++b)
					for (const char* n : { "\xE5\xB7\xA6", "\xE5\x8F\xB3" })
						for (const char* m : { "\xE8\x82\xA9", "\xE8\x85\x95", "\xE8\x85\x95\xE6\x8D\xA9", "\xE3\x81\xB2\xE3\x81\x98", "\xE6\x89\x8B\xE6\x8D\xA9", "\xE6\x89\x8B\xE9\xA6\x96" })
							if (model.bones[b].name == std::string(n) + m)
								sh.prow.armBones.push_back(static_cast<int>(b));
			// a sheet with a VCloth part gets the bust lozenges when its proxy list has none (an older file carries the
			// arms and legs only); BustPad < 0 = none
			if (sh.prow.legs.enabled && !sh.closed && std::any_of(clothCol.begin(), clothCol.end(), [](char c) { return c != 0; }) &&
			    std::none_of(sh.prow.legs.proxies.begin(), sh.prow.legs.proxies.end(), [](const SheetRowProxy& q) { return q.segment == "Bust"; }))
			{
				const auto bust = BuildRowBustProxies(sh, model, natural, space);
				sh.prow.legs.proxies.insert(sh.prow.legs.proxies.end(), bust.begin(), bust.end());
			}
			if (!sh.prow.legs.enabled)
				sh.prow.legs.proxies.clear();
			// a row rotates its joint and updates only the first child (made the column's next row by
			// MakeSkeletonExtras); any other skinned bone below a row joint keeps its animated pose - say so
			{
				std::vector<char> skinned(model.bones.size(), 0);
				for (const PmxVertex& v : model.vertices)
					for (int q = 0; q < 4; ++q)
						if (v.bones[q] >= 0 && v.bones[q] < static_cast<int>(model.bones.size()) && v.weights[q] > 0.0f)
							skinned[static_cast<std::size_t>(v.bones[q])] = 1;
				std::function<bool(int)> skinnedBelow = [&](int b) {
					if (skinned[static_cast<std::size_t>(b)])
						return true;
					for (std::size_t c = 0; c < model.bones.size(); ++c)
						if (model.bones[c].parent == b && skinnedBelow(static_cast<int>(c)))
							return true;
					return false;
				};
				std::string stale;
				for (int k = 0; k < nc; ++k)
				{
					if (clothCol[static_cast<std::size_t>(k)])
						continue;
					const auto& c = sh.columns[static_cast<std::size_t>(k)];
					for (std::size_t r = 0; r < c.size(); ++r)
						for (std::size_t b = 0; b < model.bones.size(); ++b)
							if (model.bones[b].parent == c[r] && (r + 1 >= c.size() || static_cast<int>(b) != c[r + 1]) &&
							    skinnedBelow(static_cast<int>(b)))
								stale += (stale.empty() ? "" : ", ") + model.bones[b].name + " (on " + sh.jointNames[c[r]] + ")";
				}
				if (!stale.empty())
					Diag(listener, Severity::Warning, "MMD-SHEET-STALE", "sheet '" + sh.key + "': skinned bones hanging from a row joint keep their animated pose (a row "
					     "updates only the column's next row): " + stale);
			}
		}
	}
	// the colliders of a sheet's VCloth part. VCloth sees every purpose-1 proxy (AttachmentVCloth.cpp:1116-1147). MMD's arm
	// capsules sit inside the sleeves (r ~5 cm): the parent's mesh-fitted arm lozenges replace them, as in the rows; the bust
	// lozenges are added. A collider the part's mesh lies > 3 mm inside at bind (the cape's own kinematic boxes on frontA_1 / rearE_1) is
	// left out - VCloth would push those vertices out at the first step and hold the cloth off its pins.
	for (PhysSheet& p : plan.sheets)
	{
		if (p.partOf < 0)
			continue;
		const PhysSheet&    par = plan.sheets[static_cast<std::size_t>(p.partOf)];
		const std::set<int> arm(par.prow.armBones.begin(), par.prow.armBones.end());
		const std::set<int> partBones(p.pmxBones.begin(), p.pmxBones.end());
		std::vector<Vec3>   pts;
		for (const PmxVertex& v : model.vertices)
		{
			bool on = false;
			for (int q = 0; q < 4; ++q)
				on |= v.bones[q] >= 0 && v.weights[q] > 0.0f && partBones.count(v.bones[q]) > 0;
			if (on)
				pts.push_back(space.Position(v.position));
		}
		std::vector<int> keep;
		std::string      dropped;
		for (int ci : p.colliders)
		{
			const PhysCollider& c = plan.colliders[static_cast<std::size_t>(ci)];
			const bool armCol = !par.prow.legs.proxies.empty() && arm.count(c.pmxBone) > 0;
			bool       inside = false;
			for (const Vec3& q : pts)
				inside |= ColliderBindDistance(c, q) < -0.003f;
			if (armCol || inside)
				dropped += (dropped.empty() ? "" : ", ") + c.bodyName + (armCol ? " (arm lozenges)" : " (mesh inside at bind)");
			else
				keep.push_back(ci);
		}
		p.colliders = keep;
		p.clothRowProxies.clear();
		for (const SheetRowProxy& lp : par.prow.legs.proxies)
			if (lp.segment == "Bust" || lp.segment.rfind("Shoulder", 0) == 0 || lp.segment.rfind("UpperArm", 0) == 0 || lp.segment.rfind("Forearm", 0) == 0)
				p.clothRowProxies.push_back(lp.name);
		Diag(listener, Severity::Info, "MMD-SHEET-PART", "sheet '" + par.key + "': VCloth part '" + p.key + "' (" + std::to_string(p.columns.size()) + " columns), " +
		     std::to_string(p.colliders.size()) + " colliders + " + std::to_string(p.clothRowProxies.size()) + " row proxies; left out: " + (dropped.empty() ? "none" : dropped));
	}
	// Sheet bodies as rope colliders: a sheet whose bones the rows move keeps the MMD bodies that
	// the mask of a rope hanging from it hits (e.g. belts that hang from a cape and collide with the cape bodies) as
	// physical proxies on its joints. The articulated body is set from the final pose, rows included (SkeletonPose_Process.cpp:70, SkeletonPhysics.cpp
	// 2466-2490), so such a rope lies on the simulated sheet, and a rope hanging from a sheet joint is tied to that joint's part
	// (getBonePhysParentIndex) instead of the sheet's root. Bodies out of every such rope's reach at bind are left out.
	{
		int nextId = kProxyIdBase;
		for (const PhysCollider& c : plan.colliders)
			nextId = std::max(nextId, c.proxyId + 1);
		bool added = false;
		for (const PhysSheet& sh : plan.sheets)
		{
			if (!sh.enabled || sh.system != "prow" || !sh.prow.ropeColliders)
				continue;
			for (int b : sh.pmxBodies)
			{
				const PmxRigidBody& rb = model.rigidBodies[static_cast<std::size_t>(b)];
				const auto jn = sh.jointNames.find(rb.bone);
				if (jn == sh.jointNames.end())
					continue;
				const Vec3 bodyPos = space.Position(rb.position);
				bool       seen = false;
				for (const PhysRope& r : plan.ropes)
				{
					// only a rope that hangs from this sheet (its root's parent bone is a sheet bone): the belts on the cape
					if (!r.enabled || r.system != "rope" || r.segPoints.empty() || r.pmxBones.empty() ||
					    std::find(sh.pmxBones.begin(), sh.pmxBones.end(), model.bones[static_cast<std::size_t>(r.pmxBones.front())].parent) == sh.pmxBones.end())
						continue;
					bool hit = false;
					for (int rbB : r.pmxBodies)
						hit |= Collides(model.rigidBodies[static_cast<std::size_t>(rbB)], rb);
					float len = 0.0f;
					for (std::size_t q = 1; q < r.segPoints.size(); ++q)
						len += (r.segPoints[q] - r.segPoints[q - 1]).Length();
					seen |= hit && (bodyPos - r.segPoints.front()).Length() < len + 0.1f;
				}
				if (!seen)
					continue;
				PhysCollider c;
				c.sheetBody = true;
				c.pmxBody = b;
				c.pmxBone = rb.bone;
				c.bodyName = rb.name;
				c.joint = jn->second;
				c.shape = rb.shape;
				c.group = rb.group;
				c.mask = rb.noCollisionMask;
				const float sc = space.scale;
				if (rb.shape == 0)
					c.size = Vec3(rb.size.x * sc, 0, 0);
				else if (rb.shape == 1)
					c.size = Vec3(rb.size.x * sc, rb.size.y * sc, rb.size.z * sc);
				else
					c.size = Vec3(rb.size.x * sc, rb.size.y * 0.5f * sc, 0);
				// centre and axes in the joint's bind frame (a row joint is oriented, X along the bone): the .chr proxy, the sidecar and
				// the dump analysis all read them in joint space
				const auto bro = sh.bindRotations.find(rb.bone);
				const Quat jr = bro != sh.bindRotations.end() ? bro->second : Quat{};
				const Quat ji{ -jr.x, -jr.y, -jr.z, jr.w };
				c.jointPos = space.Position(model.bones[static_cast<std::size_t>(rb.bone)].position);
				c.center = QRot(ji, bodyPos - c.jointPos);
				const Mat33 a = PmxEuler(rb.rotation);
				const Vec3 bx = QRot(ji, CoordSpace::Direction(Column(a, 0))), by = QRot(ji, CoordSpace::Direction(Column(a, 1))), bz = bx.Cross(by);
				for (int r = 0; r < 3; ++r)
				{
					c.basis.m[r][0] = (&bx.x)[r];
					c.basis.m[r][1] = (&by.x)[r];
					c.basis.m[r][2] = (&bz.x)[r];
				}
				c.proxyId = nextId++;
				plan.colliders.push_back(c);
				added = true;
			}
		}
		if (nextId > 0x400)
			Diag(listener, Severity::Error, "MMD-PHYS-PROXIES", "too many colliders for the engine's proxy id range (sheet bodies)");
		if (added)
			AssignColliderBits(plan, model, listener);
	}
	// say which colliders the pendulums leave out because their pivot starts inside (PhysicsCdfFragment)
	for (const PhysRope& r : plan.ropes)
	{
		if (!r.enabled || (r.system != "pendulum" && r.system != "rigid-pendulum") || !r.params.bodyCollisions || r.segPoints.size() < 2)
			continue;
		const std::size_t segs = r.system == "pendulum" && !(r.tree || !r.ropeVeto.empty()) ? r.jointNames.size() : r.hangsFromChain ? 0 : 1;
		for (std::size_t k = 0; k < segs && k + 1 < r.segPoints.size(); ++k)
			for (std::size_t ci = 0; ci < plan.colliders.size(); ++ci)
			{
				const auto it = plan.groupBits.find(static_cast<int>(ci));
				if (plan.colliders[ci].enabled && it != plan.groupBits.end() && (static_cast<std::uint32_t>(it->second) & r.params.collideBits) &&
				    PendulumStartsInside(plan.colliders[ci], r.segPoints[k], r.params.thickness))
					Diag(listener, Severity::Info, "MMD-PHYS-PEND-INSIDE", "pendulum on " + r.jointNames[k] + " (rope '" + r.key + "') starts inside collider '" +
					     plan.colliders[ci].bodyName + "' at bind: left out of its proxies (the engine would skip it every frame and print a setup error)");
			}
	}
}

std::vector<float> SheetPinWeights(const PhysSheet& sh, const PmxModel& model)
{
	const std::set<int> sheetBones(sh.pmxBones.begin(), sh.pmxBones.end());
	std::vector<float> pin(model.vertices.size(), 1.0f);
	for (std::size_t v = 0; v < model.vertices.size(); ++v)
	{
		const PmxVertex& pv = model.vertices[v];
		// weight on a run's pinned top rows (sh.pinBones) counts as pinned; the animFollow floor is the
		// weight-averaged floor of the vertex's free sheet bones (a run's own AnimFollow, else the sheet's)
		float onSheet = 0.0f, wsum = 0.0f, follow = 0.0f;
		for (int k = 0; k < 4; ++k)
			if (pv.bones[k] >= 0 && pv.weights[k] > 0.0f)
			{
				wsum += pv.weights[k];
				if (sheetBones.count(pv.bones[k]) && !sh.pinBones.count(pv.bones[k]))
				{
					onSheet += pv.weights[k];
					const auto it = sh.boneAnimFollow.find(pv.bones[k]);
					follow += pv.weights[k] * (it != sh.boneAnimFollow.end() ? it->second : sh.vcloth.animFollow);
				}
			}
		follow = onSheet > 0.0f ? follow / onSheet : sh.vcloth.animFollow;
		pin[v] = wsum > 0.0f ? 1.0f - onSheet / wsum : 1.0f;
		if (pin[v] >= sh.vcloth.pinThreshold)
			pin[v] = 1.0f;   // mostly-rigid vertices (the collar band) as hard pins
		if (pin[v] < 0.99f)
			pin[v] = std::min(0.99f, pin[v] + (1.0f - pin[v]) * std::min(0.99f, std::max(0.0f, follow)));
	}
	return pin;
}

std::vector<int> SheetTriangleRegions(const PhysicsPlan& plan, const PmxModel& model)
{
	std::vector<int> region(model.indices.size() / 3, -1);
	for (std::size_t s = 0; s < plan.sheets.size(); ++s)
	{
		const PhysSheet& sh = plan.sheets[s];
		if (!sh.enabled || sh.system != "vcloth")
			continue;
		const std::set<int> boneSet(sh.pmxBones.begin(), sh.pmxBones.end());
		std::vector<char> onSheet(model.vertices.size(), 0);
		for (std::size_t v = 0; v < model.vertices.size(); ++v)
		{
			const PmxVertex& pv = model.vertices[v];
			for (int k = 0; k < 4; ++k)
				if (pv.bones[k] >= 0 && pv.weights[k] > 0.0f && boneSet.count(pv.bones[k]))
					onSheet[v] = 1;
		}
		for (std::size_t t = 0; t < region.size(); ++t)
			if (region[t] < 0 && (onSheet[model.indices[3 * t]] || onSheet[model.indices[3 * t + 1]] || onSheet[model.indices[3 * t + 2]]))
				region[t] = static_cast<int>(s);
	}
	return region;
}

std::vector<int> SheetRopeTriangleRegions(const PhysicsPlan& plan, const PmxModel& model, const std::vector<int>& region,
                                          const std::vector<char>& skipMaterial)
{
	const std::size_t nTri = model.indices.size() / 3;
	std::vector<int> extra(nTri, -1);
	if (region.size() != nTri)
		return extra;
	std::vector<int> matOf(nTri, -1);
	{
		std::size_t first = 0;
		for (std::size_t m = 0; m < model.materials.size(); ++m)
		{
			const std::size_t cnt = static_cast<std::size_t>(model.materials[m].indexCount) / 3;
			for (std::size_t t = first; t < first + cnt && t < nTri; ++t)
				matOf[t] = static_cast<int>(m);
			first += cnt;
		}
	}
	// share of a vertex's weight on a bone set
	auto onBones = [&](const std::set<int>& bones, std::vector<char>& out) {
		out.assign(model.vertices.size(), 0);
		for (std::size_t v = 0; v < model.vertices.size(); ++v)
		{
			const PmxVertex& pv = model.vertices[v];
			float on = 0.0f, sum = 0.0f;
			for (int k = 0; k < 4; ++k)
				if (pv.bones[k] >= 0 && pv.weights[k] > 0.0f)
				{
					sum += pv.weights[k];
					if (bones.count(pv.bones[k]))
						on += pv.weights[k];
				}
			out[v] = sum > 0.0f && on >= 0.5f * sum;
		}
	};
	auto allOn = [&](const std::vector<char>& on, std::size_t t) {
		return on[model.indices[3 * t]] && on[model.indices[3 * t + 1]] && on[model.indices[3 * t + 2]];
	};
	auto skipped = [&](std::size_t t) {
		return region[t] >= 0 || extra[t] >= 0 || matOf[t] < 0 || (static_cast<std::size_t>(matOf[t]) < skipMaterial.size() && skipMaterial[matOf[t]]);
	};
	std::vector<char> on;
	for (std::size_t s = 0; s < plan.sheets.size(); ++s)
	{
		const PhysSheet& sh = plan.sheets[s];
		if (!sh.enabled || sh.system != "vcloth")
			continue;
		std::set<int> sheetMats;
		for (std::size_t t = 0; t < nTri; ++t)
			if (region[t] == static_cast<int>(s) && matOf[t] >= 0)
				sheetMats.insert(matOf[t]);
		if (sheetMats.empty())
			continue;
		std::set<int> owned;
		for (const PhysRope& r : plan.ropes)
		{
			if (!r.enabled || r.pmxBones.empty())
				continue;
			const std::set<int> bones(r.pmxBones.begin(), r.pmxBones.end());
			onBones(bones, on);
			std::size_t carried = 0, inSheet = 0;
			for (std::size_t t = 0; t < nTri; ++t)
				if (!skipped(t) && allOn(on, t))
				{
					++carried;
					inSheet += sheetMats.count(matOf[t]);
				}
			if (carried > 0 && static_cast<float>(inSheet) >= kSheetRopeShare * static_cast<float>(carried))
				owned.insert(bones.begin(), bones.end());
		}
		if (owned.empty())
			continue;
		onBones(owned, on);
		for (std::size_t t = 0; t < nTri; ++t)
			if (!skipped(t) && allOn(on, t))
				extra[t] = static_cast<int>(s);
	}
	return extra;
}

// =====================================================================================================================
// jiggle bones
// =====================================================================================================================

void FinalizePendulums(PhysicsPlan& plan, IConvertListener* listener)
{
	// The chains a tree's pendulums hang on: a side branch's root joint hangs from a body of another chain (its anchor).
	const std::size_t n = plan.ropes.size();
	std::vector<std::pair<int, int>> parent(n, { -1, -1 });   // (chain, segment) the chain's root hangs from
	for (std::size_t i = 0; i < n; ++i)
	{
		const PhysRope& r = plan.ropes[i];
		if (!r.hangsFromChain || r.anchorBody < 0)
			continue;
		for (std::size_t j = 0; j < n && parent[i].first < 0; ++j)
			for (std::size_t q = 0; q < plan.ropes[j].pmxBodies.size(); ++q)
				if (j != i && plan.ropes[j].pmxBodies[q] == r.anchorBody)
				{
					parent[i] = { static_cast<int>(j), static_cast<int>(q) };
					break;
				}
	}
	auto isPend = [&](std::size_t i) { return plan.ropes[i].enabled && plan.ropes[i].system == "pendulum"; };
	auto stages = [&](std::size_t i, std::size_t upTo) {   // pendulums of chain i on segments 0..upTo
		const PhysRope& r = plan.ropes[i];
		int c = 0;
		for (std::size_t k = 0; k <= upTo && k < r.pendulumAttrs.size(); ++k)
			c += r.pendulumAttrs[k].empty() ? 0 : 1;
		return c;
	};
	// stage count from the top of the pendulum structure down to (chain i, segment k); top chain of each chain
	std::function<int(std::size_t, std::size_t, int)> depth = [&](std::size_t i, std::size_t k, int guard) -> int {
		int d = isPend(i) ? stages(i, k) : 0;
		const std::pair<int, int> p = parent[i];
		if (p.first >= 0 && guard < 64 && isPend(static_cast<std::size_t>(p.first)))
			d += depth(static_cast<std::size_t>(p.first), static_cast<std::size_t>(p.second), guard + 1);
		return d;
	};
	auto top = [&](std::size_t i) {
		std::size_t t = i;
		for (int guard = 0; guard < 64 && parent[t].first >= 0 && isPend(static_cast<std::size_t>(parent[t].first)); ++guard)
			t = static_cast<std::size_t>(parent[t].first);
		return t;
	};
	std::map<std::size_t, int> deepest;
	for (std::size_t i = 0; i < n; ++i)
		if (isPend(i) && !plan.ropes[i].pendulumAttrs.empty())
		{
			int& d = deepest[top(i)];
			d = std::max(d, depth(i, plan.ropes[i].pendulumAttrs.size() - 1, 0));
		}
	int reaimed = 0, dropped = 0, floored = 0, deepTrees = 0;
	for (const auto& kv : deepest)
		deepTrees += kv.second > kDeepPendulumPath ? 1 : 0;
	for (std::size_t i = 0; i < n; ++i)
	{
		PhysRope& r = plan.ropes[i];
		r.pendulumDamping.assign(r.pendulumAttrs.size(), 0.0f);
		if (!isPend(i))
			continue;
		const bool deep = deepest[top(i)] > kDeepPendulumPath;
		for (std::size_t k = 0; k < r.pendulumAttrs.size() && k + 1 < r.segPoints.size(); ++k)
		{
			if (r.pendulumAttrs[k].empty())
			{
				++dropped;
				continue;
			}
			const bool balanced = k < r.pendulumRod.size() && r.pendulumRod[k] > 0.0f;
			reaimed += balanced ? 1 : 0;
			if (!deep)
				continue;
			// a stage driven at its resonance passes its pivot's motion on with gain omega / c: c >= omega
			const float rod = balanced ? r.pendulumRod[k] : (r.segPoints[k + 1] - r.segPoints[k]).Length();
			const float floorDamping = std::sqrt(std::max(0.0f, r.params.gravity) / std::max(1e-3f, rod));
			if (floorDamping > r.params.simDamping)
			{
				r.pendulumDamping[k] = floorDamping;
				++floored;
			}
		}
	}
	if (reaimed || dropped)
		Diag(listener, Severity::Info, "MMD-PHYS-BALANCE", std::to_string(reaimed) + " pendulums re-aimed at the centre of mass of their counterweighted subtree "
		     "(compound pendulum), " + std::to_string(dropped) + " without a lever follow their parent (no pendulum)");
	if (floored)
		Diag(listener, Severity::Info, "MMD-PHYS-BALANCE", std::to_string(floored) + " pendulums on " + std::to_string(deepTrees) + " pendulum tree(s) deeper than " +
		     std::to_string(kDeepPendulumPath) + " stages got the damping floor sqrt(g / L) (no stage amplifies its pivot)");
}

void FinalizeJiggle(PhysicsPlan& plan, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space, IConvertListener* listener)
{
	PhysJiggle& jg = plan.jiggle;
	jg.bones.clear();
	jg.skipped.clear();
	const int nBones = static_cast<int>(model.bones.size());
	auto jointName = [&](int b) -> std::string {
		const int ji = natural.pmxBoneToJoint[static_cast<std::size_t>(b)];
		return ji >= 0 ? natural.joints[static_cast<std::size_t>(ji)].name : std::string();
	};
	// candidates: the parameter file's Bones (PMX or CE names), else the breast convention names (Naming.cpp: 胸 / 乳 -> Breast)
	std::vector<std::pair<int, std::string>> cand;
	if (!jg.bonesOverride.empty())
	{
		for (const std::string& n : jg.bonesOverride)
		{
			int found = -1;
			for (int b = 0; b < nBones && found < 0; ++b)
				if (model.bones[static_cast<std::size_t>(b)].name == n || jointName(b) == n)
					found = b;
			if (found < 0)
				Diag(listener, Severity::Warning, "MMD-PHYS-JIGGLE", "jiggle bone '" + n + "' (parameter file) does not exist in the model; ignored");
			else
				cand.emplace_back(found, "parameter file");
		}
	}
	else
	{
		for (int b = 0; b < nBones; ++b)
		{
			const std::string n = jointName(b);
			if (n == "Breast_L" || n == "Breast_R" || n == "Breast")
				cand.emplace_back(b, "convention");
		}
	}
	if (!jg.enabled || jg.system == "off" || jg.system == "animated")
		return;
	// bones another system moves (an enabled rope, a row / grid sheet): that system wins
	std::set<int> moved;
	for (const PhysRope& r : plan.ropes)
		if (r.enabled)
			moved.insert(r.pmxBones.begin(), r.pmxBones.end());
	for (const PhysSheet& sh : plan.sheets)
		if (sh.enabled && sh.system != "animated")
			moved.insert(sh.pmxBones.begin(), sh.pmxBones.end());
	for (const auto& c : cand)
	{
		const int      b = c.first;
		const PmxBone& pb = model.bones[static_cast<std::size_t>(b)];
		const std::string pmxName = pb.name;
		if (moved.count(b))
		{
			jg.skipped.push_back(pmxName + ": moved by a rope or sheet (that system wins)");
			continue;
		}
		if (std::any_of(jg.bones.begin(), jg.bones.end(), [&](const JiggleBone& x) { return x.pmxBone == b; }))
			continue;
		int     weighted = 0;
		Vec3    centroid;
		float   wsum = 0.0f;
		for (const PmxVertex& v : model.vertices)
		{
			float w = 0.0f;
			for (int k = 0; k < 4; ++k)
				if (v.bones[k] == b)
					w += v.weightType == PmxWeightType::BDEF1 ? (k == 0 ? 1.0f : 0.0f) : v.weights[k];
			if (w <= 0.0f)
				continue;
			++weighted;
			if (w >= 0.5f)
				centroid = centroid + v.position * w, wsum += w;
		}
		if (weighted == 0)
		{
			jg.skipped.push_back(pmxName + ": no skin weight (moving it would show nothing)");
			continue;
		}
		Vec3 tail = (pb.flags & PMX_BONE_TAIL_IS_BONE) && pb.tailBone >= 0 && pb.tailBone < nBones ? model.bones[static_cast<std::size_t>(pb.tailBone)].position
		                                                                                         : pb.position + pb.tailOffset;
		if ((tail - pb.position).Length() < 1e-4f && wsum > 0.0f)
			tail = centroid * (1.0f / wsum); // no tail: the centre of the mass it moves
		JiggleBone jb;
		jb.pmxBone = b;
		jb.joint = jointName(b);
		jb.pivot = space.Position(pb.position);
		jb.rod = space.Position(tail) - jb.pivot;
		jb.weightedVertices = weighted;
		jb.trigger = c.second;
		if (jb.rod.Length() < 1e-3f)
		{
			jg.skipped.push_back(pmxName + ": no rest axis (no tail and no weighted mass off the joint)");
			continue;
		}
		// swing plane: vertical, through the rod (the hinge keeps the bob out of sideways swings in fast turns)
		Vec3 hn = jb.rod.Cross(Vec3(0, 0, 1));
		jb.hingeNormal = hn.Length() > 1e-4f ? hn.Normalized() : Vec3(1, 0, 0);
		jg.bones.push_back(jb);
	}
	// a bone the parameter file asked for and that is not simulated is worth a warning; a convention match is only reported
	for (const std::string& s : jg.skipped)
		Diag(listener, jg.bonesOverride.empty() ? Severity::Info : Severity::Warning, "MMD-PHYS-JIGGLE", "jiggle: " + s);
}

} // namespace mmd
