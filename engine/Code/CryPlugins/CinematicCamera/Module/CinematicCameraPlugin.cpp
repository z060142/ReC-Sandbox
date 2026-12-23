#include "StdAfx.h"
#include "CinematicCameraPlugin.h"
#include "CinematicCameraComponent.h"
#include "HDRIImport.h"
#include "CineGradeAsset.h"

#include <CrySchematyc/Env/IEnvRegistry.h>
#include <CrySchematyc/Env/EnvPackage.h>
#include <CrySchematyc/Utils/SharedString.h>
#include <CryCore/StaticInstanceList.h>

#include <CryCore/Platform/platform_impl.inl>
#include <CrySystem/IConsole.h>
#include <CrySystem/ConsoleRegistration.h>
#include <CryEntitySystem/IEntitySystem.h>

// ccam_slot <1-9>: make the cinematic camera carrying that Camera Slot the active one. Bind it
// to keys ("bind 1 ccam_slot 1") to cut between cameras; a Phone Tracker set to follow the
// active camera moves along.
static void CmdCcamSlot(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 2)
	{
		CryLogAlways("ccam_slot <1-9>: activate the cinematic camera with that Camera Slot");
		return;
	}

	const int slot = atoi(pArgs->GetArg(1));
	if (CCinematicCameraComponent* pCamera = CCinematicCameraComponent::FindBySlot(slot))
	{
		pCamera->Activate();
		CryLogAlways("[CinematicCamera] slot %d -> '%s'", slot, pCamera->GetEntity()->GetName());
	}
	else
	{
		CryLogAlways("[CinematicCamera] no cinematic camera has Camera Slot %d", slot);
	}
}

// The one instance, for the exported editor-preview entry point. Null until the plugin is up and
// null again once it is gone, which is exactly what the Sandbox side is told to expect.
static CCinematicCameraPlugin* s_pPluginInstance = nullptr;

CCinematicCameraPlugin::~CCinematicCameraPlugin()
{
	if (s_pPluginInstance == this)
		s_pPluginInstance = nullptr;

	if (gEnv->pConsole)
		gEnv->pConsole->RemoveCommand("ccam_slot");
	m_editorLook.UnregisterCVars();
	CineCam::UnregisterLutCVars();
	RemoveHDRIImportCommands();
	CineCamAssets::RemoveGradeAssetCommands();
	gEnv->pSystem->GetISystemEventDispatcher()->RemoveListener(this);
	if (gEnv->pSchematyc)
		gEnv->pSchematyc->GetEnvRegistry().DeregisterPackage(CCinematicCameraPlugin::GetCID());
}

bool CCinematicCameraPlugin::Initialize(SSystemGlobalEnvironment& env, const SSystemInitParams& initParams)
{
	gEnv->pSystem->GetISystemEventDispatcher()->RegisterListener(this, "CCinematicCameraPlugin");

	// Register for the UpdateBeforeFinalizeCamera hook so we can apply EV compensation
	// after the TOD system sets E3DPARAM_HDR_EYEADAPTATION_PARAMS.
	EnableUpdate(EUpdateStep::BeforeFinalizeCamera, true);

	REGISTER_COMMAND("ccam_slot", CmdCcamSlot, VF_NULL, "ccam_slot <1-9>: activate the cinematic camera with that Camera Slot");

	// rec_ImportHDRI - the HDRI to environment-probe importer (HDRIImport.cpp).
	RegisterHDRIImportCommands();

	// cinecam_ImportGradeAssets - adopt a take's .cdl / .cube into the asset tree (S10 item 4b).
	CineCamAssets::RegisterGradeAssetCommands();

	// cinecam_EditorLookEV - the one knob of the Sandbox viewport's CineCam camera.
	m_editorLook.RegisterCVars();

	// cinecam_LutHotReload - the display chain's .cube file watcher (S10 item 4). Registered here
	// and not by a component: the two LUT slots are process-wide and outlive any one camera.
	CineCam::RegisterLutCVars();

	s_pPluginInstance = this;

	return true;
}

