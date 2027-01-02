// MMD skeleton update. The structure of UpdatePass, UpdateAppend, SolveIk, SolveIkCore, SolvePlane and
// DecomposeEulerNearest follows saba (benikabocha/saba, MIT; PMXModel.cpp, MMDNode.cpp,
// MMDIkSolver.cpp) closely - see NOTICE. Written for this project, in MMD space and double precision.
#include "MmdCore/Solver.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace mmd
{

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

double NormalizeAngle(double a)
{
	double r = std::fmod(a, kTwoPi);
	if (r < 0.0)
		r += kTwoPi;
	if (r >= kTwoPi)
		r -= kTwoPi;
	return r;
}

double DiffAngle(double a, double b)
{
	const double d = NormalizeAngle(a) - NormalizeAngle(b);
	if (d > kPi)
		return d - kTwoPi;
	if (d < -kPi)
		return d + kTwoPi;
	return d;
}

double SafeAsin(double v) { return std::asin(std::max(-1.0, std::min(1.0, v))); }

DVec3 ToD(const Vec3& v) { return DVec3(v.x, v.y, v.z); }

double Clamp(double v, double lo, double hi) { return std::min(std::max(v, lo), hi); }
} // namespace

DVec3 DecomposeEulerNearest(const DMat3& M, const DVec3& before)
{
	// saba indexes glm matrices m[col][row]; M.m[row][col] here. Angles satisfy M = Rz(z) Ry(y) Rx(x)
	// in the non-degenerate case (saba recomposes Rx Ry Rz; both orders agree for one-axis limits).
	DVec3        r;
	const double sy = -M.m[2][0];
	const double e = 1.0e-6;
	if ((1.0 - std::fabs(sy)) < e)
	{
		r.y = SafeAsin(sy);
		const double sx = std::sin(before.x);
		const double sz = std::sin(before.z);
		if (std::fabs(sx) < std::fabs(sz))
		{
			const double cx = std::cos(before.x);
			if (cx > 0.0)
			{
				r.x = 0.0;
				r.z = SafeAsin(-M.m[0][1]);
			}
			else
			{
				r.x = kPi;
				r.z = SafeAsin(M.m[0][1]);
			}
		}
		else
		{
			const double cz = std::cos(before.z);
			if (cz > 0.0)
			{
				r.z = 0.0;
				r.x = SafeAsin(-M.m[1][2]);
			}
			else
			{
				r.z = kPi;
				r.x = SafeAsin(M.m[1][2]);
			}
		}
	}
	else
	{
		r.x = std::atan2(M.m[2][1], M.m[2][2]);
		r.y = SafeAsin(-M.m[2][0]);
		r.z = std::atan2(M.m[1][0], M.m[0][0]);
	}
	const DVec3 tests[] = {
		{ r.x + kPi, kPi - r.y, r.z + kPi },  { r.x + kPi, kPi - r.y, r.z - kPi },
		{ r.x + kPi, -kPi - r.y, r.z + kPi }, { r.x + kPi, -kPi - r.y, r.z - kPi },
		{ r.x - kPi, kPi - r.y, r.z + kPi },  { r.x - kPi, kPi - r.y, r.z - kPi },
		{ r.x - kPi, -kPi - r.y, r.z + kPi }, { r.x - kPi, -kPi - r.y, r.z - kPi },
	};
	double minErr = std::fabs(DiffAngle(r.x, before.x)) + std::fabs(DiffAngle(r.y, before.y)) + std::fabs(DiffAngle(r.z, before.z));
	for (const DVec3& t : tests)
	{
		const double err = std::fabs(DiffAngle(t.x, before.x)) + std::fabs(DiffAngle(t.y, before.y)) + std::fabs(DiffAngle(t.z, before.z));
		if (err < minErr)
		{
			minErr = err;
			r = t;
		}
	}
	return r;
}

