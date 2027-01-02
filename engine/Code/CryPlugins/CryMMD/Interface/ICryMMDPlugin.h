// CryMMD - the engine plugin's interface for other modules (the Sandbox plugin EditorMMD, stages 5b / 5c).
//
// Query it with gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>(); it exists only when the
// project lists CryMMD in its plugins. Header only: the caller links nothing of CryMMD. Everything that crosses the module
// boundary is plain data (no allocation on one side freed on the other).
#pragma once

#include <CrySystem/ICryPlugin.h>
#include <CryEntitySystem/IEntityBasicTypes.h>

struct IEntity;
struct IEntityComponent;

namespace CryMMD
{

//! The component's physics switches (Physics > Hair and Pendulums / Sheets / Jiggle / Ropes).
enum EMmdModelGroupBits : unsigned
{
	eMmdModelGroup_Hair   = 1u << 0,
	eMmdModelGroup_Sheets = 1u << 1,
	eMmdModelGroup_Jiggle = 1u << 2,
	eMmdModelGroup_Ropes  = 1u << 3,
};

//! The runtime state of an entity's MMD Model component (the MMD Tool pane re-reads it every editor idle).
struct SMmdModelState
{
	bool      hasComponent = false;
	bool      loading = false;        //!< character loaded, waiting for the motion to stream in
	bool      running = false;        //!< character loaded and physicalised
	bool      playing = false;        //!< the clock moves
	bool      loop = true;
	bool      resetting = false;      //!< this update shows the first half of a reset
	bool      physicsOn = true;       //!< Physics > Secondary Motion
	int       outlineMode = 0;        //!< Rendering > Outline: 0 off, 1 inside, 2 outside
	bool      mmdFlat = false;        //!< a material of the model uses MmdFlat (only those draw outlines)
	bool      autoRebuild = true;     //!< Physics > Rebuild on Save
	bool      selfStepping = true;    //!< the component steps the ropes (edit mode, sys_physics 0); false: the world does
	bool      rebuilding = false;     //!< the converter runs, or the reload after it is pending
	bool      lastRebuildOk = false;
	unsigned  groups = 0;             //!< EMmdModelGroupBits
	float     frame = 0.0f;           //!< MMD frame (30 per second) of the clock
	float     speed = 1.0f;
	float     startFrame = 0.0f;
	int       frameCount = 0;         //!< length of the motion in MMD frames (0: no motion)
	int       pendulums = 0, rows = 0, cloths = 0, ropes = 0;
	int       rebuildSerial = 0;      //!< +1 every time a rebuild finishes (ok or not)
	long long lastRebuildTime = 0;    //!< time(nullptr) when the last rebuild finished (0: none yet)
	float     lastRebuildSeconds = 0.0f;
	char      cdf[256] = {};          //!< game path of the loaded .cdf
	char      motion[256] = {};       //!< Motion property
	char      animName[128] = {};     //!< the animation that plays
	char      animError[256] = {};    //!< why the motion did not start ("" when it did)
	char      lastRebuild[512] = {};  //!< one line: "running", "copied ...", "FAILED: ...", "" when none
	char      rebuildDiags[2048] = {};//!< warnings / errors of the last rebuild's converter run, one per line ("level CODE: message")
	char      sourcePmx[512] = {};    //!< PMX the rebuild uses ("" = none known)
	// --- camera motion
	bool      hasCamera = false;      //!< a camera motion (.mmdcam) is loaded
	bool      cameraView = false;     //!< "look through the MMD camera" is on (editor: the pane / console switch; game: the view)
	int       cameraKeys = 0;
	int       cameraLastFrame = 0;
	float     cameraFovDeg = 0.0f;    //!< view angle at the shown frame
	char      camera[256] = {};       //!< Camera Motion property (game path of the .mmdcam)
	char      cameraError[256] = {};  //!< why it did not load ("" when it did or none is set)
	// --- music
	int       musicState = 0;         //!< 0 none, 1 decoding, 2 ready, 3 failed
	float     musicOffset = 0.0f;     //!< Music > Offset (frames; positive = the music starts later)
	float     musicVolume = 1.0f;
	bool      musicMute = false;
	bool      musicPlaying = false;   //!< the voice runs
	float     musicSeconds = 0.0f;    //!< length of the decoded music
	int       musicRate = 0;
	float     musicPosition = 0.0f;   //!< s, where the music is (or would be at the shown frame)
	float     musicErrorMs = 0.0f;    //!< audio position - the shown frame's music time, last update
	float     musicMaxErrorMs = 0.0f; //!< largest |error| while running since the music was loaded
	int       musicResyncs = 0;
	int       musicHold = 0;          //!< 0 none, 1 paused, 2 speed outside 0.25-4, 3 before the music, 4 after the end, 5 stalled, 6 jumped
	char      music[256] = {};        //!< Music property
	char      musicFailure[256] = {}; //!< why it did not load ("" when it did)
	char      musicFormat[32] = {};   //!< e.g. MP3, PCM
	// --- group dance
	char      group[64] = {};         //!< Playback > Group ("" = plays on its own)
	float     groupOffset = 0.0f;     //!< Playback > Offset (frames; positive = this model dances later)
	int       groupMembers = 0;       //!< models in the group (0 without a group)
	float     groupSpread = 0.0f;     //!< largest clock difference of the group's playing members now (timeline frames)
	int       ownFrames = 0;          //!< this model's own timeline length (motion + offset, camera, light); frameCount is the group's
	// --- light motion
	bool      hasLight = false;       //!< a light motion (.mmdlight) is loaded
	bool      lightEnabled = true;    //!< Light > Enabled
	bool      lightDriving = false;   //!< this model sets the level's sun now
	int       lightKeys = 0;
	int       lightLastFrame = 0;
	float     lightSunDir[3] = { 0, 0, 1 };      //!< world direction towards the light, as applied last
	float     lightColorScale[3] = { 1, 1, 1 };  //!< colour relative to MMD's default light, as applied last
	char      light[256] = {};        //!< Light Motion property (game path of the .mmdlight)
	char      lightError[256] = {};   //!< why it did not load ("" when it did or none is set)
	char      lightOwner[64] = {};    //!< the entity driving the sun while this model wants it too ("" otherwise)
	// --- the game view with several camera motions
	char      cameraOwner[64] = {};   //!< game mode / launcher: the entity whose MMD camera has the view while this model wants it too ("" otherwise)
	// --- MMD Material tool
	float     outlineWidth = 1.0f;    //!< Rendering > Outline Width (scale of both modes' line width)
	char      mtl[256] = {};          //!< game path of the model's .mtl ("" when none is known)
};

//! one shader public parameter of one sub-material (the MMD Material tool's live edit).
struct SMmdMaterialParam
{
	int   sub = -1;          //!< sub-material index in the model's .mtl
	char  name[32] = {};     //!< public parameter name (the .mtl PublicParams attribute)
	int   components = 1;    //!< 1 = float, 3 / 4 = colour / vector
	float value[4] = {};
};

//! What Windows makes of an audio file (the importer's check).
struct SMmdMusicProbe
{
	bool  ok = false;
	int   sampleRate = 0;
	int   channels = 0;
	float seconds = 0.0f;
	char  format[32] = {};
	char  error[256] = {};
};

//! One switchable part of a model (MMD Model > Parts).
struct SMmdPart
{
	int  kind = 0;          //!< 0 cloth (a VCloth attachment), 1 toggle (a material morph that hides materials), 2 material
	bool off = false;       //!< cloth / material hidden, toggle applied
	char key[160] = {};     //!< the saved key ("cloth:...", "toggle:...", "mat:...")
	char label[160] = {};   //!< UTF-8
};

//! drape preview / bake of a model's VCloth parts (MMD Tool > Drape..., mmd_drapebake).
struct SMmdDrapeSettings
{
	float settleSeconds = 6.0f;   //!< simulated time before the shape is taken (the last 40 % with extra damping)
	float gravityScale = 1.0f;    //!< x the cloth's gravity factor
	float collarHold = 0.0f;      //!< x the cloth's pull towards its skinned shape (0: only the hard-pinned collar holds)
	float marginCm = 0.5f;        //!< added to the radius of every cloth collider
	float armsDownDeg = 35.0f;    //!< the upper arms (MMD 腕, Arm_L / Arm_R) lowered by this much from the bind pose while the cloth
	                              //!< settles (0 = bind pose); allowed only for a cloth that no arm joint skins
};

struct SMmdDrapeState
{
	int   phase = 0;              //!< 0 off, 1 settling, 2 settled (shape taken), 3 baking (converter running / reload)
	bool  hasCloth = false;       //!< the model has a VCloth part
	bool  hasDrapeFile = false;   //!< <model>.drape.json exists next to the .cdf (a baked drape)
	float elapsed = 0.0f;         //!< simulated seconds since the start / restart
	float speedCmPerS = 0.0f;     //!< largest particle speed now
	int   particles = 0;
	SMmdDrapeSettings settings;
	char  message[512] = {};      //!< last result / reason ("" when none)
};

//! outside parent: the model follows a bone of another MMD Model (MMD Model > Attach).
struct SMmdAttachState
{
	bool  attached = false;     //!< Attach To is set
	bool  following = false;    //!< the model followed its bone in the last frame
	bool  staticMesh = false;   //!< the model is a stage (static .cgf; it can follow a bone too, but has none)
	float position[3] = { 0, 0, 0 };  //!< offset, metres in the bone's frame
	float rotation[3] = { 0, 0, 0 };  //!< offset, degrees
	char  target[128] = {};     //!< entity name
	char  bone[128] = {};       //!< converted joint name ("" = the default hand bone)
	char  message[256] = {};    //!< why it does not follow ("" when it does)
};

enum class EMmdDrapeCommand
{
	Start,     //!< bind pose, dance stopped, the cloth settles with the settings
	Restart,   //!< new settings, the cloth starts again from its bind shape
	Bake,      //!< the settled shape -> <model>.drape.json, rebuild and reload; the preview ends
	Cancel,    //!< the preview ends, everything as before
	Remove,    //!< deletes <model>.drape.json and rebuilds (the authored shape)
};

enum class EMmdModelCommand
{
	Play,             //!< Playing on (the inspector's Playing too); restarts the secondary motion at the current frame
	Pause,            //!< Playing off; Frame = the current frame
	Stop,             //!< Playing off, back to Start Frame
	Seek,             //!< value = frame; Frame = value; resets the secondary motion there
	SetSpeed,         //!< value = speed
	SetLoop,          //!< value != 0
	SetStartFrame,    //!< value = frame
	ResetPhysics,
	Rebuild,          //!< run the converter with <model>.physics.json now (Rebuild Physics)
	SetPhysics,       //!< value != 0: Secondary Motion; groups = EMmdModelGroupBits
	SetCameraView,    //!< value != 0: look through the MMD camera (runtime only, not saved)
	SetMusicOffset,   //!< value = frames; a playing music restarts at the new place at once
	SetMusicVolume,   //!< value = 0..1
	SetMusicMute,     //!< value != 0
	SetOutline,       //!< value = 0 off, 1 inside, 2 outside: Rendering > Outline (drawn by MmdFlat / MmdShade materials only)
	ResyncMusic,      //!< restart the playing music at the dance clock's position now (runtime only)
	SetGroupOffset,   //!< value = frames: Playback > Offset of this model (positive = it dances later)
	SetLightEnabled,  //!< value != 0: Light > Enabled
	SetOutlineWidth,  //!< value = scale: Rendering > Outline Width, without a log line (a slider drag sends many)
};

//! record the dance to a video file (MMD Tool > Record..., mmd_record).
struct SMmdRecordSettings
{
	char  output[512] = {};      //!< absolute path: *.mp4 = H.264 + AAC (Media Foundation); anything else = PNG sequence (+ WAV)
	char  entity[128] = {};      //!< the model whose timeline, music and camera are recorded ("" = the first with a dance)
	int   fps = 60;
	int   width = 1920;          //!< even
	int   height = 1080;         //!< even
	float startFrame = -1.0f;    //!< timeline frames (30 per second); < 0 = 0
	float endFrame = -1.0f;      //!< < 0 = the end of the dance (the group's end with a group)
	float preRollSeconds = 1.5f; //!< the secondary motion settles this long at the start frame after a reset (not recorded)
};

//! Progress of the recording (GetRecordState).
struct SMmdRecordState
{
	bool  active = false;        //!< preparing, settling or capturing
	bool  capturing = false;     //!< frames are being written
	bool  lastOk = false;        //!< the last finished recording succeeded
	bool  imageSequence = false; //!< PNG files instead of an MP4 (asked for, or Media Foundation unusable)
	int   framesDone = 0;
	int   framesTotal = 0;
	float timelineFrame = 0.0f;  //!< frame drawn last
	char  output[512] = {};      //!< the file (MP4) or the first PNG of the sequence
	char  message[512] = {};     //!< what happens / happened
};

//! The editor's part of a recording (EditorMMD): the level viewport at the output size, no helpers / gizmos / selection drawn.
struct IMmdRecordHost
{
	virtual ~IMmdRecordHost() {}
	//! Before the first frame; false (with the reason) cancels the recording.
	virtual bool PrepareView(int width, int height, char* message, int messageSize) = 0;
	//! After the last frame, a cancel or a failure.
	virtual void RestoreView() = 0;
};

//! the editor's part of a console command that changes saved properties of MMD Models (EditorMMD): one undo step per command,
//! the editor objects marked modified, so Save writes their layer - as an edit in the MMD Tool. Transport (play, pause, stop, seek,
//! record) never calls it. Without a host (launcher) the change is made alone.
struct IMmdEditHost
{
	virtual ~IMmdEditHost() {}
	//! Before the first change of one command (`what`: the undo step's name).
	virtual void BeginSavedEdit(const char* what) = 0;
	//! Before the properties of `entity` change (its editor object's undo snapshot).
	virtual void BeforeSavedChange(IEntity& entity) = 0;
	//! After the last change: the objects named in BeforeSavedChange are marked modified.
	virtual void EndSavedEdit() = 0;
};

struct ICryMMDPlugin : public Cry::IEnginePlugin
{
	CRYINTERFACE_DECLARE_GUID(ICryMMDPlugin, "{C5D1A7E2-48B3-4F0E-9A26-7B3E5D10C894}"_cry_guid);

