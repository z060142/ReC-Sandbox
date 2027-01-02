// EditorMMD - the "MMD Tool" pane (Tools > MMD Tool).
//
// One dockable pane for a converted MMD model in the level: it follows the selected MMD Model entity (or the one picked in
// its list) and shows
//   - the model and its dances (from the import record), Import PMX... / Import VMD... (the asset importers);
//   - its camera motions and the switch "Look through MMD Camera" / "Editor Camera" (the viewport follows it,
//     MmdCameraSync);
//   - its material type: Illum / MmdFlat for every sub-material (mmdconv --materials-only), the Outline switch;
//   - its musics: the dance's music, Offset (frames, seconds shown) with -5/-1/+1/+5 nudges, Resync and Save
//     (offset into the .mmdmusic), Volume, Mute, Import Music...;
//   - transport: play / pause / stop, loop, speed, start frame, a frame scrubber with frame and time; for a model in a group
//     the transport drives every member;
//   - group dance: Group (= this model's dance and transport to the selected MMD Models, or all in the level; the dance is
//     baked for members whose model lacks it), Leave, and this model's Offset (frames, positive = later);
//   - the component's physics switches, Reset / Rebuild Physics;
//   - the model's <model>.physics.json as grouped, labelled fields (MmdParamDoc) with Apply / Revert / Reset to Converter
//     Defaults and the rebuild's busy / done / failed state;
//   - a status line: converter found or not, last rebuild, warnings of the last import / rebuild.
// It is a view of the component (CryMMD, through ICryMMDPlugin): every editor idle it re-reads the runtime state, so playback
// driven from the inspector or the console shows here too.
#pragma once

#include <EditorFramework/Editor.h>
#include <IEditor.h>

#include <ICryMMDPlugin.h>

#include "MmdParamDoc.h"

#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QPropertyTree;
class QPushButton;
class QSlider;
class QSpinBox;
class QSplitter;
class QMenu;
class QToolButton;
class CBaseObject;

class CMmdToolPane : public CDockableEditor, public IEditorNotifyListener
{
	Q_OBJECT

public:
	explicit CMmdToolPane(QWidget* pParent = nullptr);
	virtual ~CMmdToolPane();

	// CDockableEditor
	virtual const char* GetEditorName() const override { return "MMD Tool"; }
	virtual void        SetLayout(const QVariantMap& state) override;
	virtual QVariantMap GetLayout() const override;
	// ~CDockableEditor

	// IEditorNotifyListener
	virtual void OnEditorNotifyEvent(EEditorNotifyEvent event) override;
	// ~IEditorNotifyListener

protected:
	//! A click on a check box's label toggles it (see Labeled()).
	virtual bool eventFilter(QObject* pObject, QEvent* pEvent) override;

public:
	//! The open pane (it is unique), or nullptr.
	static CMmdToolPane* Instance();
	//! The console command mmd_tool drives the pane's own controls (automation of the same code paths).
	bool Automation(const std::vector<string>& args, string& reply);
	//! `mmdconv model <pmx> --name --asset-dir [--scale] [--flip-v]` of a model as its import recorded them (the sidecar); false +
	//! `error` when the source PMX or the sidecar is missing.
	static bool ConverterArgsFor(const std::string& cdf, const QString& sourcePmx, QStringList& args, QString& error);
	//! material type switch, shared with the MMD Material tool: rewrites <model>.mtl with `mmdconv --materials-only --shader`
	//! (illum / mmdflat / mmdshade; the converter applies <model>.mmdlook.json) on the IO queue, reloads the material, then `done`
	//! ("" or the error) on the main thread.
	static void SwitchMaterialShader(const std::string& cdf, const QString& sourcePmx, const QString& shader, std::function<void(const QString& error)> done);

private:
	//! A check box with its text in a separate label: the editor's style sheet cuts the text of a QCheckBox short
	//! ("Secondary Motio"); stock code pads such texts with spaces (FileImporterDialog.cpp "Localized  ").
	QWidget* Labeled(QCheckBox* pCheck, const QString& text);
	QWidget* BuildModelGroup();
	QWidget* BuildPlaybackGroup();
	QWidget* BuildPhysicsGroup();
	QWidget* BuildParamsGroup();