void BindFollowPhysics::Apply(MmdSkeletonSolver& solver, double)
{
	const MmdRig& rig = solver.Rig();
	for (std::size_t b = 0; b < rig.bones.size(); ++b)
		if (rig.bones[b].PhysicsDriven())
			solver.SetLocal(static_cast<int>(b), RigidTransform(DQuat(), solver.BindOffset(static_cast<int>(b))));
	solver.UpdateGlobalsFromRoots();
}

MmdSkeletonSolver::MmdSkeletonSolver(const MmdRig& rig) : m_rig(rig)
{
	const std::size_t n = m_rig.bones.size();
	m_children.assign(n, {});
	m_bindOffset.resize(n);
	for (std::size_t i = 0; i < n; ++i)
	{
		const RigBone& b = m_rig.bones[i];
		if (b.parent >= 0)
		{
			m_children[static_cast<std::size_t>(b.parent)].push_back(static_cast<int>(i));
			m_bindOffset[i] = ToD(b.position) - ToD(m_rig.bones[static_cast<std::size_t>(b.parent)].position);
		}
		else
		{
			m_roots.push_back(static_cast<int>(i));
			m_bindOffset[i] = ToD(b.position);
		}
	}
	m_sorted.resize(n);
	for (std::size_t i = 0; i < n; ++i)
		m_sorted[i] = static_cast<int>(i);
	std::stable_sort(m_sorted.begin(), m_sorted.end(), [&](int a, int c) { return m_rig.bones[static_cast<std::size_t>(a)].layer < m_rig.bones[static_cast<std::size_t>(c)].layer; });

	m_isIkLink.assign(n, 0);
	m_ikSolverOf.assign(n, -1);
	for (std::size_t i = 0; i < n; ++i)
	{
		const RigBone& b = m_rig.bones[i];
		if (!b.IsIk())
			continue;
		IkSolver s;
		s.ikBone = static_cast<int>(i);
		s.target = b.ikTarget;
		s.iterations = b.ikLoopCount;
		s.limitAngle = b.ikLimitAngle;
		for (const RigIkLink& l : b.ikLinks)
		{
			Chain c;
			c.bone = l.bone;
			c.axisLimit = l.hasLimits;
			if (l.hasLimits)
			{
				// Native MMD space: limits as stored (saba negates and swaps them because it mirrors z).
				c.limitMin = ToD(l.lower);
				c.limitMax = ToD(l.upper);
			}
			s.chains.push_back(c);
			m_isIkLink[static_cast<std::size_t>(l.bone)] = 1;
		}
		m_ikSolverOf[i] = static_cast<int>(m_ik.size());
		m_ik.push_back(s);
	}
	m_ikInfo.resize(m_ik.size());

	m_translate.assign(n, DVec3());
	m_rotate.assign(n, DQuat());
	m_animTranslate.assign(n, DVec3());
	m_animRotate.assign(n, DQuat());
	m_ikRotate.assign(n, DQuat());
	m_appendTranslate.assign(n, DVec3());
	m_appendRotate.assign(n, DQuat());
	m_local.assign(n, RigidTransform());
	m_global.assign(n, RigidTransform());
	m_ikEnabled.assign(n, 1);
	m_morphWeight.assign(m_rig.morphs.size(), 0.0);
}

void MmdSkeletonSolver::UpdateLocal(int b)
{
	const std::size_t i = static_cast<std::size_t>(b);
	const RigBone&    rb = m_rig.bones[i];
	DVec3             t = m_animTranslate[i] + m_translate[i];
	if (rb.AppendTranslate())
		t += m_appendTranslate[i];
	DQuat r = AnimateRotate(b);
	if (m_isIkLink[i])
		r = m_ikRotate[i] * r;
	if (rb.AppendRotate())
		r = r * m_appendRotate[i];
	m_local[i] = RigidTransform(r.Normalized(), t);
}