	//! Adds (or reuses) the "MMD Model" component on the entity, marked as user-added (saved with the level), with Model =
	//! `cdf` (game path), Motion = `motion` (.caf game path or an animation name; may be empty) and Playing = `playing`.
	//! Returns the component, or nullptr when the entity cannot take it.
	virtual IEntityComponent* AddModelComponent(IEntity& entity, const char* cdf, const char* motion, bool playing) = 0;

	//! Sets Motion of the entity's MMD Model component (the model reloads with it, at its Start Frame) and Playing =
	//! `play`. False when the entity has no MMD Model component.
	virtual bool SetModelMotion(IEntity& entity, const char* motion, bool play) = 0;

	//! The game path of the `.cdf` the entity's MMD Model component shows ("" when it has none).
	virtual const char* GetModelFile(IEntity& entity) = 0;

	//! The files of a model (the `.cdf` game path) were replaced on disk (a re-import): every MMD Model showing it frees
	//! the character and loads it again at its current frame. Returns the number of components that reload.
	virtual int ReloadModel(const char* cdf) = 0;

	// --- the MMD Tool pane

	//! Fills `out` (out.hasComponent false when the entity has no MMD Model component).
	virtual bool GetModelState(IEntity& entity, SMmdModelState& out) = 0;

	//! Runs a command on the entity's MMD Model component. The runtime and the component's properties (Playing, Frame,
	//! Speed, Loop, Start Frame, the physics switches) change together, so the inspector and the saved level agree.
	//! False when the entity has no MMD Model component.
	virtual bool ModelCommand(IEntity& entity, EMmdModelCommand command, float value = 0.0f, unsigned groups = 0) = 0;