void CCinematicCameraPlugin::UpdateBeforeFinalizeCamera()
{
	// Resolve ownership from the camera manager FIRST: it is the single authority, and this
	// is also where a dethroned cinematic camera hands the render state back. Returns nullptr
	// when a non-cinematic camera is active, in which case we finalize nothing.
	// Nothing is finalized while a level is loading: FinalizeGameCamera() writes the view camera
	// and ApplyExposureGlobalParam() writes E3DPARAM_HDR_EYEADAPTATION_PARAMS, and both belong to
	// a level that exists. Same gate as CanDriveRenderState(), asked one level up so the resolver
	// does not hand the render state around mid-load either.
	if (!CCinematicCameraComponent::IsLevelReady())
		return;

	// IN THE EDITOR the Sandbox viewport decides, not the camera manager: the camera the user is
	// looking through is the one whose look the picture should show, and "the stock Default
	// camera" is a legitimate answer that publishes nothing. Outside edit mode nothing changes -
	// ResolveActive() below is authoritative and game mode is untouched.
	if (gEnv->IsEditing())
	{
		UpdateEditorPreview();
		return;
	}

	if (CCinematicCameraComponent* pActive = CCinematicCameraComponent::ResolveActive())
	{
		pActive->FinalizeGameCamera();
		pActive->ApplyExposureGlobalParam();
		// Per frame, in editor and game alike, so a ResetPostEffects (level load / RESET) cannot
		// leave the shafts stage on under an active camera.
		pActive->ApplySunShaftsOff();
	}
}

// ---------------------------------------------------------------------------
// Sandbox editor preview (decisions/s9-editor-cinecam-preview.md)
// ---------------------------------------------------------------------------
void CCinematicCameraPlugin::SetViewportPreview(ECineCamEditorPreviewMode mode, EntityId entityId, const CCamera& camera)
{
	// The camera itself is not needed yet: in edit mode the viewport writes the system view camera
	// itself immediately before RenderWorld, so nothing here may touch it. It is part of the
	// contract because the alternative - having the plugin guess the viewport's frustum - is the
	// fragile pose-matching approach this design rejected (research/editor-ccam-activation.md, B2).
	(void)camera;

	m_previewMode = mode;
	m_previewEntityId = (mode == ECineCamEditorPreviewMode::Entity) ? entityId : INVALID_ENTITYID;
	m_previewFrameId = gEnv->nMainFrameID;
}

void CCinematicCameraPlugin::ClearViewportPreview()
{
	m_previewMode = ECineCamEditorPreviewMode::Default;
	m_previewEntityId = INVALID_ENTITYID;
	m_previewFrameId = 0;

	// Hand the render state back at once rather than waiting for a frame that may never come: this
	// is called when the viewport is destroyed or the level is closing.
	CCinematicCameraComponent::SetEditorPreviewOwner(nullptr);
	m_editorLook.Restore();
}

void CCinematicCameraPlugin::LogPreviewOwnerChange(ECineCamEditorPreviewMode mode, const CCinematicCameraComponent* pOwner)
{
	const EntityId ownerId = (pOwner && pOwner->GetEntity()) ? pOwner->GetEntity()->GetId() : INVALID_ENTITYID;

	if (m_bLoggedPreviewOnce && mode == m_loggedPreviewMode && ownerId == m_loggedPreviewEntityId)
		return;

	m_bLoggedPreviewOnce = true;
	m_loggedPreviewMode = mode;
	m_loggedPreviewEntityId = ownerId;

	switch (mode)
	{
	case ECineCamEditorPreviewMode::CineCam:
		CryLog("[cinecam] editor preview -> CineCam");
		break;
	case ECineCamEditorPreviewMode::Entity:
		CryLog("[cinecam] editor preview -> Entity %s",
		       (pOwner && pOwner->GetEntity()) ? pOwner->GetEntity()->GetName() : "<gone>");
		break;
	default:
		CryLog("[cinecam] editor preview -> Default");
		break;
	}
}