void MmdSkeletonSolver::UpdateGlobal(int b)
{
	// Iterative depth-first walk: this bone, then every descendant (parents before children).
	m_stack.clear();
	m_stack.push_back(b);
	while (!m_stack.empty())
	{
		const int         c = m_stack.back();
		const std::size_t i = static_cast<std::size_t>(c);
		m_stack.pop_back();
		const int p = m_rig.bones[i].parent;
		m_global[i] = p >= 0 ? m_global[static_cast<std::size_t>(p)] * m_local[i] : m_local[i];
		for (int ch : m_children[i])
			m_stack.push_back(ch);
	}
}

void MmdSkeletonSolver::UpdateGlobalsFromRoots()
{
	for (int r : m_roots)
		UpdateGlobal(r);
}

void MmdSkeletonSolver::UpdateAppend(int b)
{
	const std::size_t i = static_cast<std::size_t>(b);
	const RigBone&    rb = m_rig.bones[i];
	const int         src = rb.appendParent;
	const std::size_t s = static_cast<std::size_t>(src);
	const RigBone&    sb = m_rig.bones[s];
	const bool        srcHasAppend = (sb.AppendRotate() || sb.AppendTranslate()) && sb.appendParent >= 0;
	if (rb.AppendRotate())
	{
		DQuat ar;
		if (rb.AppendLocal())
			ar = AnimateRotate(src);
		else if (srcHasAppend)
			ar = m_appendRotate[s]; // only the appended part is handed down
		else
			ar = AnimateRotate(src);
		if (m_isIkLink[s])
			ar = m_ikRotate[s] * ar;
		m_appendRotate[i] = Slerp(DQuat(), ar.Normalized(), rb.appendRatio);
	}
	if (rb.AppendTranslate())
	{
		// decision 5: the source's animation translation (plus any bone-morph offset) times ratio.
		const DVec3 srcDelta = m_animTranslate[s] + (m_translate[s] - m_bindOffset[s]);
		DVec3       at;
		if (rb.AppendLocal())
			at = srcDelta;
		else if (srcHasAppend)
			at = m_appendTranslate[s];
		else
			at = srcDelta;
		m_appendTranslate[i] = at * static_cast<double>(rb.appendRatio);
	}
	UpdateLocal(b);
}

int FlipMorphChild(double w, int childCount)
{
	if (!(w > 0.0) || childCount <= 0)
		return -1;
	const int i = static_cast<int>(std::floor(static_cast<double>(childCount + 1) * w)) - 1;
	return std::clamp(i, 0, childCount - 1);
}

void MmdSkeletonSolver::ApplyMorph(int m, double w, int depth)
{
	if (m < 0 || m >= static_cast<int>(m_rig.morphs.size()) || depth > 16)
		return;
	const RigMorph& rm = m_rig.morphs[static_cast<std::size_t>(m)];
	m_morphWeight[static_cast<std::size_t>(m)] += w;
	if (w == 0.0)
		return;
	switch (rm.type)
	{
	case PmxMorphType::Group:
		for (const RigGroupOffset& g : rm.groupOffsets)
			if (g.morph >= 0)
				ApplyMorph(g.morph, static_cast<double>(g.weight) * w, depth + 1);
		break;
	case PmxMorphType::Flip:
	{
		// one child, chosen by the weight; it gets its listed weight (not scaled by w)
		const int c = FlipMorphChild(w, static_cast<int>(rm.groupOffsets.size()));
		if (c >= 0 && rm.groupOffsets[static_cast<std::size_t>(c)].morph >= 0)
			ApplyMorph(rm.groupOffsets[static_cast<std::size_t>(c)].morph, static_cast<double>(rm.groupOffsets[static_cast<std::size_t>(c)].weight), depth + 1);
		break;
	}
	case PmxMorphType::Bone:
		for (const RigBoneOffset& o : rm.boneOffsets)
		{
			if (o.bone < 0)
				continue;
			const std::size_t bi = static_cast<std::size_t>(o.bone);
			m_translate[bi] += ToD(o.translation) * w;
			const DQuat q = DQuat(o.rotation.x, o.rotation.y, o.rotation.z, o.rotation.w).Normalized();
			m_rotate[bi] = Slerp(m_rotate[bi], q, w);
		}
		break;
	default:
		break; // vertex / UV / material / impulse morphs do not move bones
	}
}