	//! The entities that carry an MMD Model component (at most `maxCount` written); returns how many exist.
	virtual int ListModelEntities(EntityId* out, int maxCount) = 0;

	// --- camera motion

	//! Sets Camera Motion of the entity's MMD Model component (game path of a .mmdcam baked for its model; "" removes it). The
	//! camera follows the component's clock; while it is loaded the entity carries a stock Camera component (not saved) whose
	//! transform / FOV are the MMD camera's, so the editor viewport can look through the entity. False without a component.
	virtual bool SetModelCamera(IEntity& entity, const char* mmdcam) = 0;

	// --- music

	//! Sets Music of the entity's MMD Model component (game path of a .mmdmusic or an audio file; "" removes it). With
	//! `useSuggestedOffset` the Offset becomes the one the .mmdmusic suggests. False without a component.
	virtual bool SetModelMusic(IEntity& entity, const char* music, bool useSuggestedOffset) = 0;

	//! Decodes an audio file (absolute path) with Windows' decoders as the runtime does: the importer's check. Any thread.
	virtual bool ProbeMusic(const char* absPath, SMmdMusicProbe& out) = 0;

	// --- group dance

	//! Sets Playback > Group of the entity's MMD Model component ("" = no group). Models with one group name play one timeline:
	//! ModelCommand's transport commands (Play, Pause, Stop, Seek, SetSpeed, SetLoop, SetStartFrame, ResetPhysics) on any member run
	//! on every member, and their clocks are locked. False without a component.
	virtual bool SetModelGroup(IEntity& entity, const char* group) = 0;