void CCinematicCameraPlugin::UpdateEditorPreview()
{
	// STALENESS IS COUNTED IN FRAMES, NOT SECONDS. The editor skips frames whenever it is idle,
	// throttled by sys_MaxFPS or between levels, so a wall-clock timeout would drop the look for a
	// viewport that is simply not being redrawn. One frame of grace, plus one, because the frame
	// counter advances on every RenderBegin and a second (secondary) viewport can bump it between
	// this hook and the level editor viewport's next call.
	const uint32 kPreviewGraceFrames = 2;

	// The camera manager's answer is still resolved, exactly as before, because other things ask
	// for it in edit mode: ccam_slot, Schematyc's Activate, and CryGetActiveCinematicCameraEntity
	// (the phone tracker follows whichever camera is active). It no longer decides the PICTURE
	// while editing - CanDriveRenderState() asks the preview owner for that - so the old leak,
	// where the last-initialised camera published its look over whatever the viewport showed,
	// is gone without taking the rest of the ownership model with it.
	CCinematicCameraComponent::ResolveActive();

	ECineCamEditorPreviewMode mode = m_previewMode;
	if (gEnv->nMainFrameID - m_previewFrameId > kPreviewGraceFrames)
		mode = ECineCamEditorPreviewMode::Default;

	// Entity mode is sent for ANY camera entity the viewport looks through - a plain
	// CCameraComponent, a legacy camera object, a TrackView sequence camera. Only an entity that
	// actually carries a Cinematic Camera can drive; everything else is the stock picture.
	CCinematicCameraComponent* pOwner = nullptr;
	if (mode == ECineCamEditorPreviewMode::Entity)
	{
		IEntity* const pEntity = gEnv->pEntitySystem ? gEnv->pEntitySystem->GetEntity(m_previewEntityId) : nullptr;
		pOwner = pEntity ? pEntity->GetComponent<CCinematicCameraComponent>() : nullptr;
		if (pOwner == nullptr)
			mode = ECineCamEditorPreviewMode::Default;
	}

	// Ownership first, and only then the publication: the outgoing owner gives the render state
	// back before the incoming one latches its baselines, so switching Entity -> CineCam ->
	// Default leaves stock state behind rather than a chain of each other's values.
	CCinematicCameraComponent::SetEditorPreviewOwner(pOwner);

	if (mode != ECineCamEditorPreviewMode::CineCam)
		m_editorLook.Restore();

	LogPreviewOwnerChange(mode, pOwner);

	if (pOwner != nullptr)
	{
		// The full set. The editor-live half (lens character, viewfinder, scene referred, exposure,
		// export metadata, LUTs, grade) rides ENTITY_EVENT_UPDATE, which the preview owner is
		// subscribed to; this is the half that used to be game-only, plus the two writes that have
		// to happen after the time of day.
		pOwner->ApplyGameOnlyEffects();
		pOwner->ApplyExposureGlobalParam();
		pOwner->ApplySunShaftsOff();
	}
	else if (mode == ECineCamEditorPreviewMode::CineCam)
	{
		m_editorLook.Update();
	}
	// Default: nobody publishes. The picture is stock.
}

