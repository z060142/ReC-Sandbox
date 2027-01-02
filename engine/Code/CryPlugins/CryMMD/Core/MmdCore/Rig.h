// MmdCore - the parts of a PMX model the motion stage needs: MMD bones (hierarchy, transform order,
// append, IK, physics mode), morphs (names, types, group and bone offsets), and the CRYENGINE joint
// list the model conversion writes. Built from a parsed PMX (RigFromPmx) or from the conversion's sidecar
// <name>.mmd.json (RigFromSidecar); both give the same rig for the same model.
#pragma once

#include "Diagnostics.h"
#include "Math.h"
#include "Pmx.h"
#include "PoseMath.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

class JsonValue;

struct RigIkLink
{
	int  bone = -1;
	bool hasLimits = false;
	Vec3 lower, upper; //!< radians, MMD space as stored in the PMX
};

struct RigBone
{
	std::string            name;       //!< PMX local name (UTF-8), the name VMD tracks use
	int                    parent = -1;
	Vec3                   position;   //!< bind position, MMD space
	std::uint16_t          flags = 0;  //!< PmxBoneFlags
	int                    layer = 0;  //!< transform layer (変形階層)
	int                    appendParent = -1;
	float                  appendRatio = 0.0f;
	Vec3                   fixedAxis;
	int                    ikTarget = -1;
	int                    ikLoopCount = 0;
	float                  ikLimitAngle = 0.0f; //!< radians per iteration
	std::vector<RigIkLink> ikLinks;
	int                    physicsMode = -1; //!< -1 no rigid body; else the highest mode of the bodies on this bone

	bool IsIk() const           { return (flags & PMX_BONE_IK) != 0; }
	bool AfterPhysics() const   { return (flags & PMX_BONE_AFTER_PHYSICS) != 0; }
	bool Movable() const        { return (flags & PMX_BONE_MOVABLE) != 0; }
	bool AppendRotate() const   { return (flags & PMX_BONE_APPEND_ROTATE) != 0; }
	bool AppendTranslate() const { return (flags & PMX_BONE_APPEND_TRANSLATE) != 0; }
	bool AppendLocal() const    { return (flags & PMX_BONE_APPEND_LOCAL) != 0; }
	bool FixedAxis() const      { return (flags & PMX_BONE_FIXED_AXIS) != 0; }
	//! Driven by a dynamic rigid body (mode 1 physics, mode 2 physics + bone alignment).
	bool PhysicsDriven() const  { return physicsMode == 1 || physicsMode == 2; }
};

struct RigBoneOffset
{
	int  bone = -1;
	Vec3 translation;
	Quat rotation;
};

struct RigGroupOffset
{
	int   morph = -1;
	float weight = 0.0f;
};

struct RigMorph
{
	std::string                 name; //!< PMX local name (UTF-8)
	PmxMorphType                type = PmxMorphType::Vertex;
	std::vector<RigGroupOffset> groupOffsets; //!< Group (and Flip, listed but not evaluated)
	std::vector<RigBoneOffset>  boneOffsets;  //!< Bone
};

//! A joint of the stage-1 CRYENGINE skeleton.
struct RigJoint
{
	std::string   name;
	std::uint32_t controllerId = 0;
	int           parent = -1;  //!< joint index; -1 only for joint 0 (mmd_root)
	Vec3          cePosition;   //!< bind position, CE space, metres
	int           pmxBone = -1; //!< PMX bone, or -1
	int           pmxMorph = -1; //!< PMX morph for a morph pseudo-joint, or -1
	bool          synthetic = false; //!< physics joint (rope tip, extra collider, grid anchor): no controller, bind offset
	DQuat         ceRotation;        //!< bind rotation (CE model space); identity except oriented sheet joints
};

struct MmdRig
{
	std::vector<RigBone>  bones;
	std::vector<RigMorph> morphs;
	std::vector<RigJoint> joints;  //!< empty when built from a PMX without a skeleton
	float                 unitScale = 0.08f; //!< metres per MMD unit
	std::string           assetName;          //!< from the sidecar
	std::string           assetDir;           //!< from the sidecar
	std::string           sourceFile;         //!< PMX file name the sidecar was made from
	bool                  hasOrientedJoints = false; //!< some joint has a bind rotation (sidecar ceRotation)

	//! Checks indices and hierarchy; returns an error for data the solver cannot run on.
	Expected<bool> Validate() const;
};

//! Rig from a parsed PMX (no joints unless a CE skeleton is supplied later).
MmdRig RigFromPmx(const PmxModel& model);

//! Rig from the stage-1 sidecar (schema "mmd-sidecar", version 1).
Expected<MmdRig> RigFromSidecar(const JsonValue& sidecar);

} // namespace mmd
