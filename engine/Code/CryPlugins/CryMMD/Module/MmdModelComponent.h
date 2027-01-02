// CryMMD runtime plugin - the "MMD Model" entity component.
//
// Plays a converted MMD model's dance with its secondary motion in the Sandbox edit viewport, in game mode and in the
// launcher, and rebuilds the physics when the model's parameter file changes.
//
// Per frame (ENTITY_EVENT_UPDATE, also in edit mode):
//   1. wait for the character's in-flight update (its pose is the frame sought one update earlier);
//   2. step the character's own CryPhysics entities (host, articulated body, ropes with the post-stabilisation) when the
//      world does not (edit mode, sys_physics 0); in a running game the world steps the ropes;
//   3. advance the clock (frame time x Speed, MMD frames at 30 per second) and seek the animation.
// Pendulums, springs, rows and VCloth step on the character update; the component forces those updates (full skeleton
// every frame, CA_CharacterAuxEditor - off only while the job's pendulums / rows run, MmdEditModeGate.h) and sets every row to step on every update (ROW_FPS 255).
// Reset (play start, loop, seek / scrub, teleport, physics switches, reload): one update with every simulator off at the
// new pose, VCloth forced to its skinned pose for the render of that pose, ropes back to their bind shape, then on.
// Two updates per display frame (cvar mmd_ModelUpdates): after the physics step the component
// starts a second character update itself (mode 1: at the same pose - the latch of the mmd_phys reference captures; mode 2:
// the first update at the half frame, the second at the frame), pendulums and rows at half step each (layer-0 playback
// scale 0.5); the rope state of the step is drawn in the same frame. The next seek then waits for the plugin's BeforeSystem
// step (the second update finishes in SyncAllAnimations), where the observer also gets the pose that was drawn.
#pragma once

#include "MmdCharSim.h"
#include "MmdRebuild.h"
#include "MmdMusic.h"
#include "MmdMaterialMorph.h"
#include "MmdParts.h"
#include "MmdDrapePreview.h"
#include "../Interface/ICryMMDPlugin.h"
#include "../Core/MmdCore/CameraMotion.h"
#include "../Core/MmdCore/LightMotion.h"

#include <Cry3DEngine/IMaterial.h>
#include <CryAnimation/IAnimationPoseModifier.h>
#include <CryEntitySystem/IEntityComponent.h>
#include <CrySchematyc/MathTypes.h>
#include <CrySchematyc/ResourceTypes.h>
#include <CrySchematyc/Reflection/TypeDesc.h>
#include <CrySchematyc/Utils/SharedString.h>
#include <CrySerialization/Decorators/ActionButton.h>

#include <memory>

namespace CryMMD
{

class CMmdModelComponent;

//! Receives the pose of every update (the `mmd_record` job).
struct IMmdModelObserver
{
	virtual ~IMmdModelObserver() {}
	//! The pose of `shownFrame` as drawn: with one update per frame after FinishAnimationComputations, before this update's
	//! physics step; with two updates per frame in the next frame's BeforeSystem step (after the second update).
	virtual void OnPose(CMmdModelComponent& model, float shownFrame) = 0;
	virtual void OnModelGone() = 0;
};

struct SMmdPlaybackParams
{
	inline bool operator==(const SMmdPlaybackParams& r) const
	{
		return bPlaying == r.bPlaying && bLoop == r.bLoop && (float)speed == (float)r.speed && (float)frame == (float)r.frame &&
		       (float)startFrame == (float)r.startFrame && (int)preRoll == (int)r.preRoll && group == r.group && (float)offset == (float)r.offset;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdPlaybackParams>& desc)
	{
		desc.SetGUID("{6B1E2F7A-3C84-4D59-9E06-8A2D4C71B3F5}"_cry_guid);
		desc.SetLabel("Playback");
		desc.AddMember(&SMmdPlaybackParams::bPlaying, 'play', "Playing", "Playing",
			"Plays the motion, also in the editor viewport without game mode. Switching it on restarts the secondary motion "
			"at the current frame (a reset); in game mode and in the launcher the dance starts at Start Frame when this is on.", false);
		desc.AddMember(&SMmdPlaybackParams::bLoop, 'loop', "Loop", "Loop",
			"At the end, go back to Start Frame (with a reset) instead of stopping.", true);
		desc.AddMember(&SMmdPlaybackParams::speed, 'sped', "Speed", "Speed",
			"Playback speed. The secondary motion follows (slow motion swings slowly too).", 1.0f);
		desc.AddMember(&SMmdPlaybackParams::frame, 'fram', "Frame", "Frame",
			"MMD frame (30 per second) to go to. Editing it seeks there and resets the secondary motion; it is not updated "
			"while playing (mmd_status prints the current frame), it is set to the current frame when Playing is switched off.", 0.0f);
		desc.AddMember(&SMmdPlaybackParams::startFrame, 'strt', "StartFrame", "Start Frame",
			"Frame the dance starts from in game mode, in the launcher and when it loops.", 0.0f);
		desc.AddMember(&SMmdPlaybackParams::preRoll, 'prer', "PreRoll", "Pre-roll",
			"Extra updates to hold the pose after a reset before the clock moves (lets cloth settle). 0 = the clock moves on after one update, as the reference captures.", 0);
		desc.AddMember(&SMmdPlaybackParams::group, 'grup', "Group", "Group",
			"Group dance: models with the same group name play one timeline - play, pause, stop, seek, speed, loop and Start Frame "
			"from the MMD Tool pane (or mmd_group) act on all of them, their clocks are locked to each other, and they loop together when the "
			"longest one ends. Empty: the model plays on its own. The MMD Tool's Group button sets it.", Schematyc::CSharedString());
		desc.AddMember(&SMmdPlaybackParams::offset, 'goff', "Offset", "Offset (frames)",
			"Frames this model's dance runs behind the timeline (30 per second; positive = later, for a canon or a delayed formation; "
			"negative = earlier). Before its start the model holds the dance's first pose, after its end the last pose. Frame, Start Frame, "
			"the music and the MMD camera stay on the timeline.", 0.0f);
	}

