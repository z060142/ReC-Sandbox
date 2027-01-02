// CryMMD runtime plugin - the secondary-motion runtime of one converted MMD character, shared by the `mmd_phys`
// self-test job and the "MMD Model" entity component.
//
// What it owns, for one entity slot holding a converted character (README "Runtime recipe"):
//  - the CryPhysics side: a PE_LIVING host with dynamics off, CreateCharacterPhysics + CreateAuxilaryPhysics, the
//    CryMMD CDF extras the engine does not read (MMDCollider bits, rope MMD_CollideBits / MMD_SimDamping / MMD_Limits),
//    the fixed-order stepping (host, articulated body, then every rope in substeps) and the post-stabilisation after
//    every rope substep (length, MMD per-axis limits, colliders);
//  - the CryAnimation simulators: pendulum / spring attachments (hair, necktie, stethoscope, jiggle), CA_PROW rows,
//    CA_VCLOTH parts - collected by type, switched on and off together (the reset on a seek);
//  - the rope reset on a seek (bind shape hanging from the tied part, velocities zero);
//  - per-frame samples in the `mmd-engine-phys` dump format the offline checks read;
//  - the cape drape (CDF <MMDDrape>): a layer -1 operator queue that sets the drape joints' relative
//    rotation to bind relative x drape delta, pushed before every character update (PushDrape);
//  - the edit-mode gate (MmdEditModeGate.h): CA_CharacterAuxEditor is off only while the pendulums and rows of the animation
//    job run, so the engine's red setup labels are not drawn (cvar mmd_DebugText 1 shows them).
// It never steps the world, never touches cvars and never holds the game timer: that is the caller's policy
// (the job's capture latch, the component's clock).
#pragma once

#include "CryMMDPlugin.h"
#include "MmdEditModeGate.h"
#include "MmdRopeLength.h"
#include "MmdJson.h"

#include <CryPhysics/physinterface.h>
#include <CryAnimation/IAnimationPoseModifier.h>

#include <map>
#include <string>
#include <vector>

namespace CryMMD
{

//! Stepping options (the `mmd_phys` keys of the same name; the component uses the defaults).
struct SMmdSimOptions
{
	bool  orderedStep = true;   //!< false: IPhysicalWorld::TimeStep with ent_flagged_only (the plain engine recipe, comparison only)
	int   ropeSubsteps = 0;     //!< rope substeps per step; 0 = ceil(dt / rope MaxTimestep)
	int   worldSubsteps = 1;    //!< TimeStep calls per step (world stepping only)
	bool  post = true;          //!< post-stabilisation after every rope substep
	bool  limits = true;        //!< MMD per-axis joint limits in the post-stabilisation
	int   rowFps = 0;           //!< every row's ROW_FPS set at runtime when > 0 (255 = one step per update)
	float ropeStiffness = NAN;  //!< overrides for experiments, applied to every rope after creation (NaN = keep)
	float ropeDamping = NAN;
	float ropeGravity = NAN;
};

//! Simulator groups that can be switched separately (the component's per-group toggles).
enum EMmdSimGroup : uint32
{
	eMmdGroup_Hair   = 1 << 0,  //!< pendulum / spring CA_BONE attachments that are not jiggle (hair, ribbons, necktie, stethoscope)
	eMmdGroup_Sheets = 1 << 1,  //!< CA_PROW rows (skirt); VCloth parts follow the global ca_VClothMode guard
	eMmdGroup_Jiggle = 1 << 2,  //!< mmdjig_* pendulum / spring attachments
	eMmdGroup_Ropes  = 1 << 3,  //!< CryPhysics ropes (clock, belts): created by Physicalize or not
	eMmdGroup_All    = 0xF,
};

//! One sampled frame (entity / character space as in the dump).
struct SMmdSample
{
	int                            frame = 0;
	bool                           rewound = false;   //!< after a rewind (rewind:a,b / a component seek backwards)
	bool                           held = false;      //!< taken at a held shot (shotsample:1)
	std::vector<QuatT>             joints;            //!< character space
	std::vector<std::vector<Vec3>> aux;               //!< rope / soft points, relative to the origin
	std::vector<QuatT>             parts;             //!< articulated parts, relative to the origin
	std::vector<std::vector<Vec3>> cloth;             //!< VCloth particles per CA_VCLOTH attachment (character space)
};

//! Writes the "samples" array of an `mmd-engine-phys` dump.
void WriteMmdSamples(CJsonWriter& w, const std::vector<SMmdSample>& samples);

//! Animation helpers (manual seeking at 30 MMD frames per second, as TrackView).
//! anim: an animation name of the character's set, or a .caf path (added to the set by path).
bool  MmdStartAnimation(ICharacterInstance* pChar, const std::string& anim, std::string& outName, float& outDurationSec, std::string& outError);
//! The animation is active (a CAF still streaming leaves the character in its bind pose).
bool  MmdAnimationReady(ICharacterInstance* pChar);
//! Seek layer 0 to an MMD frame (fractional frames allowed), clamped to the animation.
void  MmdSeek(ICharacterInstance* pChar, float frame, float durationSec);

class CMmdCharSim
{
public:
	~CMmdCharSim() { Destroy(); }

