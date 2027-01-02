// MmdCore - VMD -> baked CRYENGINE animation (.caf) for one converted model.
//
// Library entry point used by `mmdconv motion` and, later, by the Sandbox plugin. No global state,
// errors as values, progress and diagnostics through IConvertListener (with cancel).
//
// For an editor preview or a later physics stage the pieces are usable frame by frame:
//   LoadRig -> MotionBinding::Bind -> per frame: MotionBinding::Evaluate, MmdSkeletonSolver::Solve,
//   MmdSkeletonSolver::Globals (MMD space) and ComputeCeJointLocals(solver.Locals(), ...) (CRYENGINE
//   joint transforms).
#pragma once

#include "CameraMotion.h"
#include "LightMotion.h"
#include "Converter.h"
#include "Diagnostics.h"
#include "PoseMath.h"
#include "Rig.h"
#include "Vmd.h"

#include <string>
#include <vector>

namespace mmd
{

struct MotionOptions
{
	std::string inputVmd;     //!< UTF-8 path
	std::string model;        //!< converted model folder (holding exactly one *.mmd.json) or the .mmd.json itself
	std::string outputDir;    //!< empty: no bake (e.g. only --dump-pose)
	std::string name;         //!< ASCII animation name / file stem; empty = sanitised VMD file stem
	std::string reportPath;   //!< optional extra copy of the report JSON
	bool        loop = false; //!< CA_ASSET_CYCLE in the .caf
	//! Non-looping motions get one extra key after the last frame holding its pose. The runtime clamps a
	//! normalised time to 0.99999 (CSkeletonAnim::SetAnimationNormalizedTime, SkeletonAnim_BlendMan.cpp:757),
	//! so without it the last frame of a clip can never be shown exactly (it is sampled 1e-5 of the clip
	//! early: 0.028 frames for a 2810-frame dance). MMD holds the last pose after a motion ends as well.
	bool        holdLastFrame = true;
	bool        registerInChrparams = true;

	std::string dumpPosePath; //!< optional pose dump (JSON lines, MMD space, PMX bone order)
	int         dumpFirst = 0;
	int         dumpLast = -1; //!< -1: last frame
	int         dumpStep = 1;
};

struct MotionResult
{
	bool                    ok = false;
	bool                    hasErrors = false;
	std::vector<OutputFile> files;
	std::string             reportJson;
	int                     lastFrame = 0;     //!< last frame of the motion (VMD)
	int                     cafLastFrame = 0;  //!< last key frame in the .caf (lastFrame + 1 with the hold frame)
	std::size_t             cafBytes = 0;
};

//! Finds and loads the sidecar of a converted model (folder or .mmd.json path).
Expected<MmdRig> LoadRig(const std::string& modelPath, std::string* sidecarPathOut = nullptr);

//! MMD-space bone locals (relative to the PMX parent, MmdSkeletonSolver::Locals) + effective morph
//! weights -> CE joint transforms relative to their CE parent (joint order of the stage-1 .chr; metres;
//! joint 0 identity; morph joints carry (weight, 0, 0)). Every CE joint of a PMX bone has the joint of
//! the PMX parent as parent (or mmd_root, which is identity), and all bind frames are identity, so a
//! local maps to a local by the axis map alone: no product, no rounding noise on untouched joints.
void ComputeCeJointLocals(const MmdRig& rig, const std::vector<RigidTransform>& boneLocals, const std::vector<double>& morphWeights,
                          std::vector<RigidTransform>& jointLocals);

//! MMD-space transform (world or local) -> CE space (metres).
RigidTransform MmdToCe(const RigidTransform& mmdWorld, double unitScale);

MotionResult ConvertMotion(const MotionOptions& options, IConvertListener& listener);

//! Rewrites the <AnimationList> of a .chrparams text: "#filepath" = modelAssetDir, adds or replaces
//! the entry name -> relativePath, keeps other entries. Exposed for tests.
std::string UpdateChrparamsAnimationList(const std::string& chrparams, const std::string& modelAssetDir, const std::string& name,
                                         const std::string& relativePath, bool& ok);

// ---------------------------------------------------------------- camera VMD

struct CameraOptions
{
	std::string inputVmd;   //!< UTF-8 path of a VMD with camera keys
	std::string model;      //!< converted model folder or its .mmd.json: the scale and the game folder come from it
	std::string outputDir;  //!< folder for <name>.mmdcam (+ .cryasset, <name>.camera.report.json)
	std::string name;       //!< ASCII file stem; empty = sanitised VMD file stem
	std::string reportPath; //!< optional extra copy of the report JSON
};

struct CameraResult
{
	bool                    ok = false;
	bool                    hasErrors = false;
	std::vector<OutputFile> files;
	std::string             reportJson;
	std::size_t             keys = 0;
	std::size_t             cuts = 0;          //!< pairs of keys on adjacent frames
	int                     lastFrame = 0;
};

//! The camera keys of a VMD as a camera motion: sorted by frame, one key per frame (the last in file order wins; `duplicates`
//! counts the dropped ones), perspective flag inverted to "1 = perspective".
camera::Motion CameraMotionFromVmd(const VmdMotion& vmd, float scale, std::size_t* duplicates = nullptr);

//! Camera VMD -> <out>/<name>.mmdcam for one converted model (its scale). Diagnostics: MMD-CAM-NONE (no camera keys: error),
//! MMD-CAM-BODY (the file also has bone / morph keys: not imported here), MMD-CAM-DUPLICATE, MMD-CAM-ORTHO (orthographic keys
//! are played in perspective), MMD-CAM-FOV20 (keys below 20 deg: the stock camera component of the editor viewport clamps them
//! to 20; game mode and the launcher are exact).
CameraResult ConvertCamera(const CameraOptions& options, IConvertListener& listener);

// ---------------------------------------------------------------- light VMD

struct LightOptions
{
	std::string inputVmd;   //!< UTF-8 path of a VMD with light keys (a light-only VMD, a camera VMD or a dance)
	std::string model;      //!< converted model folder or its .mmd.json: only the game folder comes from it (a light has no scale)
	std::string assetDir;   //!< game folder of --out when no model is given ("" = detected / none)
	std::string outputDir;  //!< folder for <name>.mmdlight (+ .cryasset, <name>.light.report.json)
	std::string name;       //!< ASCII file stem; empty = sanitised VMD file stem
	std::string reportPath; //!< optional extra copy of the report JSON
};

struct LightResult
{
	bool                    ok = false;
	bool                    hasErrors = false;
	std::vector<OutputFile> files;
	std::string             reportJson;
	std::size_t             keys = 0;
	int                     lastFrame = 0;
};

//! The light keys of a VMD as a light motion: sorted by frame, one key per frame (the last in file order wins; `duplicates` counts
//! the dropped ones), direction through the model's axis map (light::MmdToCeDir).
light::Motion LightMotionFromVmd(const VmdMotion& vmd, std::size_t* duplicates = nullptr);

//! Light keys of a VMD -> <out>/<name>.mmdlight. Diagnostics: MMD-LIGHT-NONE (no light keys: error), MMD-LIGHT-OTHER (the file
//! also has bone / morph / camera keys: only the light is imported here), MMD-LIGHT-DUPLICATE, MMD-LIGHT-ZERO (a key with a
//! zero direction: it keeps its neighbours' direction).
LightResult ConvertLight(const LightOptions& options, IConvertListener& listener);

} // namespace mmd
