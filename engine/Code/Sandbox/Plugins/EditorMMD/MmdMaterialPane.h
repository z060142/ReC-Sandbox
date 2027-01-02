// EditorMMD - the "MMD Material" pane (Tools > MMD Material).
//
// Tunes the look of one MMD character as one thing: the character level (every MmdShade / MmdFlat sub-material), a part group
// (Face/Skin, Eyes, Hair, Clothes, Other) or one sub-material, in collapsible sections (Shading, Shadows, Face, Outline, Other) of
// sliders built from the shaders' own parameters (MmdLook). Changes show at once in the viewport (also while dancing), are one undo
// step per drag, and are kept by Save in <model>.mmdlook.json and the .mtl (the converter re-applies the sidecar on every Rebuild,
// Re-import and material switch). Presets, copy / paste between characters, a strip naming the mmd_* cvars that override the
// materials now, and a line on what the active MMD Toon Light key overrides.
// A separate pane from the MMD Tool (transport, physics): this one needs its full height for the sections and the part list and
// is docked next to it when wanted.
#pragma once

#include "MmdLook.h"

#include <EditorFramework/Editor.h>
#include <IEditor.h>

#include <CryEntitySystem/IEntityBasicTypes.h>

#include <QPointer>
#include <QString>

#include <map>
#include <string>
#include <vector>

class QCheckBox;
class QCollapsibleFrame;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QMenu;
class QPushButton;
class QSlider;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class CBaseObject;
struct IEntity;

class CMmdMaterialPane : public CDockableEditor, public IEditorNotifyListener
{
	Q_OBJECT

public:
	explicit CMmdMaterialPane(QWidget* pParent = nullptr);
	virtual ~CMmdMaterialPane();

	// CDockableEditor
	virtual const char* GetEditorName() const override { return "MMD Material"; }
	virtual void        SetLayout(const QVariantMap& state) override;
	virtual QVariantMap GetLayout() const override;

	// IEditorNotifyListener
	virtual void OnEditorNotifyEvent(EEditorNotifyEvent event) override;

	static CMmdMaterialPane* Instance();
	//! Console mmd_look: drives the pane's own controls (automation of the same code paths).
	bool Automation(const std::vector<string>& args, string& reply);

	//! Level save / close hooks for the looks (registered by the plugin; work without the pane).
	static void RegisterHooks();
	static void UnregisterHooks();

protected:
	virtual bool eventFilter(QObject* pObject, QEvent* pEvent) override;

private:
	struct SRow
	{
		std::string              param;
		QWidget*                 pHost = nullptr;
		QCheckBox*               pOverride = nullptr;
		QLabel*                  pMark = nullptr;
		QLabel*                  pLabel = nullptr;
		QSlider*                 pSlider = nullptr;
		QDoubleSpinBox*          pSpin = nullptr;
		QCheckBox*               pToggle = nullptr;
		QComboBox*               pChoice = nullptr;
		QPushButton*             pColor = nullptr;
		QToolButton*             pReset = nullptr;
	};
	enum class ELevel { Character, Group, Material };

	MmdLook::CSession*     Session() const;
	IEntity*               Entity() const;
	CBaseObject*           EditorObject() const;
	void                   Bind(EntityId id);
	void                   FollowSelection();
	void                   RefreshEntityList();
	void                   Poll();
	void                   LoadSession();
	void                   BuildRows();
	void                   RefreshAll();
	void                   RefreshValues();
	void                   RefreshHeader();
	void                   RefreshLevelCombo();
	void                   RefreshTree();
	void                   RefreshWarnings();

	// the level being edited
	mmd::look::Level       LookLevel() const;
	std::string            LevelKey() const;         //!< group id / sub-material name
	//! The sub-material the rows show the baseline of (the one edited; a group's / the character's first tunable member).
	const MmdLook::SSubMaterial* ReferenceSub() const;
	bool                   ParamShown(const MmdLook::SParamDef& def) const;
	//! The value the rows show for a parameter on the current level, whether this level sets it, and the value without it.
	mmd::look::Value       ShownValue(const MmdLook::SParamDef& def, bool* pSetHere, mmd::look::Value* pBelow) const;

