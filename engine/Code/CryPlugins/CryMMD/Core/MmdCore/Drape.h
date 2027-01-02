// MmdCore - cape drape pre-bake.
//
// The cape is authored as a spread "wing" that is not a gravity-loaded shape, and every simulator's target comes from it. The
// drape pre-bake settles a VCloth part's sim mesh under gravity offline (a reference pose, the body's cloth colliders, the
// collar and the pinned top rows fixed) and fits the settled shape back to one rotation per cape joint (linear-blend skinning of
// the authored bind mesh, Levenberg-Marquardt). Result: joint-local rotation deltas that the runtime applies to the cape joints
// (CDF <MMDDrape>, CryMMD plugin) - the VCloth pull / pin target and its reset state become the hung shape. Mesh, weights, rest
// lengths and the .chr are not changed (non-destructive, switchable at runtime).
//
// Port of an offline prototype: small-step XPBD settle (stretch links = triangle
// edges at their authored length, bend links = opposite vertices of adjacent triangles, lozenge colliders with a margin and contact
// friction, particle self collision), then LM with an analytic Jacobian and a stretch-only edge term (target edges may get shorter
// - the cloth buckles - but not longer than authored). Double precision, single thread, fixed order: deterministic.
#pragma once

#include "Diagnostics.h"
#include "PoseMath.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mmd
{

struct PhysicsPlan;
struct PhysSheet;
struct CeSkeleton;
struct CeSkin;

//! Parameter file keys sheets[].ce.Drape (open strips with a VCloth part).
struct DrapeParams
{
	bool        enabled = false;          //!< off until engine-verified; runtime switch: cvar mmd_drape
	std::string regions = "mantle";       //!< "mantle" (the strip's MMD-hinge runs) or "all" (every joint of the VCloth part)
	std::string pose = "armsdown";        //!< reference pose of the settle: "bind" (MMD A-pose) or "armsdown"
	float       armsDownDeg = 38.0f;      //!< armsdown: the arms turned down by this from bind (bind: 37 deg below horizontal)
	float       gravity = 9.81f;          //!< m/s^2, model -Z
	float       seconds = 3.0f;           //!< settle time
	float       substep = 1.0f / 600.0f;  //!< settle step (s)
	float       bendCompliance = 0.01f;   //!< XPBD compliance of the bend links (0.01 = stiff felt; 1 = soft cloth the joints cannot carry)
	float       selfThickness = 0.01f;    //!< m, particle self collision (0 = off; without it the mantle's rear columns fold through each other)
	float       margin = 0.005f;          //!< m, collider margin
	float       edgeWeight = 100.0f;      //!< weight of the edge-length term of the fit
	bool        stretchOnly = true;       //!< the edge term penalises only target edges longer than authored
	bool        keepPinRows = true;       //!< the runs' PinRows rows stay pinned in the settle and their joints are not fitted
	std::string apply = "runtime";        //!< "runtime" (CDF <MMDDrape>, plugin pose modifier); "caf" is reserved (not built)
};

//! A lozenge collider (CA_PROX of purpose 1, as VCloth sees it): box half extents rounded by a radius.
struct DrapeCollider
{
	std::string name;
	int         joint = -1;               //!< joint index it follows
	DVec3       center;                   //!< bind, model space (m)
	DQuat       rotation;                 //!< bind, model space (lozenge axes)
	DVec3       half;                     //!< box half extents (m)
	double      radius = 0.0;
};

//! Everything the solver needs, independent of the converter's plan (unit tests build it directly).
struct DrapeInput
{
	// skeleton (bind, model space), parents before children
	std::vector<int>   parent;
	std::vector<DVec3> bindPosition;
	std::vector<DQuat> bindRotation;
	std::vector<std::string> jointNames;
	// sim mesh (bind, model space) with its skinning
	std::vector<DVec3>                   positions;
	std::vector<std::array<std::uint32_t, 3>> triangles;
	std::vector<std::array<int, 4>>      joints;   //!< per particle, -1 = unused
	std::vector<std::array<double, 4>>   weights;  //!< normalised
	std::vector<char>                    fixed;    //!< held at its skinned place in the settle (collar, pinned rows, regions not draped)
	std::vector<char>                    pinned;   //!< the engine's hard pins (for the "pinned moved" metric only)
	std::vector<char>                    measured; //!< particles the metrics are taken over (free particles of the draped region)
	std::vector<int>                     fitJoints; //!< joints whose rotation is fitted
	//! reference pose: joint -> rotation increment in model space at the bind pose (pre-multiplied to the joint's bind rotation)
	std::map<int, DQuat>                 poseIncrements;
	std::vector<DrapeCollider>           colliders;
	DrapeParams                          params;
};

struct DrapeStats
{
	double meanCm = 0.0, p95Cm = 0.0, maxCm = 0.0;
};
struct DrapeEdgeStats
{
	int    edges = 0;
	double meanAbsPct = 0.0, p95AbsPct = 0.0, maxStretchPct = 0.0, maxCompressPct = 0.0;
	int    over5Pct = 0, over10Pct = 0;
};

struct DrapeResult
{
	std::vector<std::pair<int, DQuat>> rotations;   //!< fitted joint -> joint-local delta (relative rotation = bind relative * delta)
	std::vector<double>                jointDeg;    //!< per rotation: angle of the delta (deg)
	DrapeStats     settledFromAuthored;             //!< measured particles: settle vs authored (reference pose)
	DrapeStats     fitError;                        //!< measured particles: fitted (LBS) vs settled
	DrapeStats     pinnedMoved;                     //!< engine-pinned particles: fitted vs authored
	DrapeStats     fixedMoved;                      //!< settle-fixed particles: fitted vs authored
	DrapeEdgeStats fittedEdges;                     //!< edges touching a fitted joint's particles: fitted vs authored length
	DrapeEdgeStats settledEdges;
	int            penetrationsFitted = 0;          //!< free particles > 1 cm inside a collider, fitted shape in the reference pose
	double         penetrationFittedWorstCm = 0.0;
	int            penetrationsAuthored = 0;        //!< the same for the authored shape in the reference pose
	int            penetrationsBind = 0;            //!< the drape applied in the bind pose (MMD A-pose): free particles > 1 cm inside
	double         penetrationBindWorstCm = 0.0;
	int            penetrationsBindAuthored = 0;
	int            selfCrossingsSettled = 0;        //!< edges through a non-adjacent triangle
	int            selfCrossingsFitted = 0;
	int            lmIterations = 0;
	double         settleMaxSpeed = 0.0;            //!< m/s at the end of the settle (convergence)
	int            selfContacts = 0;
	std::vector<DVec3> settled, fitted, authored;   //!< reference pose (tests, diagnostics)
};

//! Settle + fit. Errors: inconsistent input sizes, no joint to fit, non-finite result.
Expected<DrapeResult> SolveDrape(const DrapeInput& in);

//! Forward kinematics with joint-local rotation deltas and model-space pose increments (shared with the tests):
//! world rotation / position of every joint.
void DrapeForwardKinematics(const DrapeInput& in, const std::map<int, DMat3>& localDelta, std::vector<DMat3>& outRot,
                            std::vector<DVec3>& outPos);
//! Linear-blend skinning of the bind positions with the posed joints.
std::vector<DVec3> DrapeSkin(const DrapeInput& in, const std::vector<DMat3>& rot, const std::vector<DVec3>& pos);
//! Signed distance of a point to a posed lozenge (negative inside).
double DrapeLozengeDistance(const DVec3& p, const DVec3& center, const DMat3& rot, const DVec3& half, double radius);

//! Converter glue: the drape of a VCloth part (sheet `part`, its parent strip `strip`) from the plan, the final skeleton and the
//! part's sim skin. Returns an empty result (rotations empty) when the strip's Drape is off.
Expected<DrapeResult> SolveSheetDrape(const PhysicsPlan& plan, const PhysSheet& strip, const PhysSheet& part, const CeSkeleton& skel,
                                      const CeSkin& simSkin, IConvertListener* listener);

//! CDF lines (<MMDDrape Sheet Joint Rotation="w,x,y,z"/>) for a part's drape.
std::string DrapeCdfFragment(const std::string& partKey, const DrapeResult& r, const CeSkeleton& skel);

} // namespace mmd