	// --- part switches

	//! The parts of the entity's model (at most `maxCount` written; cloths first, then toggles, then materials); returns how many
	//! exist (0 while the character loads or without a component).
	virtual int  GetModelParts(IEntity& entity, SMmdPart* out, int maxCount) = 0;

	//! Switches a part by its key (saved: MMD Model > Parts > Hidden). Off: a cloth / material is hidden, a toggle applied. False
	//! when the entity has no component or its model no such part.
	virtual bool SetModelPart(IEntity& entity, const char* key, bool off) = 0;

	// --- drape bake

	//! A drape command on the entity's MMD Model (settings: Start / Restart; null keeps the current ones). False with no component,
	//! or when the command cannot run (the reason is in GetDrapeState's message).
	virtual bool DrapeCommand(IEntity& entity, EMmdDrapeCommand command, const SMmdDrapeSettings* settings) = 0;
	virtual bool GetDrapeState(IEntity& entity, SMmdDrapeState& out) = 0;

	// --- outside parent

	//! Attaches the entity's MMD Model to a bone of the MMD Model of entity `target` (by name; "" or "none" detaches, the model stays
	//! where it is). bone: converted joint name or PMX name ("" = the target's right hand: 右ダミー, else 右手首). offset6: position
	//! (metres) and rotation (degrees) in the bone's frame, null = zero; keepPlacement: the offset that keeps the model where it is now.
	//! Saved as MMD Model > Attach. False (with the reason in `message`, at most 256 bytes) when it cannot.
	virtual bool SetModelAttach(IEntity& entity, const char* target, const char* bone, const float* offset6, bool keepPlacement, char* message, int messageSize) = 0;
	virtual bool GetModelAttach(IEntity& entity, SMmdAttachState& out) = 0;

