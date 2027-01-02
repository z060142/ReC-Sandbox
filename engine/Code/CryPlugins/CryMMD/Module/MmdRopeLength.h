// CryMMD runtime plugin - keeps the drawn rope bones at their rest length.
//
// The CryPhysics ropes of an MMD character drive their bones in CSkeletonPhysics::Job_Physics_SynchronizeFromAux: each rope bone
// gets the segment direction as its rotation and the rope point as its position (SkeletonPhysics_Jobs.cpp). A stretched rope
// therefore shows as stretched bones. Where CMmdCharSim steps the ropes itself (edit viewport, sys_physics 0) its post-stabilisation
// keeps every segment at its length; where the world steps them (game mode, launcher, physics thread) nothing does, and single
// frames reached 3.3x a segment's length.
//
// CMmdRopeLength is a layer -1 pose modifier: it runs right after PhysicsSync (SkeletonAnim_Commands.cpp:328-341) and scales the
// parent-space translation of every rope bone after the first back to its bind length, keeping the direction physics gave it, then
// recomputes the absolute pose of the rope chains' subtrees. The first rope bone gets its bind offset from its parent: it hangs from
// the tied part, and a rope point 0 read before a queued reset reached the rope left the clock 14 cm off its belt for the frame after
// the loop. Rotations are untouched, so the motion is the rope's own. This is the
// usual "rotation-only" read-back of simulated bones (bone lengths from the skeleton, rotations from the simulation) - the bones
// keep their length however the simulation state looks. The simulation state itself is not changed.
//
// The modifier also records the largest length ratio it saw before its correction (the stretch the old path would have drawn) for
// mmd_RopeStretchLog.
#pragma once

#include <CryAnimation/IAnimationPoseModifier.h>
#include <CryExtension/ClassWeaver.h>

#include <atomic>
#include <vector>

namespace CryMMD
{

class CMmdRopeLength final : public IAnimationPoseModifier
{
public:
	CRYINTERFACE_BEGIN()
	CRYINTERFACE_ADD(IAnimationPoseModifier)
	CRYINTERFACE_END()

	CRYGENERATE_CLASS_GUID(CMmdRopeLength, "AnimationPoseModifier_CryMMD_RopeLength", "a3d61c47-2e95-4f0b-8b7a-6c41e2f90d58"_cry_guid);

	struct SChain
	{
		std::vector<int32> joints;    //!< the rope's bones, root first (nSeg + 1)
		std::vector<float> rest;      //!< bind length of joints[k] from joints[k - 1] (rest[0] unused)
		Vec3               rootRel;   //!< bind offset of joints[0] from its parent
		std::vector<int32> subtree;   //!< joints[0] and every joint below it, parents first (absolute pose recomputed from it)
	};

	CMmdRopeLength() = default;
	virtual ~CMmdRopeLength() {}

	//! Main thread, no character update in flight (the job reads the chains).
	void SetChains(std::vector<SChain>&& chains) { m_chains = std::move(chains); }
	bool HasChains() const                       { return !m_chains.empty(); }
	const std::vector<SChain>& Chains() const    { return m_chains; }
	//! Largest length ratio before the correction since the last call (main thread, after FinishAnimationComputations).
	float TakeRawMax()                           { return m_rawMax.exchange(0.0f); }

	// IAnimationPoseModifier
	virtual bool Prepare(const SAnimationPoseModifierParams& params) override { return true; }
	virtual bool Execute(const SAnimationPoseModifierParams& params) override;
	virtual void Synchronize() override {}
	virtual void GetMemoryUsage(ICrySizer* pSizer) const override { pSizer->AddObject(this, sizeof(*this)); }

	//! Off: the ratio is still recorded, the pose is left as physics wrote it (comparison runs, cvar mmd_RopeKeepLength 0).
	bool m_correct = true;

private:
	std::vector<SChain> m_chains;
	std::atomic<float>  m_rawMax { 0.0f };
};

} // namespace CryMMD