	CryMMD::ICryMMDPlugin* Plugin() const;
	IEntity*     Entity() const;
	CBaseObject* EditorObject() const;
	void         Bind(EntityId id);
	void         FollowSelection();
	void         RefreshEntityList();
	void         Poll();
	void         RefreshFromState(bool force);
	void         RefreshModel();
	void         RefreshStatusLine();

	//! One undo step around a change of a saved property (Speed, Loop, Start Frame, physics switches, the dance).
	template<typename TFunc> void UndoableEdit(const char* szWhat, TFunc func);
	void Command(CryMMD::EMmdModelCommand cmd, float value = 0.0f, unsigned groups = 0);

	void OnPlayPause();
	void OnStop();
	//! Record... - the record dialog for the shown model (its group with it).
	void OnRecord();
	//! regression check of clipped labels: every value widget of the parameter tree starts at the tree's
	//! splitter and the splitter sits in the middle part of the tree. "ok ..." or "FAIL ...".
	QString TreeCheck() const;
	void OnScrubPressed();
	void OnScrubMoved(int frame);
	void OnScrubReleased();
	void OnFrameEdited();
	void OnLoop(bool on);
	void OnSpeed();
	void OnStartFrame();
	void OnPhysicsSwitch();
	//! the bound model's dance, transport and group to the selected MMD Models (all in the level when fewer than two are
	//! selected); members whose model has no bake of the dance get one (mmdconv motion from the dance's source VMD, IO thread).
	void OnGroup(bool allInLevel = false);
	void OnLeaveGroup();
	void OnGroupOffset();
	//! Second half of OnGroup on the main thread, once the bakes are done: group name, dance, speed / loop / start, seek, play.
	void FinishGroup(const std::vector<EntityId>& members, const std::vector<std::string>& cafs, const std::string& group, const QStringList& problems, int baked);
	void OnDanceChosen(int index);
	void OnCameraChosen(int index);
	void OnCameraView();
	//! Light row - the light motion (undoable property edit) and Light > Enabled.
	void OnLightChosen(int index);
	void OnLightEnabled(bool on);
	void OnMusicChosen(int index);
	void OnMusicOffset();
	void OnMusicNudge(float frames);
	void OnMusicSave();
	//! The offset stored in the .mmdmusic the component plays (NaN: none / not a .mmdmusic).
	void ReadSavedMusicOffset();
	void OnMaterialChosen(int index);
	void OnOutline(int mode);
	// part switches
	//! drape preview / bake: the compact Drape... panel (a small tool window next to the pane)
	void OpenDrapePanel();
	void RefreshDrapePanel();
	void OnDrapeCommand(CryMMD::EMmdDrapeCommand cmd);
	CryMMD::SMmdDrapeSettings DrapeSettingsFromUi() const;
public:
	//! EditorMMD import: open the panel on an entity and start the preview (Import option "Preview drape after import")
	void StartDrapeOn(EntityId id);
private:
	// outside parent: Attach row
	void RefreshAttach();
	void FillAttachBones(const QString& targetCdf);
	void OnAttachTarget(int index);
	void OnAttachBone(int index);
	void OnAttachHere();
	void SetAttach(const QString& target, const QString& bone, const float* offset6, bool keepPlacement, const char* szUndo);

	void FillPartsMenu();
	void OnPartToggled(const std::string& key, bool off);
	void RefreshPartsButton();
	//! Shader of the model's .mtl: 0 Illum, 1 MmdFlat, 2 mixed, 3 MmdShade, -1 no file; updates the combo and the Outline switch.
	void RefreshMaterialType();
	//! `mmdconv model <pmx> --name --asset-dir [--scale] [--flip-v]` of the bound model as its import recorded them (the
	//! sidecar); false + `error` when the source PMX or the sidecar is missing.
	bool ConverterBaseArgs(QStringList& args, QString& error) const;
	void OnMusicVolume();
	void OnImportMusic(const QString& fileIn = QString());
	void OnImportPmx(const QString& fileIn = QString());
	void OnImportVmd(const QString& fileIn = QString());