	//! Bind to the character in a slot of the entity: update flags (CS_FLAG_UPDATE_ALWAYS, forced skeleton update,
	//! CA_CharacterAuxEditor) and the attachment lists. cdf: the path the character was loaded from (read for the extras).
	void Init(EntityId entity, const char* cdf, const SMmdSimOptions& options, int slot = 0);
	//! Physics off and simulators released; the character itself stays (owned by the entity).
	void Destroy();
	//! Clears the update flags set by Init (the entity keeps its character).
	void ReleaseCharacterFlags();

	ICharacterInstance* Character() const;
	bool                IsPhysicalized() const { return m_host != nullptr; }
	const SMmdSimOptions& Options() const       { return m_opt; }
	SMmdSimOptions&       Options()             { return m_opt; }

	//! Host at origin (rotation rot), CreateCharacterPhysics, CreateAuxilaryPhysics (when withRopes), CDF extras, the
	//! rope overrides and the post-stabiliser. Call in the pose the run starts in (the animation must be active).
	void Physicalize(const Vec3& origin, const Quat& rot, bool withRopes = true);
	//! Moves the host (and with it the articulated body) to a new entity location.
	void MoveHost(const Vec3& origin, const Quat& rot);

	//! One physics step of dt for the character's own entities (ordered or world, as the options say). Waits for the
	//! character's in-flight update first.
	void Step(float dt);
	//! Every MMD rope back to its bind shape hanging from its tied part (pose of the last update), velocities zero.
	void ResetRopes();
	//! Pendulums, springs and rows on (simulate) or off (rest axis of the animated pose every update); the row ROW_FPS
	//! option is applied here too. groups: which groups follow `on` - the others are switched off.
	void SetSimulatorsActive(bool on, uint32 groups = eMmdGroup_All);
	bool ClothActive() const { return m_clothActive; }

	//! the "mmdpart_" attachments hidden now. A simulator the CDF lists in <MMDPartSim>
	//! (it moves only those parts' vertices) stops while every part it moves is hidden: pendulums and rows rest on their axis (as while
	//! SetSimulatorsActive has them off), a rope is not stepped (pef_disabled, also in the world step); when a part is shown again they
	//! start like after a reset (rows / pendulums from the rest axis, a rope from its bind shape). Unchanged list: nothing happens.
	void SetHiddenParts(const std::vector<std::string>& hiddenAttachments);
	//! Simulators stopped with hidden parts now (pendulums / rows / ropes).
	int  SuspendedCount() const;
	int  PartSimCount() const { return int(m_partSims.size()); }

	//! Drape pre-bake: the CDF's <MMDDrape> rotations, read by Init. The pose modifier must be pushed before every character
	//! update (the layer -1 queue is emptied after each one); the op is an idempotent relative override, so a second push in the
	//! same engine frame changes nothing. The caller resets the secondary motion after SetDrapeOn changes the state.
	bool HasDrape() const       { return !m_drape.empty(); }
	int  DrapeJoints() const    { return int(m_drape.size()); }
	bool DrapeOn() const        { return m_drapeOn && !m_drape.empty(); }
	void SetDrapeOn(bool on)    { m_drapeOn = on; }
	//! secondUpdate: a second character update in the same engine frame (the ops of this frame are kept, the modifier is pushed again)
	//! Also pushes the edit-mode gate (PushEditModeGate).
	void PushDrape(bool secondUpdate = false);
	//! The edit-mode gate (MmdEditModeGate.h) for the next character update (layer -1 queue, emptied after every update); a
	//! second push for the same update does nothing. Not pushed with mmd_DebugText 1.
	void PushEditModeGate();
	//! The rope length keeper (MmdRopeLength.h) for the next character update: rope bones drawn at their bind length.
	//! Pushed with the edit-mode gate; cvar mmd_RopeKeepLength 0 leaves the pose as physics wrote it (the ratio is still recorded).
	void PushRopeLength();
	//! the joints the ropes draw (every rope chain's subtree), for a pose override that must leave them to physics.
	void RopeJoints(std::vector<int32>& out) const;
	//! Rope stretch of the last finished update (main thread, after FinishAnimationComputations): largest length ratio of a rope
	//! bone as physics wrote it (raw, recorded by the keeper since the last call; 0 when it did not run) and as drawn (shown, from
	//! the skeleton's absolute pose); root: largest change (m) of the first rope bone's distance from its parent (rootRope: its rope).
	//! worst: "rope/segment" of the shown max.
	void RopeStretch(float& raw, float& shown, float& root, std::string& worst, std::string& rootRope);
	//! Puts back an edit mode the gate cleared in an update whose restore hook did not run (safety net; main thread, no update in
	//! flight). Returns true when it had to.
	bool EnsureEditMode();
	//! Updates in which the gate hid the debug text / in which the restore hook ran.
	int  GateCleared() const     { return m_gate ? m_gate->cleared.load() : 0; }
	int  GateRestoreRuns() const { return m_gate ? m_gate->restoreRuns.load() : 0; }