	bool                                       bPlaying = false;
	bool                                       bLoop = true;
	Schematyc::Range<0, 8, 0, 2>               speed = 1.0f;
	Schematyc::Range<0, 100000, 0, 6000>       frame = 0.0f;
	Schematyc::Range<0, 100000, 0, 6000>       startFrame = 0.0f;
	Schematyc::Range<0, 300, 0, 60, int>       preRoll = 0;
	Schematyc::CSharedString                   group;
	Schematyc::Range<-100000, 100000, -600, 600> offset = 0.0f;
};

struct SMmdPhysicsParams
{
	inline bool operator==(const SMmdPhysicsParams& r) const
	{
		return bEnabled == r.bEnabled && bHair == r.bHair && bSheets == r.bSheets && bJiggle == r.bJiggle && bRopes == r.bRopes &&
		       sourcePmx == r.sourcePmx && bAutoRebuild == r.bAutoRebuild;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdPhysicsParams>& desc)
	{
		desc.SetGUID("{0F5C9A31-7D2E-4B86-A1C4-5E93D0B827AC}"_cry_guid);
		desc.SetLabel("Physics");
		desc.AddMember(&SMmdPhysicsParams::bEnabled, 'phen', "Enabled", "Secondary Motion",
			"Off: the model plays exactly as the baked animation (no physics, no simulated attachments).", true);
		desc.AddMember(&SMmdPhysicsParams::bHair, 'phha', "Hair", "Hair and Pendulums",
			"Pendulum attachments other than jiggle: hair, ribbons, necktie, stethoscope.", true);
		desc.AddMember(&SMmdPhysicsParams::bSheets, 'phsh', "Sheets", "Sheets (rows)",
			"Pendulum rows (skirt). The VCloth parts (cape) are not switchable per model.", true);
		desc.AddMember(&SMmdPhysicsParams::bJiggle, 'phji', "Jiggle", "Jiggle",
			"Jiggle pendulums (mmdjig_*).", true);
		desc.AddMember(&SMmdPhysicsParams::bRopes, 'phro', "Ropes", "Ropes",
			"CryPhysics ropes (clock, belts). Off: they follow the animation.", true);
		desc.AddMember(&SMmdPhysicsParams::sourcePmx, 'phpm', "SourcePmx", "Source PMX",
			"The PMX the model was converted from (absolute path), for Rebuild Physics (the converter runs again with the "
			"<model>.physics.json next to the .cdf). Leave it empty for a model imported in Sandbox: the import record "
			"<model>.mmdmodel next to the .cdf names the PMX.", Schematyc::CSharedString());
		desc.AddMember(&SMmdPhysicsParams::bAutoRebuild, 'phar', "AutoRebuild", "Rebuild on Save",
			"Rebuild and reload as soon as <model>.physics.json next to the .cdf is saved.", true);
	}

	bool                      bEnabled = true;
	bool                      bHair = true;
	bool                      bSheets = true;
	bool                      bJiggle = true;
	bool                      bRopes = true;
	Schematyc::CSharedString  sourcePmx;
	bool                      bAutoRebuild = true;
};

//! Camera motion.
struct SMmdCameraParams
{
	inline bool operator==(const SMmdCameraParams& r) const { return motion == r.motion && bInGame == r.bInGame; }
	static void ReflectType(Schematyc::CTypeDesc<SMmdCameraParams>& desc)
	{
		desc.SetGUID("{9B47C2E1-5A06-4F3D-8E21-C4D7A30F6B92}"_cry_guid);
		desc.SetLabel("Camera");
		desc.AddMember(&SMmdCameraParams::motion, 'cmot', "Motion", "Camera Motion",
			"MMD camera motion (.mmdcam, imported from a camera VMD for this model). It follows the dance's clock (seek, scrub, "
			"loop, speed) and the entity's transform. Look through it: MMD Tool > Look through MMD Camera, console mmd_camera 1, "
			"or the viewport's Camera Entity menu.", Schematyc::CSharedString());
		desc.AddMember(&SMmdCameraParams::bInGame, 'cgam', "InGame", "Use in Game",
			"In game mode and in the launcher the view is the MMD camera (mmd_camera 0 switches it off at runtime). With several models "
			"using it, the one whose entity name comes first in alphabetical order has the view.", true);
	}

	Schematyc::CSharedString motion;
	bool                     bInGame = true;
};

//! Light motion: drives the level's sun on the dance's clock.
struct SMmdLightParams
{
	inline bool operator==(const SMmdLightParams& r) const { return motion == r.motion && bEnabled == r.bEnabled; }
	static void ReflectType(Schematyc::CTypeDesc<SMmdLightParams>& desc)
	{
		desc.SetGUID("{5E2C8A41-93D7-4B1F-A6E0-27C4D9B13F58}"_cry_guid);
		desc.SetLabel("Light");
		desc.AddMember(&SMmdLightParams::motion, 'lmot', "Motion", "Light Motion",
			"MMD light motion (.mmdlight, imported from the light keys of a VMD). While it plays, the level's sun takes its direction "
			"(turned with the entity) and its colour (relative to MMD's default light, times the level's own sun colour), on the "
			"dance's clock (play, pause, seek, group, recording). Edit mode: from Play until Stop; game mode / launcher: always. The "
			"level's own sun comes back when it is switched off, on Stop, or when the model goes. One model drives the sun at a time "
			"(of the models that want it, the one whose entity name comes first in alphabetical order; the others show "
			"'waiting').", Schematyc::CSharedString());
		desc.AddMember(&SMmdLightParams::bEnabled, 'lena', "Enabled", "Enabled",
			"Off: the light motion stays assigned but the level's own sun is used.", true);
	}

	Schematyc::CSharedString motion;
	bool                     bEnabled = true;
};

//! The dance's music.
struct SMmdMusicParams
{
	inline bool operator==(const SMmdMusicParams& r) const
	{
		return music == r.music && (float)offsetFrames == (float)r.offsetFrames && (float)volume == (float)r.volume && bMute == r.bMute;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdMusicParams>& desc)
	{
		desc.SetGUID("{E3A1C6D4-7B25-4F98-A0C2-5D81B4E9F376}"_cry_guid);
		desc.SetLabel("Music");
		desc.AddMember(&SMmdMusicParams::music, 'mmus', "Music", "Music",
			"The dance's music: an MMD Music asset (.mmdmusic, imported by dropping an audio file on the Asset Browser) or an audio file "
			"Windows can decode (mp3, wav, m4a, flac, wma). It follows the dance's clock: play, pause, seek, scrub, loop, Start Frame; "
			"at Speed != 1 the pitch follows (0.25-4, else silent).", Schematyc::CSharedString());
		desc.AddMember(&SMmdMusicParams::offsetFrames, 'moff', "OffsetFrames", "Offset (frames)",
			"Dance frame at which the music starts (30 per second; positive = the music starts later, negative = it started before frame 0). "
			"The dance's readme usually names it.", 0.0f);
		desc.AddMember(&SMmdMusicParams::volume, 'mvol', "Volume", "Volume", "0..1", 1.0f);
		desc.AddMember(&SMmdMusicParams::bMute, 'mmut', "Mute", "Mute", "Silent; the music keeps its place (unmuting is in time).", false);
	}

