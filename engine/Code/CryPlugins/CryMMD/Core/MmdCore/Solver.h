// MmdCore - MMD skeleton update (append / IK / transform order), evaluated one frame at a time.
// Portions Copyright (c) 2016-2017 benikabocha (saba, MIT License), see NOTICE.
//
// The update reproduces MMD as implemented by saba (benikabocha/saba, MIT: PMXModel::UpdateNodeAnimation,
// PMXNode, MMDNode, MMDIkSolver); see NOTICE. Deliberate differences:
//   - everything runs natively in MMD space (saba mirrors z first; the maths is mirror-equivariant, and
//     IK link limits are used as stored in the PMX);
//   - append translation takes the source's animation translation (+ bone-morph offset) times ratio
//     (saba uses only the bone-morph offset);
//   - double precision.
//
// Order per frame (saba's MMDModel::UpdateAllAnimation): reset, morphs (bone / group), pass 1 on the
// bones without the after-physics flag, the physics stage, pass 2 on the after-physics bones. Inside a
// pass bones are visited in (transform layer, bone index) order: all locals, globals from the roots,
// then append and IK at each bone's place in that order, then globals from the roots again.
#pragma once

#include "Animation.h"
#include "PoseMath.h"
#include "Rig.h"

#include <cstdint>
#include <vector>

namespace mmd
{

class MmdSkeletonSolver;

//! The step between the two passes. Stage 2 uses BindFollowPhysics; replaces it with a
//! simulation that writes the local transforms of the physics-driven bones.
class IPhysicsStage
{
public:
	virtual ~IPhysicsStage() = default;
	//! Called after pass 1 with the solver's current state. Implementations set local transforms of
	//! the bones they drive (SetLocal) and must leave globals consistent (UpdateGlobalsFromRoots).
	virtual void Apply(MmdSkeletonSolver& solver, double frame) = 0;
	virtual const char* ModeName() const = 0;
};

//! rigid-body driven bones (mode 1 and 2) get no simulation and no animation; they stay at
//! their bind offset under their parent (identity local rotation).
class BindFollowPhysics : public IPhysicsStage
{
public:
	void        Apply(MmdSkeletonSolver& solver, double frame) override;
	const char* ModeName() const override { return "none"; }
};

struct IkSolveInfo
{
	int    ikBone = -1;
	bool   enabled = true;
	int    iterations = 0;  //!< iterations run (early exit when the distance stops improving)
	double distance = 0.0;  //!< final |target - IK bone| in MMD units
};

class MmdSkeletonSolver
{
public:
	explicit MmdSkeletonSolver(const MmdRig& rig);

	//! Solves one frame. physics == nullptr uses BindFollowPhysics.
	void Solve(const PoseInput& input, IPhysicsStage* physics = nullptr, double frame = 0.0);

	const MmdRig&                      Rig() const     { return m_rig; }
	const std::vector<RigidTransform>& Globals() const { return m_global; } //!< MMD space, PMX order
	const std::vector<RigidTransform>& Locals() const  { return m_local; }
	const std::vector<IkSolveInfo>&    IkInfo() const  { return m_ikInfo; }
	//! The bones in update order (layer, index), including both passes.
	const std::vector<int>&            UpdateOrder() const { return m_sorted; }
	//! Effective weight of every morph after group expansion (vertex morphs drive the CE pseudo-joints).
	const std::vector<double>&         MorphWeights() const { return m_morphWeight; }
	//! Bind offset of a bone relative to its parent (MMD units).
	const DVec3&                       BindOffset(int bone) const { return m_bindOffset[static_cast<std::size_t>(bone)]; }

	// --- for IPhysicsStage implementations
	void SetLocal(int bone, const RigidTransform& local) { m_local[static_cast<std::size_t>(bone)] = local; }
	void UpdateGlobalsFromRoots();

private:
	struct Chain
	{
		int   bone = -1;
		bool  axisLimit = false;
		DVec3 limitMin, limitMax;
		DVec3 prevAngle;
		DQuat saveIkRot;
		double planeModeAngle = 0.0;
	};
	struct IkSolver
	{
		int                ikBone = -1;
		int                target = -1;
		int                iterations = 0;
		double             limitAngle = 0.0;
		std::vector<Chain> chains;
	};

	void UpdatePass(bool afterPhysics);
	void UpdateLocal(int bone);
	void UpdateGlobal(int bone); //!< this bone and all descendants
	void UpdateAppend(int bone);
	DQuat AnimateRotate(int bone) const { return m_animRotate[static_cast<std::size_t>(bone)] * m_rotate[static_cast<std::size_t>(bone)]; }
	void SolveIk(IkSolver& ik, IkSolveInfo& info);
	void SolveIkCore(IkSolver& ik, int iteration);
	void SolvePlane(IkSolver& ik, int iteration, std::size_t chainIdx, int axis);
	void ApplyMorph(int morph, double weight, int depth);

	MmdRig                      m_rig;
	std::vector<int>            m_sorted;
	std::vector<std::vector<int>> m_children;
	std::vector<int>            m_roots;
	std::vector<DVec3>          m_bindOffset;
	std::vector<char>           m_isIkLink;   //!< saba's m_enableIK
	std::vector<int>            m_ikSolverOf; //!< bone -> index in m_ik or -1

	// per-frame state (saba names)
	std::vector<DVec3>          m_translate;      //!< bind offset + bone-morph translation
	std::vector<DQuat>          m_rotate;         //!< bone-morph rotation
	std::vector<DVec3>          m_animTranslate;
	std::vector<DQuat>          m_animRotate;
	std::vector<DQuat>          m_ikRotate;
	std::vector<DVec3>          m_appendTranslate;
	std::vector<DQuat>          m_appendRotate;
	std::vector<RigidTransform> m_local, m_global;
	std::vector<IkSolver>       m_ik;
	std::vector<IkSolveInfo>    m_ikInfo;
	std::vector<char>           m_ikEnabled;
	std::vector<double>         m_morphWeight;
	std::vector<int>            m_stack; //!< scratch for UpdateGlobal
};

//! the child a PMX 2.1 flip morph with childCount children applies at weight w: -1 for w <= 0, else
//! clamp(floor((childCount + 1) * w) - 1, 0, childCount - 1). Exposed for tests.
int FlipMorphChild(double w, int childCount);

//! MMD Euler decomposition used by the IK axis-limit path (saba MMDIkSolver.cpp Decompose): angles
//! (x, y, z) of m, choosing among equivalent solutions the one closest to "before". Exposed for tests.
DVec3 DecomposeEulerNearest(const DMat3& m, const DVec3& before);

} // namespace mmd
