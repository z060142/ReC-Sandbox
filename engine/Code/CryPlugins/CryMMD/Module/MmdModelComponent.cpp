#include "StdAfx.h"
#include "MmdModelComponent.h"
#include "MmdClothProbe.h"
#include "MmdJson.h"
#include "MmdSelfTest.h"
#include "../Core/MmdCore/GroupClock.h"

#include <CryAnimation/IAttachment.h>
#include <CryAnimation/IVertexAnimation.h>
#include <CryCore/StaticInstanceList.h>
#include <CryRenderer/IRenderer.h>
#include <CrySchematyc/Env/Elements/EnvComponent.h>
#include <CrySchematyc/Env/IEnvRegistrar.h>
#include <CryString/CryPath.h>
#include <CryString/StringUtils.h>
#include <DefaultComponents/Cameras/CameraComponent.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <map>

namespace CryMMD
{
namespace
{

void RegisterMmdModelComponent(Schematyc::IEnvRegistrar& registrar)
{
	Schematyc::CEnvRegistrationScope scope = registrar.Scope(IEntity::GetEntityScopeGUID());
	scope.Register(SCHEMATYC_MAKE_ENV_COMPONENT(CMmdModelComponent));
}

CRY_STATIC_AUTO_REGISTER_FUNCTION(&RegisterMmdModelComponent);

CMmdModelComponent* ResolveModel(EntityId id)
{
	IEntity* pEnt = id != INVALID_ENTITYID && gEnv && gEnv->pEntitySystem ? gEnv->pEntitySystem->GetEntity(id) : nullptr;
	return pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
}

const char* ModeName(bool selfStep) { return selfStep ? "component steps the ropes" : "world steps the ropes"; }

//! True when the motion is a baked VPD pose: its sidecar <anim>.motion.json, written by the converter next to the .caf, says
//! "kind": "pose". Every frame of such a clip is the same pose.
bool IsPoseMotion(const string& cafPath)
{
	const string json = PathUtil::ReplaceExtension(cafPath, "motion.json");
	FILE*        f = gEnv->pCryPak->FOpen(json.c_str(), "rb");
	if (!f)
		return false;
	std::string text(gEnv->pCryPak->FGetSize(f), '\0');
	const bool  ok = text.empty() || gEnv->pCryPak->FReadRawAll(&text[0], text.size(), f) == text.size();
	gEnv->pCryPak->FClose(f);
	return ok && text.find("\"kind\": \"pose\"") != std::string::npos;
}

//! Name of the stock Camera component the MMD Model adds to its entity while a camera motion is loaded.
const char* const kCameraComponentName = "MMD Camera";
//! Near plane of the MMD camera, metres (MMD units 0.08 m: about 1.25 units).
const float kCameraNear = 0.1f;

//! Class GUID of the stock Camera component (CameraComponent.h ReflectType). Used instead of Schematyc::GetTypeGUID<>: the class is
//! only ever instantiated by CryDefaultEntities (its vtable lives there), this module calls its virtual setters.
const CryGUID kStockCameraGuid = "{A4CB0508-5F07-46B4-B6D4-AB76BFD550F4}"_cry_guid;

//! The string value of a top-level key of a small JSON file (the import record <model>.mmdmodel, schema
//! mmd-model-import, written by EditorMMD with Qt's JSON writer). Keys of nested objects (the motions' "source") are
//! skipped. "" when the file or the key is missing.
std::string ReadJsonString(const std::string& absPath, const char* key)
{
	FILE* f = fopen(absPath.c_str(), "rb");
	if (!f)
		return std::string();
	std::string text;
	char        buf[4096];
	size_t      n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (1u << 20))
		text.append(buf, n);
	fclose(f);
	// one string token starting at text[p] == '"'; p ends after the closing quote
	auto readString = [&text](size_t& p) {
		std::string out;
		for (++p; p < text.size() && text[p] != '"'; ++p)
		{
			char c = text[p];
			if (c == '\\' && p + 1 < text.size())
			{
				c = text[++p];
				if (c == 'n') c = '\n';
				else if (c == 't') c = '\t';
				else if (c == 'u')
				{
					// the writer escapes only control characters this way; paths keep their UTF-8 bytes
					p += 4;
					continue;
				}
			}
			out.push_back(c);
		}
		++p;
		return out;
	};
	int depth = 0;
	for (size_t p = 0; p < text.size();)
	{
		const char c = text[p];
		if (c == '"')
		{
			const std::string s = readString(p);
			if (depth != 1)
				continue;
			size_t q = text.find_first_not_of(" \t\r\n", p);
			if (q == std::string::npos || text[q] != ':')
				continue;   // a value, not a key
			q = text.find_first_not_of(" \t\r\n", q + 1);
			if (s == key)
				return q != std::string::npos && text[q] == '"' ? readString(q) : std::string();
			p = q;
			continue;
		}
		if (c == '{' || c == '[')
			++depth;
		else if (c == '}' || c == ']')
			--depth;
		++p;
	}
	return std::string();
}

//! Group key: names compare without case ("Stage" and "stage" are one group).
std::string GroupKey(const char* name)
{
	std::string k = name ? name : "";
	for (char& c : k)
		c = (char)tolower((unsigned char)c);
	return k;
}

//! The lock clock of a group (MmdCore/GroupClock.h); nullptr for "" (no group).
mmd::group::Clock* GroupClockFor(const char* name)
{
	if (!name || !name[0])
		return nullptr;
	static std::map<std::string, mmd::group::Clock> s_clocks;
	return &s_clocks[GroupKey(name)];
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Rendering settings

namespace
{
//! What a level saved by an older version (bool Rendering > Outline) gets for "on" (Outside looks better).
const EMmdOutlineMode kLegacyOutlineOn = EMmdOutlineMode::Outside;
}

void SMmdRenderParams::Serialize(Serialization::IArchive& archive)
{
	Schematyc::GetTypeDesc<EMmdShadowSpec>();    // registers the yasli enum descriptions (CEnumTypeDescInterface)
	Schematyc::GetTypeDesc<EMmdOutlineMode>();
	archive(castShadowSpec, "ShadowSpec", "Cast Shadows");
	archive.doc("Minimum graphics setting at which the model (every skin, cloth and attached part) casts shadows - in the editor, in game "
	            "mode, in the launcher. None: no shadow. Receiving shadows is not affected.");
	if (!archive(outline, "OutlineMode", "Outline") && archive.isInput() && !archive.isEdit())
	{
		bool legacy = false;   // bool "Outline"
		if (archive(legacy, "Outline"))
			outline = legacy ? kLegacyOutlineOn : EMmdOutlineMode::Off;
	}
	archive.doc(kOutlineHelp);
	archive(outlineWidth, "OutlineWidth", "Outline Width");
	archive.doc(kOutlineWidthHelp);
}

// ---------------------------------------------------------------------------------------------
// Buttons

void SMmdActions::Serialize(Serialization::IArchive& archive)
{
	if (!archive.isEdit())
		return;
	// by value: the property row clones the functor and keeps it after the component is gone
	const EntityId owner = m_owner;
	archive(Serialization::ActionButton([owner]() { if (CMmdModelComponent* p = ResolveModel(owner)) p->ResetPhysics(); }),
	        "ResetPhysics", "Reset Physics");
	archive(Serialization::ActionButton([owner]() { if (CMmdModelComponent* p = ResolveModel(owner)) p->RequestRebuild(); }),
	        "RebuildPhysics", "Rebuild Physics");
}

// ---------------------------------------------------------------------------------------------
// Component

std::vector<CMmdModelComponent*>& CMmdModelComponent::Instances()
{
	static std::vector<CMmdModelComponent*> s_all;
	return s_all;
}

CMmdModelComponent::~CMmdModelComponent()
{
	auto& all = Instances();
	all.erase(std::remove(all.begin(), all.end(), this), all.end());
}

ICharacterInstance* CMmdModelComponent::Character() const
{
	return m_slot >= 0 ? m_pEntity->GetCharacter(m_slot) : nullptr;
}

void CMmdModelComponent::Initialize()
{
	auto& all = Instances();
	if (std::find(all.begin(), all.end(), this) == all.end())
		all.push_back(this);
	m_actions.SetOwnerEntity(GetEntityId());
	m_playingRt = m_playback.bPlaying;
	m_clock = gEnv->IsEditing() ? (float)m_playback.frame : (float)m_playback.startFrame;
	m_lightLive = m_playingRt;   // a level saved playing drives the sun at once; else from the first Play / seek
	LoadFromProperties();
	LoadMusic(false);
	// launcher: the view is the MMD camera when Use in Game is on; the editor starts on its own camera (the switch is runtime)
	m_viewRt = !gEnv->IsEditor() && m_camera.bInGame && HasCamera();
}

Cry::Entity::EventFlags CMmdModelComponent::GetEventMask() const
{
	return ENTITY_EVENT_UPDATE | ENTITY_EVENT_COMPONENT_PROPERTY_CHANGED | ENTITY_EVENT_RESET | ENTITY_EVENT_START_GAME;
}

void CMmdModelComponent::ProcessEvent(const SEntityEvent& event)
{
	switch (event.event)
	{
	case ENTITY_EVENT_UPDATE:
	{
		const int64 t0 = CryGetTicks();
		Update(event.fParam[0]);
		UpdateCamera();
		UpdateMusic(ClockFrameTime(event.fParam[0]));   // the time the clock moved by
		CpuStats().update += CryGetTicks() - t0;
		break;
	}
	case ENTITY_EVENT_COMPONENT_PROPERTY_CHANGED:
		m_actions.SetOwnerEntity(GetEntityId());   // the editor copies cached property values over the live component
		OnPropertiesChanged();
		break;
	case ENTITY_EVENT_RESET:
		// nParam[0] 1: entering game mode, 0: back to the editor. The dance starts at Start Frame in the game, and the
		// editor gets back its own frame; both with a reset (the simulators carry state from the other mode).
		m_playingRt = m_playback.bPlaying;
		RequestReset(event.nParam[0] ? (float)m_playback.startFrame : (float)m_playback.frame, "game");
		m_pMusic->StopVoice();   // the other mode starts it again at its own frame
		m_worldStepLogged = false;
		m_lightLive = m_playingRt;   // back in the editor the light stays only while playing
		// the view: Use in Game while playing, the editor's own switch back in edit mode
		if (event.nParam[0])
		{
			m_viewEdit = m_viewRt;
			m_viewRt = m_camera.bInGame && HasCamera();
		}
		else
			m_viewRt = m_viewEdit && HasCamera();
		break;
	case ENTITY_EVENT_START_GAME:
		m_playingRt = m_playback.bPlaying;
		RequestReset((float)m_playback.startFrame, "game");
		if (!gEnv->IsEditor())
			m_viewRt = m_camera.bInGame && HasCamera();
		break;
	default:
		break;
	}
}

void CMmdModelComponent::OnShutDown()
{
	if (m_pObserver)
	{
		m_pObserver->OnModelGone();
		m_pObserver = nullptr;
	}
	ReleaseLight("the model was removed");   // while the level (and its sun) still exists
	Unload();
	m_pMusic->Unload();
	m_pCamComp = nullptr;   // the entity owns and removes it
	auto& all = Instances();
	all.erase(std::remove(all.begin(), all.end(), this), all.end());
}

void CMmdModelComponent::Unload()
{
	if (m_drape.Active())
	{
		m_drape.Stop(Character());   // the preview's parameters belong to this instance
		m_drapeMessage = "drape preview ended (the model was unloaded)";
	}
	m_sim.Destroy();
	RemovePerObjectShadow();   // before the node can go
	ApplyHull(nullptr, false); // our overlay off the attachments while they still exist
	m_matMorph.Release(Character()); // our material clones off them too
	m_partsRt.Forget();              // the next instance gets its own list (it may reuse the address)
	m_partsDirty = true;
	if (m_slot >= 0 && Character())
	{
		m_sim.ReleaseCharacterFlags();
		m_pEntity->FreeSlot(m_slot);
	}
	else if (m_slot >= 0 && m_staticMesh && m_pEntity->GetStatObj(m_slot))
		m_pEntity->FreeSlot(m_slot);   // stage
	m_staticMesh = false;
	m_sim = CMmdCharSim();
	m_state = EState::None;
	m_animStarted = false;
	m_resetPhase = 0;
	m_preRollLeft = 0;
}

void CMmdModelComponent::LoadFromProperties()
{
	Unload();
	m_loadedCdf = m_model.value.c_str();
	m_loadedMotion = m_motion.value.c_str();
	m_lastPlayback = m_playback;
	m_lastPhysics = m_physics;
	m_lastRender = m_render;
	m_outlineWarned = false;
	m_speedRt = m_playback.speed;
	m_loopRt = m_playback.bLoop;
	m_physicsRt = m_physics.bEnabled;
	m_groupsRt = (m_physics.bHair ? eMmdGroup_Hair : 0u) | (m_physics.bSheets ? eMmdGroup_Sheets : 0u) |
	             (m_physics.bJiggle ? eMmdGroup_Jiggle : 0u) | (m_physics.bRopes ? eMmdGroup_Ropes : 0u);
	{
		// the live rebuild of this model, shared with every other entity showing it: a new one only when the model changes
		std::shared_ptr<CMmdRebuild> p = m_loadedCdf.empty() ? nullptr : CMmdRebuild::ForModel(m_loadedCdf);
		if (p != m_rebuild)
		{
			m_rebuild = p;
			m_rebuildSeen = p ? p->Generation() : 0;
		}
	}
	if (m_loadedCdf.empty())
		return;
	if (m_slot < 0)
		m_slot = GetOrMakeEntitySlotId();
	if (!stricmp(PathUtil::GetExt(m_loadedCdf.c_str()), "cgf"))
	{
		// stage: static scenery imported as a .cgf - drawn like level geometry (no character, no skinning, no simulation); casts
		// and receives shadows through the sun cascades
		m_pEntity->LoadGeometry(m_slot, m_loadedCdf.c_str());
		m_staticMesh = m_pEntity->GetStatObj(m_slot) != nullptr;
		if (!m_staticMesh)
		{
			CryLogAlways("[CryMMD] model %s: cannot load %s", m_pEntity->GetName(), m_loadedCdf.c_str());
			return;
		}
		ApplyRenderFlags();
		m_lastTM = m_pEntity->GetWorldTM();
		const AABB box = m_pEntity->GetStatObj(m_slot)->GetAABB();
		CryLogAlways("[CryMMD] model %s: loaded %s (stage: static mesh, %.1f x %.1f x %.1f m)", m_pEntity->GetName(), m_loadedCdf.c_str(),
		             box.max.x - box.min.x, box.max.y - box.min.y, box.max.z - box.min.z);
		return;
	}
	m_pEntity->LoadCharacter(m_slot, m_loadedCdf.c_str());
	ICharacterInstance* pChar = Character();
	if (!pChar)
	{
		CryLogAlways("[CryMMD] model %s: cannot load %s", m_pEntity->GetName(), m_loadedCdf.c_str());
		return;
	}
	// material morphs: <model>.mmdmorph.xml; the clones go on the attachments before the outline hull is built from them
	if (m_matMorph.Load(m_loadedCdf.c_str()))
		m_matMorph.Bind(pChar);
	m_matMorphPoll = 0.0f;
	ApplyRenderFlags();
	SMmdSimOptions o;
	o.rowFps = 255;   // a row steps on every update with the frame time, at any display rate
	m_sim.Init(GetEntityId(), m_loadedCdf.c_str(), o, m_slot);
	m_sim.SetSimulatorsActive(false);   // rest until physicalised in the first frame's pose
	m_duration = 0.0f;
	m_frameCount = 0;
	m_animError.clear();
	LoadCamera();
	LoadLight();
	if (!m_loadedMotion.empty())
	{
		m_animStarted = MmdStartAnimation(pChar, m_loadedMotion, m_animName, m_duration, m_animError);
		if (!m_animStarted)
			CryLogAlways("[CryMMD] model %s: motion '%s': %s", m_pEntity->GetName(), m_loadedMotion.c_str(), m_animError.c_str());
	}
	m_danceFrames = m_duration > 0.0f ? int(std::floor(m_duration * 30.0f + 0.5f)) : 0;
	m_motionIsPose = m_animStarted && IsPoseMotion(m_loadedMotion.c_str());
	UpdateFrameCount();
	m_clock = clamp_tpl(m_clock, 0.0f, float(std::max(0, EndFrame())));
	m_shownFrame = m_clock;
	m_state = EState::Loading;
	m_warmFrames = 0;
	m_readyFrame = -1;
	m_loadStart = gEnv->pTimer->GetAsyncTime();
	m_lastTM = m_pEntity->GetWorldTM();
	ApplyPlaybackScale();
	// the parameter file next to the .cdf (live tuning)
	const std::string cdfAbs = CMmdRebuild::AbsoluteForWriting(m_loadedCdf.c_str());
	m_paramPath = PathUtil::ReplaceExtension(cdfAbs.c_str(), "physics.json").c_str();
	m_paramStamp = CMmdRebuild::FileStamp(m_paramPath);
	m_paramPendingStamp = 0;
	CryLogAlways("[CryMMD] model %s: loaded %s, motion '%s' (%d frames), %d pendulums, %d rows, %d cloths",
	             m_pEntity->GetName(), m_loadedCdf.c_str(), m_animName.c_str(), m_frameCount, int(m_sim.Pendulums().size()),
	             int(m_sim.Rows().size()), int(m_sim.Cloths().size()));
}

void CMmdModelComponent::Reload()
{
	const float clock = m_clock;
	LoadFromProperties();
	m_clock = clamp_tpl(clock, 0.0f, float(std::max(0, EndFrame())));
}

void CMmdModelComponent::Configure(const char* cdf, const char* motion, bool playing)
{
	m_model.value = cdf ? cdf : "";
	m_motion.value = motion ? motion : "";
	m_playback.bPlaying = playing;
	m_playingRt = playing;
	m_clock = (float)m_playback.startFrame;
	LoadFromProperties();
}

void CMmdModelComponent::SetMotion(const char* motion, bool play)
{
	m_motion.value = motion ? motion : "";
	m_playback.bPlaying = play;
	m_playingRt = play;
	m_clock = (float)m_playback.startFrame;
	LoadFromProperties();
	RequestReset(m_clock, "motion");
}

void CMmdModelComponent::ReloadFromDisk()
{
	if (m_loadedCdf.empty())
		return;
	CryLogAlways("[CryMMD] model %s: %s was re-imported - reloading", m_pEntity->GetName(), m_loadedCdf.c_str());
	Unload();
	gEnv->pCharacterManager->ClearCDFCache();
	m_reloadPending = true;
	m_reloadModel = true;
	m_reloadWait = 2;
}

std::string CMmdModelComponent::SourcePmx() const
{
	if (!m_sourcePmxOverride.empty())
		return m_sourcePmxOverride;
	if (m_physics.sourcePmx.c_str()[0])
		return m_physics.sourcePmx.c_str();
	const std::string cdf = !m_loadedCdf.empty() ? m_loadedCdf : std::string(m_model.value.c_str());
	if (cdf.empty())
		return std::string();
	return ReadJsonString(CMmdRebuild::AbsoluteForWriting(PathUtil::ReplaceExtension(cdf.c_str(), "mmdmodel").c_str()), "source");
}

void CMmdModelComponent::OnPropertiesChanged()
{
	if (m_loadedCamera != m_camera.motion.c_str())
		LoadCamera();
	if (m_camera.bInGame != m_lastCamera.bInGame && !gEnv->IsEditing())
		m_viewRt = m_camera.bInGame && HasCamera();
	m_lastCamera = m_camera;
	if (m_loadedLight != m_light.motion.c_str())
		LoadLight();
	m_lastLight = m_light;
	if (m_musicParams.music != m_lastMusic.music)
		LoadMusic(true);   // a new music: its descriptor's offset
	else if (!(m_musicParams == m_lastMusic))
	{
		if ((float)m_musicParams.offsetFrames != (float)m_lastMusic.offsetFrames)
			m_pMusic->RequestResync();
		m_pMusic->SetOffset((float)m_musicParams.offsetFrames);
		m_pMusic->SetVolume((float)m_musicParams.volume, m_musicParams.bMute);
	}
	m_lastMusic = m_musicParams;
	if (!(m_render == m_lastRender))
	{
		m_lastRender = m_render;
		ApplyRenderFlags();
	}
	if (m_loadedCdf != m_model.value.c_str() || m_loadedMotion != m_motion.value.c_str())
	{
		m_clock = (float)m_playback.frame;
		LoadFromProperties();
		RequestReset(m_clock, "motion");
		return;
	}
	const SMmdPhysicsParams& p = m_physics;
	if (!(p.bEnabled == m_lastPhysics.bEnabled && p.bHair == m_lastPhysics.bHair && p.bSheets == m_lastPhysics.bSheets &&
	      p.bJiggle == m_lastPhysics.bJiggle && p.bRopes == m_lastPhysics.bRopes))
	{
		const uint32 groups = (p.bHair ? eMmdGroup_Hair : 0u) | (p.bSheets ? eMmdGroup_Sheets : 0u) | (p.bJiggle ? eMmdGroup_Jiggle : 0u) |
		                      (p.bRopes ? eMmdGroup_Ropes : 0u);
		SetGroups(groups, p.bEnabled);
	}
	if (m_playback.bPlaying != m_lastPlayback.bPlaying)
	{
		if (m_playback.bPlaying)
			Play();
		else
		{
			Pause();
			// shown by the inspector's re-read after this event; a value written here is also the one the next edit sends back
			m_playback.frame = std::floor(PendingFrame() + 0.5f);
		}
	}
	else if ((float)m_playback.frame != (float)m_lastPlayback.frame)
		SeekTo((float)m_playback.frame);
	if ((float)m_playback.speed != (float)m_lastPlayback.speed)
		SetSpeed((float)m_playback.speed);
	if (m_playback.bLoop != m_lastPlayback.bLoop)
		SetLoop(m_playback.bLoop);
	if ((float)m_playback.offset != (float)m_lastPlayback.offset)
	{
		// another pose at the same timeline frame - restart the secondary motion there
		UpdateFrameCount();
		RequestReset(PendingFrame(), "offset");
	}
	m_lastPlayback = m_playback;
	m_lastPhysics = m_physics;
}

bool CMmdModelComponent::Play()
{
	// already playing: nothing to start (a play-start reset here restarted the secondary motion mid-dance);
	// a seek requested in this frame still applies
	if (m_drape.Active())
		EndDrape(false, "play");   // playing ends the drape preview
	m_lightLive = true;
	if (m_playingRt)
		return false;
	// from the pending frame: a seek requested in the same frame wins over the clock it replaces
	float from = PendingFrame();
	if (EndFrame() > 0 && from >= float(EndFrame()) - 0.5f)
		from = (float)m_playback.startFrame;
	m_playingRt = true;
	RequestReset(from, "play");   // play start
	return true;
}

void CMmdModelComponent::Pause()
{
	m_playingRt = false;
}

void CMmdModelComponent::Stop()
{
	if (m_drape.Active())
		EndDrape(false, "stop");
	m_playingRt = false;
	m_lightLive = false;   // Stop gives the level its sun back (edit mode)
	RequestReset((float)m_playback.startFrame, "stop");
}

void CMmdModelComponent::SeekTo(float frame)
{
	if (m_drape.Active())
		EndDrape(false, "seek");
	m_lightLive = true;   // scrubbing shows the light of the frame
	RequestReset(clamp_tpl(frame, 0.0f, float(std::max(0, EndFrame()))), "seek");
}

void CMmdModelComponent::SetSpeed(float speed)
{
	m_speedRt = std::max(0.0f, speed);
	ApplyPlaybackScale();
}

void CMmdModelComponent::SetLoop(bool loop)
{
	m_loopRt = loop;
}

void CMmdModelComponent::SetCastShadowSpec(EMmdShadowSpec spec)
{
	m_render.castShadowSpec = spec;
	m_lastRender = m_render;
	ApplyRenderFlags();
	CryLogAlways("[CryMMD] model %s: cast shadows %s (spec %d)", m_pEntity->GetName(), CastsShadow() ? "on" : "off", int(spec));
}

void CMmdModelComponent::SetOutline(EMmdOutlineMode mode)
{
	m_render.outline = mode;
	m_lastRender = m_render;
	m_outlineWarned = false;
	m_hullCheck = true;
	ApplyOutline();
	ICharacterInstance* pChar = Character();
	m_mmdFlat = UsesMmdFlat(pChar);
	static const char* const names[] = { "off", "inside", "outside" };
	CryLogAlways("[CryMMD] model %s: outline %s%s", m_pEntity->GetName(), names[int(mode) % 3],
	             mode != EMmdOutlineMode::Off && pChar && !m_mmdFlat ? " - no material of this model uses the MmdFlat shader: nothing changes (outlines are drawn by MmdFlat only)" : "");
}

void CMmdModelComponent::SetOutlineWidth(float scale, bool log)
{
	m_render.outlineWidth = clamp_tpl(scale, 1.0f / 32.0f, 255.0f / 32.0f);
	m_lastRender = m_render;
	ApplyOutline();
	if (log)
		CryLogAlways("[CryMMD] model %s: outline width x%.3g", m_pEntity->GetName(), (float)m_render.outlineWidth);
}

void CMmdModelComponent::ResetPhysics()
{
	RequestReset(PendingFrame(), "reset");
}

void CMmdModelComponent::SetGroups(uint32 groups, bool physicsOn)
{
	const bool rephys = physicsOn != m_physicsRt || ((groups ^ m_groupsRt) & eMmdGroup_Ropes) != 0;
	m_groupsRt = groups;
	m_physicsRt = physicsOn;
	if (rephys && m_state == EState::Running)
	{
		// ropes and the whole physics are created or not at physicalisation: do it again, in the pose of the reset
		if (ICharacterInstance* pChar = Character())
			pChar->FinishAnimationComputations();
		m_sim.Destroy();
		if (m_physicsRt)
		{
			const Matrix34& tm = m_pEntity->GetWorldTM();
			m_sim.Physicalize(tm.GetTranslation(), Quat(tm), (m_groupsRt & eMmdGroup_Ropes) != 0);
		}
	}
	RequestReset(PendingFrame(), "physics");
}

void CMmdModelComponent::SetSourcePmx(const char* path)
{
	m_sourcePmxOverride = path ? path : "";
}

// ---------------------------------------------------------------------------------------------
// Group dance

float CMmdModelComponent::LocalFrame(float timeline) const
{
	return mmd::group::LocalFrame(timeline, (float)m_playback.offset, m_danceFrames > 0 ? m_danceFrames : int(std::ceil(m_duration * 30.0f)));
}

void CMmdModelComponent::SetGroup(const char* name)
{
	m_playback.group = name ? name : "";
	m_lastPlayback = m_playback;
	RefreshGroupFrames();
	CryLogAlways("[CryMMD] model %s: group '%s'", m_pEntity->GetName(), GroupName());
}

void CMmdModelComponent::SetGroupOffset(float frames)
{
	const float before = (float)m_playback.offset;
	m_playback.offset = clamp_tpl(frames, -100000.0f, 100000.0f);
	m_lastPlayback = m_playback;
	if ((float)m_playback.offset != before)
	{
		UpdateFrameCount();
		RefreshGroupFrames();
		RequestReset(PendingFrame(), "offset");
	}
	CryLogAlways("[CryMMD] model %s: offset %.2f frames", m_pEntity->GetName(), (float)m_playback.offset);
}

std::vector<CMmdModelComponent*> CMmdModelComponent::GroupMembers(const char* name)
{
	std::vector<CMmdModelComponent*> out;
	if (!name || !name[0])
		return out;
	for (CMmdModelComponent* p : Instances())
		if (!stricmp(p->GroupName(), name))
			out.push_back(p);
	return out;
}

void CMmdModelComponent::RefreshGroupFrames()
{
	bool any = false;
	for (CMmdModelComponent* p : Instances())
	{
		any |= p->GroupName()[0] != 0;
		if (!p->GroupName()[0])
			p->m_groupFrames = 0;
	}
	if (!any)
		return;
	std::map<std::string, int> longest;
	for (CMmdModelComponent* p : Instances())
		if (p->GroupName()[0] && p->m_state != EState::None)
		{
			int& n = longest[GroupKey(p->GroupName())];
			n = std::max(n, p->m_frameCount);
		}
	for (CMmdModelComponent* p : Instances())
		p->m_groupFrames = p->GroupName()[0] ? longest[GroupKey(p->GroupName())] : 0;
}

bool CMmdModelComponent::IsGroupTransport(EMmdModelCommand command)
{
	using C = EMmdModelCommand;
	return command == C::Play || command == C::Pause || command == C::Stop || command == C::Seek || command == C::SetSpeed || command == C::SetLoop ||
	       command == C::SetStartFrame || command == C::ResetPhysics;
}

void CMmdModelComponent::GroupCommand(EMmdModelCommand command, float value)
{
	const std::vector<CMmdModelComponent*> members = GroupMembers(GroupName());
	if (members.size() < 2 || !IsGroupTransport(command))
	{
		Command(command, value, 0);
		return;
	}
	RefreshGroupFrames();
	if (command == EMmdModelCommand::Play)
	{
		// every member starts at this model's frame (the start frame from the end) with one reset each, all in this frame: the clocks
		// start equal and the lock keeps them so (members already playing restart too)
		float from = PendingFrame();
		if (EndFrame() > 0 && from >= float(EndFrame()) - 0.5f)
			from = (float)m_playback.startFrame;
		for (CMmdModelComponent* p : members)
		{
			p->Command(EMmdModelCommand::Pause, 0.0f, 0);
			p->Command(EMmdModelCommand::Seek, from, 0);
			p->Command(EMmdModelCommand::Play, 0.0f, 0);
		}
		CryLogAlways("[CryMMD] group '%s': play %d models from frame %.2f", GroupName(), int(members.size()), from);
		return;
	}
	for (CMmdModelComponent* p : members)
		p->Command(command, value, 0);
	if (command == EMmdModelCommand::Seek)
		return;   // a scrub seeks at every step; each member logs its reset
	static const char* const names[] = { "play", "pause", "stop", "seek", "speed", "loop", "start frame", "reset physics" };
	CryLogAlways("[CryMMD] group '%s': %s %.3g on %d models", GroupName(), names[std::min(7, int(command))], value, int(members.size()));
}

float CMmdModelComponent::GroupSpread(const char* name, int* pMembers)
{
	float lo = 0.0f, hi = 0.0f;
	int   n = 0, counted = 0;
	for (CMmdModelComponent* p : GroupMembers(name))
	{
		++n;
		if (p->m_state != EState::Running || !p->m_playingRt || p->m_resetPhase != 0 || p->m_preRollLeft > 0)
			continue;
		// the frame the drawn pose shows: with one character update per frame (physics off) the clock runs one step ahead of the pose it
		// draws, with two it advances before the update that draws it (BeforeSystem) - their clocks differ by a step, their poses do not
		lo = counted ? std::min(lo, p->m_shownFrame) : p->m_shownFrame;
		hi = counted ? std::max(hi, p->m_shownFrame) : p->m_shownFrame;
		++counted;
	}
	if (pMembers)
		*pMembers = n;
	return hi - lo;
}

void CMmdModelComponent::LogJoints(ICharacterInstance* pChar, float frameTime)
{
	// measurement: one CSV line per update of a running model - the pose finished above is the one drawn
	static ICVar* s_pFile = gEnv->pConsole->GetCVar("mmd_JointLog");
	static ICVar* s_pPrefix = gEnv->pConsole->GetCVar("mmd_JointLogPrefix");
	const char* file = s_pFile ? s_pFile->GetString() : "";
	if (!file || !*file || m_state != EState::Running)
		return;
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	const char* prefix = s_pPrefix ? s_pPrefix->GetString() : "";
	const size_t n = strlen(prefix);
	FILE* f = fopen(file, "a");
	if (!f)
		return;
	const ISkeletonPose* pPose = pChar->GetISkeletonPose();
	fseek(f, 0, SEEK_END);   // "a" leaves the position at 0 until the first write (MSVC)
	if (ftell(f) == 0)
	{
		fprintf(f, "entity,fid,frameTime,timerFrameTime,clock,playing,reset,LowerBody.x,LowerBody.y,LowerBody.z,LowerBody.qw,LowerBody.qx,LowerBody.qy,LowerBody.qz");
		for (uint32 i = 0; i < skel.GetJointCount(); ++i)
			if (!strncmp(skel.GetJointNameByID(int32(i)), prefix, n))
				fprintf(f, ",%s.x,%s.y,%s.z", skel.GetJointNameByID(int32(i)), skel.GetJointNameByID(int32(i)), skel.GetJointNameByID(int32(i)));
		fprintf(f, "\n");
	}
	const int32 lb = skel.GetJointIDByName("LowerBody");
	const QuatT q = lb >= 0 ? pPose->GetAbsJointByID(lb) : QuatT(IDENTITY);
	fprintf(f, "%s,%d,%.7g,%.7g,%.4f,%d,%d,%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f", m_pEntity->GetName(), gEnv->nMainFrameID, frameTime,
	        gEnv->pTimer->GetFrameTime(), m_clock, m_playingRt ? 1 : 0, m_resetPhase, q.t.x, q.t.y, q.t.z, q.q.w, q.q.v.x, q.q.v.y, q.q.v.z);
	for (uint32 i = 0; i < skel.GetJointCount(); ++i)
		if (!strncmp(skel.GetJointNameByID(int32(i)), prefix, n))
		{
			const Vec3 p = pPose->GetAbsJointByID(int32(i)).t;
			fprintf(f, ",%.6f,%.6f,%.6f", p.x, p.y, p.z);
		}
	fprintf(f, "\n");
	fclose(f);
}

void CMmdModelComponent::UpdateParts(ICharacterInstance* pChar, float frameTime)
{
	// the list of this instance (after every load, rebuild, re-import); a list still missing a cloth's render mesh is built
	// again at most twice a second
	if (!m_partsRt.BuiltFor(pChar))
	{
		m_partsRetry -= frameTime;
		if (!m_partsRt.IsFor(pChar) || m_partsRetry <= 0.0f)
		{
			m_partsRt.Build(pChar, m_matMorph);
			m_partsRetry = 0.5f;
			m_partsDirty = true;
		}
	}
	if (m_partsApplied != m_partsParams.hidden.c_str())
	{
		m_partsApplied = m_partsParams.hidden.c_str();
		m_partsRt.SetHidden(m_partsApplied.c_str());
		m_partsDirty = true;
	}
	if (!m_partsDirty)
		return;
	m_partsDirty = false;
	if (m_partsRt.Apply(pChar, m_matMorph))
	{
		// a cloth shown again starts from its skinned pose (as after a reset), not from where it was hidden
		m_forceSkinFrame = gEnv->nMainFrameID;
		CryLogAlways("[CryMMD] model %s: cloth shown again - VCloth restarts from the skinned pose", m_pEntity->GetName());
	}
}

void CMmdModelComponent::SetPartsHidden(const char* list)
{
	m_partsParams.hidden = list ? list : "";
}

bool CMmdModelComponent::SetPartOff(const char* name, bool off, string& message)
{
	const int i = m_partsRt.Find(name);
	if (i < 0)
	{
		message.Format("no part '%s' (mmd_part list)", name);
		return false;
	}
	m_partsRt.SetHidden(m_partsParams.hidden.c_str());
	SetPartsHidden(m_partsRt.With(m_partsRt.Parts()[size_t(i)].key, off).c_str());
	return true;
}

void CMmdModelComponent::RequestReset(float targetFrame, const char* why)
{
	m_resetTarget = targetFrame;
	m_resetWhy = why;
	if (m_state == EState::Running)
		m_resetPhase = 1;
	else
		m_clock = targetFrame;   // still loading: the first frame's reset happens anyway
}

uint32 CMmdModelComponent::ActiveGroups() const
{
	return m_physicsRt ? m_groupsRt : 0u;
}

bool CMmdModelComponent::WorldSteps() const
{
	// edit mode: ESYSUPDATE_IGNORE_PHYSICS (GameEngine.cpp:1532-1535); sys_physics 0: no world step at all
	if (gEnv->IsEditing())
		return false;
	ICVar* pVar = gEnv->pConsole->GetCVar("sys_physics");
	return !pVar || pVar->GetIVal() != 0;
}

void CMmdModelComponent::ApplyPlaybackScale()
{
	// the attachments step by g_AverageFrameTime x playback scale (SocketSimulation.cpp:111, AttachmentPRow.cpp:257);
	// the manually sought animation itself does not move with it
	if (ICharacterInstance* pChar = Character())
		pChar->SetPlaybackScale(m_speedRt > 0.01f ? m_speedRt : 1.0f);
}

void CMmdModelComponent::Seek(float frame)
{
	if (ICharacterInstance* pChar = Character())
		if (m_animStarted)
			MmdSeek(pChar, LocalFrame(frame), m_duration);   // the group offset (0: the timeline frame itself)
}

void CMmdModelComponent::RequestRebuild(const std::string& drapeCapture)
{
	if (m_loadedCdf.empty() || !m_rebuild)
		return;
	if (m_drape.Active())
		EndDrape(true, "rebuild");
	if (m_rebuild->IsRunning())
	{
		// another entity of this model (or this one) started it: this entity takes the same result (a save during the run
		// restarts it with the newer file, MmdRebuild.cpp Poll)
		CryLogAlways("[CryMMD] model %s: joins the rebuild of %s that is already running", m_pEntity->GetName(), m_loadedCdf.c_str());
		m_lastRebuild = "running";
		return;
	}
	SMmdRebuildRequest r;
	r.cdf = m_loadedCdf;
	r.pmx = SourcePmx();
	r.mmdconv = CMmdRebuild::FindConverter();
	r.drapeCapture = drapeCapture;
	if (!m_rebuild->Start(r))
	{
		m_lastRebuild = "not started: " + m_rebuild->Result().message;
		m_rebuildOk = false;
		m_rebuildSeconds = 0.0f;
		m_rebuildTime = (long long)time(nullptr);
		m_rebuildDiags.clear();
		++m_rebuildSerial;
		CryLogAlways("[CryMMD] model %s: rebuild %s", m_pEntity->GetName(), m_lastRebuild.c_str());
	}
	else
		m_lastRebuild = "running";
}

void CMmdModelComponent::CheckParameterFile()
{
	if (m_paramPath.empty())
		return;
	const unsigned long long stamp = CMmdRebuild::FileStamp(m_paramPath);
	if (stamp == m_paramStamp)
	{
		m_paramPendingStamp = 0;
		return;
	}
	// wait until the file has not changed for 0.3 s (editors save in steps)
	if (stamp != m_paramPendingStamp)
	{
		m_paramPendingStamp = stamp;
		m_paramStableFor = 0.0f;
		return;
	}
	m_paramStableFor += 0.5f;
	if (m_paramStableFor < 0.3f)
		return;
	m_paramStamp = stamp;
	m_paramPendingStamp = 0;
	if (!m_physics.bAutoRebuild)
		return;
	CryLogAlways("[CryMMD] model %s: %s changed - rebuilding the physics", m_pEntity->GetName(), m_paramPath.c_str());
	RequestRebuild();
}

void CMmdModelComponent::Update(float frameTime)
{
	// ---- rebuild / reload (live tuning)
	if (m_reloadPending)
	{
		if (--m_reloadWait > 0)
			return;
		m_reloadPending = false;
		gEnv->pCharacterManager->ClearCDFCache();
		Reload();
		ICharacterInstance* pChar = Character();
		std::string jig;
		if (pChar)
		{
			IAttachmentManager* pMan = pChar->GetIAttachmentManager();
			for (int i = 0; i < pMan->GetAttachmentCount(); ++i)
				if (IAttachment* pAtt = pMan->GetInterfaceByIndex(i))
					if (!strncmp(pAtt->GetName(), "mmdjig_", 7))
					{
						char b[96];
						cry_sprintf(b, "%s%s MaxAngle %.4g", jig.empty() ? "" : ", ", pAtt->GetName(), pAtt->GetSimulationParams().m_fMaxAngle);
						jig += b;
					}
		}
		CryLogAlways("[CryMMD] model %s: reloaded after rebuild, cdf crc32 %08x%s%s", m_pEntity->GetName(), m_sim.CdfCrc(), jig.empty() ? "" : "; ", jig.c_str());
		return;
	}
	m_paramPoll += frameTime;
	if (m_paramPoll >= 0.5f)
	{
		m_paramPoll = 0.0f;
		CheckParameterFile();
	}
	if (m_rebuild)
		m_rebuild->Poll();   // every component of the model polls the shared run; whichever is first after the converter ends syncs
	if (m_rebuild && m_rebuild->Generation() != m_rebuildSeen)
	{
		// a finished run of this model's rebuild, started by this entity or another one: every entity showing the model takes it
		m_rebuildSeen = m_rebuild->Generation();
		const SMmdRebuildResult& r = m_rebuild->Result();
		CryLogAlways("[CryMMD] model %s: rebuild result (run %d): %s%s", m_pEntity->GetName(), m_rebuildSeen, r.ok ? "" : "FAILED: ", r.message.c_str());
		m_lastRebuild = (r.ok ? "" : "FAILED: ") + r.message;
		m_rebuildOk = r.ok;
		m_rebuildSeconds = r.seconds;
		m_rebuildTime = (long long)time(nullptr);
		m_rebuildDiags = r.diags;
		++m_rebuildSerial;
		if (m_drapeBaking)
		{
			// the bake / remove this entity started has finished
			m_drapeBaking = false;
			std::string what;
			for (const std::string& d : r.diags)
				if (d.find("MMD-DRAPE-CAPTURE") != std::string::npos && d.find("render vertices moved") != std::string::npos)
					what = d.substr(d.find(": ") + 2);
			const bool baked = r.ok && !what.empty();
			m_drapeMessage = !r.ok ? "FAILED: " + r.message
			                 : m_drapeRemoving ? "removed: the authored shape is back"
			                 : baked ? "baked (" + std::to_string(int(r.seconds + 0.5f)) + " s): " + what
			                         : "done: the model was rebuilt (" + r.message + ")";
			m_drapeRemoving = false;
			CryLogAlways("[CryMMD] model %s: drape %s", m_pEntity->GetName(), m_drapeMessage.c_str());
		}
		m_paramStamp = CMmdRebuild::FileStamp(m_paramPath);   // the converter may have added default entries
		if (r.ok && (r.cdfChanged || r.modelChanged))
		{
			// free the instance (and with it the model, if nothing else holds it) now, load again two updates later
			Unload();
			gEnv->pCharacterManager->ClearCDFCache();
			m_reloadPending = true;
			m_reloadModel = r.modelChanged;
			m_reloadWait = 2;
			return;
		}
	}

	UpdatePerObjectShadow(frameTime);
	ApplyOutline();

	ICharacterInstance* pChar = Character();
	if (!pChar || m_state == EState::None)
		return;
	// the update of this frame was started before the entity update with the seek of the last update: its pose is m_clock
	// as sought then; switches, resets and the physics step wait for it (torn resets otherwise)
	pChar->FinishAnimationComputations();
	UpdateParts(pChar, frameTime);
	// material morphs: the pose of the shown frame is final here; its weight joints drive this instance's materials
	if (m_matMorph.Needed() || m_matMorph.Bound())
	{
		m_matMorphPoll += frameTime;
		const bool check = m_matMorphPoll >= 1.0f;
		if (check)
			m_matMorphPoll = 0.0f;
		m_matMorph.Update(pChar, check);
	}
	// a part skin ("mmdpart_") whose materials are all hidden now is hidden as a whole; what moves only hidden parts stops
	if (m_partsRt.UpdateAttachments(pChar, m_matMorph))
	{
		std::string list;
		for (const std::string& a : m_partsRt.HiddenAttachments())
			list += (list.empty() ? "" : ", ") + a;
		CryLogAlways("[CryMMD] model %s: part attachments hidden: %s", m_pEntity->GetName(), list.empty() ? "none" : list.c_str());
	}
	m_sim.SetHiddenParts(m_partsRt.HiddenAttachments());
	// vertex / UV morph overrides: the weight joints of the next pose
	if (!m_frameOverrides.empty())
		PushMorphDriverWeights(pChar, m_frameOverrides, m_frameOverrideQueue);
	if (m_sim.EnsureEditMode())
		CryLogAlways("[CryMMD] model %s: edit mode put back after an update without the restore hook", m_pEntity->GetName());
	m_shownFrame = m_clock;
	LogJoints(pChar, frameTime);
	static ICVar* s_pStretchLog = gEnv->pConsole->GetCVar("mmd_RopeStretchLog");
	if (s_pStretchLog && s_pStretchLog->GetIVal() != 0 && m_state == EState::Running && m_sim.RopeCount() > 0)
	{
		float raw, shown, root;
		std::string worst, rootRope;
		m_sim.RopeStretch(raw, shown, root, worst, rootRope);
		CryLogAlways("[CryMMD] ropestretch %s fid %d frame %.1f raw %.3f shown %.3f root %.4f worst %s rootrope %s reset %d %s", m_pEntity->GetName(),
		             gEnv->nMainFrameID, m_clock, raw, shown, root, worst.c_str(), rootRope.c_str(), m_resetPhase, WorldSteps() ? "world" : "self");
	}
	{
		// the frame the drawn pose was computed at, read back from the engine (trace: pose, camera and music on one frame)
		ISkeletonAnim* pAnim = pChar->GetISkeletonAnim();
		m_poseFrame = m_animStarted && m_duration > 0.0f && pAnim->GetNumAnimsInFIFO(0) > 0
		              ? pAnim->GetAnimationNormalizedTime(&pAnim->GetAnimFromFIFO(0, 0)) * m_duration * 30.0f : -1.0f;
	}
	// cape drape: cvar mmd_drape switches it for every model; a change resets the secondary motion (VCloth start state,
	// row / pendulum rest axes); the pose modifier is pushed before every update (the layer -1 queue empties after each one)
	if (m_sim.HasDrape())
	{
		const ICVar* pDrape = gEnv->pConsole->GetCVar("mmd_drape");
		const bool   on = !pDrape || pDrape->GetIVal() != 0;
		if (on != m_sim.DrapeOn())
		{
			m_sim.SetDrapeOn(on);
			CryLogAlways("[CryMMD] model %s: drape %s (%d joints)", m_pEntity->GetName(), on ? "on" : "off", m_sim.DrapeJoints());
			RequestReset(PendingFrame(), "drape");
		}
	}
	m_sim.PushDrape();
	if (m_drape.Active())
	{
		std::vector<int32> ropes;
		m_sim.RopeJoints(ropes);
		m_drape.PushBindPose(pChar, 0, ropes);   // drape preview = bind pose (next update: this frame's second, or the next frame's)
	}

	if (m_state == EState::Loading)
	{
		++m_warmFrames;
		Seek(m_clock);
		// physicalise in the first frame's pose, once the CAF is active (a CAF still streaming leaves the bind pose)
		const bool ready = !m_animStarted || MmdAnimationReady(pChar);
		if (ready && m_readyFrame < 0)
			m_readyFrame = m_warmFrames;
		if (!ready || m_warmFrames <= 5 || m_warmFrames <= m_readyFrame + 2)
			return;
		const Matrix34& tm = m_pEntity->GetWorldTM();
		if (m_physicsRt)
			m_sim.Physicalize(tm.GetTranslation(), Quat(tm), (m_groupsRt & eMmdGroup_Ropes) != 0);
		m_lastTM = tm;
		m_state = EState::Running;
		m_resetPhase = 2;   // the simulators have been off since the load: this update is the reset's second half
		m_lastResetWhy = "load";
		m_lastResetFrame = m_clock;
		m_lastResetFid = gEnv->nMainFrameID;
		m_lastResetTime = gEnv->pTimer->GetAsyncTime();
		CryLogAlways("[CryMMD] model %s: running at frame %.1f after %.2f s (%s)", m_pEntity->GetName(), m_clock,
		             (gEnv->pTimer->GetAsyncTime() - m_loadStart).GetSeconds(), ModeName(!WorldSteps()));
	}

	// one or two character updates per display frame: with two, the observer gets the drawn pose (the second update)
	// in the next frame's BeforeSystem step
	m_modeRt = UpdateMode();
	m_twoUpdates = false;
	m_hookPose = m_modeRt != 0;
	m_hookAdvance = false;
	const float layerScale = m_modeRt != 0 ? 0.5f : 1.0f;
	if (layerScale != m_layerScale || pChar->GetISkeletonAnim()->GetLayerPlaybackScale(0) != layerScale)
	{
		// pendulums and rows step g_AverageFrameTime x instance scale x layer-0 scale per update (SocketSimulation.cpp:111-113,
		// AttachmentPRow.cpp:257-259); VCloth reads only the instance scale and steps once per render; a manually sought
		// animation does not move with it
		pChar->GetISkeletonAnim()->SetLayerPlaybackScale(0, layerScale);
		m_layerScale = layerScale;
	}
	if (m_pObserver && m_modeRt == 0)
		m_pObserver->OnPose(*this, m_shownFrame);

	// teleport (moved in the editor, or by game code): the host follows, the secondary motion restarts at the new place
	const Matrix34& tm = m_pEntity->GetWorldTM();
	if (!Matrix34::IsEquivalent(tm, m_lastTM, 1e-4f))
	{
		m_sim.MoveHost(tm.GetTranslation(), Quat(tm));
		m_lastTM = tm;
		// a model following a bone moves every frame - that is motion, not a teleport (its pendulums swing with the hand)
		if (m_resetPhase == 0 && !m_attFollowing)
			RequestReset(m_clock, "teleport");
	}

	m_selfStep = !WorldSteps();
	if (m_selfStep && !gEnv->IsEditing() && !m_physThreadLogged && m_sim.RopeCount() > 0)
	{
		// sys_physics 0 stops only the single-threaded world step (System.cpp:2057); the physics thread keeps stepping
		// (RequestStep, :2146) and the ropes' SetParams / status reads race it (single-frame rope points off by up to 1 m)
		const ICVar* pMT = gEnv->pConsole->GetCVar("sys_physics_enable_MT");
		if (pMT && pMT->GetIVal() > 0)
			CryLogAlways("[CryMMD] model %s: the component steps the ropes while the physics thread runs (sys_physics_enable_MT %d): "
			             "expect single-frame rope glitches; sys_physics_enable_MT 0 for captures",
			             m_pEntity->GetName(), pMT->GetIVal());
		m_physThreadLogged = true;
	}
	if (!m_selfStep && !m_worldStepLogged && m_sim.RopeCount() > 0)
	{
		m_worldStepLogged = true;
		CryLogAlways("[CryMMD] model %s: the world steps the physics here (game mode): ropes run without the MMD post-stabilisation; "
		             "their bones are drawn at bind length (mmd_RopeKeepLength); sys_physics 0 lets the component step them",
		             m_pEntity->GetName());
	}

	if (m_resetPhase == 2)
	{
		// second half of a reset: this update showed the new pose with every simulator off (bobs on the rest axis);
		// VCloth is forced to that skinned pose in this frame's render; the ropes hang in their bind shape; then on
		m_forceSkinFrame = gEnv->nMainFrameID;
		if (m_sim.IsPhysicalized())
			m_sim.ResetRopes();
		m_sim.SetSimulatorsActive(m_physicsRt, ActiveGroups());
		m_resetPhase = 0;
		// the clock holds one more update, so the target frame is also shown (and sampled) with the simulators running
		// after one step - as mmd_phys's reset (startreset / rewind) does; Pre-roll adds updates to that
		m_preRollLeft = 1 + (m_recording ? m_recPreRoll : (int)m_playback.preRoll);
	}

	// watchdog: a paused model's ropes have settled 3 s after a reset; one hanging sideways or drawn off its rope is reported
	// once per reset with the rope state (an edit-viewport belt stuck sideways was seen once and never reproduced). A rope that
	// lies sideways on a collider, against an MMD limit, in a paused pose, or is still swinging is not reported (OddRope).
	m_ropeWatchT += frameTime;
	if (m_ropeWatchT >= 1.0f && m_resetPhase == 0 && !m_playingRt && m_sim.RopeCount() > 0 && m_ropeWatchFid != m_lastResetFid &&
	    (gEnv->pTimer->GetAsyncTime() - m_lastResetTime).GetSeconds() > 3.0f)
	{
		m_ropeWatchT = 0.0f;
		const std::string odd = m_sim.OddRope(m_pEntity->GetSlotWorldTM(m_slot));
		if (!odd.empty())
		{
			m_ropeWatchFid = m_lastResetFid;
			CryLogAlways("[CryMMD] model %s: rope %s %.1f s after the reset (%s at frame %.2f) - rope state follows (please keep this log)",
			             m_pEntity->GetName(), odd.c_str(), (gEnv->pTimer->GetAsyncTime() - m_lastResetTime).GetSeconds(), m_lastResetWhy, m_lastResetFrame);
			m_sim.LogRopes(m_pEntity->GetName(), m_pEntity->GetSlotWorldTM(m_slot));
		}
	}

	const float dtPhys = std::min(0.1f, std::max(0.0f, frameTime) * (m_speedRt > 0.01f ? m_speedRt : 1.0f));
	if (m_resetPhase == 0 && m_selfStep && m_sim.IsPhysicalized() && dtPhys > 1e-5f)
	{
		m_sim.SetStatFrame(int(m_shownFrame));
		const int64 t0 = CryGetTicks();
		m_sim.Step(dtPhys);
		CpuStats().step += CryGetTicks() - t0;
	}

	// drape preview: settle timer, speed, snapshot (only while the cloth simulates: not in a reset or its forced-skinning frame)
	if (m_drape.Active())
		m_drape.Update(pChar, std::min(0.1f, std::max(0.0f, frameTime)), m_resetPhase == 0 && m_physicsRt && m_sim.ClothActive() && m_forceSkinFrame != gEnv->nMainFrameID);

	if (m_resetPhase == 1)
	{
		// first half of a reset: seek the target and switch every simulator off for the update that shows it
		m_clock = m_resetTarget;
		m_lastResetWhy = m_resetWhy;
		m_lastResetFrame = m_clock;
		m_lastResetFid = gEnv->nMainFrameID;
		m_lastResetTime = gEnv->pTimer->GetAsyncTime();
		CryLogAlways("[CryMMD] model %s: reset at frame %.2f (%s)", m_pEntity->GetName(), m_clock, m_resetWhy);
		Seek(m_clock);
		m_sim.SetSimulatorsActive(false);
		m_resetPhase = 2;
		return;
	}

	if (m_modeRt != 0)
	{
		// the second update of this frame, at this frame's pose (mode 2: update one showed the half frame); it reads the
		// rope state of the step above; the clock and the next seek wait for BeforeSystem
		if (m_modeRt == 2)
			Seek(m_clock);
		StartSecondUpdate(pChar);
		m_hookAdvance = true;
		m_hookFrameTime = ClockFrameTime(frameTime);
		return;
	}
	AdvanceClock(ClockFrameTime(frameTime));
	Seek(m_clock);
}

float CMmdModelComponent::ClockFrameTime(float frameTime)
{
	// t_Smoothing averages the frame time; the game time then wanders from the wall clock by tens of milliseconds whenever the frame
	// rate changes (Sandbox: +-30 ms within seconds), which the dance's music cannot follow inaudibly. MMD and the web players
	// advance by the wall clock; so does this clock unless a fixed step is set (captures) or the game time stands still (pause).
	static ICVar* s_pReal = gEnv->pConsole->GetCVar("mmd_RealTimeClock");
	static ICVar* s_pFixed = gEnv->pConsole->GetCVar("t_FixedStep");
	static ICVar* s_pMax = gEnv->pConsole->GetCVar("t_MaxStep");
	if (!s_pReal || s_pReal->GetIVal() == 0 || frameTime <= 0.0f || (s_pFixed && s_pFixed->GetFVal() != 0.0f))
		return frameTime;
	const float maxStep = s_pMax ? s_pMax->GetFVal() : 0.25f;
	return std::min(gEnv->pTimer->GetRealFrameTime(), maxStep) * gEnv->pTimer->GetTimeScale();
}

bool CMmdModelComponent::SetFrameMorphOverride(const char* id, float weight, string& message)
{
	ICharacterInstance* pChar = Character();
	const string joint = string(id) + "_blendWeightVertex";
	if (!pChar || pChar->GetIDefaultSkeleton().GetJointIDByName(joint.c_str()) < 0)
	{
		message.Format("no morph '%s' (material / group morph unknown, and no vertex / UV morph joint %s)", id, joint.c_str());
		return false;
	}
	for (auto& o : m_frameOverrides)
		if (o.first == id)
		{
			o.second = weight;
			return true;
		}
	m_frameOverrides.emplace_back(id, weight);
	return true;
}

bool CMmdModelComponent::ClearFrameMorphOverride(const char* id)
{
	const auto it = std::find_if(m_frameOverrides.begin(), m_frameOverrides.end(), [id](const std::pair<std::string, float>& o) { return o.first == id; });
	if (it == m_frameOverrides.end())
		return false;
	m_frameOverrides.erase(it);
	return true;
}

string CMmdModelComponent::DescribeUvMorphs() const
{
	string out;
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return out;
	const ISkeletonPose* pPose = pChar->GetISkeletonPose();
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	std::vector<string> seen;
	for (int32 a = 0, n = pMan ? pMan->GetAttachmentCount() : 0; a < n; ++a)
	{
		IAttachment* pAtt = pMan->GetInterfaceByIndex(a);
		IAttachmentObject* pObj = pAtt ? pAtt->GetIAttachmentObject() : nullptr;
		IAttachmentSkin* pSkinAtt = pObj ? pObj->GetIAttachmentSkin() : nullptr;
		ISkin* pSkin = pSkinAtt ? pSkinAtt->GetISkin() : nullptr;
		const IVertexFrames* pFrames = pSkin ? pSkin->GetVertexFrames() : nullptr;
		for (uint f = 0, fc = pFrames ? pFrames->GetCount() : 0; f < fc; ++f)
		{
			const char* name = pFrames->GetNameByIndex(f);
			if (!name || name[0] != '$' || std::find(seen.begin(), seen.end(), string(name + 1)) != seen.end())
				continue;
			seen.push_back(name + 1);
			const int32 j = skel.GetJointIDByName((string(name + 1) + "_blendWeightVertex").c_str());
			const float w = j >= 0 ? pPose->GetRelJointByID(j).t.x : 0.0f;
			string line;
			line.Format("  uv %s weight %.3f", name + 1, w);
			for (const auto& o : m_frameOverrides)
				if (o.first == name + 1)
					line += string().Format(" (override %.3f)", o.second);
			out += line + "\n";
		}
	}
	return out;
}

int CMmdModelComponent::UpdateMode() const
{
	static ICVar* s_pVar = gEnv->pConsole->GetCVar("mmd_ModelUpdates");
	const int     mode = s_pVar ? s_pVar->GetIVal() : 0;
	// two updates only serve the secondary motion
	return (mode == 1 || mode == 2) && m_physicsRt && m_state == EState::Running ? mode : 0;
}

void CMmdModelComponent::StartSecondUpdate(ICharacterInstance* pChar)
{
	// the first update has been finished above (FinishAnimationComputations clears the processing context,
	// CharacterInstanceProcessing.cpp:195), so the instance accepts a new one; SyncAllAnimations finishes it before the render
	m_sim.PushDrape(true);
	const QuatT  loc(m_pEntity->GetSlotWorldTM(m_slot));
	const float  dist = (gEnv->pSystem->GetViewCamera().GetPosition() - loc.t).GetLength();
	SAnimationProcessParams params;
	params.locationAnimation = QuatTS(loc);
	params.bOnRender = 0;
	params.zoomAdjustedDistanceFromCamera = dist;
	if (!m_frameOverrides.empty())
		PushMorphDriverWeights(pChar, m_frameOverrides, m_frameOverrideQueue);   // this update too
	const int64 t0 = CryGetTicks();
	pChar->StartAnimationProcessing(params);
	if (m_drape.Active())
	{
		std::vector<int32> ropes;
		m_sim.RopeJoints(ropes);
		m_drape.PushBindPose(pChar, 1, ropes);   // for the next frame's first update (slot 0 served this second one)
	}
	// main-thread part of the second update (with ca_thread 0 the job runs inside the call: the whole update's cost)
	m_secondTicks += CryGetTicks() - t0;
	++m_secondCount;
	m_twoUpdates = true;
}

void CMmdModelComponent::BeforeSystemAll()
{
	const int64 t0 = CryGetTicks();
	RefreshGroupFrames();   // a group loops when its longest member ends
	for (CMmdModelComponent* p : Instances())
		p->BeforeSystem();
	CpuStats().beforeSystem += CryGetTicks() - t0;
}

CMmdModelComponent::SCpuStats& CMmdModelComponent::CpuStats()
{
	static SCpuStats s_stats;
	return s_stats;
}

void CMmdModelComponent::BeforeSystem()
{
	// the engine starts this frame's first character update next (ICharacterManager::Update): the edit-mode gate for it;
	// the second update of the last frame is finished (SyncAllAnimations), so nothing is in flight
	if (ICharacterInstance* pGateChar = m_state != EState::None ? Character() : nullptr)
	{
		pGateChar->FinishAnimationComputations();   // a no-op when SyncAllAnimations finished it
		m_sim.EnsureEditMode();
		m_sim.PushEditModeGate();
	}
	if (!m_hookPose && !m_hookAdvance)
		return;
	ICharacterInstance* pChar = Character();
	if (!pChar || m_state != EState::Running)
	{
		m_hookPose = m_hookAdvance = false;
		return;
	}
	// SyncAllAnimations finished the second update at the end of the last frame; this is a no-op then
	pChar->FinishAnimationComputations();
	if (m_hookPose && m_pObserver)
		m_pObserver->OnPose(*this, m_shownFrame);
	m_hookPose = false;
	if (!m_hookAdvance)
		return;
	m_hookAdvance = false;
	const float prev = m_clock;
	AdvanceClock(m_hookFrameTime);
	// mode 2: this frame's first update shows the half frame, its second update the frame
	Seek(m_modeRt == 2 && m_resetPhase == 0 ? 0.5f * (prev + m_clock) : m_clock);
}

void CMmdModelComponent::AdvanceClock(float frameTime)
{
	// a requested reset decides the clock: advancing here first would draw one update past the paused / old frame and then jump
	// back (play from pause with two updates per frame)
	if (m_resetPhase == 1)
		return;
	if (m_preRollLeft > 0)
		--m_preRollLeft;
	else if (m_playingRt && EndFrame() > 0)
	{
		if (m_clock >= float(EndFrame()) - 1e-4f)
		{
			// the last frame has been shown (sought in the previous update, on screen in this one)
			if (m_loopRt && m_motionIsPose && !HasCamera())
				m_clock = (float)m_playback.startFrame;               // a pose: every frame is the same pose - no reset, physics keeps settling
			else if (m_loopRt)
				RequestReset((float)m_playback.startFrame, "loop");   // loop: back to the start with a reset
			else
				m_playingRt = false;
		}
		else
		{
			// a fixed step (t_FixedStep 1/30, 1/60) lands on whole frames: kept there instead of drifting by float error (in Advance).
			// a member of a group takes the group's clock (one value per frame; a member held by its own reset catches up)
			const float step = std::max(0.0f, frameTime) * 30.0f * m_speedRt;
			if (mmd::group::Clock* pGroup = GroupClockFor(GroupName()))
				m_clock = mmd::group::Advance(*pGroup, (int)gEnv->nMainFrameID, m_clock, step, float(EndFrame()));
			else
			{
				mmd::group::Clock own;
				m_clock = mmd::group::Advance(own, 0, m_clock, step, float(EndFrame()));
			}
		}
	}
}

double CMmdModelComponent::SecondUpdateMs() const
{
	return m_secondCount ? 1000.0 * gEnv->pTimer->TicksToSeconds(m_secondTicks) / m_secondCount : 0.0;
}

void CMmdModelComponent::FillState(SMmdModelState& out) const
{
	out = SMmdModelState();
	out.hasComponent = true;
	out.loading = m_state == EState::Loading;
	out.running = m_state == EState::Running;
	out.playing = m_playingRt;
	out.loop = m_loopRt;
	out.resetting = IsResetting();
	out.physicsOn = m_physicsRt;
	out.outlineMode = int(m_render.outline);
	out.outlineWidth = (float)m_render.outlineWidth;
	out.mmdFlat = m_mmdFlat;
	out.autoRebuild = m_physics.bAutoRebuild;
	out.selfStepping = m_selfStep;
	out.rebuilding = IsRebuilding();
	out.lastRebuildOk = m_rebuildOk;
	out.groups = ((m_groupsRt & eMmdGroup_Hair) ? eMmdModelGroup_Hair : 0u) | ((m_groupsRt & eMmdGroup_Sheets) ? eMmdModelGroup_Sheets : 0u) |
	             ((m_groupsRt & eMmdGroup_Jiggle) ? eMmdModelGroup_Jiggle : 0u) | ((m_groupsRt & eMmdGroup_Ropes) ? eMmdModelGroup_Ropes : 0u);
	out.frame = m_clock;
	out.speed = m_speedRt;
	out.startFrame = (float)m_playback.startFrame;
	out.frameCount = EndFrame();
	out.pendulums = int(m_sim.Pendulums().size());
	out.rows = int(m_sim.Rows().size());
	out.cloths = int(m_sim.Cloths().size());
	out.ropes = m_state == EState::Running ? m_sim.RopeCount() : 0;
	out.rebuildSerial = m_rebuildSerial;
	out.lastRebuildTime = m_rebuildTime;
	out.lastRebuildSeconds = m_rebuildSeconds;
	cry_strcpy(out.cdf, m_loadedCdf.c_str());
	if (!m_loadedCdf.empty())
		cry_strcpy(out.mtl, PathUtil::ReplaceExtension(m_loadedCdf.c_str(), "mtl").c_str());   // the converter writes <name>.mtl next to <name>.cdf
	cry_strcpy(out.motion, m_motion.value.c_str());
	cry_strcpy(out.animName, m_animName.c_str());
	cry_strcpy(out.animError, m_animError.c_str());
	cry_strcpy(out.lastRebuild, m_lastRebuild.c_str());
	std::string diags;
	for (const std::string& d : m_rebuildDiags)
		diags += d + "\n";
	cry_strcpy(out.rebuildDiags, diags.c_str());
	cry_strcpy(out.sourcePmx, SourcePmx().c_str());
	out.hasCamera = HasCamera();
	out.cameraView = m_viewRt;
	cry_strcpy(out.cameraOwner, m_camOwner.c_str());
	out.cameraKeys = int(m_cam.keys.size());
	out.cameraLastFrame = int(m_cam.LastFrame());
	out.cameraFovDeg = HasCamera() ? RAD2DEG(m_camFov) : 0.0f;
	const CMmdMusicPlayer& mp = *m_pMusic;
	out.musicState = int(mp.State());
	out.musicOffset = (float)m_musicParams.offsetFrames;
	out.musicVolume = (float)m_musicParams.volume;
	out.musicMute = m_musicParams.bMute;
	out.musicSeconds = (float)mp.Seconds();
	out.musicRate = mp.SampleRate();
	out.musicPlaying = mp.Running();
	out.musicPosition = (float)(mp.Running() ? mp.Position() : mp.Last().target);
	out.musicErrorMs = (float)(mp.Last().error * 1000.0);
	out.musicMaxErrorMs = (float)(mp.MaxAbsError() * 1000.0);
	out.musicResyncs = mp.HardResyncs();
	out.musicHold = int(mp.Last().hold);
	cry_strcpy(out.music, m_musicParams.music.c_str());
	cry_strcpy(out.musicFailure, mp.Error().c_str());
	cry_strcpy(out.musicFormat, mp.Format().c_str());
	cry_strcpy(out.camera, m_camera.motion.c_str());
	cry_strcpy(out.cameraError, m_camError.c_str());
	out.hasLight = HasLight();
	out.lightEnabled = m_light.bEnabled;
	out.lightDriving = m_lightDriving;
	out.lightKeys = LightKeys();
	out.lightLastFrame = LightLastFrame();
	for (int i = 0; i < 3; ++i)
	{
		out.lightSunDir[i] = m_lightSunDir[i];
		out.lightColorScale[i] = m_lightScale[i];
	}
	cry_strcpy(out.light, m_light.motion.c_str());
	cry_strcpy(out.lightError, m_lightError.c_str());
	cry_strcpy(out.lightOwner, m_lightOwner.c_str());
	cry_strcpy(out.group, GroupName());
	out.groupOffset = (float)m_playback.offset;
	out.groupSpread = GroupName()[0] ? GroupSpread(GroupName(), &out.groupMembers) : 0.0f;
	out.ownFrames = m_frameCount;
}

std::string CMmdModelComponent::DrapeFilePath() const
{
	if (m_loadedCdf.empty())
		return std::string();
	std::string abs = CMmdRebuild::AbsoluteForWriting(m_loadedCdf.c_str());
	const size_t dot = abs.find_last_of('.');
	return (dot == std::string::npos ? abs : abs.substr(0, dot)) + ".drape.json";
}

void CMmdModelComponent::EndDrape(bool resume, const char* why)
{
	if (!m_drape.Active())
		return;
	m_drape.Stop(Character());
	if (resume)
	{
		m_playingRt = m_drapeResumePlay;
		RequestReset(m_drapeResumeFrame, "drape end");
	}
	CryLogAlways("[CryMMD] model %s: drape preview ended (%s)", m_pEntity->GetName(), why);
}

bool CMmdModelComponent::DrapeCommand(EMmdDrapeCommand command, const SMmdDrapeSettings* settings)
{
	ICharacterInstance* pChar = Character();
	const char*         ent = m_pEntity->GetName();
	auto refuse = [&](const std::string& why) {
		m_drapeMessage = why;
		CryLogAlways("[CryMMD] model %s: drape: %s", ent, why.c_str());
		return false;
	};
	switch (command)
	{
	case EMmdDrapeCommand::Start:
	case EMmdDrapeCommand::Restart:
	{
		if (m_state != EState::Running || !pChar)
			return refuse("the model is not running yet");
		if (IsRebuilding() || m_drapeBaking)
			return refuse("a rebuild runs - wait for it to finish");
		if (!m_physicsRt)
			return refuse("Secondary Motion is off (MMD Model > Physics): the cloth does not simulate");
		const SMmdDrapeSettings s = settings ? *settings : m_drape.Settings();
		if (!m_drape.Active())
		{
			m_drapeResumePlay = m_playingRt;
			m_drapeResumeFrame = PendingFrame();
			std::string msg;
			if (!m_drape.Start(pChar, s, msg))
				return refuse(msg);
			m_playingRt = false;   // runtime only: the Playing property stays as saved
			m_drapeMessage = msg;
		}
		else
		{
			m_drape.Restart(pChar, s);
			m_drapeMessage = "restarted";
		}
		// the cloth starts from its bind shape: a reset (simulators off for one update, VCloth forced to the skinned pose)
		RequestReset(m_clock, "drape");
		const SMmdDrapeSettings& a = m_drape.Settings();
		CryLogAlways("[CryMMD] model %s: drape preview %s - bind pose (arms down %.0f deg), settle %.1f s, gravity x%.2f, collar hold x%.2f, collider margin %.2f cm", ent,
		             command == EMmdDrapeCommand::Start ? "started" : "restarted", a.armsDownDeg, a.settleSeconds, a.gravityScale, a.collarHold, a.marginCm);
		return true;
	}
	case EMmdDrapeCommand::Cancel:
		if (!m_drape.Active())
			return refuse("no drape preview runs");
		EndDrape(true, "cancel");
		m_drapeMessage = "cancelled - nothing changed";
		return true;
	case EMmdDrapeCommand::Bake:
	{
		if (!m_drape.Active())
			return refuse("start the drape preview first");
		if (IsRebuilding() || m_drapeBaking)
			return refuse("a rebuild runs - wait for it to finish");
		const std::string name = PathUtil::GetFileName(m_loadedCdf.c_str()).c_str();
		const std::string capture = CMmdRebuild::AbsoluteForWriting(("%USER%/mmd_rebuild/" + name + "_drape_capture.json").c_str());
		gEnv->pCryPak->MakeDir(PathUtil::GetParentDirectory(capture.c_str()).c_str());
		const bool early = m_drape.Phase() != CMmdDrapePreview::EPhase::Settled;
		std::string msg;
		if (!m_drape.WriteCapture(pChar, capture, m_loadedCdf.c_str(), msg))
			return refuse(msg);
		EndDrape(true, "bake");   // the model goes on as before while the converter runs, then reloads with the baked shape
		m_drapeBaking = true;
		m_drapeRemoving = false;
		RequestRebuild(capture);
		if (m_lastRebuild != "running")
		{
			m_drapeBaking = false;
			return refuse("the rebuild did not start: " + m_lastRebuild);
		}
		m_drapeMessage = std::string("baking") + (early ? " (taken before the settle time ended)" : "") + ": the converter runs, the model reloads when it is done";
		CryLogAlways("[CryMMD] model %s: drape %s (capture %s)", ent, m_drapeMessage.c_str(), capture.c_str());
		return true;
	}
	case EMmdDrapeCommand::Remove:
	{
		if (m_drape.Active())
			EndDrape(true, "remove");
		if (IsRebuilding() || m_drapeBaking)
			return refuse("a rebuild runs - wait for it to finish");
		const std::string path = DrapeFilePath();
		const wstring     wpath = CryStringUtils::UTF8ToWStr(path.c_str());
		if (path.empty() || GetFileAttributesW(wpath.c_str()) == INVALID_FILE_ATTRIBUTES)
			return refuse("no baked drape (" + path + " does not exist)");
		if (!DeleteFileW(wpath.c_str()))
			return refuse("cannot delete " + path);
		CryLogAlways("[CryMMD] model %s: drape: %s deleted - rebuilding with the authored shape", ent, path.c_str());
		m_drapeBaking = true;
		m_drapeRemoving = true;
		RequestRebuild();
		if (m_lastRebuild != "running")
		{
			m_drapeBaking = false;
			return refuse("drape file deleted, but the rebuild did not start: " + m_lastRebuild);
		}
		m_drapeMessage = "drape removed: rebuilding with the authored shape";
		return true;
	}
	}
	return false;
}

bool CMmdModelComponent::DumpDrapeCapture(const char* absPath, std::string& message) const
{
	if (!m_drape.Active())
	{
		message = "no drape preview runs";
		return false;
	}
	return m_drape.WriteCapture(Character(), absPath, m_loadedCdf.c_str(), message);
}

void CMmdModelComponent::FillDrapeState(SMmdDrapeState& out) const
{
	out = SMmdDrapeState();
	out.phase = m_drapeBaking ? 3 : int(m_drape.Phase());
	out.hasCloth = HasCloth();
	const std::string path = DrapeFilePath();
	out.hasDrapeFile = !path.empty() && GetFileAttributesW(CryStringUtils::UTF8ToWStr(path.c_str()).c_str()) != INVALID_FILE_ATTRIBUTES;
	out.elapsed = m_drape.Elapsed();
	out.speedCmPerS = m_drape.SpeedCmPerS();
	out.particles = m_drape.Particles();
	out.settings = m_drape.Settings();
	cry_strcpy(out.message, m_drapeMessage.c_str());
}

void CMmdModelComponent::Command(EMmdModelCommand command, float value, unsigned groups)
{
	// the properties are written together with the runtime and m_last* follows them, so the next inspector edit (which
	// sends the cached properties back) sees no change in these members
	switch (command)
	{
	case EMmdModelCommand::Play:
		Play();
		m_playback.bPlaying = true;
		break;
	case EMmdModelCommand::Pause:
		Pause();
		m_playback.bPlaying = false;
		m_playback.frame = std::floor(PendingFrame() + 0.5f);
		break;
	case EMmdModelCommand::Stop:
		Stop();
		m_playback.bPlaying = false;
		m_playback.frame = (float)m_playback.startFrame;
		break;
	case EMmdModelCommand::Seek:
	{
		const float f = clamp_tpl(value, 0.0f, float(std::max(0, EndFrame())));
		SeekTo(f);
		m_playback.frame = f;
		break;
	}
	case EMmdModelCommand::SetSpeed:
		m_playback.speed = clamp_tpl(value, 0.0f, 8.0f);
		SetSpeed((float)m_playback.speed);
		break;
	case EMmdModelCommand::SetLoop:
		m_playback.bLoop = value != 0.0f;
		SetLoop(m_playback.bLoop);
		break;
	case EMmdModelCommand::SetStartFrame:
		m_playback.startFrame = std::max(0.0f, value);
		break;
	case EMmdModelCommand::ResetPhysics:
		ResetPhysics();
		break;
	case EMmdModelCommand::Rebuild:
		RequestRebuild();
		break;
	case EMmdModelCommand::SetPhysics:
	{
		m_physics.bEnabled = value != 0.0f;
		m_physics.bHair = (groups & eMmdModelGroup_Hair) != 0;
		m_physics.bSheets = (groups & eMmdModelGroup_Sheets) != 0;
		m_physics.bJiggle = (groups & eMmdModelGroup_Jiggle) != 0;
		m_physics.bRopes = (groups & eMmdModelGroup_Ropes) != 0;
		const uint32 g = (m_physics.bHair ? eMmdGroup_Hair : 0u) | (m_physics.bSheets ? eMmdGroup_Sheets : 0u) |
		                 (m_physics.bJiggle ? eMmdGroup_Jiggle : 0u) | (m_physics.bRopes ? eMmdGroup_Ropes : 0u);
		SetGroups(g, m_physics.bEnabled);
		break;
	}
	case EMmdModelCommand::SetCameraView:
		SetCameraView(value != 0.0f);
		break;
	case EMmdModelCommand::SetMusicOffset:
		SetMusicOffset(value);
		break;
	case EMmdModelCommand::SetMusicVolume:
		SetMusicVolume(value, m_musicParams.bMute);
		break;
	case EMmdModelCommand::SetMusicMute:
		SetMusicVolume((float)m_musicParams.volume, value != 0.0f);
		break;
	case EMmdModelCommand::SetOutline:
		SetOutline(EMmdOutlineMode(clamp_tpl(int(value + 0.5f), 0, 2)));
		break;
	case EMmdModelCommand::ResyncMusic:
		m_pMusic->RequestResync();
		break;
	case EMmdModelCommand::SetGroupOffset:
		SetGroupOffset(value);
		break;
	case EMmdModelCommand::SetLightEnabled:
		SetLightEnabled(value != 0.0f);
		break;
	case EMmdModelCommand::SetOutlineWidth:
		SetOutlineWidth(value, false);
		break;
	}
	m_lastPlayback = m_playback;
	m_lastPhysics = m_physics;
}

bool CMmdModelComponent::CastsShadow() const
{
	// as the stock mesh components (BaseMeshComponent.h:285): spec None never, else the system spec must reach it - except that
	// sys_spec "Custom" (0, CONFIG_CUSTOM: no sys_spec set, the launcher of the test project; the engine logs "Custom (assuming 9)")
	// counts as the highest spec here; the stock comparison would switch every shadow off there
	const EMmdShadowSpec spec = m_render.castShadowSpec;
	const int            sys = int(gEnv->pSystem->GetConfigSpec());
	return spec != EMmdShadowSpec::None && (sys == CONFIG_CUSTOM || sys >= int(spec));
}

void CMmdModelComponent::ApplyRenderFlags()
{
	// component entities are exported without CastShadowMinSpec (EntityObject.cpp:3170-3183 writes it for legacy objects only), so
	// ENTITY_FLAG_CASTSHADOW is never set in game / launcher; the slot flag is what the render node reads besides it
	// (EntitySlot.cpp:175). Skins and VCloth draw with the character's node, bone-attached objects inherit it
	// (AttachmentManager.cpp:2288-2296).
	if (m_slot < 0 || (!m_pEntity->GetCharacter(m_slot) && !(m_staticMesh && m_pEntity->GetStatObj(m_slot))))
		return;
	if (!CastsShadow())
		RemovePerObjectShadow();   // while the node still casts (the engine's clean-up needs the flag)
	const uint32 flags = m_pEntity->GetSlotFlags(m_slot);
	const uint32 want = CastsShadow() ? (flags | ENTITY_SLOT_CAST_SHADOW) : (flags & ~ENTITY_SLOT_CAST_SHADOW);
	if (want == flags)
		return;
	m_pEntity->SetSlotFlags(m_slot, want);
	// the octree marks a node (and its parents) as holding shadow casters only when an object is registered
	// (ObjectsTree.cpp:3318-3346); the character's node was registered by LoadCharacter before this flag: register it again,
	// as EntitySlot does on a GI mode change (EntitySlot.cpp:224-230)
	if (IRenderNode* pNode = m_pEntity->GetSlotRenderNode(m_slot))
		gEnv->p3DEngine->RegisterEntity(pNode);
}

namespace
{
//! The code MmdOutline.cfi reads in CD_CustomData1 (RGBA8, CompiledRenderObject.cpp unpacks r from the top byte): 'M', 'M',
//! kind ('D' = Inside: the MmdFlat colour pass draws its line; 'O' = Outside: the hull only reads the width), width scale x 32
//! (32 = 1.0).
const uint32 kOutlineCodeBase = 0x4D4D0000u;
const uint32 kOutlineKindInside = 'D', kOutlineKindOutside = 'O';
bool IsOutlineCode(uint32 v)
{
	const uint32 kind = (v >> 8) & 0xFF;
	return (v & 0xFFFF0000u) == kOutlineCodeBase && (kind == kOutlineKindInside || kind == kOutlineKindOutside);
}
}

void CMmdModelComponent::ApplyOutline()
{
	ICharacterInstance* pChar = Character();
	IRenderNode* pNode = m_slot >= 0 && pChar ? m_pEntity->GetSlotRenderNode(m_slot) : nullptr;
	if (!pNode)
		return;
	const EMmdOutlineMode mode = m_render.outline;
	if (mode != EMmdOutlineMode::Off)
	{
		const float  width = clamp_tpl((float)m_render.outlineWidth, 1.0f / 32.0f, 255.0f / 32.0f);
		const uint32 code = kOutlineCodeBase | ((mode == EMmdOutlineMode::Inside ? kOutlineKindInside : kOutlineKindOutside) << 8) |
		                    uint32(clamp_tpl(int(width * 32.0f + 0.5f), 1, 255));
		if (pNode->m_nHUDSilhouettesParam != code)
			pNode->m_nHUDSilhouettesParam = code;
	}
	else if (IsOutlineCode(pNode->m_nHUDSilhouettesParam))
		pNode->m_nHUDSilhouettesParam = 0;   // a value someone else set is left alone
	ApplyHull(pChar, mode == EMmdOutlineMode::Outside);
	if (mode != EMmdOutlineMode::Off && !m_outlineWarned && m_state == EState::Running && m_perObjPoll >= 0.99f)   // right after the once-a-second material check
	{
		m_outlineWarned = true;
		m_hullCheck = true;   // the source materials may have been edited: compare their signatures once a second
		if (!m_mmdFlat)
			CryLogAlways("[CryMMD] model %s: Outline is on, but no material of this model uses the MmdFlat shader - nothing is drawn "
			             "(outlines come from MmdFlat materials only)", m_pEntity->GetName());
	}
	if (m_perObjPoll >= 0.99f)
		m_hullCheck = true;
}

namespace
{

//! %MMD_HULL's bit in MmdFlat's generation mask. MmdFlat.ext declares 0x4, but the shader system remaps the flags of every
//! shader whose .ext says UsesCommonGlobalFlags to a mask shared by all of them (user shader cache, globals.txt): a cache
//! created while MmdFlat.ext exists lists MmdFlat there and moves %MMD_HULL elsewhere. Ask the renderer, as the material
//! loader does for a StringGenMask; it returns the declared 0x4 while MmdFlat is not remapped.
uint64 HullGenBit()
{
	const uint64 kDeclared = 0x4;
	const uint64 bit = gEnv->pRenderer ? gEnv->pRenderer->EF_GetShaderGlobalMaskGenFromString("MmdFlat", "%MMD_HULL", kDeclared) : kDeclared;
	return bit ? bit : kDeclared;
}

//! MmdFlat or MmdShade (the shaded variant has the same outline parameters; its hull is MmdFlat %MMD_HULL too)
bool IsMmdFlat(const SShaderItem& si)
{
	const char* n = si.m_pShader ? si.m_pShader->GetName() : nullptr;
	return n && (!stricmp(n, "MmdFlat") || !stricmp(n, "MmdShade"));
}

//! Hash of what the hull copies from a material: shader, its flags, every public parameter value, the resource pointer.
uint32 HullSignature(IMaterial* pMtl)
{
	uint32 h = 2166136261u;
	auto mix = [&h](const void* p, size_t n) { for (size_t i = 0; i < n; ++i) h = (h ^ ((const uint8*)p)[i]) * 16777619u; };
	auto one = [&](IMaterial* m)
	{
		if (!m)
			return;
		const SShaderItem& si = m->GetShaderItem();
		const void* ptrs[2] = { si.m_pShader, si.m_pShaderResources };
		mix(ptrs, sizeof(ptrs));
		const int flags = m->GetFlags();
		mix(&flags, sizeof(flags));
		if (si.m_pShader)
		{
			const uint64 gen = si.m_pShader->GetGenerationMask();
			mix(&gen, sizeof(gen));
		}
		if (si.m_pShaderResources)
		{
			DynArrayRef<SShaderParam>& params = si.m_pShaderResources->GetParameters();
			for (int i = 0; i < params.size(); ++i)
			{
				mix(params[i].m_Name, strlen(params[i].m_Name));
				if (params[i].m_Type != eType_STRING)
					mix(&params[i].m_Value, sizeof(params[i].m_Value));
			}
			const ColorF c = si.m_pShaderResources->GetColorValue(EFTT_DIFFUSE);
			const float o = si.m_pShaderResources->GetStrengthValue(EFTT_OPACITY);
			mix(&c, sizeof(c));
			mix(&o, sizeof(o));
		}
	};
	one(pMtl);
	for (int i = 0; pMtl && i < pMtl->GetSubMtlCount(); ++i)
		one(pMtl->GetSubMtl(i));
	return h;
}

float ParamValue(IRenderShaderResources* pRes, const char* name, float def)
{
	if (!pRes)
		return def;
	DynArrayRef<SShaderParam>& params = pRes->GetParameters();
	for (int i = 0; i < params.size(); ++i)
		if (!stricmp(params[i].m_Name, name))
			return params[i].m_Value.m_Float;
	return def;
}

//! One sub-material of the hull: MmdFlat %MMD_HULL with the source's resources (textures, Outline params, alpha test),
//! one-sided; NoDraw for everything else (Illum, Outline Edge 0).
_smart_ptr<IMaterial> MakeHullSub(IMaterial* pSrc, const char* name, int& drawn)
{
	IMaterialManager* pMM = gEnv->p3DEngine->GetMaterialManager();
	_smart_ptr<IMaterial> pSub = pMM->CreateMaterial(name, pSrc ? (pSrc->GetFlags() & ~(MTL_FLAG_2SIDED | MTL_FLAG_MULTI_SUBMTL)) : 0);
	const SShaderItem& si = pSrc ? pSrc->GetShaderItem() : SShaderItem();
	if (pSrc && IsMmdFlat(si) && si.m_pShaderResources && ParamValue(si.m_pShaderResources, "OutlineEdge", 1.0f) >= 0.5f)
	{
		SInputShaderResourcesPtr pRes = gEnv->pRenderer->EF_CreateInputShaderResource(si.m_pShaderResources);
		pRes->m_ResFlags &= ~MTL_FLAG_2SIDED;   // the hull is the back faces only
		pSub->AssignShaderItem(gEnv->pRenderer->EF_LoadShaderItem("MmdFlat", true, 0, pRes, si.m_pShader->GetGenerationMask() | HullGenBit()));
		++drawn;
	}
	else
		pSub->AssignShaderItem(gEnv->pRenderer->EF_LoadShaderItem("NoDraw", true));
	return pSub;
}

} // namespace

IMaterial* CMmdModelComponent::HullFor(IMaterial* pBase)
{
	if (!pBase)
		return nullptr;
	for (SHull& h : m_hulls)
		if (h.base == pBase)
		{
			if (!m_hullCheck || HullSignature(m_matMorph.SourceOf(pBase)) == h.signature)
				return h.hull;
			h.hull = nullptr;   // edited: build again below
		}
	m_hulls.erase(std::remove_if(m_hulls.begin(), m_hulls.end(), [](const SHull& h) { return !h.hull; }), m_hulls.end());

	static int s_serial = 0;
	SHull h;
	h.base = pBase;
	h.signature = HullSignature(m_matMorph.SourceOf(pBase));   // our material-morph clone: its .mtl source tells an edit
	string name;
	name.Format("%s_mmdhull%d", pBase->GetName(), ++s_serial);
	IMaterialManager* pMM = gEnv->p3DEngine->GetMaterialManager();
	if (pBase->GetSubMtlCount() > 0)
	{
		h.hull = pMM->CreateMaterial(name, MTL_FLAG_MULTI_SUBMTL);
		h.hull->SetSubMtlCount(pBase->GetSubMtlCount());
		for (int i = 0; i < pBase->GetSubMtlCount(); ++i)
		{
			string sub;
			sub.Format("%s_%d", name.c_str(), i);
			h.hull->SetSubMtl(i, MakeHullSub(m_matMorph.ShownSub(pBase, i), sub, h.drawn));   // not our NoDraw stand-in
		}
	}
	else
		h.hull = MakeHullSub(pBase, name, h.drawn);
	CryLogAlways("[CryMMD] model %s: outline hull material %s (%d of %d sub-materials draw an edge)", m_pEntity->GetName(), name.c_str(),
	             h.drawn, max(pBase->GetSubMtlCount(), 1));
	m_hulls.push_back(h);
	return h.hull;
}

void CMmdModelComponent::OnMaterialParams(const char* mtl, const SMmdMaterialParam* params, int count, std::vector<IMaterial*>& written)
{
	auto unify = [](string p) {
		p.replace('\\', '/');
		p.MakeLower();
		const size_t dot = p.rfind('.');
		return dot != string::npos && p.find('/', dot) == string::npos ? p.substr(0, dot) : p;
	};
	if (m_loadedCdf.empty() || unify(PathUtil::ReplaceExtension(m_loadedCdf.c_str(), "mtl")) != unify(mtl))
		return;
	// the materials our skins draw with: each skin's own material (what a clone copies; the editor may hold a second engine
	// material of the same name), the named one the caller wrote
	std::vector<IMaterial*> sources(written.begin(), written.end());
	if (ICharacterInstance* pChar = Character())
		if (IAttachmentManager* pMan = pChar->GetIAttachmentManager())
			for (int i = 0; i < pMan->GetAttachmentCount(); ++i)
			{
				IAttachment*       pAtt = pMan->GetInterfaceByIndex(i);
				IAttachmentObject* pObj = pAtt ? pAtt->GetIAttachmentObject() : nullptr;
				IAttachmentSkin*   pSkin = pObj ? pObj->GetIAttachmentSkin() : nullptr;
				IMaterial*         pMtl = pSkin && pSkin->GetISkin() ? pSkin->GetISkin()->GetIMaterial(0) : nullptr;
				if (pMtl && std::find(sources.begin(), sources.end(), pMtl) == sources.end())
				{
					for (int k = 0; k < pMtl->GetSubMtlCount(); ++k)
						WriteShaderParams(pMtl->GetSubMtl(k), params, count, k);
					sources.push_back(pMtl);
					written.push_back(pMtl);
				}
			}
	for (IMaterial* pSource : sources)
		m_matMorph.OnSourceParams(pSource, params, count);
	bool edge = false;
	for (int k = 0; k < count; ++k)
		edge |= !stricmp(params[k].name, "OutlineEdge");
	for (SHull& h : m_hulls)
	{
		IMaterial* pSource = h.hull ? m_matMorph.SourceOf(h.base) : nullptr;
		if (!pSource || std::find(sources.begin(), sources.end(), pSource) == sources.end())
			continue;
		for (int i = 0; i < h.hull->GetSubMtlCount(); ++i)
			WriteShaderParams(h.hull->GetSubMtl(i), params, count, i);   // a NoDraw sub-material has none of them: skipped
		if (!edge)
			h.signature = HullSignature(pSource);   // the hull has the values already: no rebuild
	}
	if (edge)
		m_hullCheck = true;   // Outline Edge decides which sub-materials draw a hull: build it again
}

void CMmdModelComponent::ApplyHull(ICharacterInstance* pChar, bool on)
{
	if (m_hullChar && (m_hullChar != pChar || !on))
	{
		// off, or another instance: take our overlay away - only from an instance we know is alive (the slot's own; Unload
		// calls this before it frees the slot). A replaced instance went with its attachments and our overlay.
		if (m_hullChar == Character())
		{
			IAttachmentManager* pMan = m_hullChar->GetIAttachmentManager();
			for (int i = 0; pMan && i < pMan->GetAttachmentCount(); ++i)
				if (IAttachment* pAtt = pMan->GetInterfaceByIndex(i))
					pAtt->SetOverlayMaterial(nullptr);
		}
		m_hullChar = nullptr;
	}
	if (!on || !pChar)
	{
		if (!on)
			m_hulls.clear();
		return;
	}
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (int i = 0; pMan && i < pMan->GetAttachmentCount(); ++i)
	{
		IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
		if (!pAtt || (pAtt->GetType() != CA_SKIN && pAtt->GetType() != CA_VCLOTH))
			continue;
		IAttachmentObject* pObj = pAtt->GetIAttachmentObject();
		IMaterial* pBase = pObj ? (pObj->GetReplacementMaterial(0) ? pObj->GetReplacementMaterial(0) : pObj->GetBaseMaterial(0)) : nullptr;
		IMaterial* pHull = HullFor(pBase);
		if (pAtt->GetOverlayMaterial() != pHull)
			pAtt->SetOverlayMaterial(pHull);
	}
	m_hullChar = pChar;
	m_hullCheck = false;
}

namespace
{

bool MaterialUsesShader(IMaterial* pMtl, const char* shader, int depth = 0)
{
	if (!pMtl || depth > 2)
		return false;
	if (IShader* pShader = pMtl->GetShaderItem().m_pShader)
		if (pShader->GetName() && !stricmp(pShader->GetName(), shader))
			return true;
	for (int i = 0; i < pMtl->GetSubMtlCount(); ++i)
		if (MaterialUsesShader(pMtl->GetSubMtl(i), shader, depth + 1))
			return true;
	return false;
}

int CVarInt(const char* name, int def)
{
	const ICVar* p = gEnv->pConsole->GetCVar(name);
	return p ? p->GetIVal() : def;
}

float CVarFloat(const char* name, float def)
{
	const ICVar* p = gEnv->pConsole->GetCVar(name);
	return p ? p->GetFVal() : def;
}

//! e_ShadowsPerObject (global, default 0) as the plugin handles it: set from 0 to 1 once, the first time a
//! model needs it, with a log line; never again once the user has set it to anything else (or had it <= 0 / changed it).
enum class EPerObjCvar { Unseen, Ours, TheirsOn, User };
EPerObjCvar s_perObjCvar = EPerObjCvar::Unseen;
int         s_perObjCvarSeen = 0;

//! True when per-object shadows are active (e_ShadowsPerObject > 0) after giving the plugin the chance to switch them on.
bool EnsurePerObjectShadowCvar()
{
	ICVar* p = gEnv->pConsole->GetCVar("e_ShadowsPerObject");
	if (!p)
		return false;
	const int v = p->GetIVal();
	switch (s_perObjCvar)
	{
	case EPerObjCvar::Unseen:
		if (v == 0)
		{
			p->Set(1);
			s_perObjCvar = EPerObjCvar::Ours;
			s_perObjCvarSeen = 1;
			CryLogAlways("[CryMMD] e_ShadowsPerObject 0 -> 1 for mmd_PerObjectShadow (MmdFlat characters get their own sun shadow map: "
			             "no self shadow, ground shadow from that map; MmdFlat reads the other characters' maps, r_ShadowsPerObjectForward). Not set back by the "
			             "plugin; e_ShadowsPerObject 0 switches it off for the session (the plugin then leaves it alone).");
			return p->GetIVal() > 0;
		}
		s_perObjCvar = v > 0 ? EPerObjCvar::TheirsOn : EPerObjCvar::User;
		s_perObjCvarSeen = v;
		if (v < 0)
			CryLogAlways("[CryMMD] e_ShadowsPerObject is %d (set outside the plugin): MMD self shadow removal is off", v);
		return v > 0;
	case EPerObjCvar::Ours:
	case EPerObjCvar::TheirsOn:
		if (v != s_perObjCvarSeen)
		{
			s_perObjCvar = EPerObjCvar::User;
			CryLogAlways("[CryMMD] e_ShadowsPerObject changed to %d: the plugin leaves it alone from now on (MMD self shadow removal %s)",
			             v, v > 0 ? "stays on" : "is off");
		}
		return v > 0;
	default:
		return v > 0;
	}
}

} // namespace

bool CMmdModelComponent::UsesMmdFlat(ICharacterInstance* pChar) const
{
	if (!pChar)
		return false;
	// MmdShade counts as MmdFlat here: same outlines, same per-object sun map (its Self Shadow reads that map)
	const auto uses = [](IMaterial* pMtl) { return MaterialUsesShader(pMtl, "MmdFlat") || MaterialUsesShader(pMtl, "MmdShade"); };
	if (uses(m_slot >= 0 ? m_pEntity->GetSlotMaterial(m_slot) : nullptr) || uses(pChar->GetIMaterial()))
		return true;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (int i = 0; pMan && i < pMan->GetAttachmentCount(); ++i)
		if (IAttachment* pAtt = pMan->GetInterfaceByIndex(i))
			if (IAttachmentObject* pObj = pAtt->GetIAttachmentObject())
				if (uses(pObj->GetReplacementMaterial(0)) || uses(pObj->GetBaseMaterial(0)))
					return true;
	return false;
}

void CMmdModelComponent::RemovePerObjectShadow()
{
	if (!m_pPerObjNode)
		return;
	gEnv->p3DEngine->RemovePerObjectShadow(m_pPerObjNode);
	m_pPerObjNode = nullptr;
	m_perObjParams = Vec4(0, 0, 0, 0);
}

void CMmdModelComponent::UpdatePerObjectShadow(float frameTime)
{
	ICharacterInstance* pChar = Character();
	IRenderNode*        pNode = pChar ? m_pEntity->GetSlotRenderNode(m_slot) : nullptr;
	m_perObjPoll -= frameTime;
	if (pNode != m_pPerObjNode || m_perObjPoll <= 0.0f)
	{
		m_mmdFlat = UsesMmdFlat(pChar);   // the material can be changed in the editor at any time: checked once a second
		m_perObjPoll = 1.0f;
	}
	const int mode = CVarInt("mmd_PerObjectShadow", 1);
	const char* state = "on";
	if (!pNode)
		state = "off (no model)";
	else if (mode <= 0)
		state = "off (mmd_PerObjectShadow 0)";
	else if (!CastsShadow())
		state = "off (no cast shadows)";
	else if (mode == 1 && !m_mmdFlat)
		state = "off (no MmdFlat material)";
	else if (!EnsurePerObjectShadowCvar())
		state = "off (e_ShadowsPerObject <= 0)";
	m_perObjState = state;
	if (strcmp(state, "on") != 0)
	{
		RemovePerObjectShadow();
		return;
	}
	if (m_pPerObjNode && m_pPerObjNode != pNode)
		RemovePerObjectShadow();
	// (An earlier version drew the node into its map by OR-ing BIT(0) into its traversal mark here; the engine marks per-object casters with a
	// bit of their own - COctreeNode::kPerObjectTraversalLod - so nothing is needed any more.)
	const Vec4 params((float)std::max(64, CVarInt("mmd_PerObjectShadowSize", 1024)), std::max(1.0f, CVarFloat("mmd_PerObjectShadowBoxScale", 1.2f)),
	                  CVarFloat("mmd_PerObjectShadowBias", 0.001f), CVarFloat("mmd_PerObjectShadowSlopeBias", 0.01f));
	if (m_pPerObjNode == pNode && params == m_perObjParams)
		return;
	// AddPerObjectShadow updates the entry in place for a node it knows; the jitter (PCF kernel, metres in light space) as the
	// stock flow-graph node "Per Entity Shadows" (ComputeLightingNode.cpp)
	gEnv->p3DEngine->AddPerObjectShadow(pNode, params.z, params.w, 0.01f, Vec3(params.y), (uint)params.x);
	if (m_pPerObjNode != pNode)
		CryLogAlways("[CryMMD] model %s: own sun shadow map %d px, box x%.2f (mmd_PerObjectShadow: no self shadow)", m_pEntity->GetName(), (int)params.x, params.y);
	m_pPerObjNode = pNode;
	m_perObjParams = params;
}

std::string CMmdModelComponent::Status() const
{
	char buf[1024];
	cry_sprintf(buf, "%s: %s | motion '%s' frame %.2f / %d | %s%s speed %.3g | %s | physics %s groups %s%s%s%s | %d pendulums, %d rows, %d cloths, %d ropes | %s | rebuild: %s",
	            m_pEntity->GetName(), m_loadedCdf.c_str(), m_animName.c_str(), m_clock, m_frameCount,
	            m_state == EState::Running ? (m_playingRt ? "playing" : "paused") : (m_state == EState::Loading ? "loading" : "not loaded"),
	            m_loopRt ? " loop" : "", m_speedRt, IsResetting() ? "resetting" : "steady", m_physicsRt ? "on" : "off",
	            (m_groupsRt & eMmdGroup_Hair) ? "H" : "-", (m_groupsRt & eMmdGroup_Sheets) ? "S" : "-", (m_groupsRt & eMmdGroup_Jiggle) ? "J" : "-",
	            (m_groupsRt & eMmdGroup_Ropes) ? "R" : "-", int(m_sim.Pendulums().size()), int(m_sim.Rows().size()), int(m_sim.Cloths().size()),
	            m_sim.RopeCount(), ModeName(m_selfStep), m_lastRebuild.empty() ? "none" : m_lastRebuild.c_str());
	std::string s = buf;
	{
		char b[512];
		if (HasCamera())
			cry_sprintf(b, " | camera %s (%d keys, to frame %u) at %.2f fov %.2f deg, view %s", m_loadedCamera.c_str(), int(m_cam.keys.size()), m_cam.LastFrame(),
			            m_camFrame, RAD2DEG(m_camFov), m_viewRt ? (m_camOwner.empty() ? "MMD camera" : ("waiting - " + m_camOwner + " has the game view (first by name)").c_str()) : "off");
		else
			cry_sprintf(b, " | camera %s", m_loadedCamera.empty() ? "none" : ("FAILED: " + m_camError).c_str());
		s += b;
		s += " | " + LightStatus();
	}
	if (GroupName()[0])
	{
		char b[256];
		int  members = 0;
		const float spread = GroupSpread(GroupName(), &members);
		cry_sprintf(b, " | group '%s' (%d models, drawn-frame spread %.4f frames, group end %d) offset %.2f -> motion frame %.2f", GroupName(), members, spread,
		            m_groupFrames, (float)m_playback.offset, LocalFrame(m_clock));
		s += b;
	}
	s += " | " + m_pMusic->Describe();
	{
		char b[160];
		if (m_lastResetFid >= 0)
			cry_sprintf(b, " | last reset: %s at frame %.2f (frame id %d)", m_lastResetWhy, m_lastResetFrame, m_lastResetFid);
		else
			cry_sprintf(b, " | last reset: none");
		s += b;
	}
	{
		char b[256];
		const ICharacterInstance* pChar = Character();
		const IRenderNode* pNode = m_slot >= 0 ? m_pEntity->GetSlotRenderNode(m_slot) : nullptr;
		cry_sprintf(b, " | cast shadows %d (spec %d): slot %d entity %d node %d | debug text gate: %d hidden, %d restores, edit mode %u",
		            CastsShadow() ? 1 : 0, int(gEnv->pSystem->GetConfigSpec()),
		            m_slot >= 0 && (m_pEntity->GetSlotFlags(m_slot) & ENTITY_SLOT_CAST_SHADOW) ? 1 : 0,
		            (m_pEntity->GetFlags() & ENTITY_FLAG_CASTSHADOW) ? 1 : 0, pNode && (pNode->GetRndFlags() & ERF_CASTSHADOWMAPS) ? 1 : 0,
		            m_sim.GateCleared(), m_sim.GateRestoreRuns(), pChar ? pChar->GetCharEditMode() : 0u);
		s += b;
		static const char* const names[] = { "off", "inside", "outside" };
		int hullAtts = 0, hullDrawn = 0;
		if (pChar && m_hullChar == pChar)
			if (IAttachmentManager* pMan = const_cast<ICharacterInstance*>(pChar)->GetIAttachmentManager())
				for (int i = 0; i < pMan->GetAttachmentCount(); ++i)
					if (pMan->GetInterfaceByIndex(i) && pMan->GetInterfaceByIndex(i)->GetOverlayMaterial())
						++hullAtts;
		for (const SHull& h : m_hulls)
			hullDrawn += h.drawn;
		cry_sprintf(b, " | outline %s%s (MmdFlat %d, node code %08x, hull on %d attachments, %d edge sub-materials)", names[int(m_render.outline) % 3],
		            m_render.outline != EMmdOutlineMode::Off && !m_mmdFlat ? ", no MmdFlat material: nothing drawn" : "",
		            m_mmdFlat ? 1 : 0, pNode ? pNode->m_nHUDSilhouettesParam : 0u, hullAtts, hullDrawn);
		s += b;
	}
	{
		char b[320];
		const ICVar* pPo = gEnv->pConsole->GetCVar("e_ShadowsPerObject");
		int nCustom = 0;
		ShadowMapFrustum** pCustom = nullptr;
		gEnv->p3DEngine->GetCustomShadowMapFrustums(pCustom, nCustom);
		cry_sprintf(b, " | own sun shadow map: %s, MmdFlat %d, e_ShadowsPerObject %d, entry %d, frustums %d (node %u/%08x, frame %u)", m_perObjState,
		            m_mmdFlat ? 1 : 0, pPo ? pPo->GetIVal() : -99, m_pPerObjNode && gEnv->p3DEngine->GetPerObjectShadow(m_pPerObjNode) ? 1 : 0, nCustom,
		            m_pPerObjNode ? m_pPerObjNode->m_onePassTraversalFrameId : 0u, m_pPerObjNode ? m_pPerObjNode->m_onePassTraversalShadowCascades : 0u, gEnv->nMainFrameID);
		s += b;
	}
	if (m_sim.HasDrape())
	{
		char b[96];
		cry_sprintf(b, " | drape %s (%d joints)", m_sim.DrapeOn() ? "on" : "off", m_sim.DrapeJoints());
		s += b;
	}
	{
		char b[160];
		cry_sprintf(b, " | %d updates per frame (mmd_ModelUpdates), second update %.3f ms main thread (%d)", UpdatesPerFrame(), SecondUpdateMs(), m_secondCount);
		s += b;
	}
	if (ICharacterInstance* pChar = Character())
	{
		IAttachmentManager* pMan = pChar->GetIAttachmentManager();
		for (int i = 0; i < pMan->GetAttachmentCount(); ++i)
			if (IAttachment* pAtt = pMan->GetInterfaceByIndex(i))
				if (!strncmp(pAtt->GetName(), "mmdjig_", 7))
				{
					char b[128];
					cry_sprintf(b, " | %s MaxAngle %.4g", pAtt->GetName(), pAtt->GetSimulationParams().m_fMaxAngle);
					s += b;
				}
	}
	if (m_partsParams.hidden.c_str()[0])
		s += std::string(" | parts off: ") + m_partsParams.hidden.c_str();
	if (m_partsRt.AttachmentPartCount() > 0)
	{
		// part skins hidden as a whole, simulators stopped with them
		char b[160];
		cry_sprintf(b, " | part skins hidden %d of %d, simulators stopped %d of %d", int(m_partsRt.HiddenAttachments().size()), m_partsRt.AttachmentPartCount(),
		            m_sim.SuspendedCount(), m_sim.PartSimCount());
		s += b;
	}
	if (m_staticMesh)
		s += " | static mesh (stage)";
	if (m_attach.target.c_str()[0])
	{
		char b[512];
		cry_sprintf(b, " | attached to %s:%s offset (%.3f %.3f %.3f) (%.1f %.1f %.1f) %s", m_attach.target.c_str(), m_attach.bone.c_str(),
		            m_attach.position.x, m_attach.position.y, m_attach.position.z, m_attach.rotation.x, m_attach.rotation.y, m_attach.rotation.z,
		            m_attFollowing ? "following" : ("NOT following: " + m_attMessage).c_str());
		s += b;
	}
	return s;
}

// ---------------------------------------------------------------------------------------------
// Outside parent (MMD's 外部親). The stock entity bone link (IEntity::AttachChild with
// ATTACHMENT_CHARACTERBONE, CharacterBoneAttachmentManager.cpp) reads the joint before the entity update - the previous frame's pose,
// while this frame's update may still run - on slot 0 only, and keeps a joint index across a re-import. The same idea is applied after
// the animations are synchronised (plugin BeforeRender step), on the model's own slot, with the joint looked up by name.

namespace
{

//! The converted joint name of a PMX bone name, from the model's sidecar <model>.mmd.json (its "joints" entries carry "name" and
//! "originalName"); "" when the file or the bone is missing.
std::string SidecarJointName(const char* cdf, const char* pmxName)
{
	if (!cdf || !*cdf || !pmxName || !*pmxName)
		return std::string();
	const std::string path = CMmdRebuild::AbsoluteForWriting(PathUtil::ReplaceExtension(cdf, "mmd.json").c_str());
	FILE* f = fopen(path.c_str(), "rb");
	if (!f)
		return std::string();
	std::string text;
	char        buf[65536];
	size_t      n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
	{
		text.append(buf, n);
		if (text.find("\"pmxBoneToJoint\"") != std::string::npos)
			break;   // the joints come first: the rest of the file (vertex maps) is not needed
	}
	fclose(f);
	const size_t first = text.find("\"joints\"");
	if (first == std::string::npos)
		return std::string();
	const size_t last = std::min(text.find("\"pmxBoneToJoint\""), text.size());
	const std::string key = std::string("\"originalName\": \"") + pmxName + "\"";
	const size_t      at = text.find(key, first);
	if (at == std::string::npos || at > last)
		return std::string();
	const size_t open = text.rfind('{', at);
	const size_t nameAt = text.find("\"name\": \"", open);
	if (open == std::string::npos || nameAt == std::string::npos || nameAt > at)
		return std::string();
	const size_t b = nameAt + 9, e = text.find('"', b);
	return e == std::string::npos ? std::string() : text.substr(b, e - b);
}

CMmdModelComponent* ModelOfEntityName(const char* name)
{
	IEntity* pEntity = name && *name ? gEnv->pEntitySystem->FindEntityByName(name) : nullptr;
	return pEntity ? pEntity->GetComponent<CMmdModelComponent>() : nullptr;
}

//! Hops from `start` along the Attach targets until a free model; -1 when the chain returns to `self` or is longer than 8.
int AttachDepth(const CMmdModelComponent* start, const CMmdModelComponent* self)
{
	int depth = 0;
	for (const CMmdModelComponent* p = start; p && p->AttachParams().target.c_str()[0]; ++depth)
	{
		if (depth >= 8)
			return -1;
		p = ModelOfEntityName(p->AttachParams().target.c_str());
		if (p == self)
			return -1;
	}
	return depth;
}

} // namespace

int CMmdModelComponent::ResolveJoint(ICharacterInstance* pChar, const char* cdf, const char* bone, std::string* pName)
{
	if (!pChar || !bone || !*bone)
		return -1;
	const IDefaultSkeleton& sk = pChar->GetIDefaultSkeleton();
	int id = sk.GetJointIDByName(bone);
	std::string name = bone;
	if (id < 0)
	{
		name = SidecarJointName(cdf, bone);
		id = name.empty() ? -1 : sk.GetJointIDByName(name.c_str());
	}
	if (id >= 0 && pName)
		*pName = sk.GetJointNameByID(id);
	return id;
}

std::string CMmdModelComponent::DefaultAttachBone(ICharacterInstance* pChar, const char* cdf)
{
	if (!pChar)
		return std::string();
	// MMD's ダミー bones are where a hand holds an item; the wrist otherwise
	static const char* const kCandidates[] = { "\xE5\x8F\xB3\xE3\x83\x80\xE3\x83\x9F\xE3\x83\xBC" /* 右ダミー */, "\xE5\x8F\xB3\xE6\x89\x8B\xE5\x85\x88" /* 右手先 */, "\xE5\x8F\xB3\xE6\x89\x8B\xE9\xA6\x96" /* 右手首 */, "Dummy_R", "Wrist_R" };
	std::string name;
	for (const char* c : kCandidates)
		if (ResolveJoint(pChar, cdf, c, &name) >= 0)
			return name;
	const IDefaultSkeleton& sk = pChar->GetIDefaultSkeleton();
	return sk.GetJointCount() > 1 ? sk.GetJointNameByID(1) : std::string();
}

bool CMmdModelComponent::AttachFrame(Matrix34& out, std::string* pWhy)
{
	auto why = [pWhy](const std::string& s) { if (pWhy) *pWhy = s; return false; };
	const char* target = m_attach.target.c_str();
	if (!*target)
		return why("not attached");
	if (m_attTargetName != target)
	{
		m_attTargetName = target;
		m_attTarget = INVALID_ENTITYID;
		m_attChar = nullptr;
		m_attHaveLast = false;
	}
	IEntity* pTarget = m_attTarget != INVALID_ENTITYID ? gEnv->pEntitySystem->GetEntity(m_attTarget) : nullptr;
	if (!pTarget || stricmp(pTarget->GetName(), target) != 0)
	{
		// by name: the saved property is the entity's name (a renamed or re-created target is found again)
		pTarget = gEnv->pEntitySystem->FindEntityByName(target);
		m_attTarget = pTarget ? pTarget->GetId() : INVALID_ENTITYID;
		m_attChar = nullptr;
	}
	if (!pTarget)
		return why(std::string("no entity named '") + target + "'");
	if (pTarget == m_pEntity)
		return why("a model cannot follow itself");
	CMmdModelComponent* pModel = pTarget->GetComponent<CMmdModelComponent>();
	const int           slot = pModel ? pModel->Slot() : 0;
	ICharacterInstance* pChar = slot >= 0 ? pTarget->GetCharacter(slot) : nullptr;
	if (!pChar)
	{
		// a re-import / rebuild frees the target's character for a couple of updates; the model holds the bone's last frame
		// relative to the target (it moves with the target's entity) instead of standing still
		if (m_attHaveLast && m_attBone == m_attach.bone.c_str())
		{
			out = pTarget->GetWorldTM() * m_attLastLocal;
			m_attChar = nullptr;
			return true;
		}
		return why(std::string(target) + " has no character loaded (yet)");
	}
	if (pChar != m_attChar || m_attBone != m_attach.bone.c_str())
	{
		// a new instance after a re-import, rebuild or reload: the joint is looked up again by name
		m_attChar = pChar;
		m_attBone = m_attach.bone.c_str();
		const char* cdf = pModel ? pModel->CdfPath() : pChar->GetFilePath();
		const std::string bone = m_attBone.empty() ? DefaultAttachBone(pChar, cdf) : m_attBone;
		m_attJoint = ResolveJoint(pChar, cdf, bone.c_str());
	}
	if (m_attJoint < 0)
		return why(std::string(target) + " has no bone '" + m_attach.bone.c_str() + "'");
	// the pose drawn in this frame (a second update started by the target's component may still run)
	pChar->FinishAnimationComputations();
	const QuatT abs = pChar->GetISkeletonPose()->GetAbsJointByID(m_attJoint);
	const QuatT bind = pChar->GetIDefaultSkeleton().GetDefaultAbsJointByID(m_attJoint);
	// MMD's frame of a bone: its rest frame has the world axes (the converter writes identity bind orientations), so the frame is the
	// bone's deformation applied at its rest position
	out = pTarget->GetSlotWorldTM(slot) * Matrix34(QuatT((abs.q * bind.q.GetInverted()).GetNormalized(), abs.t));
	m_attLastLocal = pTarget->GetWorldTM().GetInverted() * out;
	m_attHaveLast = true;
	return true;
}

void CMmdModelComponent::ApplyAttachment()
{
	m_attFollowing = false;
	if (!(m_attach == m_lastAttach))
	{
		// another bone or offset: the secondary motion of the model starts again at its new place
		m_lastAttach = m_attach;
		m_attChar = nullptr;
		if (m_state == EState::Running && m_resetPhase == 0)
			RequestReset(PendingFrame(), "attach");
	}
	if (!m_attach.target.c_str()[0])
	{
		m_attMessage.clear();
		return;
	}
	Matrix34    frame;
	std::string why;
	if (!AttachFrame(frame, &why))
	{
		if (why != m_attMessage)
			CryLogAlways("[CryMMD] model %s: attached to %s but not following: %s", m_pEntity->GetName(), m_attach.target.c_str(), why.c_str());
		m_attMessage = why;
		return;
	}
	m_attMessage.clear();
	const Vec3&    r = m_attach.rotation;
	const Matrix34 w = frame * Matrix34::Create(Vec3(1.0f), Quat(Ang3(DEG2RAD(r.x), DEG2RAD(r.y), DEG2RAD(r.z))), m_attach.position);
	// the target's scale moves the bone and the offset, the model keeps its own scale
	Matrix33 rot(w);
	rot.OrthonormalizeFast();
	const Matrix34& cur = m_pEntity->GetWorldTM();
	const Vec3      scale(cur.GetColumn0().GetLength(), cur.GetColumn1().GetLength(), cur.GetColumn2().GetLength());
	const Matrix34  want = Matrix34::Create(scale, Quat(rot).GetNormalized(), w.GetTranslation());
	if (!Matrix34::IsEquivalent(want, cur, 1e-5f))
		m_pEntity->SetWorldTM(want);
	m_attFollowing = true;
}

void CMmdModelComponent::ApplyAttachmentsAll()
{
	// targets before the models that follow them (a hat on a prop on a hand); a cycle is not applied
	std::vector<std::pair<int, CMmdModelComponent*>> order;
	for (CMmdModelComponent* p : Instances())
	{
		const int depth = AttachDepth(p, p);
		if (depth < 0)
		{
			if (p->m_attMessage != "attachment cycle")
				CryLogAlways("[CryMMD] model %s: the Attach targets form a cycle - not following", p->m_pEntity->GetName());
			p->m_attMessage = "attachment cycle";
			p->m_attFollowing = false;
			continue;
		}
		order.push_back({ depth, p });
	}
	std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	for (auto& e : order)
		e.second->ApplyAttachment();
}

bool CMmdModelComponent::SetAttach(const char* target, const char* bone, const float* offset6, bool keepPlacement, string& message)
{
	message.clear();
	if (!target || !*target || !stricmp(target, "none"))
	{
		m_attach = SMmdAttachParams();
		m_attFollowing = false;
		m_attMessage.clear();
		message = "detached (stays where it is)";
		return true;
	}
	IEntity* pTarget = gEnv->pEntitySystem->FindEntityByName(target);
	if (!pTarget)
	{
		message.Format("no entity named '%s'", target);
		return false;
	}
	CMmdModelComponent* pModel = pTarget->GetComponent<CMmdModelComponent>();
	if (pTarget == m_pEntity || !pModel)
	{
		message.Format(pTarget == m_pEntity ? "a model cannot follow itself" : "%s has no MMD Model", target);
		return false;
	}
	if (AttachDepth(pModel, this) < 0)
	{
		message.Format("%s follows this model (directly or through others): that would be a cycle", target);
		return false;
	}
	std::string boneName = bone ? bone : "";
	if (ICharacterInstance* pChar = pModel->Character())
	{
		const std::string want = boneName.empty() ? DefaultAttachBone(pChar, pModel->CdfPath()) : boneName;
		if (ResolveJoint(pChar, pModel->CdfPath(), want.c_str(), &boneName) < 0)
		{
			message.Format("%s has no bone '%s'", target, want.c_str());
			return false;
		}
	}
	SMmdAttachParams a;
	a.target = pTarget->GetName();
	a.bone = boneName.c_str();
	if (offset6)
	{
		a.position = Vec3(offset6[0], offset6[1], offset6[2]);
		a.rotation = Vec3(offset6[3], offset6[4], offset6[5]);
	}
	m_attach = a;
	m_attChar = nullptr;
	if (keepPlacement)
	{
		// the offset that keeps the model where it is now, relative to the bone as it is now
		Matrix34    frame;
		std::string why;
		if (!AttachFrame(frame, &why))
		{
			message = "attached, but the placement could not be kept: " + string(why.c_str());
		}
		else
		{
			Matrix34 cur = m_pEntity->GetWorldTM();
			Matrix33 r(cur);
			r.OrthonormalizeFast();
			cur = Matrix34(r, cur.GetTranslation());
			const Matrix34 off = frame.GetInverted() * cur;
			Matrix33 ro(off);
			ro.OrthonormalizeFast();
			const Ang3 ang(Quat(ro).GetNormalized());
			m_attach.position = off.GetTranslation();
			m_attach.rotation = Vec3(RAD2DEG(ang.x), RAD2DEG(ang.y), RAD2DEG(ang.z));
		}
	}
	if (message.empty())
		message.Format("attached to %s:%s", m_attach.target.c_str(), m_attach.bone.c_str());
	return true;
}

// ---------------------------------------------------------------------------------------------
// Camera motion

void CMmdModelComponent::UpdateFrameCount()
{
	// the clock runs to the end of the longer of dance and camera (MMD plays to the last key of either; the dance holds its last
	// pose, MmdSeek clamps)
	// the dance shifted by the group offset (a delayed member's timeline runs to its last pose)
	m_frameCount = mmd::group::MemberEnd(m_danceFrames, (float)m_playback.offset,
	                                     std::max(HasCamera() ? int(m_cam.LastFrame()) : 0, HasLight() ? int(m_lightMotion.LastFrame()) : 0));
}

void CMmdModelComponent::LoadCamera()
{
	m_loadedCamera = m_camera.motion.c_str();
	m_lastCamera = m_camera;
	m_cam = mmd::camera::Motion();
	m_camError.clear();
	m_camFrame = -1.0f;
	if (!m_loadedCamera.empty())
	{
		std::vector<uint8> bytes;
		if (FILE* f = gEnv->pCryPak->FOpen(m_loadedCamera.c_str(), "rb"))
		{
			bytes.resize(gEnv->pCryPak->FGetSize(f));
			if (!bytes.empty() && gEnv->pCryPak->FReadRawAll(bytes.data(), bytes.size(), f) != bytes.size())
				bytes.clear();
			gEnv->pCryPak->FClose(f);
		}
		if (bytes.empty())
			m_camError = "cannot read " + m_loadedCamera;
		else if (!mmd::camera::Read(bytes.data(), bytes.size(), m_cam, m_camError))
			m_cam = mmd::camera::Motion();
		else if (m_cam.keys.empty())
			m_camError = "the camera motion has no keys";
		if (!m_camError.empty())
			CryLogAlways("[CryMMD] model %s: camera '%s': %s", m_pEntity->GetName(), m_loadedCamera.c_str(), m_camError.c_str());
		else
			CryLogAlways("[CryMMD] model %s: camera %s, %d keys, to frame %u", m_pEntity->GetName(), m_loadedCamera.c_str(), int(m_cam.keys.size()),
			             m_cam.LastFrame());
	}
	if (!HasCamera())
	{
		RemoveCameraComponent();
		m_viewRt = false;
	}
	UpdateFrameCount();
}

void CMmdModelComponent::SetCameraMotion(const char* mmdcam)
{
	m_camera.motion = mmdcam ? mmdcam : "";
	LoadCamera();
	m_lastCamera = m_camera;
	if (!gEnv->IsEditor())
		m_viewRt = m_camera.bInGame && HasCamera();   // launcher: Use in Game decides the view
}

void CMmdModelComponent::SetCameraView(bool on)
{
	m_viewRt = on && HasCamera();
	CryLogAlways("[CryMMD] model %s: view %s", m_pEntity->GetName(), m_viewRt ? "through the MMD camera" : (on ? "unchanged - no camera motion" : "back to the normal camera"));
}

void CMmdModelComponent::RemoveCameraComponent()
{
	DynArray<IEntityComponent*> cams;
	m_pEntity->GetComponentsByTypeId(kStockCameraGuid, cams);
	for (IEntityComponent* p : cams)
		if (!strcmp(p->GetName(), kCameraComponentName))
			m_pEntity->RemoveComponent(p);
	m_pCamComp = nullptr;
}

void CMmdModelComponent::UpdateCamera()
{
	if (!HasCamera())
		return;
	// the frame the drawn pose shows: camera and dance on one clock by construction
	m_camFrame = m_shownFrame;
	const mmd::camera::Pose p = mmd::camera::ToCe(mmd::camera::Evaluate(m_cam, m_camFrame), m_cam.scale);
	Matrix34                local;
	local.SetFromVectors(Vec3((float)p.right[0], (float)p.right[1], (float)p.right[2]), Vec3((float)p.forward[0], (float)p.forward[1], (float)p.forward[2]),
	                     Vec3((float)p.up[0], (float)p.up[1], (float)p.up[2]), Vec3((float)p.position[0], (float)p.position[1], (float)p.position[2]));
	m_camLocal = local;
	m_camFov = clamp_tpl((float)p.fovRad, DEG2RAD(0.5f), DEG2RAD(179.0f));
	m_camWorld = m_pEntity->GetWorldTM() * local;
	m_camWorld.OrthonormalizeFast();

	// the stock Camera component (not saved, never activated by itself): the editor viewport looking through this entity reads
	// its world transform and FOV in its render, after this update (LevelEditorViewport.cpp OnRender)
	using Cry::DefaultComponents::CCameraComponent;
	CCameraComponent* pCam = nullptr;
	{
		DynArray<IEntityComponent*> cams;
		m_pEntity->GetComponentsByTypeId(kStockCameraGuid, cams);
		for (IEntityComponent* c : cams)
			if (!strcmp(c->GetName(), kCameraComponentName))
				pCam = static_cast<CCameraComponent*>(c);
	}
	if (!pCam)
	{
		// only the editor viewport needs it (game mode / launcher: FinalizeCameraAll sets the view itself)
		if (!gEnv->IsEditor())
			return;
		IPlugin_CryDefaultEntities* pDefault = gEnv->pSystem->GetIPluginManager()->QueryPlugin<IPlugin_CryDefaultEntities>();
		if (!pDefault)
		{
			if (m_camError.empty())
				m_camError = "the project does not load CryDefaultEntities: no Camera component for the editor viewport";
			return;
		}
		pCam = static_cast<CCameraComponent*>(m_pEntity->CreateComponentByInterfaceID(kStockCameraGuid));
		if (!pCam)
			return;
		pCam->SetName(kCameraComponentName);
		pCam->GetComponentFlags().Add(EEntityComponentFlags::NoSave);
		// its Initialize made it the active game camera (Active defaults on): take it out of the camera manager so it never sets
		// the view itself (the editor viewport reads it as a camera object; game mode views go through FinalizeCameraAll)
		pCam->EnableAutomaticActivation(false);
		pDefault->GetICameraManager()->RemoveCamera(pCam);
		m_pEntity->UpdateComponentEventMask(pCam);
		CryLogAlways("[CryMMD] model %s: added the '%s' camera component", m_pEntity->GetName(), kCameraComponentName);
	}
	m_pCamComp = pCam;
	if (!Matrix34::IsEquivalent(pCam->GetTransformMatrix(), local, 0.0f))
		pCam->SetTransformMatrix(local);
	pCam->SetFieldOfView(CryTransform::CAngle::FromRadians(m_camFov));   // the stock component clamps to >= 20 deg
	pCam->SetNearPlane(kCameraNear);
}

void CMmdModelComponent::FinalizeCameraAll()
{
	std::vector<CMmdModelComponent*> wanting;
	for (CMmdModelComponent* p : Instances())
	{
		p->m_camOwner.clear();
		if (!gEnv->IsEditing() && p->m_viewRt && p->HasCamera() && p->m_camFrame >= 0.0f)
			wanting.push_back(p);
	}
	// edit mode: the viewport looks through the entity's Camera component (EditorMMD switches it); no rule, no log
	// the light's rule - the first entity name in alphabetical order (case-insensitive), ties by entity id; before, the
	// order of registration decided (it changes with level load, re-import, game mode)
	std::sort(wanting.begin(), wanting.end(), [](CMmdModelComponent* a, CMmdModelComponent* b)
	{
		const int c = stricmp(a->m_pEntity->GetName(), b->m_pEntity->GetName());
		return c != 0 ? c < 0 : a->GetEntityId() < b->GetEntityId();
	});
	{
		// one line whenever the set of models that want the view changes (not every frame)
		static string s_lastSet;
		string set;
		for (CMmdModelComponent* p : wanting)
			set += string(p->m_pEntity->GetName()) + "=" + p->m_loadedCamera.c_str() + ";";
		if (set != s_lastSet)
		{
			s_lastSet = set;
			if (wanting.size() > 1)
			{
				string others;
				for (size_t i = 1; i < wanting.size(); ++i)
					others += string(i > 1 ? ", " : "") + wanting[i]->m_pEntity->GetName() + " (" + wanting[i]->m_loadedCamera.c_str() + ")";
				CryLogAlways("[CryMMD] camera: %d models want the game view; %s (%s) has it - first entity name in alphabetical order; waiting: %s",
				             int(wanting.size()), wanting.front()->m_pEntity->GetName(), wanting.front()->m_loadedCamera.c_str(), others.c_str());
			}
		}
	}
	if (wanting.empty())
		return;
	CMmdModelComponent* p = wanting.front();
	for (size_t i = 1; i < wanting.size(); ++i)
		wanting[i]->m_camOwner = p->m_pEntity->GetName();
	CCamera cam = gEnv->pSystem->GetViewCamera();
	cam.SetMatrix(p->m_camWorld);
	cam.SetFrustum(cam.GetViewSurfaceX(), cam.GetViewSurfaceZ(), p->m_camFov, kCameraNear, cam.GetFarPlane(), cam.GetPixelAspectRatio());
	gEnv->pSystem->SetViewCamera(cam);
}

// ---------------------------------------------------------------------------------------------
// Music

void CMmdModelComponent::LoadMusic(bool useSuggestedOffset)
{
	m_pMusic->Load(m_musicParams.music.c_str());
	const double suggested = m_pMusic->DescriptorOffset();
	if (useSuggestedOffset && m_pMusic->State() != CMmdMusicPlayer::EState::Failed && !std::isnan(suggested))
		m_musicParams.offsetFrames = (float)suggested;
	m_pMusic->SetOffset((float)m_musicParams.offsetFrames);
	m_pMusic->SetVolume((float)m_musicParams.volume, m_musicParams.bMute);
	m_lastMusic = m_musicParams;
	if (m_musicParams.music.c_str()[0])
		CryLogAlways("[CryMMD] model %s: music %s, offset %.2f frames (%.3f s)", m_pEntity->GetName(), m_musicParams.music.c_str(),
		             (float)m_musicParams.offsetFrames, (float)m_musicParams.offsetFrames / 30.0f);
}

void CMmdModelComponent::SetMusic(const char* music, bool useSuggestedOffset)
{
	m_musicParams.music = music ? music : "";
	LoadMusic(useSuggestedOffset);
}

void CMmdModelComponent::SetMusicOffset(float frames)
{
	const float before = (float)m_musicParams.offsetFrames;
	m_musicParams.offsetFrames = clamp_tpl(frames, -100000.0f, 100000.0f);
	m_pMusic->SetOffset((float)m_musicParams.offsetFrames);
	if ((float)m_musicParams.offsetFrames != before)
		m_pMusic->RequestResync();   // heard at once, not after the controller's slow trim (nudging by ear)
	m_lastMusic = m_musicParams;
}

void CMmdModelComponent::SetMusicVolume(float volume, bool mute)
{
	m_musicParams.volume = clamp_tpl(volume, 0.0f, 1.0f);
	m_musicParams.bMute = mute;
	m_pMusic->SetVolume((float)m_musicParams.volume, mute);
	m_lastMusic = m_musicParams;
}

void CMmdModelComponent::SetRecordMode(bool on, int preRollUpdates)
{
	m_recPreRoll = std::max(0, preRollUpdates);
	if (on == m_recording)
		return;
	m_recording = on;
	if (on)
	{
		m_recSavedLoop = m_loopRt;
		m_recSavedSpeed = m_speedRt;
		m_recSavedLightLive = m_lightLive;   // after the recording the light is as before it (edit mode)
		m_loopRt = false;
		m_speedRt = 1.0f;
		m_pMusic->StopVoice();
	}
	else
	{
		m_loopRt = m_recSavedLoop;
		m_speedRt = m_recSavedSpeed;
	}
	ApplyPlaybackScale();
}

void CMmdModelComponent::UpdateMusic(float frameTime)
{
	// the music runs while the shown frame advances; a reset (play start, seek, loop, Start Frame) holds it like the dance, and the
	// last frame of the dance (the clock stops there before the loop / the end) stops it at once
	const bool ended = EndFrame() > 0 && m_shownFrame >= float(EndFrame()) - 1e-4f;
	// while a recording runs the music goes into the file, not to the speakers (the clock runs at the capture's pace)
	const bool playing = m_state == EState::Running && m_playingRt && m_resetPhase == 0 && !m_reloadPending && !ended && !m_recording;
	char       extra[192] = "";
	if (m_pMusic->Recorder())
	{
		// trace: the drawn pose's frame read back from the engine, the camera's frame, the clock, the reset
		// phase and the reason of the reset applied in this update (empty otherwise)
		cry_sprintf(extra, ", \"pf\": %.4f, \"cf\": %.4f, \"clk\": %.4f, \"rp\": %d, \"why\": \"%s\"", m_poseFrame, m_camFrame, m_clock, m_resetPhase,
		            m_lastResetFid == (int)gEnv->nMainFrameID ? m_lastResetWhy : "");
	}
	m_pMusic->Sync(m_shownFrame, playing, m_speedRt, frameTime, extra);
}

} // namespace CryMMD