	Schematyc::CSharedString             music;
	Schematyc::Range<-100000, 100000, -6000, 6000> offsetFrames = 0.0f;
	Schematyc::Range<0, 1, 0, 1>         volume = 1.0f;
	bool                                 bMute = false;
};

//! Minimum graphics setting at which the model casts shadows: the stock components' "Minimum Shadow Graphics" values
//! (CryDefaultEntities BaseMeshComponent.h EMiniumSystemSpec: None, Low = always, Medium, High, Very High) with our own type GUID.
enum class EMmdShadowSpec
{
	None = 0,
	Low,
	Medium,
	High,
	VeryHigh
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdShadowSpec>& desc)
{
	desc.SetGUID("{C2F47A90-3B6E-4E1D-9A85-7D0E61B3F428}"_cry_guid);
	desc.SetLabel("Minimum Shadow Graphics");
	desc.SetDescription("Minimum graphics setting (sys_spec) at which the model casts shadows");
	desc.SetDefaultValue(EMmdShadowSpec::Low);
	desc.AddConstant(EMmdShadowSpec::None, "None", "None");
	desc.AddConstant(EMmdShadowSpec::Low, "Low", "Low");
	desc.AddConstant(EMmdShadowSpec::Medium, "Medium", "Medium");
	desc.AddConstant(EMmdShadowSpec::High, "High", "High");
	desc.AddConstant(EMmdShadowSpec::VeryHigh, "VeryHigh", "Very High");
}

//! Edge lines: two kinds, drawn only by MmdFlat materials whose Outline Edge is 1.
enum class EMmdOutlineMode
{
	Off,
	Inside,  //!< screen-space line on the character's own pixels (MmdFlat forward pass, MmdOutline.cfi)
	Outside, //!< MMD-style inverted hull outside the silhouette (MmdFlat %MMD_HULL as the skins' overlay material)
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdOutlineMode>& desc)
{
	desc.SetGUID("{5B0E2C71-9D4A-4E86-A3F1-C82D6B19E740}"_cry_guid);
	desc.SetLabel("Outline Mode");
	desc.SetDescription("Edge lines: Off, Inside (screen-space line inside the silhouette) or Outside (MMD-style edge outside the silhouette)");
	desc.SetDefaultValue(EMmdOutlineMode::Outside);   // new models draw the MMD edge (was Off)
	desc.AddConstant(EMmdOutlineMode::Off, "Off", "Off");
	desc.AddConstant(EMmdOutlineMode::Inside, "Inside", "Inside");
	desc.AddConstant(EMmdOutlineMode::Outside, "Outside", "Outside");
}

//! Rendering settings.
struct SMmdRenderParams
{
	inline bool operator==(const SMmdRenderParams& r) const { return castShadowSpec == r.castShadowSpec && outline == r.outline && outlineWidth == r.outlineWidth; }
	static void ReflectType(Schematyc::CTypeDesc<SMmdRenderParams>& desc)
	{
		desc.SetGUID("{8E3D51B7-A240-4C6F-B9E8-03F7C25D1A64}"_cry_guid);
		desc.SetLabel("Rendering");
		desc.AddMember(&SMmdRenderParams::castShadowSpec, 'shad', "ShadowSpec", "Cast Shadows",
			"Minimum graphics setting at which the model (every skin, cloth and attached part) casts shadows - in the editor, in game mode, "
			"in the launcher. None: no shadow. Receiving shadows is not affected.", EMmdShadowSpec::Low);
		desc.AddMember(&SMmdRenderParams::outline, 'outm', "OutlineMode", "Outline", kOutlineHelp, EMmdOutlineMode::Outside);
		desc.AddMember(&SMmdRenderParams::outlineWidth, 'outw', "OutlineWidth", "Outline Width", kOutlineWidthHelp, 1.0f);
	}
	//! Custom so that levels saved by an older version (bool "Outline") load: true -> Outside, false -> Off.
	void Serialize(Serialization::IArchive& archive);

	static constexpr const char* kOutlineHelp =
		"Edge lines on this model, drawn by materials using the MmdFlat shader whose Outline Edge is 1 (the PMX edge flag), in their "
		"Outline Color / Width. Inside: a screen-space line on the model's own pixels (no extra draw). Outside: the MMD edge - a band "
		"outside the silhouette (each skin is drawn a second time). Illum materials draw no line. Console: mmd_outline off|inside|outside [entity].";
	static constexpr const char* kOutlineWidthHelp =
		"Scale of the edge line width of both outline modes (1 = the materials' Outline Width: about 1.2 pixels at 1080 lines for the "
		"common PMX edge size 1; still at most 3 mm per unit in the world, so far models thin out). 0.03 .. 7.9.";

	EMmdShadowSpec  castShadowSpec = EMmdShadowSpec::Low;
	EMmdOutlineMode outline = EMmdOutlineMode::Outside;   // default (a level that stores a value keeps it)
	float           outlineWidth = 1.0f;                 // per-entity scale of the line width
};

//! Part switches (MmdParts.h): the parts of the model that are off.
struct SMmdPartsParams
{
	inline bool operator==(const SMmdPartsParams& r) const { return hidden == r.hidden; }
	static void ReflectType(Schematyc::CTypeDesc<SMmdPartsParams>& desc)
	{
		desc.SetGUID("{4C8E2A17-95D3-4B6F-8E1A-D37C05B9F264}"_cry_guid);
		desc.SetLabel("Parts");
		desc.AddMember(&SMmdPartsParams::hidden, 'phid', "Hidden", "Hidden Parts",
			"Parts of the model that are switched off, separated by ';': cloth:<VCloth attachment> (not drawn, no shadow or outline, not "
			"simulated; its materials are hidden in the other skins too), toggle:<material morph id> (a PMX morph that hides materials, "
			"applied), mat:<material> (one material hidden). Set them with the MMD Tool's Parts menu or mmd_part.", Schematyc::CSharedString());
	}

	Schematyc::CSharedString hidden;
};

//! Outside parent (MMD's 外部親): the model follows a bone of another MMD Model every frame - a prop in a hand, a hat on a head.
//! The offset is in the bone's frame as MMD uses it (the bone's rest frame has the world axes; it turns and moves with the bone).
struct SMmdAttachParams
{
	inline bool operator==(const SMmdAttachParams& r) const
	{
		return target == r.target && bone == r.bone && position == r.position && rotation == r.rotation;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdAttachParams>& desc)
	{
		desc.SetGUID("{7C2B94E1-0D5A-4F38-9B6E-A41F3C8D2E57}"_cry_guid);
		desc.SetLabel("Attach");
		desc.AddMember(&SMmdAttachParams::target, 'atgt', "Target", "Attach To",
			"Name of the entity (an MMD Model) whose bone this model follows every frame - dance, pause, seek, group playback. Empty: free. "
			"The MMD Tool's Attach row or mmd_attach set it; dropping a prop on a character attaches it to the right hand.", Schematyc::CSharedString());
		desc.AddMember(&SMmdAttachParams::bone, 'abon', "Bone", "Bone",
			"Joint of the target's model (the converted name, e.g. Dummy_R; the MMD Tool lists the PMX names). Empty: the right hand "
			"(右ダミー, else 右手首).", Schematyc::CSharedString());
		desc.AddMember(&SMmdAttachParams::position, 'apos', "Position", "Offset Position",
			"Metres in the bone's frame (MMD: the bone's rest frame has the world axes and turns with the bone).", Vec3(ZERO));
		desc.AddMember(&SMmdAttachParams::rotation, 'arot', "Rotation", "Offset Rotation",
			"Degrees (x, y, z) in the bone's frame.", Vec3(ZERO));
	}

