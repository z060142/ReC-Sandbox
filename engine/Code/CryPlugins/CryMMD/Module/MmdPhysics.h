// CryMMD runtime plugin - secondary motion on CryPhysics.
//
// mmd_phys <cdf> <out.json> [key:value ...]
//
// Spawns the character, physicalises it the way the Character Tool does (a PE_LIVING host with
// dynamics off, CreateCharacterPhysics, CreateAuxilaryPhysics; CharacterDocument.cpp:611-616) and
// steps the physics itself, once per animation frame with a fixed time step, for only the character's
// own entities (TimeStep with ent_flagged_only and pef_update, CharacterDocument.cpp:1843-1886).
// The same recipe works in the launcher and in the Sandbox viewport outside game mode, and it is
// deterministic, so a capture can repeat it. The animation is driven with manual seeking (the
// TrackView path). Joint transforms, rope points and collider parts are written to JSON for the
// offline checks; screenshots can be taken at chosen frames.
#pragma once

#include "CryMMDPlugin.h"

namespace CryMMD
{

struct SPhysCamera
{
	std::string name;
	Vec3        target = ZERO;        //!< entity space
	Vec3        dir = Vec3(0, 1, 0);  //!< from target to camera
	float       dist = 1.0f;
	float       fovDeg = 30.0f;
};

struct SPhysParams
{
	std::string              cdf;
	std::string              outJson;
	std::string              anim;                 //!< animation name or .caf path; empty = no animation (rest test)
	bool                     physics = true;       //!< false = the rigid baseline (same playback, no physics)
	//! with physics:0, still run the CryAnimation pendulum attachments (they step on every character update, without
	//! the job stepping anything): shows whether they work where nothing steps physics (Sandbox edit viewport)
	bool                     pendulumsOnly = false;
	bool                     selfStep = true;      //!< true: the job steps the physics; false: the engine's world step does
	int                      firstFrame = 0;
	int                      lastFrame = -1;       //!< -1 = end of the animation (or firstFrame + restFrames without one)
	int                      rewindAt = -1;        //!< after sampling this frame once, seek back to rewindTo (reset-on-seek check)
	int                      rewindTo = 0;
	int                      restFrames = 300;     //!< frames to run without an animation
	int                      preroll = 60;         //!< frames held at firstFrame before playback (MMD's warm-up)
	int                      substeps = 1;         //!< TimeStep calls per animation frame (stepmode world only)
	float                    frameDt = 1.0f / 30.0f;
	//! true (stepmode:ordered, default): the job steps the character's entities itself in a fixed order -
	//! host, articulated body (once per frame: it records the part history the ropes interpolate), then
	//! every rope in its own substeps (StartStep + DoStep). false (stepmode:world): IPhysicalWorld::TimeStep
	//! with ent_flagged_only, i.e. in the world's entity-list order (the plain engine recipe).
	bool                     orderedStep = true;
	int                      ropeSubsteps = 0;     //!< rope substeps per frame; 0 = ceil(frameDt / rope MaxTimestep)
	bool                     post = true;          //!< post-stabilisation after every rope substep (length, limits, collision)
	bool                     startReset = true;    //!< startreset:0 to skip - reset pendulums, rows, cloth and ropes at the first dance frame (as a seek)
	int                      rowFps = 0;           //!< rowfps:N - set every row's ROW_FPS at runtime (0: as in the CDF)
	int                      drape = -1;           //!< drape:0|1 - the cape drape (CDF <MMDDrape>) off / on; -1 = the cvar mmd_drape
	bool                     split = false;        //!< split:1 - the latched capture without timer holds (t_FixedStep dt / 2, two updates per frame) as with a VCloth, also without one (same row stepping for a baseline)
	int                      fps = 0;              //!< fps:N - engine updates per second of dance time (0: one per MMD frame, 30)
	bool                     rowTiming = false;     //!< rowtiming:1 - per tick frame time and row time accumulators in the dump (measurement)
	bool                     limits = true;        //!< MMD per-axis joint limits (MMD_Limits) in the post-stabilisation
	bool                     latch = true;         //!< two character updates per frame: bones show this frame's step (see StepRunLatched)
	int                      stepLog = 0;          //!< log the order of the character's entities in the world's lists for N frames
	int                      sampleStep = 1;       //!< dump every n-th frame (0 = none)
	//! false: leave ca_VClothMode alone (shows what the engine does by itself, e.g. in the Sandbox edit viewport)
	bool                     vclothGuard = true;
	int                      clothLog = 0;         //!< log the VCloth state for the first N updates of the job
	int                      clothStep = 1;        //!< VCloth particles every n-th dumped frame (0 = none; latched mode only)
	std::vector<int>         sampleFrames;         //!< dump these frames in addition
	std::vector<std::string> joints;               //!< joints to dump; empty = every joint
	bool                     dumpPreroll = false;  //!< also dump the pre-roll frames (frame index -preroll..-1)
	// screenshots
	std::string              shotDir;
	std::string              shotPrefix = "phys";
	std::vector<int>         shotFrames;
	std::vector<std::string> shotViews = { "front" };
	std::vector<SPhysCamera> cameras;
	bool                     follow = true;
	bool                     followRot = false;    //!< named cameras turn with the LowerBody yaw and follow Center in z (close-ups)
	bool                     neutralLight = true;
	float                    ev = 15.0f;
	float                    hour = 9.0f;
	float                    settleSec = 1.0f;
	//! false (shothold:0): take a shot without holding the frame - the image is the frame's first (stepping) update, as in
	//! continuous playback; one view per shot frame. true: hold the frame for settleSec / 20 updates per view (rows and
	//! pendulums keep projecting and relaxing in those updates).
	bool                     shotHold = true;
	bool                     shotSample = false;   //!< shotsample:1 - also dump the pose at the moment each held shot is taken ("h":1)
	float                    fill = 0.0f;          //!< fill light at the camera (shadowless point light, colour multiplier); 0 = none
	float                    fillRadius = 8.0f;
	bool                     castShadow = false;   //!< shadow:1 - the character casts shadows (ENTITY_SLOT_CAST_SHADOW; off by default)
	bool                     drawHelpers = false;  //!< p_draw_helpers for the shots (ropes and proxies)
	std::vector<std::pair<std::string, std::string>> cvars; //!< set for the whole job, restored afterwards
	// rope parameter overrides for experiments (applied to every rope after creation; NaN = keep)
	float                    ropeStiffness = NAN;
	float                    ropeDamping = NAN;
	float                    ropeGravity = NAN;
};

std::unique_ptr<CJob> CreatePhysJob(const SPhysParams& params);

} // namespace CryMMD