	void LoadParams(bool keepStatus = false);
	void OnParamsChanged();
	void OnApply();
	void RebakeDances();
	void OnRevert();
	void OnResetDefaults(bool skipQuestion = false, const std::string& groupIn = std::string(), bool groupGiven = false);
	void FinishReset(const std::string& group, const QString& error);
	//! The converter's defaults for this model (m_defaults), computed once per model in the background; then FinishReset(group)
	//! (reset) or FillMissing (keys a file from an older converter lacks).
	void StartDefaults(const std::string& group, bool reset);
	void FillMissing();
	void SetParamStatus(const QString& text, const char* szTone = "");
	void UpdateParamButtons();
	bool SaveShot(const QString& path, QString& error);

	// binding
	EntityId               m_entityId = INVALID_ENTITYID;
	bool                   m_follow = true;
	std::vector<EntityId>  m_listed;
	CryMMD::SMmdModelState m_state;
	bool                   m_haveState = false;
	std::string            m_cdf;               //!< the .cdf of the bound model (game path)
	QString                m_recordAbs, m_paramAbs, m_modelFolderAbs;
	QStringList            m_danceCafs;         //!< game paths, combo order
	QStringList            m_cameraFiles;       //!< .mmdcam game paths, camera combo order after "(none)"
	QStringList            m_lightFiles;        //!< .mmdlight game paths, light combo order after "(none)"
	QStringList            m_musicFiles;        //!< .mmdmusic game paths, music combo order after "(none)"
	QStringList            m_importWarnings;
	int                    m_listCountdown = 0;
	bool                   m_updating = false;  //!< widgets are being set from the state: their signals are not edits

	// transport
	bool m_scrubbing = false;
	bool m_scrubWasPlaying = false;

	// parameters
	MmdParams::CParamDoc   m_doc;
	std::string            m_docError;
	unsigned long long     m_docStamp = 0;
	bool                   m_applyPending = false;
	int                    m_applySerial = 0;
	qint64                 m_applyStartMs = 0;
	bool                   m_sawRebuilding = false;
	bool                   m_defaultsBusy = false;
	std::unique_ptr<MmdParams::CParamDoc> m_defaults;
	std::string            m_defaultsFor;       //!< cdf the defaults belong to
	bool                   m_importBusy = false;
	bool                   m_groupBusy = false;      //!< Group is baking dances
	bool                   m_rebakeAfterApply = false; //!< the pending Apply switched a simulator: bake the dances again after the rebuild
	bool                   m_rebakeBusy = false;     //!< the dances are being baked again

	// material type
	int                    m_mtlType = -1;     //!< 0 Illum, 1 MmdFlat, 2 mixed, 3 MmdShade, -1 no file
	unsigned long long     m_mtlStamp = 0;
	bool                   m_mtlBusy = false;
	// music offset saved in the .mmdmusic
	float                  m_musicSavedOffset = 0.0f;
	bool                   m_musicSavable = false;   //!< the music is a .mmdmusic that could be read
	std::string            m_musicSavedFor;          //!< music path m_musicSavedOffset belongs to

	// widgets
	QComboBox*      m_pEntityCombo = nullptr;
	QCheckBox*      m_pFollow = nullptr;
	QLabel*         m_pHeader = nullptr;
	QWidget*        m_pBody = nullptr;
	QSplitter*      m_pSplitter = nullptr;