	Schematyc::CSharedString target;
	Schematyc::CSharedString bone;
	Vec3                     position = Vec3(ZERO);
	Vec3                     rotation = Vec3(ZERO);
};

//! The two buttons. The functor captures the EntityId by value, never a pointer: the property row clones it and
//! outlives the component (CineGradeComponent.h).
struct SMmdActions
{
	inline bool operator==(const SMmdActions&) const { return true; }
	void        Serialize(Serialization::IArchive& archive);
	void        SetOwnerEntity(EntityId id) { m_owner = id; }

private:
	EntityId m_owner = INVALID_ENTITYID;
};

inline void ReflectType(Schematyc::CTypeDesc<SMmdActions>& desc)
{
	desc.SetGUID("{A8D3E5C2-61F4-4C0B-9B57-2E7F10C4D963}"_cry_guid);
	desc.SetLabel("Actions");
	desc.SetDescription("Reset Physics, Rebuild Physics");
}

class CMmdModelComponent final : public IEntityComponent
{
public:
	static void ReflectType(Schematyc::CTypeDesc<CMmdModelComponent>& desc)
	{
		desc.SetGUID("{3D7A9C15-E2B8-4F60-8D41-B5C6F09E2A78}"_cry_guid);
		desc.SetEditorCategory("Geometry");
		desc.SetLabel("MMD Model");
		desc.SetDescription(
			"A converted MikuMikuDance model playing its dance with secondary motion (hair, skirt, cape, jiggle, ropes), "
			"also in the editor viewport without game mode. Tune <model>.physics.json next to the .cdf and save: the "
			"physics is rebuilt and reloaded. Console: mmd_play, mmd_pause, mmd_seek, mmd_reset, mmd_rebuild, mmd_status.");
		desc.SetIcon("icons:General/Mannequin.ico");
		desc.SetComponentFlags({ IEntityComponent::EFlags::Transform, IEntityComponent::EFlags::Singleton });
		desc.AddMember(&CMmdModelComponent::m_model, 'mmdl', "Model", "Model", "Converted MMD character (.cdf).", Schematyc::CharacterFileName());
		desc.AddMember(&CMmdModelComponent::m_motion, 'mmot', "Motion", "Motion",
			"Baked dance (.caf, or an animation name of the model's .chrparams). Empty: the model stands still.", Schematyc::AnyLowLevelAnimationName());
		desc.AddMember(&CMmdModelComponent::m_playback, 'mpbk', "Playback", "Playback", "", SMmdPlaybackParams());
		desc.AddMember(&CMmdModelComponent::m_physics, 'mphy', "Physics", "Physics", "", SMmdPhysicsParams());
		desc.AddMember(&CMmdModelComponent::m_camera, 'mcam', "Camera", "Camera", "", SMmdCameraParams());
		desc.AddMember(&CMmdModelComponent::m_light, 'mlgt', "Light", "Light", "", SMmdLightParams());
		desc.AddMember(&CMmdModelComponent::m_musicParams, 'mmsc', "Music", "Music", "", SMmdMusicParams());
		desc.AddMember(&CMmdModelComponent::m_render, 'mrnd', "Rendering", "Rendering", "", SMmdRenderParams());
		desc.AddMember(&CMmdModelComponent::m_partsParams, 'mprt', "Parts", "Parts", "", SMmdPartsParams());
		desc.AddMember(&CMmdModelComponent::m_attach, 'matt', "Attach", "Attach", "", SMmdAttachParams());
		desc.AddMember(&CMmdModelComponent::m_actions, 'mact', "Actions", "Actions", "", SMmdActions());
	}

	CMmdModelComponent() = default;
	virtual ~CMmdModelComponent() override;

	// IEntityComponent
	virtual void                    Initialize() override;
	virtual Cry::Entity::EventFlags GetEventMask() const override;
	virtual void                    ProcessEvent(const SEntityEvent& event) override;
	virtual void                    OnShutDown() override;
	// ~IEntityComponent

