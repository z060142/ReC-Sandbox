// MmdCore - secondary motion on CryPhysics: MMD rigid bodies and joints -> physical proxies
// on the skeleton (collision body) and CryPhysics ropes (CDF CA_BONE PhysPropType="Rope").
//
// Classification (from the PMX data only, nothing from bone names):
//  - kinematic body (mode 0)                       -> collider (physical proxy on its bone's joint)
//  - dynamic body whose joints to its anchors are all locked (zero rotation and translation range)
//                                                  -> "locked": stays animated (bind-follow)
//  - dynamic bodies connected by joints form components; a body with a free lateral joint (a joint to a
//    dynamic body that is neither its body-parent nor its body-child) belongs to a sheet
//  - every other dynamic body belongs to a chain: bodies linked parent -> child along the bone
//    hierarchy; one CryPhysics rope per chain.
#pragma once

#include "Character.h"
#include "Diagnostics.h"
#include "Drape.h"
#include "JsonReader.h"
#include "Pmx.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace mmd
{

//! Engine limits on physical proxy chunk ids (CryAnimation Model.h:275-280 and Model.cpp
//! SetupPhysicalProxiesChr): an id must be in (0, 0x400].
//! a counterweighted chain a rope could carry becomes compound pendulums when a segment of its bind pose is at
//! least this far (degrees) from straight down; closer to plumb, the rope loses little shape and collides better.
constexpr float kCurledChainDeg = 35.0f;

constexpr int kProxyIdBase = 0x100;

struct PhysCollider
{
	int         pmxBody = -1;
	int         pmxBone = -1;
	std::string bodyName;          //!< PMX name (UTF-8)
	std::string joint;             //!< joint carrying the proxy (the bone's joint, or a synthetic child)
	bool        syntheticJoint = false;
	int         shape = 0;         //!< 0 sphere, 1 box, 2 capsule (PMX)
	Vec3        size;              //!< metres: sphere (r,0,0), box half extents, capsule (r, half height, 0)
	Vec3        center;            //!< joint space, metres (joint bind rotation is identity)
	Mat33       basis;             //!< joint space; columns = body axes X, Y, Z (right-handed); capsule axis = Y
	int         group = 0;         //!< PMX collision group 0..15
	int         mask = 0xFFFF;     //!< PMX "noCollisionMask" field: bit g set = collides with group g
	int         proxyId = 0;       //!< CompiledPhysicalProxies chunk id
	bool        enabled = true;
	Vec3        jointPos;          //!< bind position of the bone (metres, CE); the proxy joint sits there too
	//! A dynamic body of a sheet whose bones a row simulator moves: a physical proxy on its joint for the ropes whose
	//! MMD mask hits it (the articulated body follows the final pose, rows included), no CA_PROX. FinalizeSheets adds these;
	//! their center and basis are in the joint's bind frame (oriented row joint), not model axes.
	bool        sheetBody = false;
};

//! Parameters written to the CDF (CA_BONE PhysPropType="Rope", lod0_<Key>) and applied at runtime.
struct RopeParams
{
	float       gravity = 7.84f;      //!< m/s^2 (MMD 9.8*10 units/s^2 * unit scale)
	float       stiffness = 0.0f;     //!< target-pose mode 2 angular stiffness, 1/s^2 (ropeentity.cpp ApplyStiffness)
	float       stiffnessDecay = 0.0f;
	float       damping = 0.0f;       //!< CDF "Damping" = dampingAnim (spring damping, 1/s)
	float       simDamping = 0.2f;    //!< pe_simulation_params.damping, 1/s (runtime; not a CDF key)
	float       jointLimit = 0.0f;    //!< degrees, cone around the rest direction; 0 = none
	float       jointLimitIncrease = 0.0f;
	float       mass = 1.0f;
	float       thickness = 0.01f;    //!< m
	float       maxTimestep = 1.0f / 120.0f;
	bool        bodyCollisions = true;
	bool        envCollisions = false;
	int         hinge = 0;            //!< 0 none, 1 HingeY, 2 HingeZ
	std::uint32_t collideBits = 0;    //!< rope flagsCollider bits for the collider groups (runtime)
};

//! The MMD values a rope's parameters were derived from (shown next to the CE values by the tool).
struct RopeSource
{
	float mass = 0.0f;               //!< sum over the chain's bodies
	float linearDamping = 0.0f, angularDamping = 0.0f; //!< root body
	float springRotation = 0.0f;     //!< root joint, mean of the free swing axes (MMD units)
	float rotationLimitDeg = 0.0f;   //!< max |limit| over the chain's free swing axes
	Vec3  rotationMinDeg, rotationMaxDeg; //!< root joint, as stored (degrees)
	float pivotDistance = 0.0f;      //!< root body centre to its joint pivot (MMD units)
	float segmentLength = 0.0f;      //!< root bone to its tail (MMD units)
	int   group = 0, mask = 0;
	std::string hingeNote;
};

struct PhysRope
{
	std::string      key;            //!< stable id in the parameter file: the root bone's original ASCII name
	std::string      label;          //!< family label (e.g. "Hair_front", "Stethoscope")
	std::vector<int> pmxBones;       //!< root .. last
	std::vector<int> pmxBodies;      //!< one dynamic body per bone
	std::vector<std::string> jointNames; //!< rope-safe names for pmxBones
	std::string      tipJoint;       //!< existing child used as tip, or the synthetic tip's name
	bool             syntheticTip = true;
	Vec3             tipPosition;    //!< CE, metres
	int              anchorBody = -1; //!< body the root's joint connects to (kinematic or locked)
	RopeParams       params;
	RopeSource       source;
	std::vector<std::string> ignoreColliders; //!< collider body names this rope must not see (parameter file)
	std::vector<std::string> autoIgnored;     //!< colliders the converter's cover rule excluded (ApplyCoverRule)
	std::vector<std::string> autoIgnoredWhy;  //!< reason per autoIgnored entry (written to the parameter file)
	//! Colliders a rigid pendulum does not see (every MMD-mask collider but the body the chain lies on), with reasons;
	//! applied only while system == "rigid-pendulum".
	std::vector<std::string> rigidIgnored, rigidIgnoredWhy;
	std::vector<std::string> keepColliders;   //!< parameter file: colliders the rule must not exclude
	//! Per segment, the MMD joint to the segment's parent body for the runtime's per-axis limit clamp
	//! (CDF MMD_Limits): "rx,ry,rz,minx,miny,minz,maxx,maxy,maxz,twist,aIsChild" in radians as stored in
	//! the PMX, segments separated by ';', "-" for a segment without a joint.
	std::string      limitsAttr;
	//! "rope" (CryPhysics rope, the default), "pendulum" (one CryAnimation CA_BONE pendulum with redirect
	//! per segment) or "rigid-pendulum" (one CA_BONE pendulum with redirect on the root, rod = root -> chain tip;
	//! the rest of the chain follows the root rigidly); parameter file key ce.System.
	std::string      system = "rope";
	std::string      systemNote;      //!< why the converter chose the system (written to the parameter file)
	//! machine-readable id of the rule behind systemNote (parameter file key systemRule; empty = the default choice):
	//! "branching-tree", "rope-veto" (no CryPhysics rope possible), "counterweighted-curl", "near-hinge"
	std::string      systemRule;
	//! Per segment, the pendulum attachment's attributes (written when system == "pendulum"). Empty = the segment gets no pendulum
	//! (a counterweighted segment without a lever follows its parent rigidly).
	std::vector<std::string> pendulumAttrs;
	//! per segment: rod length (m) of a pendulum re-aimed at the centre of mass of its counterweighted
	//! subtree (compound-pendulum length I / (m d)); 0 = the bone rod (no rider below the joint).
	std::vector<float>       pendulumRod;
	//! per segment: PA_Damping floor of a pendulum on a deep pendulum path (FinalizePendulums); 0 = none.
	std::vector<float>       pendulumDamping;
	//! The root pendulum's clamp attributes for system "rigid-pendulum" (multi-segment chains only).
	std::string      rigidAttrs;
	float            rigidRodLength = 0.0f; //!< root -> chain tip, metres
	std::vector<Vec3>        segPoints;       //!< bind positions root .. tip (CE, metres)
	bool             enabled = true;
	//! the chain is part of a branching tree of dynamic bodies (it branches, or it hangs from another chain's body)
	bool             tree = false;
	bool             hangsFromChain = false;   //!< a side branch of a tree (its root hangs from another chain's body)
	//! why a CryPhysics rope cannot carry this chain (empty = it can): a link that is not the bone's first child, or a
	//! skinned bone off the chain that the rope's write-back would leave behind (SkeletonPhysics_Jobs.cpp Job_Physics_SynchronizeFromAux)
	std::string      ropeVeto;
};

//! CE parameters of a sheet. One block per system; ce.System selects which one is
//! written. Names follow the engine attribute names (VCloth: SVClothParams / CDF keys, PRow: ROW_*, grid: CDF Cloth keys).
struct SheetVCloth
{
	//! Pin floor for the free sheet vertices (0 = free, MMD's weights as they are): VCloth's pullStiffness pulls a particle
	//! toward its skinned (bind-follow) position in proportion to its pin weight - MMD's joint springs toward the bind
	//! pose have no other VCloth equivalent. Also blends collision and bending toward the skinned pose.
	float animFollow = 0.0f;
	//! a vertex whose weight on bones outside the sheet is >= this is written fully pinned (VCloth attaches only
	//! w > 0.99, AttachmentVClothPreProcess.h IsAttached; a partially pinned particle is free apart from pullStiffness * w). 1 = as weighted.
	float pinThreshold = 1.0f;
	float simWeld = 0.001f;            //!< m: sim mesh vertices closer than this are merged (>= the engine's 1 mm weld)
	//! A piece of the sheet material lying over another piece (e.g. a coat's lower panels over a skirt,
	//! both weighted on the skirt bones) wraps onto it instead of being simulated: two independent cloth layers pass
	//! through each other (VCloth has no cloth-cloth contact).
	bool  wrapOuterLayers = true;
	//! "cage": a smooth grid around a closed sheet is simulated and every render vertex wraps onto it (Character.h
	//! SimCageParams); "render": the welded render triangles are simulated. Closed rings only.
	std::string simMesh = "cage";
	int   cageColumns = 32;
	float cageRowSpacing = 0.03f;
	float cageSurface = 0.25f;          //!< near the pleat valleys: the legs push the surface they would come through
	float timeStep = 0.004f;            //!< 0.007 (engine default) turned the skirt's 1-2 mm pleat bevel links NaN
	int   timeStepMax = 20;
	int   numIterations = 5;
	int   collideEveryNthStep = 1;
	float collisionMultipleShiftFactor = 0.5f;  //!< two simultaneous contacts resolved (legs together); 0 leaves them inside
	float gravityFactor = 0.08f;        //!< 0.1 = 9.8 m/s^2 (AttachmentVCloth.cpp PositionsIntegrate); MMD 7.84 -> 0.08
	float stretchStiffness = 0.8f;
	float shearStiffness = 0.5f;
	float bendStiffness = 0.3f;         //!< closed sheets (cage) get 1.0 (Physics.cpp defaults): 0.3 let the cage fold over the hips
	float bendStiffnessByTrianglesAngle = 0.0f;
	float pullStiffness = 0.0f;
	float friction = 0.016f;            //!< v *= 1 - friction per substep; MMD damping d: 1 - (1 - d)^timeStep
	float rigidDamping = 0.0f;
	float maxAnimDistance = 0.0f;
	bool  nndc = false;
	float nndcAllowedExtension = 0.1f;
	float nndcMaximumShiftFactor = 0.25f;
};

//! A CA_PROX made for the rows only (purpose 0, listed by no pendulum, not a CryPhysics proxy).
struct SheetRowProxy
{
	std::string name;                   //!< CA_PROX AName
	std::string joint;                  //!< joint it follows (bind rotation identity)
	std::string segment;                //!< Top, Upper, Lower, Knee
	Vec3        position;               //!< bind centre, model space (m)
	Quat        rotation;               //!< bind rotation, model space; X along the limb, Y forward
	Vec4        params;                 //!< lozenge: box half extents x, y, z rounded by w (m)
};

//! The rows' leg proxies: per leg lozenges enclosing the leg mesh between fractions of hip -> knee, padded
//! where a lifted thigh meets the skirt (front, outer), not between the legs, and a knee sphere. Generated from the mesh
//! when 'proxies' is empty; the parameter file keeps the inputs and the result (edit either; clear 'Proxies' to regenerate).
struct SheetRowLegs
{
	bool               enabled = true;
	std::vector<float> segments{ 0.0f, 0.27f, 0.52f, 0.85f }; //!< fractions of hip -> knee: Top | Upper | Lower
	float              padFront = 0.02f;  //!< m, Upper / Lower (Top keeps the mesh: the skirt hugs the hips)
	float              padBack = 0.005f;
	float              padOuter = 0.01f;
	float              padInner = 0.0f;   //!< the thighs touch at the top: any inner pad overlaps the other leg
	float              padKnee = 0.02f;
	float              armPadUp = 0.015f;   //!< open strips: arm lozenges padded up ...
	float              armPadSide = 0.005f; //!< ... and front / back, nothing below (the capelet lies on top)
	//! Open strips with a VCloth part: a lozenge per breast joint enclosing the mesh weighted on it, padded outward by
	//! this (m; < 0 = none), added to the proxies when missing. A CA_PROX follows the pose before any redirect, so it follows the
	//! animated bust, not the jiggle pendulum (AttachmentManager.cpp PrepareAllRedirectedTransformations). Default off: the box fit
	//! held 16 capelet particles > 1 cm inside at bind; MMD's chest capsule stays a cloth collider.
	float              bustPad = -1.0f;
	std::vector<SheetRowProxy> proxies;
};

//! Open sheets: a row attachment has one clamp mode, cone, spring and proxy list, so the
//! strip's columns are split into runs of equal MMD joint kind; each run and row level is one CA_PROW (joints <name>_xNN_<row>).
//! A closed sheet has no runs (one run over the ring with the sheet's own values, as before).
struct SheetRowRun
{
	std::string name;                   //!< joint / attachment prefix
	int         first = 0, last = 0;    //!< columns [first, last] in strip order
	std::string clamp = "cone";         //!< "cone", "hinge" (front / back swing, MMD's single-axis joints) or "halfcone"
	float       coneAngle = 60.0f;      //!< degrees
	float       jointSpring = 10.0f;    //!< m/s^2 toward the rest axis
	float       damping = 2.3f;         //!< 1/s
	float       restDroop = 0.0f;       //!< degrees: the rest axis turned down about the joint's Y (ROW_ConeRotation y), cone runs
	//! "prow" (rows) or "vcloth": the columns of every vcloth run of a sheet are simulated by one VCloth part of the
	//! sheet (FinalizeSheets splits it off: its own render / sim skin, the sheet's VCloth parameters); the prow runs stay rows
	std::string system = "prow";
	//! vcloth runs: pin floor of the run's free particles (< 0 = the sheet's ce.VCloth animFollow) - how strongly the
	//! run follows its animated (skinned) shape; and how many of the run's top rows are hard pins following the skinning (0 = none)
	float       animFollow = -1.0f;
	int         pinRows = 0;
	bool        systemFromFile = false;  //!< System came from the parameter file (the VCloth wrap gate leaves it alone)
	// MMD values the defaults come from (written next to them in the parameter file)
	bool        mmdHinge = false;
	float       mmdSpring = 0.0f;       //!< median non-zero rotation spring of the run's vertical joints (MMD units)
	float       mmdLimitDeg = 0.0f;     //!< largest |rotation limit| of those joints
};

struct SheetPRow
{
	float coneAngle = 30.0f;            //!< degrees (MMD joint rotation limit)
	float mass = 1.0f;
	float gravity = 7.84f;
	float damping = 2.3f;               //!< 1/s, absolute bob velocity (MMD -ln(1 - d))
	float jointSpring = 10.0f;          //!< m/s^2 toward the rest axis (MMD spring / (m d))
	float stretch = 0.1f;
	int   relaxLoops = 2;
	int   fps = 30;
	float capsuleRadius = 0.015f;       //!< m, collision capsule around the rod
	float maxVelocity = 8.0f;
	bool  halfCone = true;              //!< ROW_ClampMode 2 with ROW_ConeRotation 180,0,0: a rod may not swing toward the body past its rest plane (closed sheets: ConeAngle >= 60)
	bool  lastRowFullCone = true;       //!< the lowest row (the hem) keeps a full cone: under a half cone relative to the row above it bounced off the plane
	bool  translationalRows = true;     //!< before every row a ClampMode-3 row on the same joints moves its pivots out of the row's proxies
	float translationalMargin = 0.002f; //!< m, translational row radius = row radius + this (the pendulum row's skip test needs >= 0.7 / 1 mm)
	SheetRowLegs legs;                  //!< the rows' own leg proxies (replace MMD's leg colliders in the rows)
	std::vector<SheetRowRun> runs;      //!< open sheets: runs of columns; empty for a closed ring
	std::vector<int> armBones;          //!< open strips: PMX arm bones whose MMD colliders the arm lozenges replace (derived)
	bool  ropeColliders = true;         //!< the sheet's MMD bodies that a rope's mask hits become physical proxies on the sheet joints
	// the skirt shook like jelly - spring 5 g on 7-8 cm rods rings at ~3.3 Hz and the
	// absolute damping (3x MMD's rate) gave a damping ratio of ~0.14. Relative damping damps the swing about the moving rest axis
	// (CryAnimation FLAGS_ATTACH_ROW_RELATIVE_DAMPING) without dragging the rods behind the body as stronger absolute damping does.
	bool  relativeDamping = false;      //!< the rows' damping acts on the bob velocity relative to the animated rest point (closed rings: on)
	float dampingRatio = 0.0f;          //!< > 0: each row's damping is at least 2 x ratio x sqrt((spring + gravity) / rod length) (closed rings)
	bool  oneStepPerFrame = false;      //!< a character update at the pose of the last one does not step the rows (FLAGS_ATTACH_ROW_SKIP_HELD; off by default)
};

struct SheetGrid
{
	float maxTimestep = 0.008333334f;
	float maxStretch = 0.02f;           //!< value; 0.1 with stiffness 500 exploded on the synthetic skirt
	float stiffness = 50.0f;
	float thickness = 0.015f;
	float friction = 0.0f;
	float stiffnessNorm = 0.0f;
	float stiffnessTang = 0.0f;
	float damping = 2.3f;
	float stiffnessAnim = 0.0f;
	float stiffnessDecayAnim = 0.0f;
	float dampingAnim = 0.0f;
	float maxDistAnim = 0.0f;
	int   maxIters = 20;
	bool  envCollisions = true;         //!< required for the host proxies to be seen
	bool  bodyCollisions = true;
};

struct SheetSource
{
	float mass = 0.0f;                  //!< sum over the sheet's bodies
	float linearDamping = 0.0f, angularDamping = 0.0f;
	float springRotation = 0.0f;        //!< mean free-axis rotation spring of the vertical joints (MMD units)
	float rotationLimitDeg = 0.0f;      //!< largest |limit| of the vertical joints' swing axes
	float positionLimit = 0.0f;         //!< largest |position limit| of the lateral joints (MMD units)
	float pivotDistance = 0.0f;         //!< mean body centre to joint pivot (MMD units)
	int   lateralJoints = 0;
	int   group = 0, mask = 0;
};

struct PhysSheet
{
	std::string      label;
	std::vector<int> pmxBodies;
	std::vector<int> pmxBones;
	// structure and system
	std::string      key;                     //!< stable id in the parameter file (first column root's ASCII name)
	std::string      name;                    //!< CamelCase family name used for joint / skin names (e.g. "Skirt")
	std::vector<std::vector<int>> columns;    //!< ring order (around the sheet's axis), PMX bones top -> bottom
	std::vector<Vec3> columnTips;             //!< CE positions of the columns' tails
	std::map<int, Vec3> rowPositions;         //!< PMX bone -> CE bind position
	bool             closed = false;          //!< ring closes (skirt) or open strip (cape)
	int              rootParentBone = -1;     //!< PMX bone the column roots hang from
	std::vector<int> rootChain;               //!< rootParentBone and its ancestors (open strips: colliders that do not move against the roots)
	std::vector<int> rootBranches;            //!< bones below rootParentBone outside the sheet (arms, neck, head): a hinge run does not list them
	std::string      system = "vcloth";       //!< "vcloth", "prow", "grid" or "animated"; parameter file ce.System
	std::string      systemNote;
	bool             enabled = true;
	SheetVCloth      vcloth;
	SheetPRow        prow;
	SheetGrid        grid;
	SheetSource      source;
	std::vector<std::string> ignoreColliders; //!< parameter file: collider bodies the sheet must not see
	std::vector<int> colliders;               //!< indices into PhysicsPlan::colliders the sheet collides with
	// Derived from the system (FinalizeSheets)
	std::map<int, std::string> jointNames;    //!< PMX bone -> joint name (prow / grid)
	std::vector<std::string> tipNames;        //!< per column (prow / grid)
	std::vector<std::string> anchorNames;     //!< per column (grid)
	std::map<int, Quat> bindRotations;        //!< PMX bone -> CE bind rotation (prow: X along the bone)
	std::vector<Quat> tipRotations;           //!< per column (prow)
	std::map<int, Vec3> hingeAxes;            //!< PMX bone -> MMD free axis (CE) of a hinge run's joint (open strips, prow frames)
	//! a VCloth part split off sheet [partOf] (its vcloth runs' columns; FinalizeSheets). Not written to the parameter
	//! file (its parameters are the parent's ce.VCloth); its colliders are purpose-1 proxies, plus the parent's row proxies named here.
	int              partOf = -1;
	std::vector<std::string> clothRowProxies;
	//! (part only): per PMX bone of a vcloth run with its own AnimFollow, that floor; bones of a run's top PinRows rows
	//! (weight on them counts as pinned, like weight outside the part)
	std::map<int, float> boneAnimFollow;
	std::set<int>    pinBones;
	//! Drape pre-bake: parameter file ce.Drape of an open strip; used by the strip's VCloth part
	DrapeParams      drape;
};

//! jiggle bones: soft secondary motion of bones MMD leaves animated (breasts are often
//! locked there). One CryAnimation CA_BONE attachment with redirect per bone, on the bone's own joint (no rename, no new
//! joint, the .chr and the motions do not change); its rest pose is the animated pose. No collision proxies.
struct JiggleBone
{
	int         pmxBone = -1;
	std::string joint;            //!< CE joint name (unchanged)
	Vec3        pivot;            //!< CE bind position of the joint (metres)
	Vec3        rod;              //!< CE bind vector joint -> PMX tail (metres): the pendulum's rest axis
	Vec3        hingeNormal;      //!< CE: normal of the swing plane (rod x model up) for the hinge clamp
	int         weightedVertices = 0;
	std::string trigger;          //!< "convention" or "parameter file"
};
struct PhysJiggle
{
	bool        enabled = true;
	std::string system = "pendulum";   //!< "pendulum" (CA_BONE PA_*), "spring" (CA_BONE SA_*)
	std::string clamp = "hinge";       //!< pendulum: "hinge" (swing in the vertical plane through the rod), "cone", "halfcone" (never below the rest axis)
	float       frequencyHz = 5.0f;    //!< natural frequency of the small swing / translation (10 Hz / 7 deg looked stiff; 5 Hz / 20 deg chosen by eye)
	float       dampingRatio = 0.15f;  //!< of the (absolute-velocity) damping: PA/SA_Damping = 2 * ratio * 2 pi f
	float       maxAngle = 20.0f;      //!< pendulum clamp, degrees
	float       gravity = 0.0f;        //!< m/s^2; 0 keeps the rest pose exactly the animated pose (no sag)
	float       springRadius = 0.003f; //!< spring: horizontal radius of the clamp ellipsoid (metres)
	float       springScaleUp = 3.0f;  //!< spring: vertical semi-axis above / below = radius * scale
	float       springScaleDown = 3.0f;
	std::vector<std::string> bonesOverride; //!< parameter file "Bones" (PMX names); empty = the convention names
	std::vector<JiggleBone>  bones;         //!< resolved (FinalizeJiggle)
	std::vector<std::string> skipped;       //!< "bone: reason"
	bool        missingInFile = false;
};

struct PhysicsPlan
{
	std::vector<PhysCollider> colliders;
	std::vector<PhysRope>     ropes;
	std::vector<PhysSheet>    sheets;
	PhysJiggle                jiggle;
	std::vector<int>          lockedBodies;   //!< dynamic bodies kept animated (locked joints)
	std::vector<int>          unhandledBodies; //!< dynamic bodies neither rope, sheet nor locked
	//! dynamic bodies locked to another dynamic body move rigidly with it (MMD: one compound body). Rider -> host;
	//! the rider is no segment of its own, its bone follows the host's joint through the skeleton (when it descends from it).
	std::map<int, int>        riderBodies;
	std::vector<int>          inertJoints;    //!< joints that constrain nothing (InertJoint); ignored by the classification
	std::map<int, int>        groupBits;       //!< PMX group -> rope collider bit (geom_colltype7..12)
	int                       sheetsMissingInFile = 0; //!< sheets without an entry in an existing parameter file
	float                     gravity = 7.84f;
};

//! a PMX joint that constrains nothing (every axis free or out of reach, no spring); see Physics.cpp.
bool InertJoint(const PmxJoint& j);

//! Classifies the rigid bodies and derives default parameters. natural = the skeleton built without
//! physics extras (gives the ASCII names the rope-safe names are derived from).
Expected<PhysicsPlan> BuildPhysicsPlan(const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space,
                                       IConvertListener* listener);

//! Renames and synthetic joints (tips, extra colliders) the skeleton needs for the plan.
SkeletonExtras MakeSkeletonExtras(const PhysicsPlan& plan, const PmxModel& model, const CoordSpace& space);

//! The per-model parameter file (<name>.physics.json): written with the defaults when absent, read
//! (and never rewritten) when present. Values found there replace the defaults, by rope key / collider
//! body name. Unknown or missing entries produce diagnostics.
std::string PhysicsParamsJson(const PhysicsPlan& plan, const PmxModel& model);
void ApplyPhysicsParams(const JsonValue& file, const PmxModel& model, PhysicsPlan& plan, IConvertListener* listener);

//! column / ring structure and default parameters of every sheet (called by BuildPhysicsPlan), and the
//! system-dependent joint names, tips, anchors, bind rotations and collider sets (call after ApplyPhysicsParams).
void BuildSheetStructure(PhysicsPlan& plan, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space,
                         IConvertListener* listener);
void FinalizeSheets(PhysicsPlan& plan, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space,
                    IConvertListener* listener);

//! the jiggle bones (call after ApplyPhysicsParams). Trigger: the bones whose CE name is the breast convention name
//! (Naming: 胸 / 乳 -> Breast, Breast_L / Breast_R) or the parameter file's jiggle.ce.Bones; a bone must carry skin weight and
//! must not be moved by a rope or a sheet.
void FinalizeJiggle(PhysicsPlan& plan, const PmxModel& model, const CeSkeleton& natural, const CoordSpace& space,
                    IConvertListener* listener);

//! pendulum paths deeper than kDeepPendulumPath stages (counted along the chains a tree's pendulums
//! hang on) get a damping floor sqrt(g / L) per stage, so no stage amplifies the motion of its pivot (resonance gain <= 1).
//! Call after ApplyPhysicsParams (the systems are final then); also says how many pendulums fix A re-aimed or dropped.
constexpr int kDeepPendulumPath = 4;
void FinalizePendulums(PhysicsPlan& plan, IConvertListener* listener);

//! the compound pendulum of a segment whose subtree carries counterweights. bodies = the rigid bodies
//! below the joint, riders included; pivot in CE metres. Returns false when the subtree has no lever (|COM - pivot| < minLever):
//! no pendulum. Otherwise rodDir = pivot -> centre of mass (unit), rodLength = I_pivot / (m d) clamped to [minLength, maxLength].
constexpr float kBalanceMinLever = 0.002f;   //!< m
constexpr float kBalanceMaxRod = 1.2f;       //!< m
bool CompoundPendulum(const PmxModel& model, const std::vector<int>& bodies, const Vec3& pivot, float scale, float minLength,
                      Vec3& rodDir, float& rodLength);

//! Per PMX vertex: the VCloth pin weight of a sheet's sim mesh (1 = attached to the skinning): the weight outside the sheet's free
//! bones, >= ce.VCloth pinThreshold -> 1, else raised by the animFollow floor (used by the converter's sim skin and
//! the VCloth wrap gate).
std::vector<float> SheetPinWeights(const PhysSheet& sh, const PmxModel& model);

//! Per PMX triangle (index / 3): the sheet a triangle belongs to (-1 = body). A triangle belongs to a VCloth sheet if
//! one of its vertices has weight on the sheet's bones; only sheets with system "vcloth" split the mesh.
std::vector<int> SheetTriangleRegions(const PhysicsPlan& plan, const PmxModel& model);

//! per PMX triangle, the VCloth sheet whose ropes it hangs on (-1 = none): the straps and buckles of a cape's belts. A rope
//! belongs to a sheet when at least kSheetRopeShare of the triangles it carries (every vertex >= half its weight on the rope's
//! bones, outside the sheet region) use materials of the sheet region; a triangle belongs to it when every vertex has >= half its
//! weight on the bones of the sheet's ropes. Triangles of a sheet region and of skipMaterial (face materials) are never taken. The
//! converter writes them as a skin of their own next to the cloth ("<name>_<Sheet>Extra", CA_SKIN "mmdclothx_<Sheet>"), so a part
//! switch can hide them with the cloth; the ropes still drive them.
constexpr float kSheetRopeShare = 0.2f;
std::vector<int> SheetRopeTriangleRegions(const PhysicsPlan& plan, const PmxModel& model, const std::vector<int>& region,
                                          const std::vector<char>& skipMaterial);

//! CDF fragment: CA_BONE rope entries and MMDCollider descriptions (ignored by the engine, read by
//! the CryMMD runtime). jointOf: rope joint name lookups use plan names.
struct SheetSkinPaths
{
	std::map<std::string, std::pair<std::string, std::string>> skins; //!< sheet key -> (render skin, sim skin) game paths
	std::string material;                                              //!< game path of the .mtl
};
std::string PhysicsCdfFragment(const PhysicsPlan& plan, const SheetSkinPaths& sheetSkins = SheetSkinPaths());

//! The CA_PROX lozenges with ProxyPurpose 1 (what every VCloth of the character collides with), as written to the CDF.
struct ClothProxy
{
	std::string name;
	std::string joint;
	Vec3        position;   //!< bind, model space (m)
	Quat        rotation;   //!< bind, model space
	Vec4        params;     //!< box half extents x, y, z rounded by w (m)
};
std::vector<ClothProxy> ClothProxies(const PhysicsPlan& plan);

//! Proxy chunk payload for the .chr (CompiledPhysicalProxies 0x2003) and the per-joint proxy table.
struct ChrProxy
{
	int         joint = -1;      //!< joint index in the final skeleton
	int         proxyId = 0;
	std::string prop;            //!< "box", "capsule", "sphere"
	std::vector<Vec3>          points;   //!< joint space, metres
	std::vector<std::uint16_t> indices;  //!< 3 per triangle
};
std::vector<ChrProxy> BuildChrProxies(const PhysicsPlan& plan, const CeSkeleton& skel);

} // namespace mmd