void CCinematicCameraPlugin::OnSystemEvent(ESystemEvent event, UINT_PTR wparam, UINT_PTR lparam)
{
	switch (event)
	{
	case ESYSTEM_EVENT_REGISTER_SCHEMATYC_ENV:
	{
		auto staticAutoRegisterLambda = [](Schematyc::IEnvRegistrar& registrar)
		{
			Detail::CStaticAutoRegistrar<Schematyc::IEnvRegistrar&>::InvokeStaticCallbacks(registrar);
		};

		if (gEnv->pSchematyc)
		{
			gEnv->pSchematyc->GetEnvRegistry().RegisterPackage(
				stl::make_unique<Schematyc::CEnvPackage>(
					CCinematicCameraPlugin::GetCID(),
					"CinematicCameraComponents",
					"CryEngine",
					"Cinematic Camera Components",
					staticAutoRegisterLambda));
		}
		break;
	}

	// Level lifetime (2026-09-07). The cinematic camera drives shared render state - the
	// post-effect bus, two uploaded 3D LUT textures, the engine-side light-unit convention and,
	// through it, a forced time-of-day and sky-dome recompute. None of that may happen while a
	// level is being torn down or built: the targets, the bus and the time of day all belong to
	// the level. CCinematicCameraComponent::CanDriveRenderState() already refuses for the
	// duration (it asks ESYSTEM_GLOBAL_STATE), so these two hooks only have to bracket it -
	// release what we own while it is still ours, and forget what we cached once the level is up.
	case ESYSTEM_EVENT_LEVEL_UNLOAD_START:
	case ESYSTEM_EVENT_LEVEL_UNLOAD:
	case ESYSTEM_EVENT_LEVEL_POST_UNLOAD:
	case ESYSTEM_EVENT_LEVEL_LOAD_PREPARE:
	case ESYSTEM_EVENT_LEVEL_LOAD_START:
		CCinematicCameraComponent::OnLevelTeardown();
		// The editor look latched its baselines from a bus that is about to be reset; writing them
		// back later would restore values from the previous level. Drop them without writing, the
		// same answer the components get from OnLevelTeardown().
		m_editorLook.ClearSavedBaselines();
		break;

	case ESYSTEM_EVENT_LEVEL_LOAD_END:
	case ESYSTEM_EVENT_LEVEL_GAMEPLAY_START:
		CCinematicCameraComponent::OnLevelLoaded();
		m_editorLook.ClearSavedBaselines();
		break;

	// The engine is quitting. A fast quit (the "quit" command) shuts the renderer down first and
	// unloads the level afterwards, so the level events above still arrive, with the post-effect
	// manager already freed. Flag it before they do.
	case ESYSTEM_EVENT_FAST_SHUTDOWN:
	case ESYSTEM_EVENT_FULL_SHUTDOWN:
		CCinematicCameraComponent::OnEngineShutdown();
		m_editorLook.ClearSavedBaselines();
		break;

	// Ctrl+G either way. CGameEngine::SwitchToInGame/SwitchToInEditor call
	// I3DEngine::ResetPostEffects() on both edges, so every baseline the editor look captured is
	// stale: drop them WITHOUT writing, exactly as the components do on ENTITY_EVENT_RESET(1).
	// The preview state goes back to Default and is re-established by the viewport's next call.
	case ESYSTEM_EVENT_EDITOR_GAME_MODE_CHANGED:
		m_editorLook.ClearSavedBaselines();
		m_previewMode = ECineCamEditorPreviewMode::Default;
		m_previewEntityId = INVALID_ENTITYID;
		m_previewFrameId = 0;
		break;

	default:
		break;
	}
}

CRYREGISTER_SINGLETON_CLASS(CCinematicCameraPlugin)

// ---------------------------------------------------------------------------
// C entry point used by other plugins (CryPhoneTracker) to drive the lens without
// linking against this module. See Interface/ICinematicCameraOptics.h.
// ---------------------------------------------------------------------------
// The Sandbox level-editor viewport resolves this by name from the already loaded
// CinematicCamera.dll and tolerates a null answer (it then behaves exactly stock).
// See Interface/ICineCamEditorPreview.h.
extern "C" DLL_EXPORT ICineCamEditorPreview* CryGetCineCamEditorPreview()
{
	return s_pPluginInstance;
}

extern "C" DLL_EXPORT ICinematicCameraOptics* CryGetCinematicCameraOptics(IEntity* pEntity)
{
	if (pEntity == nullptr)
		return nullptr;

	return pEntity->GetComponent<CCinematicCameraComponent>();
}

// Entity of the active cinematic camera, so a controller can follow camera switches.
extern "C" DLL_EXPORT IEntity* CryGetActiveCinematicCameraEntity()
{
	CCinematicCameraComponent* pActive = CCinematicCameraComponent::GetActiveComponent();
	return pActive ? pActive->GetEntity() : nullptr;
}

extern "C" DLL_EXPORT bool CryActivateCinematicCameraSlot(int slot)
{
	if (CCinematicCameraComponent* pCamera = CCinematicCameraComponent::FindBySlot(slot))
	{
		pCamera->Activate();
		return true;
	}
	return false;
}