	// runtime control (console commands, buttons); none of these change the saved properties except SetSourcePmx
	//! Starts the clock with a play-start reset at the pending frame (a seek requested in the same frame wins); false (nothing
	//! done) when the model is already playing.
	bool        Play();
	void        Pause();
	void        Stop();
	void        SeekTo(float frame);
	void        SetSpeed(float speed);
	void        SetLoop(bool loop);
	//! Sets the Rendering > Cast Shadows property from code (mmd_shadow) and applies it.
	void        SetCastShadowSpec(EMmdShadowSpec spec);
	//! Sets the Rendering > Outline property from code (mmd_outline, the pane) and applies it.
	void        SetOutline(EMmdOutlineMode mode);
	//! Sets the Rendering > Outline Width property (scale of the line width) from code (mmd_outlinewidth).
	void        SetOutlineWidth(float scale, bool log = true);
	//! public parameters of the model's .mtl (`mtl` game path) set live (MMD Material tool): when this component shows that
	//! .mtl, its skins' materials, their material-morph clones and the Outside hull get them. pWritten: the materials written already
	//! (the named engine material first); the ones written here are added.
	void        OnMaterialParams(const char* mtl, const SMmdMaterialParam* params, int count, std::vector<IMaterial*>& written);
	void        ResetPhysics();
	//! drapeCapture: a drape capture to bake first (MmdRebuild.h)
	void        RequestRebuild(const std::string& drapeCapture = std::string());
	void        SetGroups(uint32 groups, bool physicsOn);
	void        SetSourcePmx(const char* path);
	//! Load / reload the character from the properties (model, motion), keeping the clock.
	void        Reload();
	//! Sets the properties from code (mmd_spawn) and loads.
	void        Configure(const char* cdf, const char* motion, bool playing);
	//! Sets the Motion property (and Playing) from code - a motion dropped on the entity in the editor - and loads it at
	//! Start Frame.
	void        SetMotion(const char* motion, bool play);
	//! Sets the Camera Motion property from code (a camera asset dropped on the entity, the MMD Tool pane) and loads it.
	void        SetCameraMotion(const char* mmdcam);
	//! Sets Music from code (an MMD Music asset dropped on the entity, the MMD Tool pane, mmd_music) and loads it; with
	//! `useSuggestedOffset` the offset becomes the one the .mmdmusic descriptor suggests (when it has one).
	void        SetMusic(const char* music, bool useSuggestedOffset);
	void        SetMusicOffset(float frames);
	void        SetMusicVolume(float volume, bool mute);
	CMmdMusicPlayer& MusicPlayer()       { return *m_pMusic; }
	const SMmdMusicParams& MusicParams() const { return m_musicParams; }
	//! Look through the MMD camera (runtime switch; the editor plugin follows it with the viewport, the game with the view).
	void        SetCameraView(bool on);
	bool        CameraView() const       { return m_viewRt; }
	bool        HasCamera() const        { return !m_cam.keys.empty(); }
	//! The MMD camera at the shown frame, world space (orthonormal) and its vertical FOV in radians (unclamped).
	const Matrix34& CameraWorld() const  { return m_camWorld; }
	float       CameraFov() const        { return m_camFov; }
	float       CameraFrame() const      { return m_camFrame; }
	// --- light motion (MmdLight.cpp)
	//! Sets Light > Light Motion from code (an MMD Light asset dropped on the entity, the pane, mmd_light) and loads it.
	void        SetLightMotion(const char* mmdlight);
	//! Sets Light > Enabled from code.
	void        SetLightEnabled(bool on);
	bool        HasLight() const         { return !m_lightMotion.keys.empty(); }
	bool        LightEnabled() const     { return m_light.bEnabled; }
	//! This model drives the sun now (of the models that want it, the one whose entity name sorts first).
	bool        LightDriving() const     { return m_lightDriving; }
	//! The entity that drives the sun while this model wants it but another one wins ("" otherwise).
	const std::string& LightOwner() const { return m_lightOwner; }
	const char* LightProperty() const    { return m_light.motion.c_str(); }
	const std::string& LightError() const { return m_lightError; }
	int         LightKeys() const        { return int(m_lightMotion.keys.size()); }
	int         LightLastFrame() const   { return int(m_lightMotion.LastFrame()); }
	//! The light motion wants the sun in this frame: enabled, loaded and (edit mode) live since the last Play / seek.
	bool        WantsLight() const;
	//! Plugin BeforeRender step: of the models that want the sun, the one whose entity name sorts first (case-insensitive, ties by
	//! entity id) sets it (direction, colour) at its shown frame - the same rule alone, in a group, in game mode and the launcher; the
	//! others wait, and one log line names the winner whenever that set changes. With none the level's sun comes back.
	//! The level's values are taken when the override starts and whenever something else (time of day) set them.
	static void ApplyLightAll();
	//! Gives the sun back now if this model drives it (shutdown, level unload).
	void        ReleaseLight(const char* why);
	//! One line for mmd_light / mmd_status.
	std::string LightStatus() const;
	//! The light as applied last (world sun direction, colour scale; valid while LightDriving()).
	const Vec3& LightSunDir() const      { return m_lightSunDir; }
	const Vec3& LightColorScale() const  { return m_lightScale; }

	//! Plugin BeforeFinalizeCamera step: in game mode / the launcher the system view is the MMD camera (exact FOV; the stock Camera
	//! component's own view is never activated) of the model looking through its camera whose entity name sorts first
	//! (case-insensitive, ties by entity id) - the light's rule; the others wait, and one log line names the winner whenever
	//! that set changes. Before, the order of registration decided.
	static void FinalizeCameraAll();
	//! Game mode / launcher: the entity whose MMD camera has the view while this model wants it too ("" otherwise).
	const std::string& CameraOwner() const { return m_camOwner; }

	//! The model's files were replaced on disk (re-import): free the character, clear the CDF cache, load it again at the
	//! current frame two updates later (the rebuild's reload path).
	void        ReloadFromDisk();
	const char* ModelProperty() const    { return m_model.value.c_str(); }
	//! The source PMX the rebuild uses: Source PMX / mmd_source, else the "source" of the import record
	//! <model>.mmdmodel next to the .cdf (written by the editor importer); "" when neither exists.
	std::string SourcePmx() const;