	//! Sample of the current pose (after FinishAnimationComputations); jointIds empty = every joint.
	void Sample(int frame, const std::vector<int32>& jointIds, const Vec3& origin, SMmdSample& out);
	//! Number of points of every aux entity (fixed after Physicalize), for sampling.
	const std::vector<int>& AuxPoints() const { return m_auxPoints; }
	//! Physics description object ("physicsDescription" of the dump): articulated parts and aux entities.
	void DescribePhysics(CJsonWriter& w, const Vec3& origin) const;

	// attachments by type
	const std::vector<std::string>& Pendulums() const { return m_pendulums; }
	const std::vector<std::string>& Rows() const      { return m_rows; }
	const std::vector<std::string>& Cloths() const    { return m_cloths; }
	uint32                          CdfCrc() const    { return m_cdfCrc; }

	// statistics (dump)
	int   AuxCount() const          { return m_auxCount; }
	int   ExtrasColliders() const   { return m_extrasColliders; }
	int   ExtrasRopes() const       { return m_extrasRopes; }
	int   ExtrasFailed() const      { return m_extrasFailed; }
	int64 RopeSubstepsTotal() const { return m_ropeSubstepsTotal; }
	int64 PostLimitClamps() const   { return m_postLimitClamps; }
	int64 PostCollisions() const    { return m_postCollisions; }
	int64 PostUnresolved() const    { return m_postUnresolved; }
	int64 PostStartInside() const   { return m_postStartInside; }
	int64 PostMoves() const         { return m_postMoves; }
	float PostMaxMove() const       { return m_postMaxMove; }
	void  WritePerRopeStats(CJsonWriter& w) const;
	//! One line per MMD rope (mmd_ropes): physics points and drawn rope bones as segment angles from straight down (deg),
	//! the tip offset of both from the root (m, world), awake state and the post-stabiliser's counters. slotTM: the slot's world TM.
	void  LogRopes(const char* entity, const Matrix34& slotTM) const;
	//! watchdog for a settled (paused) model: the first MMD rope whose upper half points more than 70 deg away from straight
	//! down, or whose drawn bones are more than 5 cm from its physics points; empty when none. Call with no update in flight.
	//! only a settled rope is judged (every point < 10 cm/s; the first call after a reset or after playback only takes the
	//! counters), and "sideways" only counts for a rope that nothing holds there - it touched no collider and no MMD limit since the
	//! previous call (post-stabiliser counters, CryPhysics contacts), and its bind shape in the current pose is not sideways itself.
	std::string OddRope(const Matrix34& slotTM);
	//! test aid (mmd_ropes stick): lays every MMD rope out horizontally from its root, at rest, and stops stepping the ropes until
	//! the next reset - the "belt stuck sideways" state the paused-rope watchdog must still report. Only where the component steps the ropes
	//! (edit viewport, sys_physics 0).
	void StickRopesSideways(const Matrix34& slotTM);
	int   RopeCount() const         { return int(m_ropes.size()); }
	//! frame number recorded with per-rope statistics (largest correction)
	void  SetStatFrame(int frame)   { m_statFrame = frame; }
	//! log the order of the character's entities in the world's lists (the order TimeStep steps them in)
	void  LogStepOrder(int frame) const;

private:
	struct SShape
	{
		int      partIndex = -1;
		int      type = -1;
		uint32   flags = 0;
		Vec3     center = ZERO;
		Vec3     axis = Vec3(0, 0, 1);
		float    hh = 0.0f, r = 0.0f;
		Matrix33 basis = Matrix33(IDENTITY);
		Vec3     size = ZERO;
		float    scale = 1.0f;
		float    bound = 0.0f;
	};
	struct SSegLimit
	{
		bool  valid = false;
		Quat  frame = Quat(IDENTITY);
		Vec3  mn = ZERO, mx = ZERO;
		int   twist = -1;
		bool  aIsChild = false;
	};
	struct SRope
	{
		IPhysicalEntity*       pEnt = nullptr;
		std::string            root;
		std::string            limitsAttr;
		int                    nSeg = 0;
		float                  length = 0.0f;    //!< the rope's own length (pe_params_rope::length), passed back with the points
		int                    tiedIndex = -1;
		Quat                   qTiedBindInv = Quat(IDENTITY);
		std::vector<float>     len;
		std::vector<Vec3>      bindDir;
		std::vector<int32>     chain;            //!< the rope's joints, root first (nSeg + 1)
		std::vector<SSegLimit> lim;
		std::vector<int>       shapes;
		float                  margin = 0.0f;
		float                  maxTimeStep = 0.01f;
		std::vector<Vec3>      pts, vel;
		Vec3                   tieLocal = Vec3(ZERO);
		bool                   hasTie = false;
		float                  maxMove = 0.0f;
		int                    maxMoveFrame = 0;
		int64                  clamps = 0, collisions = 0, startInside = 0;
		int64                  watchMark = -1;   //!< clamps + collisions + startInside at the last OddRope call (-1 = none since a reset)
		bool                   suspended = false; //!< stopped with a hidden part (pef_disabled, not stepped)
	};
	//! CDF <MMDPartSim>
	struct SPartSim
	{
		std::string              name;        //!< attachment (pendulum / row / rope attachment)
		std::string              rope;        //!< rope root joint ("" when not a rope)
		std::vector<std::string> parts;       //!< "mmdpart_" attachments whose vertices it moves
		bool                     suspended = false;
	};