	// --- record to video

	//! Starts a recording (fixed step: the clock advances exactly 1 / fps per captured frame, independent of real time). False with
	//! the reason in `message` when it cannot start (one at a time).
	virtual bool StartRecord(const SMmdRecordSettings& settings, char* message, int messageSize) = 0;
	//! Stops a running recording and deletes what it wrote.
	virtual void CancelRecord() = 0;
	virtual void GetRecordState(SMmdRecordState& out) = 0;
	//! The editor plugin registers itself (null: none); without a host the launcher's window is resized (r_Width / r_Height).
	virtual void SetRecordHost(IMmdRecordHost* pHost) = 0;

	// --- light motion

	//! Sets Light > Light Motion of the entity's MMD Model component (game path of a .mmdlight; "" removes it). The light follows the
	//! component's clock and drives the level's sun (direction, colour) while it plays; the level's own sun comes back when it is
	//! disabled, stopped (edit mode) or removed. False without a component.
	virtual bool SetModelLight(IEntity& entity, const char* mmdlight) = 0;

	// --- console changes saved like pane edits

	//! The editor plugin registers itself (null: none).
	virtual void SetEditHost(IMmdEditHost* pHost) = 0;

	// --- MMD Material tool

	//! Sets shader public parameters live: in the engine material of `mtl` (game path of the .mtl) and in the per-instance copies the
	//! MMD Models showing it draw with (material-morph clones, the Outside outline hull). Parameters the sub-material's shader does not
	//! have are skipped. Not saved (the editor writes the .mtl). Returns the number of parameters written into the source material.
	virtual int SetMaterialParams(const char* mtl, const SMmdMaterialParam* params, int count) = 0;

	//! One line on what the active MMD Toon Light key overrides ("TL_Key: Shade Strength 1.8, Stat Depth 1"); "" when nothing.
	virtual void GetToonKeyOverrides(char* out, int outSize) = 0;
};

} // namespace CryMMD
