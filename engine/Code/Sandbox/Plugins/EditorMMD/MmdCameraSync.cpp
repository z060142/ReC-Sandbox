#include "StdAfx.h"
#include "MmdCameraSync.h"

#include <ICryMMDPlugin.h>

#include <IUndoObject.h>

#include <IObjectManager.h>
#include <IViewportManager.h>
#include <Objects/ISelectionGroup.h>
#include <Objects/EntityObject.h>
#include <RenderViewport.h>

#include <CryEntitySystem/IEntitySystem.h>
#include <CrySystem/ConsoleRegistration.h>
#include <CrySystem/ICryPluginManager.h>

#include <algorithm>

namespace
{

CMmdCameraSync* s_pInstance = nullptr;

//! mmd_EditorAttachSync 0: the editor objects of attached props are not moved with them (diagnostics of "level modified" reports)
int s_attachSync = 1;

CryMMD::ICryMMDPlugin* EnginePlugin()
{
	return gEnv && gEnv->pSystem && gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

} // namespace

CMmdCameraSync::CMmdCameraSync()
{
	s_pInstance = this;
	if (GetIEditor())
	{
		GetIEditor()->RegisterNotifyListener(this);
		m_registered = true;
		if (IUndoManager* pUndo = GetIEditor()->GetIUndoManager())
		{
			pUndo->AddListener(this);
			m_undoListener = true;
		}
	}
	if (gEnv && gEnv->pConsole && !gEnv->pConsole->GetCVar("mmd_EditorAttachSync"))
		REGISTER_CVAR2("mmd_EditorAttachSync", &s_attachSync, 1, VF_NULL,
		               "EditorMMD: 1 = the editor objects of MMD Models attached to a bone follow the prop (selection box, gizmo; a gizmo move sets the "
		               "offset), 0 = not moved (diagnostics)");
}

CMmdCameraSync::~CMmdCameraSync()
{
	if (m_hostSet)
		if (CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin())
		{
			pPlugin->SetRecordHost(nullptr);
			pPlugin->SetEditHost(nullptr);
		}
	if (m_undoListener && GetIEditor() && GetIEditor()->GetIUndoManager())
		GetIEditor()->GetIUndoManager()->RemoveListener(this);
	if (m_registered && GetIEditor())
		GetIEditor()->UnregisterNotifyListener(this);
	if (gEnv && gEnv->pConsole)
		gEnv->pConsole->UnregisterVariable("mmd_EditorAttachSync", true);
	if (s_pInstance == this)
		s_pInstance = nullptr;
}

EntityId CMmdCameraSync::Applied()
{
	return s_pInstance ? s_pInstance->m_applied : INVALID_ENTITYID;
}

void CMmdCameraSync::OnEditorNotifyEvent(EEditorNotifyEvent event)
{
	switch (event)
	{
	case eNotify_OnIdleUpdate:
		if (!m_hostSet)
			if (CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin())
			{
				pPlugin->SetRecordHost(this);   // the recorder asks this for the viewport
				pPlugin->SetEditHost(this);     // console changes of saved properties: undo step + object modified
				m_hostSet = true;
			}
		Sync();
		SyncAttached();
		break;
	case eNotify_OnBeginNewScene:
	case eNotify_OnBeginSceneOpen:
	case eNotify_OnBeginSceneClose:
	case eNotify_OnClearLevelContents:
		m_applied = INVALID_ENTITYID;   // the viewport drops its camera object with the level
		m_following.clear();
		m_pushed.clear();
		break;
	default:
		break;
	}
}

void CMmdCameraSync::Sync()
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!pPlugin || !gEnv->pEntitySystem || GetIEditor()->IsInGameMode() || !GetIEditor()->GetViewportManager())
		return;
	CRenderViewport* pView = dynamic_cast<CRenderViewport*>(GetIEditor()->GetViewportManager()->GetGameViewport());
	if (!pView)
		return;

	// the model whose switch is on (first with a camera motion)
	EntityId ids[64];
	const int n = std::min(pPlugin->ListModelEntities(ids, 64), 64);
	EntityId  wanted = INVALID_ENTITYID;
	for (int i = 0; i < n && wanted == INVALID_ENTITYID; ++i)
		if (IEntity* pEnt = gEnv->pEntitySystem->GetEntity(ids[i]))
		{
			CryMMD::SMmdModelState st;
			if (pPlugin->GetModelState(*pEnt, st) && st.hasCamera && st.cameraView)
				wanted = ids[i];
		}

	CBaseObject* pCurrent = pView->GetCameraObject();
	if (m_applied != INVALID_ENTITYID)
	{
		CBaseObject* pApplied = CEntityObject::FindFromEntityId(m_applied);
		if (!pApplied || pCurrent != pApplied)
		{
			// the user picked another camera in the viewport menu (or the object is gone): the model's switch follows
			if (IEntity* pEnt = gEnv->pEntitySystem->GetEntity(m_applied))
				pPlugin->ModelCommand(*pEnt, CryMMD::EMmdModelCommand::SetCameraView, 0.0f);
			CryLogAlways("[EditorMMD] viewport camera changed by the user: MMD camera view of %s off",
			             pApplied ? pApplied->GetName().c_str() : "(gone)");
			m_applied = INVALID_ENTITYID;
			return;
		}
		if (wanted != m_applied)
		{
			pView->SetCameraObject(nullptr);   // back to the default camera; the viewport restores the view it had
			CryLogAlways("[EditorMMD] viewport: back to the editor camera");
			m_applied = INVALID_ENTITYID;
		}
	}
	if (wanted != INVALID_ENTITYID && m_applied == INVALID_ENTITYID)
	{
		CBaseObject* pObject = CEntityObject::FindFromEntityId(wanted);
		if (!pObject)
			return;
		pView->SetCameraObject(pObject);
		m_applied = wanted;
		CryLogAlways("[EditorMMD] viewport: looking through the MMD camera of %s", pObject->GetName().c_str());
	}
}

