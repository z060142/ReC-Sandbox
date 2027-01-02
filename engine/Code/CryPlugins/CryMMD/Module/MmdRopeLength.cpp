#include "StdAfx.h"
#include "MmdRopeLength.h"

namespace CryMMD
{

CRYREGISTER_CLASS(CMmdRopeLength)

bool CMmdRopeLength::Execute(const SAnimationPoseModifierParams& params)
{
	// animation job, after PhysicsSync: the rope bones hold the rope points (SkeletonPhysics_Jobs.cpp Job_Physics_SynchronizeFromAux)
	IAnimationPoseData* pPose = params.pPoseData;
	if (!pPose || !params.pCharacterInstance)
		return false;
	const IDefaultSkeleton& skel = params.GetIDefaultSkeleton();
	const uint32            nJoints = pPose->GetJointCount();
	float                   rawMax = 0.0f;
	bool                    changed = false;
	for (const SChain& c : m_chains)
	{
		bool moved = false;
		if (m_correct && !c.joints.empty() && uint32(c.joints[0]) < nJoints)
		{
			const uint32 j = uint32(c.joints[0]);
			if ((pPose->GetJointRelativeP(j) - c.rootRel).len2() > 1e-12f)
			{
				pPose->SetJointRelativeP(j, c.rootRel);
				moved = true;
			}
		}
		for (size_t k = 1; k < c.joints.size(); ++k)
		{
			const uint32 j = uint32(c.joints[k]);
			if (j >= nJoints || c.rest[k] <= 1e-6f)
				continue;
			const Vec3  t = pPose->GetJointRelativeP(j);
			const float l = t.GetLength();
			rawMax = max(rawMax, l / c.rest[k]);
			if (!m_correct || l <= 1e-7f || fabs_tpl(l - c.rest[k]) <= 1e-5f * c.rest[k])
				continue;
			pPose->SetJointRelativeP(j, t * (c.rest[k] / l));
			moved = true;
		}
		if (!moved)
			continue;
		changed = true;
		for (const int32 j : c.subtree)
		{
			const int32 p = skel.GetJointParentIDByID(j);
			if (uint32(j) < nJoints && p >= 0 && uint32(p) < nJoints)
				pPose->SetJointAbsolute(uint32(j), pPose->GetJointAbsolute(uint32(p)) * pPose->GetJointRelative(uint32(j)));
		}
	}
	float prev = m_rawMax.load();
	while (rawMax > prev && !m_rawMax.compare_exchange_weak(prev, rawMax))
		;
	return changed;
}

} // namespace CryMMD