void MmdSkeletonSolver::Solve(const PoseInput& in, IPhysicsStage* physics, double frame)
{
	const std::size_t n = m_rig.bones.size();
	// Begin: initial TRS, IK rotation and append state reset (saba BeginUpdateTransform).
	for (std::size_t i = 0; i < n; ++i)
	{
		m_translate[i] = m_bindOffset[i];
		m_rotate[i] = DQuat();
		m_ikRotate[i] = DQuat();
		m_appendTranslate[i] = DVec3();
		m_appendRotate[i] = DQuat();
		const bool hasInput = i < in.boneTranslation.size() && i < in.boneRotation.size();
		// decision 7: physics-driven bones ignore their keys.
		if (hasInput && !m_rig.bones[i].PhysicsDriven())
		{
			m_animTranslate[i] = in.boneTranslation[i];
			m_animRotate[i] = in.boneRotation[i].Normalized();
		}
		else
		{
			m_animTranslate[i] = DVec3();
			m_animRotate[i] = DQuat();
		}
		m_ikEnabled[i] = i < in.ikEnabled.size() ? in.ikEnabled[i] : 1;
	}
	std::fill(m_morphWeight.begin(), m_morphWeight.end(), 0.0);
	for (std::size_t m = 0; m < m_rig.morphs.size() && m < in.morphWeight.size(); ++m)
		ApplyMorph(static_cast<int>(m), in.morphWeight[m], 0);

	UpdatePass(false);
	BindFollowPhysics bindFollow;
	(physics ? physics : &bindFollow)->Apply(*this, frame);
	UpdatePass(true);
}

void MmdSkeletonSolver::UpdatePass(bool afterPhysics)
{
	auto inPass = [&](int b) { return m_rig.bones[static_cast<std::size_t>(b)].AfterPhysics() == afterPhysics; };
	for (int b : m_sorted)
		if (inPass(b))
			UpdateLocal(b);
	for (int b : m_sorted)
		if (inPass(b) && m_rig.bones[static_cast<std::size_t>(b)].parent < 0)
			UpdateGlobal(b);
	for (int b : m_sorted)
	{
		if (!inPass(b))
			continue;
		const RigBone& rb = m_rig.bones[static_cast<std::size_t>(b)];
		if ((rb.AppendRotate() || rb.AppendTranslate()) && rb.appendParent >= 0)
		{
			UpdateAppend(b);
			UpdateGlobal(b);
		}
		const int ik = m_ikSolverOf[static_cast<std::size_t>(b)];
		if (ik >= 0)
		{
			SolveIk(m_ik[static_cast<std::size_t>(ik)], m_ikInfo[static_cast<std::size_t>(ik)]);
			UpdateGlobal(b);
		}
	}
	for (int b : m_sorted)
		if (inPass(b) && m_rig.bones[static_cast<std::size_t>(b)].parent < 0)
			UpdateGlobal(b);
}