void CMmdCameraSync::SyncAttached()
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!pPlugin || !gEnv->pEntitySystem || GetIEditor()->IsInGameMode() || !s_attachSync)
		return;
	CryMMD::SMmdRecordState rec;
	pPlugin->GetRecordState(rec);
	EntityId  ids[256];
	const int n = std::min(pPlugin->ListModelEntities(ids, 256), 256);
	std::map<EntityId, bool> now;
	for (int i = 0; i < n; ++i)
	{
		IEntity* pEnt = gEnv->pEntitySystem->GetEntity(ids[i]);
		CryMMD::SMmdAttachState st;
		if (!pEnt || !pPlugin->GetModelAttach(*pEnt, st))
			continue;
		const bool wasFollowing = m_following.count(ids[i]) && m_following[ids[i]];
		if (st.following)
			now[ids[i]] = true;
		CEntityObject* pObj = (st.following || wasFollowing) ? CEntityObject::FindFromEntityId(ids[i]) : nullptr;
		if (!pObj || (st.following && !pObj->IsSelected()))
		{
			m_pushed.erase(ids[i]);
			continue;
		}
		const Matrix34 objTM = pObj->GetWorldTM();
		auto           pushed = m_pushed.find(ids[i]);
		if (st.following && pushed != m_pushed.end() && !Matrix34::IsEquivalent(objTM, pushed->second, 1e-4f) && !rec.active)
		{
			// the user moved / turned the object (gizmo, inspector) since this step last wrote it: the offset that keeps the prop
			// there. The move's own undo step holds the object as it was, components included, so Ctrl+Z restores the old offset.
			pEnt->SetWorldTM(objTM);
			char msg[256] = {};
			if (pPlugin->SetModelAttach(*pEnt, st.target, st.bone, nullptr, true, msg, sizeof(msg)))
			{
				CryMMD::SMmdAttachState a;
				pPlugin->GetModelAttach(*pEnt, a);
				CryLogAlways("[EditorMMD] %s moved in the viewport: attach offset (%.4f %.4f %.4f) m (%.1f %.1f %.1f) deg%s", pEnt->GetName(), a.position[0],
				             a.position[1], a.position[2], a.rotation[0], a.rotation[1], a.rotation[2],
				             GetIEditor()->GetIUndoManager()->IsUndoRecording() ? " (in the move's undo step)" : "");
			}
			pushed->second = objTM;
			continue;
		}
		const Matrix34& tm = pEnt->GetWorldTM();
		if (!Matrix34::IsEquivalent(tm, objTM, 1e-4f))
			pObj->SetWorldTM(tm, eObjectUpdateFlags_Animated);
		if (st.following)
			m_pushed[ids[i]] = pObj->GetWorldTM();
		else
			m_pushed.erase(ids[i]);
	}
	m_following.swap(now);
}

// ---------------------------------------------------------------------------------------------
// the recorder's editor part