	std::string Status() const;
	//! The state the MMD Tool pane shows (ICryMMDPlugin::GetModelState).
	void        FillState(SMmdModelState& out) const;
	//! A command of the MMD Tool pane (ICryMMDPlugin::ModelCommand): the runtime and the properties change together, as if
	//! the inspector had been edited (Playing, Frame, Speed, Loop, Start Frame, the physics switches).
	void        Command(EMmdModelCommand command, float value, unsigned groups);
	//! drape preview / bake (MMD Tool > Drape..., mmd_drapebake, MmdDrapePreview.h). False when it cannot run (DrapeMessage says why).
	bool        DrapeCommand(EMmdDrapeCommand command, const SMmdDrapeSettings* settings);
	void        FillDrapeState(SMmdDrapeState& out) const;
	//! mmd_drapebake dump: the capture file Bake would write (measurements; the entity must be the selected / first model)
	bool        DumpDrapeCapture(const char* absPath, std::string& message) const;
	const std::string& DrapeMessage() const { return m_drapeMessage; }
	bool        DrapeActive() const       { return m_drape.Active(); }
	//! Absolute path of <model>.drape.json next to the loaded .cdf ("" before a load).
	std::string DrapeFilePath() const;
	// group dance (MmdCore/GroupClock.h)
	const char* GroupName() const        { return m_playback.group.c_str(); }
	float       GroupOffset() const      { return (float)m_playback.offset; }
	//! Playback > Group from code (pane, mmd_group, mmd_spawn); "" leaves the group. No reset.
	void        SetGroup(const char* name);
	//! Playback > Offset from code; the pose changes at once (a reset at the current frame).
	void        SetGroupOffset(float frames);
	//! The live members of a group (empty name: none).
	static std::vector<CMmdModelComponent*> GroupMembers(const char* name);
	//! A transport command for every member of this model's group (or this model alone when it has none): Play starts all at this
	//! model's frame with one reset each; Pause, Stop, Seek, SetSpeed, SetLoop, SetStartFrame, ResetPhysics as Command on each.
	void        GroupCommand(EMmdModelCommand command, float value);
	//! True for the commands GroupCommand passes to the whole group.
	static bool IsGroupTransport(EMmdModelCommand command);
	//! Largest difference of the members' drawn frames (timeline frames) now, counting only running, playing members not in a reset.
	static float GroupSpread(const char* name, int* pMembers = nullptr);
	//! Every member's group length (the longest m_frameCount of its group); every frame in BeforeSystemAll and on group changes.
	static void RefreshGroupFrames();
	//! Loop / end frame of the timeline: the longer of this model's own (motion + offset, camera) and its group's longest.
	int         EndFrame() const         { return std::max(m_frameCount, m_groupFrames); }
	//! Motion frame shown at timeline frame `timeline` (offset applied, clamped to the motion).
	float       LocalFrame(float timeline) const;
	float       CurrentFrame() const     { return m_clock; }
	//! Timeline frame of the pose drawn in this frame.
	float       ShownFrame() const       { return m_shownFrame; }
	//! Updates the clock still holds after the last reset (Pre-roll).
	int         PreRollLeft() const      { return m_preRollLeft; }
	//! recording: runtime overrides while a recording runs - loop off, speed 1, no music voice (the recorder writes the music
	//! into the file), and `preRollUpdates` updates held after each reset instead of Pre-roll. Off restores them. The properties are
	//! not touched (the level is not modified).
	void        SetRecordMode(bool on, int preRollUpdates);
	bool        RecordMode() const       { return m_recording; }
	//! after the recorder put the transport back (its seek makes the light live): the light as before the recording.
	void        RestoreRecordLight()     { m_lightLive = m_recSavedLightLive || m_playingRt; }
	//! The frame the transport is at: the target of a requested reset (seek / play start) that the next update applies,
	//! else the clock.
	float       PendingFrame() const     { return m_resetPhase == 1 ? m_resetTarget : m_clock; }
	int         FrameCount() const       { return m_frameCount; }
	bool        IsRunning() const        { return m_state == EState::Running; }
	bool        IsPlaying() const        { return m_playingRt; }
	//! The update shows a pose with the simulators off (the first half of a reset): not a sample of the motion.
	bool        IsResetting() const      { return m_resetPhase != 0; }
	bool        IsRebuilding() const     { return (m_rebuild && m_rebuild->IsRunning()) || m_reloadPending; }
	const char* CdfPath() const          { return m_loadedCdf.c_str(); }
	int         Slot() const             { return m_slot; }
	CMmdCharSim& Sim()                   { return m_sim; }
	//! Part switches: the list of the loaded character (built after the load; empty before), the saved state.
	const CMmdParts& Parts() const       { return m_partsRt; }
	const char* PartsHidden() const      { return m_partsParams.hidden.c_str(); }
	//! Parts > Hidden from code (pane, mmd_part); applied in the next update.
	void        SetPartsHidden(const char* list);
	//! Switches one part by key / name; false with a message when the model has no such part.
	bool        SetPartOff(const char* name, bool off, string& message);
	// --- outside parent
	//! Attaches to `target`'s bone (empty bone: the default hand bone; a PMX name is accepted) with the offset (pos metres, rot degrees;
	//! null = zero), or with the offset that keeps the model where it is now (keepPlacement). target "" detaches (the model stays where
	//! it is). False with a message when it cannot (no such entity, no MMD Model, unknown bone, a cycle).
	bool        SetAttach(const char* target, const char* bone, const float* offset6, bool keepPlacement, string& message);
	const SMmdAttachParams& AttachParams() const { return m_attach; }
	bool        AttachFollowing() const  { return m_attFollowing; }
	const std::string& AttachMessage() const { return m_attMessage; }
	//! The joint name `bone` resolves to on the character (CE joint name, or a PMX name through the model's sidecar); -1 when unknown.
	static int  ResolveJoint(ICharacterInstance* pChar, const char* cdf, const char* bone, std::string* pName = nullptr);
	//! The default bone of a model for a prop: 右ダミー, 右手先, 右手首 (or Dummy_R, Wrist_R), else its first PMX bone; "" without a character.
	static std::string DefaultAttachBone(ICharacterInstance* pChar, const char* cdf);
	//! Plugin BeforeRender step (after the animations are synchronised): every attached model goes to its bone (targets first).
	static void ApplyAttachmentsAll();
	//! The world frame of the target bone now (MMD convention: the deformation of the bone's rest frame); false when unresolved.
	bool        AttachFrame(Matrix34& out, std::string* pWhy = nullptr);
	//! True when the model is static scenery (a stage .cgf in its slot).
	bool        IsStaticMesh() const     { return m_staticMesh; }

	//! PMX material morphs of this instance: weights from the pose, mmd_morph overrides.
	CMmdMaterialMorphs& MaterialMorphs() { return m_matMorph; }
	//! Runtime weight override of a morph played by a morph frame (vertex / UV morph) by its id: the weight joint
	//! "<id>_blendWeightVertex" is overridden in the pose each update (an operator queue, as mmd_selftest). Not saved.
	bool        SetFrameMorphOverride(const char* id, float weight, string& message);
	bool        ClearFrameMorphOverride(const char* id);
	void        ClearFrameMorphOverrides()   { m_frameOverrides.clear(); }
	//! One line per texture-coordinate frame ('$' frames, UV morphs) of the skin attachments: id, weight now, override.
	string      DescribeUvMorphs() const;
	ICharacterInstance* Character() const;
	//! VCloth must be forced to its skinned pose in this frame's render (reset), or the model has a cloth that must not
	//! see a zero frame time; read by the plugin's ca_VClothMode guard.
	bool        WantsClothForcedSkinning() const { return m_forceSkinFrame == gEnv->nMainFrameID || (m_state != EState::None && !m_sim.Cloths().empty() && !m_sim.ClothActive()); }
	bool        HasCloth() const         { return m_state != EState::None && !m_sim.Cloths().empty(); }
	bool        SelfStepping() const     { return m_selfStep; }
	uint32      Groups() const           { return m_groupsRt; }
	bool        PhysicsOn() const        { return m_physicsRt; }

	void        SetObserver(IMmdModelObserver* p) { m_pObserver = p; }
	IMmdModelObserver* Observer() const  { return m_pObserver; }

	//! Main-thread time of every MMD Model since the last reset (cost breakdown, mmd_frametime): entity updates (incl. the
	//! second character update's main-thread part, camera, music), of which the component's own physics steps, and the BeforeSystem step.
	struct SCpuStats
	{
		int64 update = 0, step = 0, beforeSystem = 0;
	};
	static SCpuStats& CpuStats();
	//! All live MMD Model components (console commands pick one).
	static std::vector<CMmdModelComponent*>& Instances();
	//! Plugin BeforeSystem step (before ICharacterManager::Update starts this frame's updates): with two updates per frame,
	//! hand the drawn pose to the observer and seek the next frame (the second update of the last frame is finished).
	static void BeforeSystemAll();
	//! Character updates per display frame of this model in the last frame (1 or 2).
	int         UpdatesPerFrame() const  { return m_twoUpdates ? 2 : 1; }
	//! Mean main-thread time of the second update (StartAnimationProcessing; the whole update with ca_thread 0), ms.
	double      SecondUpdateMs() const;

private:
	enum class EState { None, Loading, Running };