void MmdSkeletonSolver::SolveIk(IkSolver& ik, IkSolveInfo& info)
{
	info.ikBone = ik.ikBone;
	info.enabled = m_ikEnabled[static_cast<std::size_t>(ik.ikBone)] != 0;
	info.iterations = 0;
	info.distance = 0.0;
	if (!info.enabled || ik.target < 0)
		return;
	for (Chain& c : ik.chains)
	{
		c.prevAngle = DVec3();
		m_ikRotate[static_cast<std::size_t>(c.bone)] = DQuat();
		c.planeModeAngle = 0.0;
		UpdateLocal(c.bone);
		UpdateGlobal(c.bone);
	}
	const std::size_t tgt = static_cast<std::size_t>(ik.target), ikb = static_cast<std::size_t>(ik.ikBone);
	double            maxDist = std::numeric_limits<double>::max();
	for (int i = 0; i < ik.iterations; ++i)
	{
		SolveIkCore(ik, i);
		++info.iterations;
		const double dist = (m_global[tgt].t - m_global[ikb].t).Length();
		if (dist < maxDist)
		{
			maxDist = dist;
			for (Chain& c : ik.chains)
				c.saveIkRot = m_ikRotate[static_cast<std::size_t>(c.bone)];
		}
		else
		{
			for (Chain& c : ik.chains)
			{
				m_ikRotate[static_cast<std::size_t>(c.bone)] = c.saveIkRot;
				UpdateLocal(c.bone);
				UpdateGlobal(c.bone);
			}
			break;
		}
	}
	info.distance = (m_global[tgt].t - m_global[ikb].t).Length();
}

void MmdSkeletonSolver::SolveIkCore(IkSolver& ik, int iteration)
{
	const DVec3 ikPos = m_global[static_cast<std::size_t>(ik.ikBone)].t;
	for (std::size_t ci = 0; ci < ik.chains.size(); ++ci)
	{
		Chain& c = ik.chains[ci];
		if (c.bone == ik.target)
			continue; // the target vector would be zero
		if (c.axisLimit)
		{
			// One-axis limited links use the plane solver (saba's knee handling; its test, verbatim:
			// one axis has a non-zero bound, each other axis has a zero bound).
			const DVec3& mn = c.limitMin;
			const DVec3& mx = c.limitMax;
			if ((mn.x != 0 || mx.x != 0) && (mn.y == 0 || mx.y == 0) && (mn.z == 0 || mx.z == 0))
			{
				SolvePlane(ik, iteration, ci, 0);
				continue;
			}
			if ((mn.y != 0 || mx.y != 0) && (mn.x == 0 || mx.x == 0) && (mn.z == 0 || mx.z == 0))
			{
				SolvePlane(ik, iteration, ci, 1);
				continue;
			}
			if ((mn.z != 0 || mx.z != 0) && (mn.x == 0 || mx.x == 0) && (mn.y == 0 || mx.y == 0))
			{
				SolvePlane(ik, iteration, ci, 2);
				continue;
			}
		}
		const std::size_t    cb = static_cast<std::size_t>(c.bone);
		const DVec3          targetPos = m_global[static_cast<std::size_t>(ik.target)].t;
		const RigidTransform inv = m_global[cb].Inverse();
		const DVec3          chainIkPos = inv.TransformPoint(ikPos);
		const DVec3          chainTargetPos = inv.TransformPoint(targetPos);
		if (chainIkPos.Length() == 0.0 || chainTargetPos.Length() == 0.0)
			continue; // degenerate (saba would produce NaN)
		const DVec3 chainIkVec = chainIkPos.Normalized();
		const DVec3 chainTargetVec = chainTargetPos.Normalized();
		const double dot = Clamp(chainTargetVec.Dot(chainIkVec), -1.0, 1.0);
		double       angle = std::acos(dot);
		if (angle * (180.0 / kPi) < 1.0e-3)
			continue;
		angle = Clamp(angle, -ik.limitAngle, ik.limitAngle);
		const DVec3 cross = chainTargetVec.Cross(chainIkVec);
		if (cross.Length() == 0.0)
			continue; // opposite vectors: no defined axis
		const DQuat rot = DQuat::AngleAxis(angle, cross);
		DQuat       chainRot = m_ikRotate[cb] * AnimateRotate(c.bone) * rot;
		if (c.axisLimit)
		{
			const DVec3 rotXYZ = DecomposeEulerNearest(DMat3::FromQuat(chainRot.Normalized()), c.prevAngle);
			DVec3       clampXYZ(Clamp(rotXYZ.x, c.limitMin.x, c.limitMax.x), Clamp(rotXYZ.y, c.limitMin.y, c.limitMax.y),
			                     Clamp(rotXYZ.z, c.limitMin.z, c.limitMax.z));
			clampXYZ = DVec3(Clamp(clampXYZ.x - c.prevAngle.x, -ik.limitAngle, ik.limitAngle) + c.prevAngle.x,
			                 Clamp(clampXYZ.y - c.prevAngle.y, -ik.limitAngle, ik.limitAngle) + c.prevAngle.y,
			                 Clamp(clampXYZ.z - c.prevAngle.z, -ik.limitAngle, ik.limitAngle) + c.prevAngle.z);
			// saba recomposes glm::rotate(glm::rotate(glm::rotate(I, x, X), y, Y), z, Z) = Rx * Ry * Rz.
			chainRot = DQuat::AngleAxis(clampXYZ.x, DVec3(1, 0, 0)) * DQuat::AngleAxis(clampXYZ.y, DVec3(0, 1, 0)) * DQuat::AngleAxis(clampXYZ.z, DVec3(0, 0, 1));
			c.prevAngle = clampXYZ;
		}
		m_ikRotate[cb] = (chainRot * AnimateRotate(c.bone).Inverse()).Normalized();
		UpdateLocal(c.bone);
		UpdateGlobal(c.bone);
	}
}