bool CMmdCameraSync::PrepareView(int width, int height, char* message, int messageSize)
{
	CRenderViewport* pView = GetIEditor()->GetViewportManager() ? dynamic_cast<CRenderViewport*>(GetIEditor()->GetViewportManager()->GetGameViewport()) : nullptr;
	if (!pView)
	{
		cry_strcpy(message, messageSize, "no level viewport");
		return false;
	}
	// with a second 3D (Perspective) viewport open the recording stalled after the first frame (1 of 30 frames in 50 s, Sandbox
	// stopped advancing the level viewport's frames); refuse with the way out instead of hanging
	const int views = GetIEditor()->GetViewportManager()->GetNumberOfGameViewports();
	if (views > 1)
	{
		cry_sprintf(message, messageSize, "%d Perspective viewports are open - close the other one(s) and record again (only one 3D viewport can be recorded)",
		            views);
		return false;
	}
	pView->GetResolution(m_savedW, m_savedH);
	m_savedMode = int(pView->GetResolutionMode());
	m_viewSaved = true;
	// the swap chain at the output size (the viewport header's custom resolution); the widget shows it scaled
	pView->SetResolution(width, height);
	// no selection highlight / gizmo in the frames; selected again afterwards (not an undo step)
	m_savedSelection.clear();
	if (const ISelectionGroup* pSel = GetIEditor()->GetISelectionGroup())
		for (int i = 0; i < pSel->GetCount(); ++i)
			if (CBaseObject* pObj = pSel->GetObject(i))
				m_savedSelection.push_back(pObj->GetId());
	if (!m_savedSelection.empty())
	{
		GetIEditor()->GetIUndoManager()->Suspend();
		GetIEditor()->GetObjectManager()->ClearSelection();
		GetIEditor()->GetIUndoManager()->Resume();
	}
	CryLogAlways("[EditorMMD] record: level viewport at %d x %d (was %d x %d, mode %d), %d object(s) deselected", width, height, m_savedW, m_savedH, m_savedMode,
	             int(m_savedSelection.size()));
	return true;
}

void CMmdCameraSync::RestoreView()
{
	CRenderViewport* pView = GetIEditor()->GetViewportManager() ? dynamic_cast<CRenderViewport*>(GetIEditor()->GetViewportManager()->GetGameViewport()) : nullptr;
	if (pView && m_viewSaved)
	{
		pView->SetResolution(m_savedW, m_savedH);
		pView->SetResolutionMode(CViewport::EResolutionMode(m_savedMode));
	}
	m_viewSaved = false;
	std::vector<CBaseObject*> objs;
	for (const CryGUID& id : m_savedSelection)
		if (CBaseObject* pObj = GetIEditor()->GetObjectManager()->FindObject(id))
			objs.push_back(pObj);
	if (!objs.empty())
	{
		GetIEditor()->GetIUndoManager()->Suspend();
		GetIEditor()->GetObjectManager()->SelectObjects(objs);
		GetIEditor()->GetIUndoManager()->Resume();
	}
	m_savedSelection.clear();
	CryLogAlways("[EditorMMD] record: level viewport back to %d x %d, %d object(s) selected again", m_savedW, m_savedH, int(objs.size()));
}

// ---------------------------------------------------------------------------------------------
// console changes of saved MMD Model properties (CryMMD::IMmdEditHost)

void CMmdCameraSync::BeginSavedEdit(const char* what)
{
	if (m_editDepth++ > 0)
		return;   // a command run from inside another one: one step
	m_editWhat = what ? what : "MMD Model";
	m_editObjects.clear();
	if (!GetIEditor() || GetIEditor()->IsInGameMode())
		return;   // game mode: the editor puts the entities back when it ends, nothing to save or undo
	m_editUndo.reset(new CUndo(m_editWhat.c_str()));
}

void CMmdCameraSync::BeforeSavedChange(IEntity& entity)
{
	if (!m_editUndo)
		return;
	CBaseObject* pObject = CEntityObject::FindFromEntityId(entity.GetId());
	if (!pObject || std::find(m_editObjects.begin(), m_editObjects.end(), pObject) != m_editObjects.end())
		return;   // a runtime entity (mmd_spawn): nothing to undo or to save
	// the object's snapshot includes its components: one Ctrl+Z restores the property (the pane's UndoableEdit)
	pObject->StoreUndo(m_editWhat.c_str());
	m_editObjects.push_back(pObject);
}

void CMmdCameraSync::EndSavedEdit()
{
	if (m_editDepth > 0 && --m_editDepth > 0)
		return;
	for (CBaseObject* pObject : m_editObjects)
	{
		pObject->SetModified(false, false);
		pObject->UpdateUIVars();
	}
	m_editObjects.clear();
	m_editUndo.reset();   // accepts the step (empty steps are dropped by the undo manager)
}