	// edits
	void                   SetValue(const std::string& param, const mmd::look::Value& v, const char* szUndo);
	void                   ResetValue(const std::string& param);
	void                   BeginDrag();
	void                   EndDrag(const std::string& param);
	void                   OnColorClicked(const std::string& param);
	void                   MoveToGroup(const std::string& material, const std::string& group);   //!< "" = the automatic group
	void                   SetLevel(ELevel level, const std::string& key);
	void                   OnSave();
	void                   OnRevert();
	void                   OnShaderChosen(int index);
	void                   FillPresetMenu();
	void                   ApplyPreset(const mmd::look::Look& preset, const QString& name);
	bool                   SavePreset(const QString& name, QString& error);
	void                   CopyLook();
	bool                   PasteLook(QString& error);
	void                   ClearCvars();
	// the component's outline (Rendering > Outline, Outline Width): undoable edits of the entity
	template<typename TFunc> void UndoableEntityEdit(const char* szWhat, TFunc func);
	void                   OnOutlineMode(int mode);
	void                   OnOutlineWidthMoved(int v);
	void                   OnOutlineWidthReleased();
	QString                Dump() const;

	// binding
	EntityId               m_entityId = INVALID_ENTITYID;
	bool                   m_follow = true;
	std::vector<EntityId>  m_listed;
	std::string            m_cdf;
	QString                m_sourcePmx;
	QString                m_loadError;
	int                    m_listCountdown = 0;
	bool                   m_updating = false;
	int                    m_shownSerial = -1;
	MmdLook::CSession*     m_builtFor = nullptr;
	size_t                 m_builtParams = 0;
	unsigned long long     m_mtlStamp = 0;
	bool                   m_shaderBusy = false;

	// level
	ELevel                 m_level = ELevel::Character;
	std::string            m_levelKey;

	// drag
	bool                   m_dragging = false;
	mmd::look::Look        m_dragBefore;
	float                  m_outlineWidthBefore = -1.0f;

	// clipboard of Copy Look (also put on the system clipboard as text)
	QString                m_copied;

	// widgets
	QComboBox*             m_pEntityCombo = nullptr;
	QCheckBox*             m_pFollow = nullptr;
	QLabel*                m_pModelLine = nullptr;
	QComboBox*             m_pShader = nullptr;
	QLabel*                m_pDirty = nullptr;
	QPushButton*           m_pSave = nullptr;
	QPushButton*           m_pRevert = nullptr;
	QToolButton*           m_pPresets = nullptr;
	QMenu*                 m_pPresetMenu = nullptr;
	QWidget*               m_pWarnHost = nullptr;
	QLabel*                m_pWarn = nullptr;
	QPushButton*           m_pWarnClear = nullptr;
	QLabel*                m_pKeyLine = nullptr;
	QComboBox*             m_pLevel = nullptr;
	QLabel*                m_pLevelInfo = nullptr;
	QWidget*               m_pBody = nullptr;
	QWidget*               m_pSectionsHost = nullptr;
	QCollapsibleFrame*     m_pSections[MmdLook::eSection_Count] = {};
	QGridLayout*           m_pGrids[MmdLook::eSection_Count] = {};
	QWidget*               m_pOutlineComponent = nullptr;   //!< Outline Mode + Model Line Width (character level only)
	QComboBox*             m_pOutlineMode = nullptr;
	QSlider*               m_pOutlineWidth = nullptr;
	QLabel*                m_pOutlineWidthValue = nullptr;
	QCollapsibleFrame*     m_pPartsFrame = nullptr;
	QTreeWidget*           m_pTree = nullptr;
	QLabel*                m_pStatus = nullptr;
	std::vector<SRow>      m_rows;
};