void MmdSkeletonSolver::SolvePlane(IkSolver& ik, int iteration, std::size_t chainIdx, int axis)
{
	const DVec3 rotateAxis(axis == 0 ? 1.0 : 0.0, axis == 1 ? 1.0 : 0.0, axis == 2 ? 1.0 : 0.0);
	Chain&            c = ik.chains[chainIdx];
	const std::size_t cb = static_cast<std::size_t>(c.bone);
	const DVec3       ikPos = m_global[static_cast<std::size_t>(ik.ikBone)].t;
	const DVec3       targetPos = m_global[static_cast<std::size_t>(ik.target)].t;
	const RigidTransform inv = m_global[cb].Inverse();
	const DVec3       chainIkPos = inv.TransformPoint(ikPos);
	const DVec3       chainTargetPos = inv.TransformPoint(targetPos);
	if (chainIkPos.Length() == 0.0 || chainTargetPos.Length() == 0.0)
		return;
	const DVec3  chainIkVec = chainIkPos.Normalized();
	const DVec3  chainTargetVec = chainTargetPos.Normalized();
	const double dot = Clamp(chainTargetVec.Dot(chainIkVec), -1.0, 1.0);
	double       angle = std::acos(dot);
	angle = Clamp(angle, -ik.limitAngle, ik.limitAngle);

	const DVec3  targetVec1 = DQuat::AngleAxis(angle, rotateAxis).Rotate(chainTargetVec);
	const double dot1 = targetVec1.Dot(chainIkVec);
	const DVec3  targetVec2 = DQuat::AngleAxis(-angle, rotateAxis).Rotate(chainTargetVec);
	const double dot2 = targetVec2.Dot(chainIkVec);

	double newAngle = c.planeModeAngle;
	if (dot1 > dot2)
		newAngle += angle;
	else
		newAngle -= angle;
	const double lo = c.limitMin[axis], hi = c.limitMax[axis];
	if (iteration == 0)
	{
		if (newAngle < lo || newAngle > hi)
		{
			if (-newAngle > lo && -newAngle < hi)
				newAngle *= -1.0;
			else
			{
				const double halfRad = (lo + hi) * 0.5;
				if (std::fabs(halfRad - newAngle) > std::fabs(halfRad + newAngle))
					newAngle *= -1.0;
			}
		}
	}
	newAngle = Clamp(newAngle, lo, hi);
	c.planeModeAngle = newAngle;
	m_ikRotate[cb] = (DQuat::AngleAxis(newAngle, rotateAxis) * AnimateRotate(c.bone).Inverse()).Normalized();
	UpdateLocal(c.bone);
	UpdateGlobal(c.bone);
}

} // namespace mmd