	void CollectAttachments(ICharacterInstance* pChar);
	void ReadPartSims();
	bool Suspended(const char* attachment) const;
	void ApplySuspension();
	void ResetRope(SRope& r, const std::vector<QuatT>& parts);
	void CreateEditModeGate(ICharacterInstance* pChar);
	void ReadDrape(ICharacterInstance* pChar);
	void ApplyMmdExtras(ICharacterInstance* pChar);
	void CollectPartsAndAux(ICharacterInstance* pChar);
	void BuildStabilizer(ICharacterInstance* pChar);
	void ReadParts(std::vector<QuatT>& out) const;
	static std::vector<SSegLimit> ParseLimits(const std::string& s);
	static void ReadAux(IPhysicalEntity* pAux, int n, std::vector<Vec3>& out);
	Vec3 ClampLimit(const SSegLimit& L, const Quat& dA, const Vec3& p, const Vec3& c, bool& clamped) const;
	Vec3 ResolveCollisions(SRope& r, const Vec3& a, Vec3 c, float L, float f, bool& hard);
	void PostStabilize(SRope& r, float f);
	static void WriteRopeState(SRope& r);
	void StepOrdered(ICharacterInstance* pChar, float dt);

	SMmdSimOptions           m_opt;
	EntityId                 m_entityId = INVALID_ENTITYID;
	int                      m_slot = 0;
	std::string              m_cdf;
	uint32                   m_cdfCrc = 0;
	IPhysicalEntity*         m_host = nullptr;
	int                      m_auxCount = 0;
	int                      m_extrasColliders = 0, m_extrasRopes = 0, m_extrasFailed = 0;
	std::map<IPhysicalEntity*, std::pair<std::string, std::string>> m_ropeInfo; //!< rope -> (root joint, MMD_Limits)
	std::vector<SShape>      m_shapes;
	std::vector<SRope>       m_ropes;
	bool                     m_ropesStuck = false;   //!< StickRopesSideways: ropes not stepped until the next ResetRopes
	std::vector<int>         m_partIds;
	std::vector<int>         m_auxPoints;
	std::vector<QuatT>       m_partPrev, m_partCur;
	std::vector<std::string> m_pendulums, m_rows, m_cloths;
	std::vector<bool>        m_pendulumIsJiggle;
	bool                     m_clothActive = false;
	bool                     m_activeOn = false;      //!< the last SetSimulatorsActive
	uint32                   m_activeGroups = 0;
	std::vector<SPartSim>    m_partSims;
	std::vector<std::string> m_hiddenParts;
	bool                     m_hiddenPartsSet = false;
	std::vector<std::pair<int32, Quat>>      m_drape;          //!< joint id -> relative rotation (bind relative x delta)
	std::shared_ptr<IAnimationOperatorQueue> m_drapeQueue;
	std::shared_ptr<SMmdEditModeGateState>   m_gate;
	std::shared_ptr<CMmdEditModeGate>        m_gateModifier;
	std::shared_ptr<CMmdRopeLength>          m_ropeLength;
	bool                     m_drapeOn = true;
	int                      m_drapePushFrame = -1;
	int                      m_statFrame = 0;
	int64                    m_ropeSubstepsTotal = 0;
	int64                    m_postLimitClamps = 0, m_postCollisions = 0, m_postUnresolved = 0, m_postStartInside = 0, m_postMoves = 0;
	float                    m_postMaxMove = 0.0f;
};

} // namespace CryMMD