	void   Unload();
	void   LoadFromProperties();
	void   Update(float frameTime);
	void   OnPropertiesChanged();
	//! `why`: a string literal naming the trigger (logged when the reset is applied, mmd_status, the mmd_musicrecord trace).
	void   RequestReset(float targetFrame, const char* why);
	uint32 ActiveGroups() const;
	bool   WorldSteps() const;
	void   CheckParameterFile();
	void   ApplyPlaybackScale();
	void   Seek(float frame);
	void   BeforeSystem();
	void   AdvanceClock(float frameTime);
	//! The time the dance clock advances by in this frame (mmd_RealTimeClock: the unsmoothed frame time unless t_FixedStep is set).
	static float ClockFrameTime(float frameTime);
	int    UpdateMode() const;
	void   StartSecondUpdate(ICharacterInstance* pChar);
	float  WrapClock(float frame, bool& wrapped, bool& ended) const;
	void   LoadCamera();
	void   LoadLight();
	void   UpdateCamera();
	void   RemoveCameraComponent();
	void   UpdateFrameCount();
	void   LoadMusic(bool useSuggestedOffset);
	//! Cast Shadows -> ENTITY_SLOT_CAST_SHADOW on the model's slot (as the stock mesh components, BaseMeshComponent.h:283-288).
	void   ApplyRenderFlags();
	bool   CastsShadow() const;
	//! Outline -> the per-entity code the MmdFlat shader tests (MmdOutline.cfi): the HUD-silhouette value of the slot's render
	//! node, which the engine copies to every skin, the cloth and bone attachments and hands to the shader as CD_CustomData1.
	//! Written only while on; set back to 0 only if it still holds our code. Every frame:
	//! a reload / rebuild / game-mode switch makes a new node. Mode Inside only.
	//! Mode Outside: every skin / cloth attachment gets the overlay material (IAttachment::SetOverlayMaterial) = our
	//! hull copy of its material (MmdFlat sub-materials with Outline Edge 1 -> MmdFlat %MMD_HULL, all others NoDraw).
	void   ApplyOutline();
	//! Sets / refreshes the hull overlay on the attachments of pChar; nullptr or another mode: removes it.
	void   ApplyHull(ICharacterInstance* pChar, bool on);
	IMaterial* HullFor(IMaterial* pBase);
	//! No self shadow (cvar mmd_PerObjectShadow, default 1 = MmdFlat models): the
	//! character gets its own sun shadow map (I3DEngine::AddPerObjectShadow on the slot's render node, which draws every skin, the
	//! cloth and the attachments); the engine takes it out of the sun cascades, which are all MmdFlat samples, and its ground
	//! shadow comes from that map through the screen shadow mask (renderer fixes). Needs e_ShadowsPerObject 1 (set once
	//! by the plugin, with a log line).
	void   UpdatePerObjectShadow(float frameTime);
	//! Removes the engine's entry; must run while the node is alive (the engine cleans up only for nodes that still cast).
	void   RemovePerObjectShadow();
	bool   UsesMmdFlat(ICharacterInstance* pChar) const;
	void   UpdateMusic(float frameTime);
	//! Part switches: builds the list for the instance, applies Parts > Hidden when it changed.
	void   UpdateParts(ICharacterInstance* pChar, float frameTime);
	void   LogJoints(ICharacterInstance* pChar, float frameTime);   //!< mmd_JointLog CSV lines
	//! ends the drape preview, parameters back; `resume`: the dance state from before the preview (clock, playing) with a reset.
	void   EndDrape(bool resume, const char* why);

	// properties
	Schematyc::CharacterFileName       m_model;
	Schematyc::AnyLowLevelAnimationName m_motion;
	SMmdPlaybackParams                 m_playback;
	SMmdPhysicsParams                  m_physics;
	SMmdActions                        m_actions;
	SMmdCameraParams                   m_camera;
	SMmdLightParams                    m_light;
	SMmdRenderParams                   m_render;
	SMmdRenderParams                   m_lastRender;
	SMmdPartsParams                    m_partsParams;
	SMmdAttachParams                   m_attach;

	// what the runtime was built from (property change detection)
	std::string        m_loadedCdf, m_loadedMotion;
	SMmdPlaybackParams m_lastPlayback;
	SMmdPhysicsParams  m_lastPhysics;
	std::string        m_sourcePmxOverride;

	// runtime
	EState             m_state = EState::None;
	int                m_slot = -1;
	CMmdCharSim        m_sim;
	std::string        m_animName, m_animError;
	bool               m_animStarted = false;
	bool               m_motionIsPose = false;  //!< a VPD pose (<anim>.motion.json kind "pose"): a loop wraps without a physics reset
	float              m_duration = 0.0f;
	int                m_frameCount = 0;        //!< this model's own timeline length (motion + offset, camera)
	int                m_groupFrames = 0;       //!< longest m_frameCount of its group (BeforeSystemAll), 0 without a group
	float              m_clock = 0.0f;          //!< MMD frame the next seek goes to
	float              m_shownFrame = 0.0f;     //!< frame of the pose of this update (sought one update earlier)
	bool               m_playingRt = false;
	float              m_speedRt = 1.0f;
	bool               m_loopRt = true;
	uint32             m_groupsRt = eMmdGroup_All;
	bool               m_physicsRt = true;
	int                m_resetPhase = 0;        //!< 1: requested, 2: the update with the simulators off is running
	float              m_resetTarget = 0.0f;
	const char*        m_resetWhy = "";         //!< reason of the requested reset (the last request of the frame)
	const char*        m_lastResetWhy = "";     //!< reason of the last applied reset
	float              m_lastResetFrame = -1.0f;
	int                m_lastResetFid = -1;     //!< gEnv->nMainFrameID of that
	CTimeValue         m_lastResetTime;         //!< async time of that (paused-rope watchdog)
	float              m_poseFrame = -1.0f;     //!< frame of the drawn pose read back from the layer-0 animation time
	int                m_preRollLeft = 0;
	bool               m_recording = false;     //!< SetRecordMode
	int                m_recPreRoll = 0;
	bool               m_recSavedLoop = false;
	float              m_recSavedSpeed = 1.0f;
	int                m_warmFrames = 0, m_readyFrame = -1;
	int                m_forceSkinFrame = -1;
	bool               m_selfStep = true;
	bool               m_worldStepLogged = false;
	bool               m_physThreadLogged = false;
	float              m_ropeWatchT = 0.0f;     //!< rope watchdog: seconds since the last check
	int                m_ropeWatchFid = -1;     //!< reset frame id the watchdog last reported for (one report per reset)
	Matrix34           m_lastTM = Matrix34(IDENTITY);
	CTimeValue         m_loadStart;

