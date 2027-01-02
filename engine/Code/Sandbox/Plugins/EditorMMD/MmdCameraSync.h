// EditorMMD - keeps the level viewport in step with the MMD Models' "look through the MMD camera" switch.
//
// The switch lives in the runtime (CryMMD component, set by the MMD Tool pane, the console mmd_camera or the interface); every
// editor idle this looks for the first MMD Model with the switch on and a camera motion and makes the game viewport look through
// its entity (CRenderViewport::SetCameraObject; the entity carries the stock Camera component the component drives, so the
// viewport reads its transform and FOV in its render). Switch off -> back to the default camera (the viewport restores the view
// it had). The user choosing another camera in the viewport's menu switches the model's flag off. Edit mode only: in game mode
// the runtime sets the view itself.
// the same idle step keeps the editor objects of MMD Models attached to a bone (MMD Model > Attach) where the runtime draws
// them, so the selection box and the gizmo sit on the prop in the hand: the selected ones every idle, the others once when they
// stop following (detached: the object stays where the prop was). Animated update (no undo step, no transform pushed back).
// a selected attached prop that the user moved or turned (gizmo, inspector) gets the offset that keeps it there (inside the
// move's undo step: Ctrl+Z restores the old offset); the object is only written when the prop really moved (no level change from
// following). The recorder's editor part (CryMMD::IMmdRecordHost): the game viewport at the output size, selection cleared.
// the editor's part of console commands that change saved MMD Model properties (CryMMD::IMmdEditHost): one undo step per
// command, the objects marked modified (Save writes their layer) - as UndoableEdit in the MMD Tool pane. In game mode nothing is
// recorded (the editor puts the entities back when game mode ends).
#pragma once

#include <IEditor.h>
#include <IUndoManager.h>

#include <CryEntitySystem/IEntityBasicTypes.h>
#include <CryMath/Cry_Math.h>
#include <CryExtension/CryGUID.h>

#include <ICryMMDPlugin.h>

#include <map>
#include <memory>
#include <vector>

class CUndo;
class CBaseObject;

class CMmdCameraSync : public IEditorNotifyListener, public IUndoManagerListener, public CryMMD::IMmdRecordHost, public CryMMD::IMmdEditHost
{
public:
	CMmdCameraSync();
	~CMmdCameraSync();

	virtual void OnEditorNotifyEvent(EEditorNotifyEvent event) override;

	// IUndoManagerListener: an undo / redo restores objects; the next idle takes their transforms as they are (not a user move)
	virtual void EndUndoTransaction() override    { m_pushed.clear(); }
	virtual void EndRestoreTransaction() override { m_pushed.clear(); }

	// CryMMD::IMmdRecordHost
	virtual bool PrepareView(int width, int height, char* message, int messageSize) override;
	virtual void RestoreView() override;

	// CryMMD::IMmdEditHost
	virtual void BeginSavedEdit(const char* what) override;
	virtual void BeforeSavedChange(IEntity& entity) override;
	virtual void EndSavedEdit() override;

	//! The entity the viewport looks through because of us (INVALID_ENTITYID: none).
	static EntityId Applied();

private:
	void Sync();
	void SyncAttached();

	EntityId m_applied = INVALID_ENTITYID;
	std::map<EntityId, bool> m_following;   //!< attached models that followed their bone at the last idle
	std::map<EntityId, Matrix34> m_pushed;  //!< the transform this step last wrote to the (selected) object
	bool     m_registered = false;
	bool     m_undoListener = false;
	bool     m_hostSet = false;
	// recording
	bool     m_viewSaved = false;
	int      m_savedW = 0, m_savedH = 0, m_savedMode = 0;
	std::vector<CryGUID> m_savedSelection;
	// console edits
	int                    m_editDepth = 0;
	string                 m_editWhat;
	std::unique_ptr<CUndo> m_editUndo;
	std::vector<CBaseObject*> m_editObjects;
};