	QLabel*         m_pModelLabel = nullptr;
	QComboBox*      m_pDanceCombo = nullptr;
	QPushButton*    m_pImportPmx = nullptr;
	QPushButton*    m_pImportVmd = nullptr;
	QComboBox*      m_pCameraCombo = nullptr;
	QPushButton*    m_pCameraView = nullptr;
	QComboBox*      m_pLightCombo = nullptr;
	QCheckBox*      m_pLightOn = nullptr;
	QLabel*         m_pLightInfo = nullptr;
	QComboBox*      m_pMusicCombo = nullptr;
	QPushButton*    m_pImportMusic = nullptr;
	QDoubleSpinBox* m_pMusicOffset = nullptr;
	QLabel*         m_pMusicSeconds = nullptr;
	QSlider*        m_pMusicVolume = nullptr;
	QCheckBox*      m_pMusicMute = nullptr;
	QLabel*         m_pMusicInfo = nullptr;
	QPushButton*    m_pNudge[4] = {};
	QPushButton*    m_pMusicResync = nullptr;
	QPushButton*    m_pMusicSave = nullptr;
	QComboBox*      m_pMaterialCombo = nullptr;
	QComboBox*      m_pOutline = nullptr;       //!< Off / Inside / Outside
	QWidget*        m_pOutlineHost = nullptr;
	QLabel*         m_pMaterialInfo = nullptr;
	QToolButton*    m_pParts = nullptr;       //!< "Parts" drop-down with check boxes
	QMenu*          m_pPartsMenu = nullptr;
	QComboBox*      m_pAttachTarget = nullptr;  //!< "(free)" + the other MMD Models
	QComboBox*      m_pAttachBone = nullptr;    //!< the target's bones (PMX names)
	QPushButton*    m_pAttachHere = nullptr;    //!< attach keeping the current placement
	QLabel*         m_pAttachInfo = nullptr;
	QString         m_attachBonesFor;           //!< .cdf whose bones m_pAttachBone lists
	QStringList     m_attachTargets;            //!< names m_pAttachTarget lists (after "(free)")
	QString         m_attachMessage;            //!< the last refused attach (shown until the next change)

	QPushButton*    m_pPlay = nullptr;
	QPushButton*    m_pStop = nullptr;
	QCheckBox*      m_pLoop = nullptr;
	QDoubleSpinBox* m_pSpeed = nullptr;
	QSpinBox*       m_pStartFrame = nullptr;
	QSlider*        m_pScrub = nullptr;
	QSpinBox*       m_pFrame = nullptr;
	QLabel*         m_pTime = nullptr;
	QLabel*         m_pGroupInfo = nullptr;     //!< "stage - 5 models, in sync" / "none"
	QDoubleSpinBox* m_pGroupOffset = nullptr;
	QPushButton*    m_pGroup = nullptr;
	QPushButton*    m_pLeaveGroup = nullptr;

	QCheckBox*      m_pPhysOn = nullptr;
	QCheckBox*      m_pHair = nullptr;
	QCheckBox*      m_pSheets = nullptr;
	QCheckBox*      m_pJiggle = nullptr;
	QCheckBox*      m_pRopes = nullptr;
	QPushButton*    m_pResetPhys = nullptr;
	QPushButton*    m_pRebuild = nullptr;
	QLabel*         m_pSimInfo = nullptr;
	QPushButton*    m_pDrape = nullptr;          //!< opens the drape panel
	QPushButton*    m_pRecord = nullptr;         //!< Record...
	QPointer<class CMmdRecordDialog> m_recordDialog;
	QWidget*        m_pDrapePanel = nullptr;
	QDoubleSpinBox* m_pDrapeSettle = nullptr;
	QDoubleSpinBox* m_pDrapeGravity = nullptr;
	QDoubleSpinBox* m_pDrapeHold = nullptr;
	QDoubleSpinBox* m_pDrapeMargin = nullptr;
	QDoubleSpinBox* m_pDrapeArms = nullptr;
	QLabel*         m_pDrapeStatus = nullptr;
	QPushButton*    m_pDrapeStart = nullptr;
	QPushButton*    m_pDrapeBake = nullptr;
	QPushButton*    m_pDrapeCancel = nullptr;
	QPushButton*    m_pDrapeRemove = nullptr;
	int             m_drapePhase = 0;            //!< last phase shown (0 off, 1 settling, 2 settled, 3 baking)

	QGroupBox*      m_pParamsBox = nullptr;
	QPropertyTree*  m_pTree = nullptr;
	QPushButton*    m_pApply = nullptr;
	QPushButton*    m_pRevert = nullptr;
	QComboBox*      m_pResetGroup = nullptr;
	QPushButton*    m_pReset = nullptr;
	QLabel*         m_pParamStatus = nullptr;

	QLabel*         m_pStatus = nullptr;
};