	// rebuild
	std::shared_ptr<CMmdRebuild> m_rebuild;  //!< shared by every component showing this .cdf (CMmdRebuild::ForModel)
	int                m_rebuildSeen = 0;       //!< the shared rebuild's Generation() this component has consumed
	bool               m_reloadPending = false;
	bool               m_reloadModel = false;
	int                m_reloadWait = 0;
	unsigned long long m_paramStamp = 0;
	std::string        m_paramPath;
	float              m_paramPoll = 0.0f;
	unsigned long long m_paramPendingStamp = 0;
	float              m_paramStableFor = 0.0f;
	std::string        m_lastRebuild;
	int                m_rebuildSerial = 0;     //!< +1 per finished (or refused) rebuild
	long long          m_rebuildTime = 0;       //!< time(nullptr) of that
	bool               m_rebuildOk = false;
	float              m_rebuildSeconds = 0.0f;
	std::vector<std::string> m_rebuildDiags;

	// two updates per display frame (mmd_ModelUpdates 1 / 2)
	int                m_modeRt = 0;            //!< mode of the last entity update
	bool               m_twoUpdates = false;    //!< the last entity update started a second character update
	bool               m_hookPose = false;      //!< BeforeSystem hands the drawn pose to the observer
	bool               m_hookAdvance = false;   //!< BeforeSystem advances the clock and seeks
	float              m_hookFrameTime = 0.0f;
	float              m_layerScale = 1.0f;     //!< layer-0 playback scale last set
	int64              m_secondTicks = 0;
	int                m_secondCount = 0;

	IMmdModelObserver* m_pObserver = nullptr;

	// per-object sun shadow
	IRenderNode*       m_pPerObjNode = nullptr; //!< the node registered with AddPerObjectShadow (null: none)
	float              m_perObjPoll = 0.0f;     //!< seconds to the next material check
	bool               m_mmdFlat = false;       //!< a material of the character uses MmdFlat (last check)
	bool               m_outlineWarned = false; //!< "outline on but no MmdFlat material" logged for this load
	// Outside outline: our hull copies of the attachments' materials, rebuilt when a source material changes
	struct SHull
	{
		_smart_ptr<IMaterial> base;
		_smart_ptr<IMaterial> hull;
		uint32                signature = 0;
		int                   drawn = 0;            //!< sub-materials that draw a hull
	};
	std::vector<SHull>  m_hulls;
	// material morphs: per-instance material clones written from the weight joints
	CMmdMaterialMorphs  m_matMorph;
	float               m_matMorphPoll = 0.0f;      //!< seconds since the last source material check
	// part switches
	CMmdParts           m_partsRt;
	std::string         m_partsApplied;             //!< the Hidden property the runtime last applied
	bool                m_partsDirty = true;
	float               m_partsRetry = 0.0f;        //!< seconds to the next build of an incomplete list
	// vertex / UV morph overrides: morph id -> weight, pushed as a pose modifier every update
	std::vector<std::pair<std::string, float>> m_frameOverrides;
	std::shared_ptr<IAnimationOperatorQueue>   m_frameOverrideQueue;
	ICharacterInstance* m_hullChar = nullptr;       //!< the instance whose attachments carry our overlay (null: none)
	bool                m_hullCheck = true;         //!< compare the source materials' signatures on the next ApplyHull
	Vec4               m_perObjParams = Vec4(0, 0, 0, 0); //!< size, box scale, const bias, slope bias last passed
	const char*        m_perObjState = "off";   //!< for mmd_status

	// outside parent
	void               ApplyAttachment();
	EntityId           m_attTarget = INVALID_ENTITYID;  //!< resolved target entity (by name)
	std::string        m_attTargetName;                 //!< the name it was resolved from
	ICharacterInstance* m_attChar = nullptr;            //!< the target instance the joint was resolved on
	std::string        m_attBone;                       //!< the bone string it was resolved from
	int                m_attJoint = -1;
	bool               m_attFollowing = false;          //!< the last ApplyAttachment moved the model
	std::string        m_attMessage;                    //!< why it does not follow ("" when it does)
	Matrix34           m_attLastLocal = Matrix34(IDENTITY);   //!< the bone's last frame in the target entity's space
	bool               m_attHaveLast = false;
	SMmdAttachParams   m_lastAttach;                    //!< a change resets the secondary motion once
	bool               m_staticMesh = false;            //!< stage: a .cgf in the slot, no character

	// camera motion
	std::string        m_loadedCamera;
	SMmdCameraParams   m_lastCamera;
	mmd::camera::Motion m_cam;
	std::string        m_camError;
	int                m_danceFrames = 0;       //!< length of the dance alone (m_frameCount = max(dance, camera))
	bool               m_viewRt = false;        //!< look through the MMD camera
	bool               m_viewEdit = false;      //!< the edit-mode switch, restored when game mode ends
	IEntityComponent*  m_pCamComp = nullptr;    //!< the stock Camera component we added (owned by the entity)
	Matrix34           m_camLocal = Matrix34(IDENTITY);
	Matrix34           m_camWorld = Matrix34(IDENTITY);
	float              m_camFov = 0.5f;
	float              m_camFrame = -1.0f;

	// light motion
	std::string        m_loadedLight;
	SMmdLightParams    m_lastLight;
	mmd::light::Motion m_lightMotion;
	std::string        m_lightError;
	bool               m_lightLive = false;     //!< edit mode: Play / seek since the last Stop
	bool               m_recSavedLightLive = false;
	bool               m_lightDriving = false;
	std::string        m_lightOwner;            //!< the entity driving the sun while this model waits
	std::string        m_camOwner;              //!< the entity whose camera has the game view while this model waits
	float              m_lightFrame = -1.0f;
	Vec3               m_lightSunDir = Vec3(0, 0, 1);
	Vec3               m_lightScale = Vec3(1, 1, 1);

	// music
	SMmdMusicParams    m_musicParams;
	SMmdMusicParams    m_lastMusic;
	std::unique_ptr<CMmdMusicPlayer> m_pMusic { new CMmdMusicPlayer() };
	// drape preview / bake
	CMmdDrapePreview   m_drape;
	std::string        m_drapeMessage;
	bool               m_drapeResumePlay = false;
	float              m_drapeResumeFrame = 0.0f;
	bool               m_drapeBaking = false;     //!< the rebuild with the drape capture runs; its result ends it
	bool               m_drapeRemoving = false;   //!< that rebuild is a Remove Drape
	int                m_drapeRebuildSerial = 0;  //!< m_rebuildSerial when the bake / remove started
};

} // namespace CryMMD
