#include "StdAfx.h"
#include "MmdMaterialPane.h"

#include "MmdImport.h"
#include "MmdParamDoc.h"
#include "MmdToolPane.h"

#include <ICryMMDPlugin.h>

#include <CryIcon.h>
#include <IObjectManager.h>
#include <IUndoManager.h>
#include <Objects/BaseObject.h>
#include <Objects/EntityObject.h>
#include <Objects/ISelectionGroup.h>
#include <QCollapsibleFrame.h>
#include <QtUtil.h>
#include <QtViewPane.h>
#include <ThreadingUtils.h>

#include <CryEntitySystem/IEntitySystem.h>
#include <CryAnimation/ICryAnimation.h>
#include <CryAnimation/IAttachment.h>
#include <Cry3DEngine/I3DEngine.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryRenderer/IShader.h>
#include <CrySystem/ICryPluginManager.h>
#include <CrySystem/IConsole.h>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QInputDialog>
#include <QLineEdit>
#include <QRegExp>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include <cmath>
#include <set>

// Tools > MMD Material. Unique: it follows the selection like the MMD Tool.
REGISTER_VIEWPANE_FACTORY(CMmdMaterialPane, "MMD Material", "Tools", true)

namespace
{

using mmd::look::Level;
using mmd::look::Value;

CMmdMaterialPane* g_pMaterialPane = nullptr;

const char* const kMarkColor = "#e0a040";   // "differs from the default"
const int         kSliderSteps = 1000;

CryMMD::ICryMMDPlugin* Plugin()
{
	return gEnv && gEnv->pSystem && gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

float LinearToSrgb(float c)
{
	c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
	return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

float SrgbToLinear(float c)
{
	c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

//! The colours of the .mtl are linear; the dialog and the swatch show display (sRGB) colours.
QColor DisplayColor(const Value& v)
{
	return QColor::fromRgbF(LinearToSrgb(v.v[0]), LinearToSrgb(v.v[1]), LinearToSrgb(v.v[2]), v.n > 3 ? qBound(0.0f, v.v[3], 1.0f) : 1.0f);
}

Value FromDisplay(const QColor& c, float alpha)
{
	return Value(SrgbToLinear(float(c.redF())), SrgbToLinear(float(c.greenF())), SrgbToLinear(float(c.blueF())), alpha);
}

QString ValueText(const Value& v)
{
	return QString::fromStdString(mmd::look::MtlText(v));
}

int Decimals(float step)
{
	if (step <= 0.0f)
		return 3;
	return qBound(0, int(std::ceil(-std::log10(step) - 1e-4)), 4);
}

QIcon ChipIcon(const QColor& c)
{
	QPixmap pm(12, 12);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setPen(QColor(20, 20, 20));
	p.setBrush(c.isValid() ? c : QColor(128, 128, 128));
	p.drawRect(0, 0, 11, 11);
	return QIcon(pm);
}

//! Texture thumbnails of the part list (source textures read on the IO queue once per file).
std::map<QString, QIcon>& Thumbs()
{
	static std::map<QString, QIcon> m;
	return m;
}
std::set<QString>& ThumbsPending()
{
	static std::set<QString> s;
	return s;
}

//! Level save / close: the looks follow the level (works without the pane).
class CLookHooks : public IEditorNotifyListener
{
public:
	virtual void OnEditorNotifyEvent(EEditorNotifyEvent event) override
	{
		switch (event)
		{
		case eNotify_OnBeginSceneSave:
		{
			const int n = MmdLook::CSession::SaveAll();
			if (n)
				CryLogAlways("[EditorMMD] MMD Material: level save - %d changed look(s) saved with it", n);
			break;
		}
		case eNotify_OnBeginNewScene:
		case eNotify_OnBeginSceneOpen:
		case eNotify_OnBeginSceneClose:
		case eNotify_OnClearLevelContents:
		case eNotify_OnQuit:
			MmdLook::CSession::DropAll();
			break;
		default:
			break;
		}
	}
};
CLookHooks* g_pHooks = nullptr;

} // namespace

void CMmdMaterialPane::RegisterHooks()
{
	if (!g_pHooks)
	{
		g_pHooks = new CLookHooks();
		GetIEditor()->RegisterNotifyListener(g_pHooks);
	}
}

void CMmdMaterialPane::UnregisterHooks()
{
	if (g_pHooks)
	{
		GetIEditor()->UnregisterNotifyListener(g_pHooks);
		delete g_pHooks;
		g_pHooks = nullptr;
	}
}

// ---------------------------------------------------------------------------------------------
// Construction

CMmdMaterialPane::CMmdMaterialPane(QWidget* pParent)
	: CDockableEditor(pParent)
{
	g_pMaterialPane = this;

	m_pEntityCombo = new QComboBox(this);
	m_pEntityCombo->setToolTip(tr("The MMD characters in the level. With Follow the pane shows the selected one."));
	m_pEntityCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_pEntityCombo->setMinimumContentsLength(6);
	connect(m_pEntityCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, [this](int index)
	{
		if (index >= 0)
			Bind(EntityId(m_pEntityCombo->itemData(index).toUInt()));
	});
	m_pFollow = new QCheckBox(this);   // its text in a separate label: the editor's style sheet cuts a QCheckBox's own text short
	m_pFollow->setChecked(true);
	m_pFollow->setToolTip(tr("Show the MMD character selected in the level."));
	connect(m_pFollow, &QCheckBox::toggled, this, [this](bool on)
	{
		m_follow = on;
		if (on)
			FollowSelection();
	});

	m_pModelLine = new QLabel(this);
	m_pModelLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
	m_pModelLine->setMinimumWidth(10);
	m_pModelLine->setWordWrap(true);

	m_pShader = new QComboBox(this);
	m_pShader->addItem(tr("Illum"), "illum");
	m_pShader->addItem(tr("MmdFlat"), "mmdflat");
	m_pShader->addItem(tr("MmdShade"), "mmdshade");
	m_pShader->setToolTip(tr("Shader of every material of this character (as the MMD Tool's Material switch): MmdShade = two-tone shade, MmdFlat = "
	                         "unlit texture colour, Illum = the engine's standard shading. Switching rewrites the .mtl; the saved look is applied "
	                         "again (unsaved changes are saved first)."));
	m_pShader->setFocusPolicy(Qt::StrongFocus);
	m_pShader->installEventFilter(this);
	connect(m_pShader, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdMaterialPane::OnShaderChosen);

	m_pDirty = new QLabel(this);
	m_pSave = new QPushButton(tr("Save"), this);
	m_pSave->setToolTip(tr("Write the look to <model>.mmdlook.json (re-applied by Rebuild, Re-import and the material switch) and into the .mtl "
	                       "(what the game and the launcher use). Saving the level saves it too."));
	connect(m_pSave, &QPushButton::clicked, this, &CMmdMaterialPane::OnSave);
	m_pRevert = new QPushButton(tr("Revert"), this);
	m_pRevert->setToolTip(tr("Back to the saved look (unsaved changes are dropped; undo brings them back)."));
	connect(m_pRevert, &QPushButton::clicked, this, &CMmdMaterialPane::OnRevert);
	m_pPresets = new QToolButton(this);
	m_pPresets->setText(tr("Presets"));
	m_pPresets->setPopupMode(QToolButton::InstantPopup);
	m_pPresets->setToolTip(tr("Built-in and saved looks (character and group levels; they map by part group onto any character), "
	                          "save the current look as a preset, copy / paste the look between characters."));
	m_pPresetMenu = new QMenu(m_pPresets);
	m_pPresets->setMenu(m_pPresetMenu);
	connect(m_pPresetMenu, &QMenu::aboutToShow, this, &CMmdMaterialPane::FillPresetMenu);

	// the cvar strip: global overrides that make sliders do nothing
	m_pWarnHost = new QWidget(this);
	m_pWarnHost->setObjectName("mmdWarn");
	m_pWarnHost->setStyleSheet("#mmdWarn { background: #5a4420; border-radius: 3px; }");
	m_pWarn = new QLabel(m_pWarnHost);
	m_pWarn->setWordWrap(true);
	m_pWarnClear = new QPushButton(tr("Clear"), m_pWarnHost);
	m_pWarnClear->setToolTip(tr("Set these console variables back to 'use the material value'."));
	connect(m_pWarnClear, &QPushButton::clicked, this, &CMmdMaterialPane::ClearCvars);
	{
		QHBoxLayout* pRow = new QHBoxLayout(m_pWarnHost);
		pRow->setContentsMargins(6, 3, 3, 3);
		pRow->addWidget(m_pWarn, 1);
		pRow->addWidget(m_pWarnClear, 0, Qt::AlignTop);
	}
	m_pWarnHost->hide();
	m_pKeyLine = new QLabel(this);
	m_pKeyLine->setWordWrap(true);
	m_pKeyLine->setStyleSheet("color: #9aa3ad;");
	m_pKeyLine->hide();

	m_pLevel = new QComboBox(this);
	m_pLevel->setToolTip(tr("What the sliders change: the whole character, one part group, or one sub-material. A value set on a group or a "
	                        "sub-material wins over the character's."));
	m_pLevel->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLength);
	m_pLevel->setMinimumContentsLength(14);
	m_pLevel->setMaxVisibleItems(30);
	m_pLevel->setFocusPolicy(Qt::StrongFocus);
	m_pLevel->installEventFilter(this);
	connect(m_pLevel, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, [this](int index)
	{
		const QString d = m_pLevel->itemData(index).toString();
		if (d.startsWith("g:"))
			SetLevel(ELevel::Group, QtUtil::ToString(d.mid(2)).c_str());
		else if (d.startsWith("m:"))
			SetLevel(ELevel::Material, d.mid(2).toStdString());
		else
			SetLevel(ELevel::Character, std::string());
	});
	m_pLevelInfo = new QLabel(this);
	m_pLevelInfo->setWordWrap(true);
	m_pLevelInfo->setStyleSheet("color: #9aa3ad;");

	// sections
	m_pSectionsHost = new QWidget(this);
	QVBoxLayout* pSections = new QVBoxLayout(m_pSectionsHost);
	pSections->setContentsMargins(0, 0, 0, 0);
	pSections->setSpacing(4);
	for (int s = 0; s < MmdLook::eSection_Count; ++s)
	{
		QWidget*     pContent = new QWidget();
		QVBoxLayout* pV = new QVBoxLayout(pContent);
		pV->setContentsMargins(4, 2, 2, 4);
		pV->setSpacing(2);
		if (s == MmdLook::eSection_Outline)
		{
			// Rendering > Outline / Outline Width of the component (the model, not its materials)
			m_pOutlineComponent = new QWidget(pContent);
			QGridLayout* pG = new QGridLayout(m_pOutlineComponent);
			pG->setContentsMargins(0, 0, 0, 2);
			pG->setHorizontalSpacing(4);
			pG->setVerticalSpacing(2);
			m_pOutlineMode = new QComboBox(m_pOutlineComponent);
			m_pOutlineMode->addItems({ tr("Off"), tr("Inside"), tr("Outside") });
			m_pOutlineMode->setToolTip(tr("Rendering > Outline of the MMD Model: Off, Inside (a line inside the silhouette from the depth on screen) or "
			                              "Outside (the MMD edge: the model drawn a second time, a band outside the silhouette). Drawn by sub-materials "
			                              "with Draw Outline on."));
			m_pOutlineMode->setFocusPolicy(Qt::StrongFocus);
			m_pOutlineMode->installEventFilter(this);
			connect(m_pOutlineMode, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdMaterialPane::OnOutlineMode);
			m_pOutlineWidth = new QSlider(Qt::Horizontal, m_pOutlineComponent);
			m_pOutlineWidth->setRange(3, 400);
			m_pOutlineWidth->setToolTip(tr("Rendering > Outline Width of the MMD Model: scale of every sub-material's line width (both modes)."));
			m_pOutlineWidth->setFocusPolicy(Qt::StrongFocus);
			m_pOutlineWidth->installEventFilter(this);
			connect(m_pOutlineWidth, &QSlider::sliderPressed, this, [this]()
			{
				CryMMD::SMmdModelState st;
				IEntity* pEntity = Entity();
				m_outlineWidthBefore = pEntity && Plugin() && Plugin()->GetModelState(*pEntity, st) ? st.outlineWidth : -1.0f;
			});
			connect(m_pOutlineWidth, &QSlider::valueChanged, this, &CMmdMaterialPane::OnOutlineWidthMoved);
			connect(m_pOutlineWidth, &QSlider::sliderReleased, this, &CMmdMaterialPane::OnOutlineWidthReleased);
			m_pOutlineWidthValue = new QLabel(m_pOutlineComponent);
			m_pOutlineWidthValue->setFixedWidth(m_pOutlineWidthValue->fontMetrics().width("x0.00") + 8);
			QLabel* pL1 = new QLabel(tr("Outline Mode"), m_pOutlineComponent);
			pL1->setToolTip(m_pOutlineMode->toolTip());
			QLabel* pL2 = new QLabel(tr("Model Line Width"), m_pOutlineComponent);
			pL2->setToolTip(m_pOutlineWidth->toolTip());
			pG->addWidget(pL1, 0, 0);
			pG->addWidget(m_pOutlineMode, 0, 1, 1, 2);
			pG->addWidget(pL2, 1, 0);
			pG->addWidget(m_pOutlineWidth, 1, 1);
			pG->addWidget(m_pOutlineWidthValue, 1, 2);
			pG->setColumnStretch(1, 1);
			pV->addWidget(m_pOutlineComponent);
		}
		QWidget* pGridHost = new QWidget(pContent);
		m_pGrids[s] = new QGridLayout(pGridHost);
		m_pGrids[s]->setContentsMargins(0, 0, 0, 0);
		m_pGrids[s]->setHorizontalSpacing(3);
		m_pGrids[s]->setVerticalSpacing(1);
		pV->addWidget(pGridHost);
		m_pSections[s] = new QCollapsibleFrame(tr(MmdLook::SectionLabel(s)), m_pSectionsHost);
		m_pSections[s]->SetWidget(pContent);
		m_pSections[s]->SetCollapsed(s == MmdLook::eSection_Other);
		pSections->addWidget(m_pSections[s]);
	}

	// the part list: groups and their sub-materials
	m_pTree = new QTreeWidget(this);
	m_pTree->setColumnCount(2);
	m_pTree->setHeaderLabels({ tr("Part / sub-material"), tr("Shader") });
	m_pTree->header()->setStretchLastSection(false);
	m_pTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	m_pTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	m_pTree->setRootIsDecorated(true);
	m_pTree->setIndentation(12);
	m_pTree->setIconSize(QSize(14, 14));
	m_pTree->setUniformRowHeights(true);
	m_pTree->setContextMenuPolicy(Qt::CustomContextMenu);
	m_pTree->setMinimumHeight(120);
	m_pTree->setToolTip(tr("Click a group or a sub-material to edit it. Right-click a sub-material to move it to another group."));
	connect(m_pTree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* pItem, int)
	{
		const QString d = pItem ? pItem->data(0, Qt::UserRole).toString() : QString();
		if (d.startsWith("g:"))
			SetLevel(ELevel::Group, d.mid(2).toStdString());
		else if (d.startsWith("m:"))
			SetLevel(ELevel::Material, d.mid(2).toStdString());
	});
	connect(m_pTree, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos)
	{
		QTreeWidgetItem* pItem = m_pTree->itemAt(pos);
		const QString    d = pItem ? pItem->data(0, Qt::UserRole).toString() : QString();
		if (!d.startsWith("m:"))
			return;
		const std::string mat = d.mid(2).toStdString();
		QMenu menu(this);
		menu.addAction(tr("Edit this sub-material"), [this, mat]() { SetLevel(ELevel::Material, mat); });
		QMenu* pMove = menu.addMenu(tr("Move to"));
		for (int g = 0; g < mmd::look::kGroupCount; ++g)
		{
			const std::string id = mmd::look::kGroups[g];
			pMove->addAction(tr(mmd::look::GroupLabel(id)), [this, mat, id]() { MoveToGroup(mat, id); });
		}
		menu.addAction(tr("Back to the automatic group"), [this, mat]() { MoveToGroup(mat, std::string()); });
		menu.exec(m_pTree->viewport()->mapToGlobal(pos));
	});
	m_pPartsFrame = new QCollapsibleFrame(tr("Parts"), m_pSectionsHost);
	m_pPartsFrame->SetWidget(m_pTree);
	pSections->addWidget(m_pPartsFrame);
	pSections->addStretch(1);

	QScrollArea* pScroll = new QScrollArea(this);
	pScroll->setWidgetResizable(true);
	pScroll->setFrameShape(QFrame::NoFrame);
	pScroll->setWidget(m_pSectionsHost);

	m_pStatus = new QLabel(this);
	m_pStatus->setWordWrap(true);
	m_pStatus->setStyleSheet("color: #9aa3ad;");

	// layout
	QHBoxLayout* pTop = new QHBoxLayout();
	pTop->setContentsMargins(0, 0, 0, 0);
	pTop->setSpacing(4);
	pTop->addWidget(m_pEntityCombo, 1);
	pTop->addWidget(m_pFollow);
	{
		QLabel* pFollowLabel = new QLabel(tr("Follow"), this);
		pFollowLabel->setBuddy(m_pFollow);
		pFollowLabel->setToolTip(m_pFollow->toolTip());
		pFollowLabel->installEventFilter(this);
		pTop->addWidget(pFollowLabel);
	}
	QHBoxLayout* pTools = new QHBoxLayout();
	pTools->setContentsMargins(0, 0, 0, 0);
	pTools->setSpacing(4);
	pTools->addWidget(m_pShader);
	pTools->addWidget(m_pDirty, 1, Qt::AlignRight);
	pTools->addWidget(m_pSave);
	pTools->addWidget(m_pRevert);
	pTools->addWidget(m_pPresets);
	QHBoxLayout* pLevelRow = new QHBoxLayout();
	pLevelRow->setContentsMargins(0, 0, 0, 0);
	pLevelRow->setSpacing(4);
	pLevelRow->addWidget(new QLabel(tr("Edit"), this));
	pLevelRow->addWidget(m_pLevel, 1);

	m_pBody = new QWidget(this);
	QVBoxLayout* pBody = new QVBoxLayout(m_pBody);
	pBody->setContentsMargins(0, 0, 0, 0);
	pBody->setSpacing(4);
	pBody->addLayout(pTools);
	pBody->addWidget(m_pWarnHost);
	pBody->addWidget(m_pKeyLine);
	pBody->addLayout(pLevelRow);
	pBody->addWidget(m_pLevelInfo);
	pBody->addWidget(pScroll, 1);

	QVBoxLayout* pMain = new QVBoxLayout();
	pMain->setContentsMargins(6, 6, 6, 6);
	pMain->setSpacing(4);
	pMain->addLayout(pTop);
	pMain->addWidget(m_pModelLine);
	pMain->addWidget(m_pBody, 1);
	pMain->addWidget(m_pStatus);
	SetContent(pMain);

	// the editor's style sheet pads more than the size hints say: without a minimum width the texts are cut in a narrow dock
	for (QPushButton* p : { m_pSave, m_pRevert, m_pWarnClear })
	{
		p->ensurePolished();
		p->setMinimumWidth(p->fontMetrics().width(p->text()) + 22);
	}
	m_pShader->setMinimumWidth(m_pShader->fontMetrics().width("MmdShade") + 40);
	m_pPresets->ensurePolished();
	m_pPresets->setMinimumWidth(m_pPresets->fontMetrics().width(m_pPresets->text()) + 36);

	GetIEditor()->RegisterNotifyListener(this);
	RefreshEntityList();
	FollowSelection();
	if (m_entityId == INVALID_ENTITYID && !m_listed.empty())
		Bind(m_listed.front());
	RefreshAll();
}

CMmdMaterialPane::~CMmdMaterialPane()
{
	GetIEditor()->UnregisterNotifyListener(this);
	if (g_pMaterialPane == this)
		g_pMaterialPane = nullptr;
}

CMmdMaterialPane* CMmdMaterialPane::Instance()
{
	return g_pMaterialPane;
}

void CMmdMaterialPane::SetLayout(const QVariantMap& state)
{
	CDockableEditor::SetLayout(state);
	if (state.contains("mmdFollow"))
		m_pFollow->setChecked(state.value("mmdFollow").toBool());
	for (int s = 0; s < MmdLook::eSection_Count; ++s)
		if (state.contains(QString("mmdSection%1").arg(s)))
			m_pSections[s]->SetCollapsed(state.value(QString("mmdSection%1").arg(s)).toBool());
	if (state.contains("mmdParts"))
		m_pPartsFrame->SetCollapsed(state.value("mmdParts").toBool());
}

QVariantMap CMmdMaterialPane::GetLayout() const
{
	QVariantMap state = CDockableEditor::GetLayout();
	state.insert("mmdFollow", m_pFollow->isChecked());
	for (int s = 0; s < MmdLook::eSection_Count; ++s)
		state.insert(QString("mmdSection%1").arg(s), m_pSections[s]->Collapsed());
	state.insert("mmdParts", m_pPartsFrame->Collapsed());
	return state;
}

bool CMmdMaterialPane::eventFilter(QObject* pObject, QEvent* pEvent)
{
	// a passing mouse wheel must not change a value (only a focused control takes it)
	if (pEvent->type() == QEvent::Wheel)
		if (QWidget* pW = qobject_cast<QWidget*>(pObject))
			if (!pW->hasFocus() && (qobject_cast<QComboBox*>(pW) || qobject_cast<QSlider*>(pW) || qobject_cast<QDoubleSpinBox*>(pW)))
			{
				pEvent->ignore();
				return true;
			}
	// a click on a check box's label toggles it
	if (pEvent->type() == QEvent::MouseButtonRelease)
		if (QLabel* pLabel = qobject_cast<QLabel*>(pObject))
			if (QCheckBox* pCheck = qobject_cast<QCheckBox*>(pLabel->buddy()))
				if (pCheck->isEnabled())
				{
					pCheck->click();
					return true;
				}
	return CDockableEditor::eventFilter(pObject, pEvent);
}

// ---------------------------------------------------------------------------------------------
// Binding

MmdLook::CSession* CMmdMaterialPane::Session() const
{
	return MmdLook::CSession::Get(m_cdf, false);
}

IEntity* CMmdMaterialPane::Entity() const
{
	return m_entityId != INVALID_ENTITYID && gEnv->pEntitySystem ? gEnv->pEntitySystem->GetEntity(m_entityId) : nullptr;
}

CBaseObject* CMmdMaterialPane::EditorObject() const
{
	return m_entityId != INVALID_ENTITYID ? CEntityObject::FindFromEntityId(m_entityId) : nullptr;
}

void CMmdMaterialPane::OnEditorNotifyEvent(EEditorNotifyEvent event)
{
	switch (event)
	{
	case eNotify_OnSelectionChange:
		FollowSelection();
		break;
	case eNotify_OnIdleUpdate:
		Poll();
		break;
	case eNotify_OnBeginNewScene:
	case eNotify_OnBeginSceneOpen:
	case eNotify_OnBeginSceneClose:
	case eNotify_OnClearLevelContents:
		m_entityId = INVALID_ENTITYID;
		m_listed.clear();
		m_cdf.clear();
		m_builtFor = nullptr;
		m_listCountdown = 0;
		break;
	default:
		break;
	}
}

void CMmdMaterialPane::FollowSelection()
{
	if (!m_follow || !Plugin())
		return;
	const ISelectionGroup* pSel = GetIEditor()->GetISelectionGroup();
	if (!pSel || pSel->GetCount() != 1)
		return;
	CBaseObject* pObject = pSel->GetObject(0);
	IEntity*     pEntity = pObject ? pObject->GetIEntity() : nullptr;
	CryMMD::SMmdModelState st;
	if (pEntity && Plugin()->GetModelState(*pEntity, st) && pEntity->GetId() != m_entityId)
		Bind(pEntity->GetId());
}

void CMmdMaterialPane::RefreshEntityList()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	std::vector<EntityId>  ids;
	if (pPlugin)
	{
		ids.resize(size_t(std::max(0, pPlugin->ListModelEntities(nullptr, 0))));
		if (!ids.empty())
			ids.resize(size_t(pPlugin->ListModelEntities(ids.data(), int(ids.size()))));
	}
	if (ids == m_listed && m_pEntityCombo->count() == int(ids.size()))
		return;
	m_listed = ids;
	m_updating = true;
	m_pEntityCombo->clear();
	for (EntityId id : ids)
	{
		IEntity* pEnt = gEnv->pEntitySystem->GetEntity(id);
		if (!pEnt)
			continue;
		const QString cdf = QString::fromUtf8(pPlugin->GetModelFile(*pEnt));
		m_pEntityCombo->addItem(QString::fromUtf8(pEnt->GetName()) + "   (" + QFileInfo(cdf).completeBaseName() + ")", QVariant(uint(id)));
	}
	m_pEntityCombo->setCurrentIndex(m_pEntityCombo->findData(QVariant(uint(m_entityId))));
	m_updating = false;
	if (m_entityId != INVALID_ENTITYID && m_pEntityCombo->findData(QVariant(uint(m_entityId))) < 0)
		m_entityId = INVALID_ENTITYID;
	if (m_entityId == INVALID_ENTITYID && !ids.empty())
		Bind(ids.front());
}

void CMmdMaterialPane::Bind(EntityId id)
{
	m_entityId = id;
	m_updating = true;
	m_pEntityCombo->setCurrentIndex(m_pEntityCombo->findData(QVariant(uint(id))));
	m_updating = false;
	LoadSession();
}

void CMmdMaterialPane::LoadSession()
{
	IEntity*               pEntity = Entity();
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	CryMMD::SMmdModelState st;
	const std::string      before = m_cdf;
	m_cdf.clear();
	m_loadError.clear();
	if (pEntity && pPlugin && pPlugin->GetModelState(*pEntity, st) && st.cdf[0])
	{
		m_cdf = st.cdf;
		m_sourcePmx = QString::fromUtf8(st.sourcePmx);
		QString error;
		if (!MmdLook::CSession::Get(m_cdf, true, &error))
		{
			m_loadError = error;
			m_cdf.clear();
		}
		else
			m_mtlStamp = MmdParams::CParamDoc::FileStamp(QtUtil::ToString(Session()->MtlAbs()).c_str());
	}
	if (m_cdf != before)
	{
		m_level = ELevel::Character;
		m_levelKey.clear();
	}
	m_builtFor = nullptr;
	RefreshAll();
}

void CMmdMaterialPane::Poll()
{
	if (!isVisible())
		return;
	if (--m_listCountdown <= 0)
	{
		m_listCountdown = 30;
		RefreshEntityList();
		// the character finished loading after the bind, or its model changed
		if (IEntity* pEntity = Entity())
		{
			CryMMD::SMmdModelState st;
			if (Plugin() && Plugin()->GetModelState(*pEntity, st) && st.cdf[0] && (m_cdf != st.cdf || !Session()) && !m_shaderBusy)
				LoadSession();
		}
		// the .mtl changed on disk (a material switch, a Rebuild, a re-import, the Material Editor): read it again; an unsaved look
		// stays and is pushed again
		if (MmdLook::CSession* s = Session())
		{
			const unsigned long long stamp = MmdParams::CParamDoc::FileStamp(QtUtil::ToString(s->MtlAbs()).c_str());
			if (stamp != m_mtlStamp && stamp == s->MtlWriteStamp())
				m_mtlStamp = stamp;   // our own Save (also the one a level save makes)
			else if (stamp != m_mtlStamp && !m_shaderBusy)
			{
				m_mtlStamp = stamp;
				QString error;
				if (!s->Reload(error))
					m_pStatus->setText(tr("<span style='color:#e06c60'>%1</span>").arg(error.toHtmlEscaped()));
				else
					m_pStatus->setText(tr("The .mtl changed on disk: read again, the look applied."));
				m_builtFor = nullptr;
				RefreshAll();
			}
		}
		RefreshWarnings();
	}
	if (MmdLook::CSession* s = Session())
		if (s->Serial() != m_shownSerial)
		{
			if (m_dragging)
			{
				RefreshHeader();
				RefreshValues();
				m_shownSerial = s->Serial();
			}
			else
				RefreshAll();
		}
}

// ---------------------------------------------------------------------------------------------
// The level being edited

mmd::look::Level CMmdMaterialPane::LookLevel() const
{
	return m_level == ELevel::Group ? Level::Group : m_level == ELevel::Material ? Level::Material : Level::Character;
}

std::string CMmdMaterialPane::LevelKey() const
{
	return m_level == ELevel::Character ? std::string() : m_levelKey;
}

const MmdLook::SSubMaterial* CMmdMaterialPane::ReferenceSub() const
{
	MmdLook::CSession* s = Session();
	if (!s)
		return nullptr;
	if (m_level == ELevel::Material)
		return s->Sub(m_levelKey);
	for (const MmdLook::SSubMaterial& sub : s->Subs())
		if (sub.tunable && (m_level == ELevel::Character || s->GroupOf(sub) == m_levelKey))
			return &sub;
	return nullptr;
}

bool CMmdMaterialPane::ParamShown(const MmdLook::SParamDef& def) const
{
	MmdLook::CSession* s = Session();
	if (!s)
		return false;
	for (const MmdLook::SSubMaterial& sub : s->Subs())
	{
		if (!s->Has(sub, def.name))
			continue;
		if (m_level == ELevel::Character || (m_level == ELevel::Group && s->GroupOf(sub) == m_levelKey) || (m_level == ELevel::Material && sub.name == m_levelKey))
			return true;
	}
	return false;
}

Value CMmdMaterialPane::ShownValue(const MmdLook::SParamDef& def, bool* pSetHere, Value* pBelow) const
{
	MmdLook::CSession* s = Session();
	Value              base = def.def;
	// the baseline of the sub-material the rows stand for (the PMX outline values differ per sub-material)
	const MmdLook::SSubMaterial* pRef = ReferenceSub();
	if (pRef && !s->Has(*pRef, def.name))
		pRef = nullptr;
	if (!pRef && s)
		for (const MmdLook::SSubMaterial& sub : s->Subs())
			if (s->Has(sub, def.name) && (m_level == ELevel::Character || s->GroupOf(sub) == m_levelKey || sub.name == m_levelKey))
			{
				pRef = &sub;
				break;
			}
	if (pRef)
		base = pRef->baseline.at(def.name);
	Value below = base;
	bool  setHere = false;
	Value v = base;
	if (s)
	{
		const mmd::look::Look& l = s->Look();
		const std::string      group = pRef ? s->GroupOf(*pRef) : m_levelKey;
		mmd::look::Inherited(l, LookLevel(), pRef ? pRef->name : std::string(), m_level == ELevel::Group ? m_levelKey : group, def.name, &below);
		v = below;
		const mmd::look::ValueMap* pMap = mmd::look::LevelMap(const_cast<mmd::look::Look&>(l), LookLevel(), LevelKey(), false);
		if (pMap)
		{
			auto it = pMap->find(def.name);
			if (it != pMap->end())
			{
				v = it->second;
				setHere = true;
			}
		}
	}
	if (pSetHere)
		*pSetHere = setHere;
	if (pBelow)
		*pBelow = base;
	return v;
}

void CMmdMaterialPane::SetLevel(ELevel level, const std::string& key)
{
	m_level = level;
	m_levelKey = level == ELevel::Character ? std::string() : key;
	RefreshAll();
}

// ---------------------------------------------------------------------------------------------
// Rows

void CMmdMaterialPane::BuildRows()
{
	for (SRow& r : m_rows)
		delete r.pHost;
	m_rows.clear();
	MmdLook::CSession* s = Session();
	m_builtFor = s;
	m_builtParams = s ? size_t(s->LoadId()) : 0;
	if (!s)
		return;
	int rowOf[MmdLook::eSection_Count] = {};
	for (const MmdLook::SParamDef& def : s->Params())
	{
		SRow r;
		r.param = def.name;
		QGridLayout* pGrid = m_pGrids[def.section];
		QWidget*     pParent = pGrid->parentWidget();
		r.pHost = new QWidget(pParent);
		QHBoxLayout* pRow = new QHBoxLayout(r.pHost);
		pRow->setContentsMargins(0, 0, 0, 0);
		pRow->setSpacing(3);
		const QString tip = def.help.isEmpty() ? def.label : def.label + "\n\n" + def.help + (def.cvar ? tr("\n\nConsole override for every material: %1").arg(def.cvar) : QString());
		r.pOverride = new QCheckBox(r.pHost);
		r.pOverride->setToolTip(tr("Set for this group / sub-material only (unticked: follows the level above)."));
		r.pMark = new QLabel(QString::fromUtf8("\xE2\x97\x8F"), r.pHost);   // a dot
		r.pMark->setFixedWidth(8);
		r.pLabel = new QLabel(def.label, r.pHost);
		r.pLabel->setToolTip(tip);
		r.pLabel->setFixedWidth(r.pLabel->fontMetrics().width("Self Shadow Smooth") + 6);
		pRow->addWidget(r.pOverride);
		pRow->addWidget(r.pMark);
		pRow->addWidget(r.pLabel);
		const std::string param = def.name;
		switch (def.widget)
		{
		case MmdLook::EWidget::Slider:
		{
			r.pSlider = new QSlider(Qt::Horizontal, r.pHost);
			r.pSlider->setRange(0, kSliderSteps);
			r.pSlider->setToolTip(tip);
			r.pSlider->setFocusPolicy(Qt::StrongFocus);
			r.pSlider->installEventFilter(this);
			r.pSlider->setMinimumWidth(40);
			r.pSpin = new QDoubleSpinBox(r.pHost);
			r.pSpin->setRange(def.minV, def.maxV);
			r.pSpin->setDecimals(Decimals(def.step));
			r.pSpin->setSingleStep(def.step);
			r.pSpin->setKeyboardTracking(false);
			r.pSpin->setButtonSymbols(QAbstractSpinBox::NoButtons);
			r.pSpin->setToolTip(tip);
			r.pSpin->setFixedWidth(r.pSpin->fontMetrics().width("-0.0000") + 10);
			r.pSpin->setFocusPolicy(Qt::StrongFocus);
			r.pSpin->installEventFilter(this);
			const float minV = def.minV, maxV = def.maxV, step = def.step;
			QSlider*    pSlider = r.pSlider;
			connect(r.pSlider, &QSlider::sliderPressed, this, [this]() { BeginDrag(); });
			connect(r.pSlider, &QSlider::valueChanged, this, [this, param, minV, maxV, step, pSlider](int i)
			{
				if (m_updating)
					return;
				double v = double(minV) + double(maxV - minV) * double(i) / double(kSliderSteps);
				if (step > 0.0f)
				{
					// snap to the shader's step, then to the shown decimals (no 0.200000048 in the look file)
					v = double(minV) + std::round((v - double(minV)) / double(step)) * double(step);
					const double k = std::pow(10.0, Decimals(step));
					v = std::round(v * k) / k;
				}
				SetValue(param, Value(qBound(minV, float(v), maxV)), pSlider->isSliderDown() || m_dragging ? nullptr : "MMD Material");
			});
			connect(r.pSlider, &QSlider::sliderReleased, this, [this, param]() { EndDrag(param); });
			connect(r.pSpin, static_cast<void (QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged), this, [this, param](double v)
			{
				if (!m_updating)
					SetValue(param, Value(float(v)), "MMD Material");
			});
			pRow->addWidget(r.pSlider, 1);
			pRow->addWidget(r.pSpin);
			break;
		}
		case MmdLook::EWidget::Toggle:
			r.pToggle = new QCheckBox(r.pHost);
			r.pToggle->setToolTip(tip);
			connect(r.pToggle, &QCheckBox::clicked, this, [this, param](bool on) { SetValue(param, Value(on ? 1.0f : 0.0f), "MMD Material"); });
			pRow->addWidget(r.pToggle, 1);
			break;
		case MmdLook::EWidget::Choice:
			r.pChoice = new QComboBox(r.pHost);
			r.pChoice->addItems(def.choices);
			r.pChoice->setToolTip(tip);
			r.pChoice->setFocusPolicy(Qt::StrongFocus);
			r.pChoice->installEventFilter(this);
			connect(r.pChoice, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, [this, param](int i) { SetValue(param, Value(float(i)), "MMD Material"); });
			pRow->addWidget(r.pChoice, 1);
			break;
		case MmdLook::EWidget::Color:
			r.pColor = new QPushButton(r.pHost);
			r.pColor->setToolTip(tip);
			r.pColor->setFixedHeight(r.pColor->fontMetrics().height() + 4);
			connect(r.pColor, &QPushButton::clicked, this, [this, param]() { OnColorClicked(param); });
			pRow->addWidget(r.pColor, 1);
			break;
		}
		r.pReset = new QToolButton(r.pHost);
		r.pReset->setIcon(CryIcon("icons:General/History_Undo.ico"));
		r.pReset->setAutoRaise(true);
		r.pReset->setIconSize(QSize(12, 12));
		r.pReset->setToolTip(tr("Reset: remove the value set on this level (the level above, or the default, applies)."));
		connect(r.pReset, &QToolButton::clicked, this, [this, param]() { ResetValue(param); });
		connect(r.pOverride, &QCheckBox::clicked, this, [this, param](bool on)
		{
			if (!on)
			{
				ResetValue(param);
				return;
			}
			const MmdLook::SParamDef* pDef = Session() ? Session()->Param(param) : nullptr;
			if (pDef)
				SetValue(param, ShownValue(*pDef, nullptr, nullptr), "MMD Material override");
		});
		pRow->addWidget(r.pReset);
		pGrid->addWidget(r.pHost, rowOf[def.section]++, 0);
		m_rows.push_back(r);
	}
}

void CMmdMaterialPane::RefreshAll()
{
	MmdLook::CSession* s = Session();
	if (s && (m_builtFor != s || m_builtParams != size_t(s->LoadId())))
		BuildRows();
	else if (!s && !m_rows.empty())
		BuildRows();
	// a level that no longer exists (a re-import renamed a sub-material)
	if (s && m_level == ELevel::Material && !s->Sub(m_levelKey))
		m_level = ELevel::Character;
	RefreshHeader();
	RefreshLevelCombo();
	RefreshValues();
	RefreshTree();
	RefreshWarnings();
	m_shownSerial = s ? s->Serial() : -1;
}

void CMmdMaterialPane::RefreshHeader()
{
	MmdLook::CSession* s = Session();
	CryMMD::SMmdModelState st;
	IEntity* pEntity = Entity();
	const bool haveState = pEntity && Plugin() && Plugin()->GetModelState(*pEntity, st);
	if (!Plugin())
		m_pModelLine->setText(tr("The project does not load the CryMMD plugin."));
	else if (!s)
		m_pModelLine->setText(m_loadError.isEmpty() ? tr("No MMD character selected (select one in the level or pick it above).")
		                                            : tr("<span style='color:#e06c60'>%1</span>").arg(m_loadError.toHtmlEscaped()));
	else
	{
		const QString shader = s->ShaderSummary();
		m_pModelLine->setText(tr("<b>%1</b> &nbsp;%2.mtl &nbsp;<span style='color:#9aa3ad'>%3 sub-materials, %4 tunable</span>")
		                      .arg(s->ModelName().toHtmlEscaped(), s->ModelName().toHtmlEscaped()).arg(s->Subs().size()).arg(s->TunableCount()));
		m_pModelLine->setToolTip(tr("%1\n%2\nLook: %3").arg(QString::fromUtf8(m_cdf.c_str()), QString::fromUtf8(s->MtlGame().c_str()), s->LookAbs()));
	}
	m_pBody->setEnabled(s != nullptr && !m_shaderBusy);
	const QString shader = s ? s->ShaderSummary().toLower() : QString();
	m_updating = true;
	m_pShader->setCurrentIndex(!s ? -1 : shader == "mmdshade" ? 2 : shader == "mmdflat" ? 1 : shader.isEmpty() ? 0 : -1);
	if (haveState)
	{
		m_pOutlineMode->setCurrentIndex(st.outlineMode);
		if (!m_pOutlineWidth->isSliderDown())
			m_pOutlineWidth->setValue(int(std::round(st.outlineWidth * 100.0f)));
		m_pOutlineWidthValue->setText(QString("x%1").arg(double(st.outlineWidth), 0, 'f', 2));
	}
	m_updating = false;
	const bool dirty = s && s->Dirty();
	m_pDirty->setText(dirty ? tr("<span style='color:%1'>\xE2\x97\x8F unsaved</span>").arg(kMarkColor) : (s ? tr("<span style='color:#9aa3ad'>saved</span>") : QString()));
	m_pDirty->setToolTip(dirty ? tr("The look differs from <model>.mmdlook.json / the .mtl: Save keeps it (so does saving the level).") : QString());
	m_pSave->setEnabled(dirty);
	m_pRevert->setEnabled(dirty);
}

void CMmdMaterialPane::RefreshLevelCombo()
{
	MmdLook::CSession* s = Session();
	m_updating = true;
	m_pLevel->clear();
	QString info;
	if (s)
	{
		m_pLevel->addItem(tr("Character (all parts)"), "c");
		std::map<std::string, int> counts;
		for (const MmdLook::SSubMaterial& sub : s->Subs())
			if (sub.tunable)
				++counts[s->GroupOf(sub)];
		for (int g = 0; g < mmd::look::kGroupCount; ++g)
		{
			const std::string id = mmd::look::kGroups[g];
			const bool set = s->Look().groups.count(id) != 0;
			m_pLevel->addItem(tr("Group: %1 (%2)%3").arg(tr(mmd::look::GroupLabel(id))).arg(counts[id]).arg(set ? QString::fromUtf8(" \xE2\x97\x8F") : QString()),
			                  QString("g:") + id.c_str());
		}
		for (const MmdLook::SSubMaterial& sub : s->Subs())
			if (sub.tunable)
			{
				const bool set = s->Look().materials.count(sub.name) != 0;
				m_pLevel->addItem(tr("    %1%2").arg(QString::fromUtf8(sub.name.c_str())).arg(set ? QString::fromUtf8(" \xE2\x97\x8F") : QString()),
				                  QString("m:") + QString::fromUtf8(sub.name.c_str()));
			}
		const QString want = m_level == ELevel::Character ? QString("c") : (m_level == ELevel::Group ? "g:" : "m:") + QString::fromUtf8(m_levelKey.c_str());
		m_pLevel->setCurrentIndex(std::max(0, m_pLevel->findData(want)));
		if (m_level == ELevel::Character)
			info = tr("Applies to every part unless a group or a sub-material sets its own value (%1 marks a value that differs from the default).").arg(QString::fromUtf8("\xE2\x97\x8F"));
		else if (m_level == ELevel::Group)
			info = tr("%1: %2 sub-material(s). Tick a parameter to set it for this group only; unticked ones follow the character.")
			       .arg(tr(mmd::look::GroupLabel(m_levelKey))).arg(counts[m_levelKey]);
		else if (const MmdLook::SSubMaterial* pSub = s->Sub(m_levelKey))
			info = tr("%1 (%2) in %3, %4. Tick a parameter to set it for this sub-material only; unticked ones follow %3 / the character.")
			       .arg(QString::fromUtf8(pSub->name.c_str()), pSub->pmxName, tr(mmd::look::GroupLabel(s->GroupOf(*pSub))), QString::fromUtf8(pSub->shader.c_str()));
	}
	m_updating = false;
	m_pLevelInfo->setText(info);
}

void CMmdMaterialPane::RefreshValues()
{
	MmdLook::CSession* s = Session();
	m_updating = true;
	int shown[MmdLook::eSection_Count] = {};
	for (SRow& r : m_rows)
	{
		const MmdLook::SParamDef* pDef = s ? s->Param(r.param) : nullptr;
		const bool                visible = pDef && ParamShown(*pDef);
		r.pHost->setVisible(visible);
		if (!visible)
			continue;
		++shown[pDef->section];
		bool        setHere = false;
		Value       base;
		const Value v = ShownValue(*pDef, &setHere, &base);
		r.pOverride->setVisible(m_level != ELevel::Character);
		r.pOverride->setChecked(setHere);
		const bool differs = v != base;
		r.pMark->setText(differs ? QString("<span style='color:%1'>\xE2\x97\x8F</span>").arg(kMarkColor) : QString());
		r.pMark->setToolTip(differs ? tr("Differs from the default (%1)").arg(ValueText(base)) : QString());
		QFont f = r.pLabel->font();
		f.setBold(setHere);
		r.pLabel->setFont(f);
		r.pLabel->setEnabled(m_level == ELevel::Character || setHere);
		r.pReset->setEnabled(setHere);
		if (r.pSlider)
		{
			if (!r.pSlider->isSliderDown())
				r.pSlider->setValue(int(std::round((v.v[0] - pDef->minV) / std::max(1e-6f, pDef->maxV - pDef->minV) * kSliderSteps)));
			if (!r.pSpin->hasFocus())
				r.pSpin->setValue(v.v[0]);
		}
		if (r.pToggle)
			r.pToggle->setChecked(v.v[0] >= 0.5f);
		if (r.pChoice)
			r.pChoice->setCurrentIndex(qBound(0, int(v.v[0] + 0.5f), r.pChoice->count() - 1));
		if (r.pColor)
		{
			const QColor c = DisplayColor(v);
			r.pColor->setStyleSheet(QString("QPushButton { background: %1; border: 1px solid #202020; color: %2; }").arg(c.name(), c.lightnessF() > 0.55 ? "#101010" : "#e0e0e0"));
			r.pColor->setText(c.name().toUpper());
		}
	}
	m_pOutlineComponent->setVisible(m_level == ELevel::Character);
	if (m_level == ELevel::Character && s && s->TunableCount() > 0)
		++shown[MmdLook::eSection_Outline];
	for (int k = 0; k < MmdLook::eSection_Count; ++k)
		m_pSections[k]->setVisible(shown[k] > 0);
	m_updating = false;
	m_pPartsFrame->setVisible(s != nullptr);
}

void CMmdMaterialPane::RefreshTree()
{
	MmdLook::CSession* s = Session();
	const QString current = m_level == ELevel::Group ? "g:" + QString::fromUtf8(m_levelKey.c_str())
	                        : m_level == ELevel::Material ? "m:" + QString::fromUtf8(m_levelKey.c_str()) : QString();
	m_pTree->clear();
	if (!s)
		return;
	QPointer<CMmdMaterialPane> self(this);
	for (int g = 0; g < mmd::look::kGroupCount; ++g)
	{
		const std::string id = mmd::look::kGroups[g];
		QTreeWidgetItem*  pGroup = new QTreeWidgetItem(m_pTree);
		int               n = 0;
		for (const MmdLook::SSubMaterial& sub : s->Subs())
		{
			if (s->GroupOf(sub) != id)
				continue;
			++n;
			QTreeWidgetItem* pItem = new QTreeWidgetItem(pGroup);
			const bool       moved = s->Look().moved.count(sub.name) != 0;
			const bool       set = s->Look().materials.count(sub.name) != 0;
			pItem->setText(0, QString::fromUtf8(sub.name.c_str()) + (set ? QString::fromUtf8(" \xE2\x97\x8F") : QString()) + (moved ? tr("  (moved)") : QString()));
			pItem->setText(1, QString::fromUtf8(sub.shader.c_str()));
			pItem->setData(0, Qt::UserRole, "m:" + QString::fromUtf8(sub.name.c_str()));
			pItem->setToolTip(0, tr("%1\nPMX: %2\nAutomatic group: %3%4%5").arg(QString::fromUtf8(sub.name.c_str()), sub.pmxName, tr(mmd::look::GroupLabel(sub.autoGroup)),
			                                                                  moved ? tr("\nMoved here by you") : QString(), sub.tunable ? QString() : tr("\nNot tunable: not MmdShade / MmdFlat")));
			if (!sub.tunable)
				pItem->setForeground(0, QColor(120, 120, 120));
			// thumbnail of the source texture (read once on the IO queue), the diffuse colour until then
			auto thumb = Thumbs().find(sub.textureAbs);
			pItem->setIcon(0, thumb != Thumbs().end() ? thumb->second : ChipIcon(sub.chip));
			if (!sub.textureAbs.isEmpty() && thumb == Thumbs().end() && !ThumbsPending().count(sub.textureAbs))
			{
				const QString path = sub.textureAbs;
				ThumbsPending().insert(path);
				ThreadingUtils::AsyncQueue([self, path]()
				{
					QImage img(path);
					if (!img.isNull())
						img = img.scaled(14, 14, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
					ThreadingUtils::PostOnMainThread([self, path, img]()
					{
						Thumbs()[path] = img.isNull() ? QIcon() : QIcon(QPixmap::fromImage(img));
						if (self)
							self->RefreshTree();
					});
				});
			}
			if (pItem->data(0, Qt::UserRole).toString() == current)
				pItem->setSelected(true);
		}
		const bool set = s->Look().groups.count(id) != 0;
		pGroup->setText(0, tr("%1 (%2)%3").arg(tr(mmd::look::GroupLabel(id))).arg(n).arg(set ? QString::fromUtf8(" \xE2\x97\x8F") : QString()));
		pGroup->setData(0, Qt::UserRole, QString("g:") + id.c_str());
		QFont f = pGroup->font(0);
		f.setBold(true);
		pGroup->setFont(0, f);
		pGroup->setExpanded(true);
		if (pGroup->data(0, Qt::UserRole).toString() == current)
			pGroup->setSelected(true);
	}
	// height: every row visible (the pane scrolls, not the list)
	int rows = 0;
	for (QTreeWidgetItemIterator it(m_pTree); *it; ++it)
		++rows;
	m_pTree->setFixedHeight(std::max(120, (rows + 1) * (m_pTree->fontMetrics().height() + 6) + 8));
}

void CMmdMaterialPane::RefreshWarnings()
{
	MmdLook::CSession* s = Session();
	QStringList        lines;
	if (s)
	{
		for (const MmdLook::SCvarOverride& o : MmdLook::ActiveCvarOverrides(*s))
			lines << tr("<b>%1 = %2</b> overrides %3 on every material").arg(o.cvar).arg(double(o.value)).arg(o.param.toHtmlEscaped());
		if (s->TunableCount() == 0)
			lines << tr("This character's materials are Illum: choose MmdShade or MmdFlat above to tune them.");
	}
	m_pWarn->setText(lines.join("<br>"));
	m_pWarnHost->setVisible(!lines.isEmpty());
	m_pWarnClear->setVisible(s && !MmdLook::ActiveCvarOverrides(*s).empty());
	char key[512] = {};
	if (Plugin() && s && s->ShaderSummary().compare("MmdFlat", Qt::CaseInsensitive) != 0)
		Plugin()->GetToonKeyOverrides(key, sizeof(key));
	m_pKeyLine->setText(key[0] ? tr("Key light overrides - %1 (these sliders show no change while it does)").arg(QString::fromUtf8(key).toHtmlEscaped()) : QString());
	m_pKeyLine->setVisible(key[0] != 0);
}

// ---------------------------------------------------------------------------------------------
// Edits

void CMmdMaterialPane::SetValue(const std::string& param, const Value& v, const char* szUndo)
{
	MmdLook::CSession* s = Session();
	if (!s || m_updating)
		return;
	const mmd::look::Look before = s->Look();
	mmd::look::Look       l = before;
	(*mmd::look::LevelMap(l, LookLevel(), LevelKey(), true))[param] = v;
	s->SetLook(l);
	if (szUndo && !m_dragging)
	{
		const MmdLook::SParamDef* pDef = s->Param(param);
		MmdLook::RecordUndo(*s, before, QtUtil::ToString(tr("MMD Material: %1").arg(pDef ? pDef->label : QString())).c_str());
	}
	if (m_dragging)
	{
		// a drag: the rows and the dirty mark only (the level list and the part list follow on release)
		RefreshHeader();
		RefreshValues();
		m_shownSerial = s->Serial();
	}
	else
		RefreshAll();
}

void CMmdMaterialPane::ResetValue(const std::string& param)
{
	MmdLook::CSession* s = Session();
	if (!s)
		return;
	const mmd::look::Look before = s->Look();
	mmd::look::Look       l = before;
	if (mmd::look::ValueMap* pMap = mmd::look::LevelMap(l, LookLevel(), LevelKey(), false))
		pMap->erase(param);
	s->SetLook(l);
	const MmdLook::SParamDef* pDef = s->Param(param);
	MmdLook::RecordUndo(*s, before, QtUtil::ToString(tr("MMD Material: reset %1").arg(pDef ? pDef->label : QString())).c_str());
	RefreshAll();
}

void CMmdMaterialPane::BeginDrag()
{
	if (MmdLook::CSession* s = Session())
	{
		m_dragBefore = s->Look();
		m_dragging = true;
	}
}

void CMmdMaterialPane::EndDrag(const std::string& param)
{
	if (!m_dragging)
		return;
	m_dragging = false;
	if (MmdLook::CSession* s = Session())
	{
		const MmdLook::SParamDef* pDef = s->Param(param);
		MmdLook::RecordUndo(*s, m_dragBefore, QtUtil::ToString(tr("MMD Material: %1").arg(pDef ? pDef->label : QString())).c_str());
	}
	RefreshAll();
}

void CMmdMaterialPane::OnColorClicked(const std::string& param)
{
	MmdLook::CSession* s = Session();
	const MmdLook::SParamDef* pDef = s ? s->Param(param) : nullptr;
	if (!pDef)
		return;
	const Value     start = ShownValue(*pDef, nullptr, nullptr);
	const float     alpha = start.n > 3 ? start.v[3] : 1.0f;
	QColorDialog    dlg(DisplayColor(start), this);
	dlg.setWindowTitle(pDef->label);
	BeginDrag();
	connect(&dlg, &QColorDialog::currentColorChanged, this, [this, param, alpha](const QColor& c) { SetValue(param, FromDisplay(c, alpha), nullptr); });
	if (dlg.exec() == QDialog::Accepted)
	{
		SetValue(param, FromDisplay(dlg.selectedColor(), alpha), nullptr);
		EndDrag(param);
	}
	else
	{
		m_dragging = false;
		s->SetLook(m_dragBefore);
		RefreshAll();
	}
}

void CMmdMaterialPane::MoveToGroup(const std::string& material, const std::string& group)
{
	MmdLook::CSession* s = Session();
	const MmdLook::SSubMaterial* pSub = s ? s->Sub(material) : nullptr;
	if (!pSub)
		return;
	const mmd::look::Look before = s->Look();
	mmd::look::Look       l = before;
	const std::string     to = group.empty() ? pSub->autoGroup : group;
	l.assign[material] = to;
	if (to == pSub->autoGroup)
		l.moved.erase(material);
	else
		l.moved.insert(material);
	s->SetLook(l);
	MmdLook::RecordUndo(*s, before, "MMD Material: move to group");
	RefreshAll();
}

void CMmdMaterialPane::OnSave()
{
	MmdLook::CSession* s = Session();
	QString            error;
	if (!s)
		return;
	if (s->Save(error))
	{
		m_mtlStamp = MmdParams::CParamDoc::FileStamp(QtUtil::ToString(s->MtlAbs()).c_str());
		m_pStatus->setText(tr("Saved %1 and %2.mtl.").arg(QFileInfo(s->LookAbs()).fileName(), s->ModelName()));
	}
	else
		m_pStatus->setText(tr("<span style='color:#e06c60'>Not saved: %1</span>").arg(error.toHtmlEscaped()));
	RefreshAll();
}

void CMmdMaterialPane::OnRevert()
{
	MmdLook::CSession* s = Session();
	if (!s)
		return;
	const mmd::look::Look before = s->Look();
	QString               error;
	if (!s->Revert(error))
		m_pStatus->setText(tr("<span style='color:#e06c60'>%1</span>").arg(error.toHtmlEscaped()));
	else
	{
		MmdLook::RecordUndo(*s, before, "MMD Material: revert");
		m_pStatus->setText(tr("Back to the saved look."));
	}
	RefreshAll();
}

void CMmdMaterialPane::OnShaderChosen(int index)
{
	MmdLook::CSession* s = Session();
	if (m_updating || !s || index < 0 || m_shaderBusy)
		return;
	const QString shader = m_pShader->itemData(index).toString();
	if (shader.compare(s->ShaderSummary(), Qt::CaseInsensitive) == 0 || (shader == "illum" && s->TunableCount() == 0))
		return;
	if (s->Dirty())
	{
		QString error;
		if (!s->Save(error))
		{
			m_pStatus->setText(tr("<span style='color:#e06c60'>Not switched: the look could not be saved first (%1)</span>").arg(error.toHtmlEscaped()));
			return;
		}
	}
	m_shaderBusy = true;
	m_pStatus->setText(tr("Writing the materials with %1...").arg(m_pShader->itemText(index)));
	RefreshHeader();
	QPointer<CMmdMaterialPane> self(this);
	const std::string cdf = m_cdf;
	CMmdToolPane::SwitchMaterialShader(m_cdf, m_sourcePmx, shader, [self, cdf](const QString& error)
	{
		if (!self)
			return;
		self->m_shaderBusy = false;
		if (!error.isEmpty())
			self->m_pStatus->setText(tr("<span style='color:#e06c60'>Not switched: %1</span>").arg(error.toHtmlEscaped()));
		else if (MmdLook::CSession* s = MmdLook::CSession::Get(cdf, false))
		{
			QString e;
			s->Reload(e);
			self->m_mtlStamp = MmdParams::CParamDoc::FileStamp(QtUtil::ToString(s->MtlAbs()).c_str());
			self->m_pStatus->setText(e.isEmpty() ? tr("Materials switched; the look is applied.") : e);
		}
		self->m_builtFor = nullptr;
		self->RefreshAll();
	});
}

// ---------------------------------------------------------------------------------------------
// Presets, copy / paste

void CMmdMaterialPane::FillPresetMenu()
{
	m_pPresetMenu->clear();
	MmdLook::CSession* s = Session();
	m_pPresetMenu->addSection(tr("Built-in"));
	for (const auto& p : MmdLook::BuiltinPresets())
	{
		const mmd::look::Look look = p.second;
		const QString         name = p.first;
		m_pPresetMenu->addAction(name, [this, look, name]() { ApplyPreset(look, name); })->setEnabled(s != nullptr);
	}
	const QDir dir(MmdLook::PresetFolder());
	const QStringList files = dir.entryList(QStringList() << "*.json", QDir::Files, QDir::Name);
	if (!files.isEmpty())
		m_pPresetMenu->addSection(tr("Saved"));
	for (const QString& f : files)
	{
		const QString path = dir.absoluteFilePath(f);
		m_pPresetMenu->addAction(QFileInfo(f).completeBaseName(), [this, path]()
		{
			QFile           file(path);
			mmd::look::Look look;
			std::string     error;
			if (file.open(QIODevice::ReadOnly) && mmd::look::Read(file.readAll().toStdString(), look, error))
				ApplyPreset(look, QFileInfo(path).completeBaseName());
			else
				m_pStatus->setText(tr("<span style='color:#e06c60'>%1: %2</span>").arg(QFileInfo(path).fileName(), QString::fromStdString(error)));
		})->setEnabled(s != nullptr);
	}
	m_pPresetMenu->addSeparator();
	m_pPresetMenu->addAction(tr("Save Look as Preset..."), [this]()
	{
		bool          ok = false;
		const QString name = QInputDialog::getText(this, tr("Save Look as Preset"), tr("Preset name:"), QLineEdit::Normal, Session() ? Session()->ModelName() : QString(), &ok);
		QString       error;
		if (ok && !name.trimmed().isEmpty())
			m_pStatus->setText(SavePreset(name.trimmed(), error) ? tr("Preset '%1' saved in %2.").arg(name.trimmed(), MmdLook::PresetFolder())
			                                                     : tr("<span style='color:#e06c60'>%1</span>").arg(error.toHtmlEscaped()));
	})->setEnabled(s != nullptr);
	m_pPresetMenu->addAction(tr("Load Preset File..."), [this]()
	{
		const QString path = QFileDialog::getOpenFileName(this, tr("Load Look Preset"), MmdLook::PresetFolder(), tr("Look presets (*.json)"));
		if (path.isEmpty())
			return;
		QFile           file(path);
		mmd::look::Look look;
		std::string     error;
		if (file.open(QIODevice::ReadOnly) && mmd::look::Read(file.readAll().toStdString(), look, error))
			ApplyPreset(mmd::look::PresetOf(look), QFileInfo(path).completeBaseName());
		else
			m_pStatus->setText(tr("<span style='color:#e06c60'>%1: %2</span>").arg(QFileInfo(path).fileName(), QString::fromStdString(error)));
	})->setEnabled(s != nullptr);
	m_pPresetMenu->addSeparator();
	m_pPresetMenu->addAction(tr("Copy Look"), [this]() { CopyLook(); })->setEnabled(s != nullptr);
	m_pPresetMenu->addAction(tr("Paste Look"), [this]()
	{
		QString error;
		if (!PasteLook(error))
			m_pStatus->setText(tr("<span style='color:#e06c60'>%1</span>").arg(error.toHtmlEscaped()));
	})->setEnabled(s != nullptr);
	m_pPresetMenu->addSeparator();
	m_pPresetMenu->addAction(tr("Reset Whole Look"), [this]()
	{
		ApplyPreset(mmd::look::Look(), tr("defaults"));
		if (MmdLook::CSession* s = Session())
		{
			const mmd::look::Look before = s->Look();
			mmd::look::Look       l = before;
			l.materials.clear();
			s->SetLook(l);
			MmdLook::RecordUndo(*s, before, "MMD Material: reset sub-materials");
			RefreshAll();
		}
	})->setEnabled(s != nullptr);
}

void CMmdMaterialPane::ApplyPreset(const mmd::look::Look& preset, const QString& name)
{
	MmdLook::CSession* s = Session();
	if (!s)
		return;
	const mmd::look::Look before = s->Look();
	mmd::look::Look       l = before;
	mmd::look::ApplyPreset(l, preset);
	s->SetLook(l);
	MmdLook::RecordUndo(*s, before, QtUtil::ToString(tr("MMD Material: preset %1").arg(name)).c_str());
	m_pStatus->setText(tr("Preset '%1' applied (character and group levels; sub-material values kept).").arg(name));
	RefreshAll();
}

bool CMmdMaterialPane::SavePreset(const QString& name, QString& error)
{
	MmdLook::CSession* s = Session();
	if (!s)
		return false;
	QDir().mkpath(MmdLook::PresetFolder());
	QString file = name;
	file.replace(QRegExp("[^A-Za-z0-9 _\\-\\.]"), "_");
	QSaveFile f(MmdLook::PresetFolder() + "/" + file + ".json");
	const std::string text = mmd::look::Write(mmd::look::PresetOf(s->Look()), name.toUtf8().constData());
	if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size()) || !f.commit())
	{
		error = tr("cannot write %1").arg(f.fileName());
		return false;
	}
	return true;
}

void CMmdMaterialPane::CopyLook()
{
	if (MmdLook::CSession* s = Session())
	{
		m_copied = QString::fromStdString(mmd::look::Write(mmd::look::PresetOf(s->Look()), s->ModelName().toUtf8().constData()));
		QApplication::clipboard()->setText(m_copied);
		m_pStatus->setText(tr("Look of %1 copied (character and group levels).").arg(s->ModelName()));
	}
}

bool CMmdMaterialPane::PasteLook(QString& error)
{
	QString text = QApplication::clipboard()->text();
	if (!text.contains("mmd-material-look"))
		text = m_copied;
	mmd::look::Look look;
	std::string     e, name;
	if (text.isEmpty() || !mmd::look::Read(text.toStdString(), look, e, &name))
	{
		error = text.isEmpty() ? tr("nothing copied (Copy Look on another character first)") : QString::fromStdString(e);
		return false;
	}
	ApplyPreset(mmd::look::PresetOf(look), tr("pasted from %1").arg(QString::fromUtf8(name.c_str())));
	return true;
}

void CMmdMaterialPane::ClearCvars()
{
	MmdLook::CSession* s = Session();
	if (!s)
		return;
	for (const MmdLook::SCvarOverride& o : MmdLook::ActiveCvarOverrides(*s))
		if (ICVar* p = gEnv->pConsole->GetCVar(QtUtil::ToString(o.cvar).c_str()))
		{
			p->Set(o.neutral);
			CryLogAlways("[EditorMMD] MMD Material: %s = %g (use the material values)", p->GetName(), double(o.neutral));
		}
	RefreshWarnings();
}

// ---------------------------------------------------------------------------------------------
// The component's outline

template<typename TFunc>
void CMmdMaterialPane::UndoableEntityEdit(const char* szWhat, TFunc func)
{
	CBaseObject* pObject = EditorObject();
	if (pObject)
	{
		CUndo undo(szWhat);
		pObject->StoreUndo(szWhat);
		func();
		pObject->SetModified(false, false);
		pObject->UpdateUIVars();
	}
	else
		func();
}

void CMmdMaterialPane::OnOutlineMode(int mode)
{
	IEntity* pEntity = Entity();
	if (m_updating || !pEntity || !Plugin())
		return;
	UndoableEntityEdit("MMD Model outline", [&]() { Plugin()->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetOutline, float(mode)); });
}

void CMmdMaterialPane::OnOutlineWidthMoved(int v)
{
	IEntity* pEntity = Entity();
	if (m_updating || !pEntity || !Plugin())
		return;
	m_pOutlineWidthValue->setText(QString("x%1").arg(double(v) / 100.0, 0, 'f', 2));
	if (m_pOutlineWidth->isSliderDown())
		Plugin()->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetOutlineWidth, float(v) / 100.0f);   // live; one undo step on release
	else
		UndoableEntityEdit("MMD Model outline width", [&]() { Plugin()->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetOutlineWidth, float(v) / 100.0f); });
}

void CMmdMaterialPane::OnOutlineWidthReleased()
{
	IEntity* pEntity = Entity();
	if (!pEntity || !Plugin())
		return;
	const float v = float(m_pOutlineWidth->value()) / 100.0f;
	if (m_outlineWidthBefore > 0.0f)
		Plugin()->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetOutlineWidth, m_outlineWidthBefore);   // the undo snapshot takes the old value
	UndoableEntityEdit("MMD Model outline width", [&]() { Plugin()->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetOutlineWidth, v); });
	m_outlineWidthBefore = -1.0f;
}

// ---------------------------------------------------------------------------------------------
// Automation (mmd_look)

QString CMmdMaterialPane::Dump() const
{
	MmdLook::CSession* s = Session();
	QString            o = "{\n";
	IEntity*           pEntity = Entity();
	o += QString("  \"entity\": \"%1\",\n  \"cdf\": \"%2\",\n").arg(pEntity ? QString::fromUtf8(pEntity->GetName()) : QString(), QString::fromUtf8(m_cdf.c_str()));
	o += QString("  \"level\": \"%1\",\n  \"levelKey\": \"%2\",\n").arg(m_level == ELevel::Character ? "character" : m_level == ELevel::Group ? "group" : "material",
	                                                                   QString::fromUtf8(m_levelKey.c_str()));
	if (s)
	{
		o += QString("  \"dirty\": %1,\n  \"shader\": \"%2\",\n").arg(s->Dirty() ? "true" : "false", s->ShaderSummary());
		o += QString("  \"warning\": \"%1\",\n  \"keyLine\": \"%2\",\n").arg(m_pWarnHost->isVisible() ? m_pWarn->text().replace('"', '\'') : QString(),
		                                                                    m_pKeyLine->isVisible() ? m_pKeyLine->text().replace('"', '\'') : QString());
		int visible = 0;
		for (const SRow& r : m_rows)
			visible += r.pHost->isVisibleTo(m_pSectionsHost) ? 1 : 0;
		o += QString("  \"rowsVisible\": %1,\n").arg(visible);
		o += "  \"look\": " + QString::fromStdString(mmd::look::Write(s->Look())).trimmed().replace("\n", "\n  ") + ",\n";
		o += "  \"effective\": {\n";
		bool first = true;
		for (const MmdLook::SSubMaterial& sub : s->Subs())
		{
			if (!sub.tunable)
				continue;
			o += QString(first ? "" : ",\n") + QString("    \"%1\": { \"group\": \"%2\"").arg(QString::fromUtf8(sub.name.c_str()), QString::fromUtf8(s->GroupOf(sub).c_str()));
			first = false;
			for (const auto& kv : sub.baseline)
				o += QString(", \"%1\": \"%2\"").arg(QString::fromUtf8(kv.first.c_str()), ValueText(s->Effective(sub, kv.first)));
			o += " }";
		}
		o += "\n  }\n";
	}
	else
		o += QString("  \"error\": \"%1\"\n").arg(m_loadError);
	o += "}\n";
	return o;
}

bool CMmdMaterialPane::Automation(const std::vector<string>& a, string& reply)
{
	auto arg = [&a](size_t i) { return i < a.size() ? a[i] : string(); };
	const string cmd = arg(0);
	MmdLook::CSession* s = Session();
	auto rowOf = [this](const string& param) -> SRow* {
		for (SRow& r : m_rows)
			if (!stricmp(r.param.c_str(), param.c_str()))
				return &r;
		return nullptr;
	};
	auto parse = [&](const string& text, const MmdLook::SParamDef& def) { return mmd::look::ParseMtlText(text.c_str(), def.components); };
	if (cmd == "bind")
	{
		IEntity* pEntity = gEnv->pEntitySystem->FindEntityByName(arg(1).c_str());
		if (!pEntity)
		{
			reply = "no entity " + arg(1);
			return false;
		}
		m_pFollow->setChecked(false);
		Bind(pEntity->GetId());
		reply = Session() ? "bound " + arg(1) : "bound, no look: " + QtUtil::ToString(m_loadError);
		return Session() != nullptr;
	}
	if (cmd == "follow")
	{
		m_pFollow->setChecked(arg(1) != "0");
		reply = "follow " + arg(1);
		return true;
	}
	if (!s)
	{
		reply = "no character bound";
		return false;
	}
	if (cmd == "level")
	{
		const string k = arg(1);
		if (k.empty() || k == "character")
			SetLevel(ELevel::Character, std::string());
		else if (mmd::look::IsGroup(k.c_str()))
			SetLevel(ELevel::Group, k.c_str());
		else if (s->Sub(k.c_str()))
			SetLevel(ELevel::Material, k.c_str());
		else
		{
			reply = "no level " + k;
			return false;
		}
		reply = "level " + k;
		return true;
	}
	if (cmd == "set" || cmd == "drag" || cmd == "reset" || cmd == "override")
	{
		const MmdLook::SParamDef* pDef = s->Param(arg(1).c_str());
		if (!pDef || !rowOf(arg(1)))
		{
			reply = "no parameter " + arg(1);
			return false;
		}
		if (cmd == "set")
			SetValue(pDef->name, parse(arg(2), *pDef), "MMD Material");
		else if (cmd == "reset")
			ResetValue(pDef->name);
		else if (cmd == "override")
		{
			if (arg(2) == "0")
				ResetValue(pDef->name);
			else
				SetValue(pDef->name, ShownValue(*pDef, nullptr, nullptr), "MMD Material override");
		}
		else
		{
			// drag <param> <from> <to> <ticks>: the slider's own path - pressed, N value changes, released = one undo step
			SRow* pRow = rowOf(arg(1));
			if (!pRow->pSlider)
			{
				reply = "not a slider";
				return false;
			}
			const float from = float(atof(arg(2).c_str())), to = float(atof(arg(3).c_str()));
			const int   ticks = std::max(1, atoi(arg(4).c_str()));
			BeginDrag();
			for (int i = 0; i <= ticks; ++i)
			{
				const float v = from + (to - from) * float(i) / float(ticks);
				SetValue(pDef->name, Value(v), nullptr);
			}
			EndDrag(pDef->name);
		}
		reply = cmd + " " + arg(1) + " -> " + QtUtil::ToString(ValueText(ShownValue(*pDef, nullptr, nullptr)));
		return true;
	}
	if (cmd == "move")
	{
		if (!s->Sub(arg(1).c_str()))
		{
			reply = "no sub-material " + arg(1);
			return false;
		}
		MoveToGroup(arg(1).c_str(), arg(2) == "auto" ? std::string() : std::string(arg(2).c_str()));
		reply = "moved " + arg(1) + " to " + s->GroupOf(*s->Sub(arg(1).c_str())).c_str();
		return true;
	}
	if (cmd == "save")
	{
		OnSave();
		reply = s->Dirty() ? "NOT saved" : "saved";
		return !s->Dirty();
	}
	if (cmd == "revert")
	{
		OnRevert();
		reply = "reverted";
		return true;
	}
	if (cmd == "undo" || cmd == "redo")
	{
		if (cmd == "undo")
			GetIEditor()->GetIUndoManager()->Undo();
		else
			GetIEditor()->GetIUndoManager()->Redo();
		RefreshAll();
		reply = cmd + " done";
		return true;
	}
	if (cmd == "preset")
	{
		const QString want = QtUtil::ToQString(arg(1)).replace('_', ' ');
		for (const auto& p : MmdLook::BuiltinPresets())
			if (p.first.startsWith(want, Qt::CaseInsensitive))
			{
				ApplyPreset(p.second, p.first);
				reply = "preset " + QtUtil::ToString(p.first);
				return true;
			}
		QString path = QtUtil::ToQString(arg(1));
		if (!QFileInfo(path).isAbsolute())
			path = MmdLook::PresetFolder() + "/" + path + (path.endsWith(".json") ? "" : ".json");
		QFile           f(path);
		mmd::look::Look look;
		std::string     error;
		if (!f.open(QIODevice::ReadOnly) || !mmd::look::Read(f.readAll().toStdString(), look, error))
		{
			reply = "cannot read preset " + QtUtil::ToString(path) + " " + error.c_str();
			return false;
		}
		ApplyPreset(mmd::look::PresetOf(look), QFileInfo(path).completeBaseName());
		reply = "preset " + QtUtil::ToString(path);
		return true;
	}
	if (cmd == "presetsave")
	{
		QString error;
		const bool ok = SavePreset(QtUtil::ToQString(arg(1)), error);
		reply = ok ? "preset saved in " + QtUtil::ToString(MmdLook::PresetFolder()) : QtUtil::ToString(error);
		return ok;
	}
	if (cmd == "copy")
	{
		CopyLook();
		reply = "copied";
		return true;
	}
	if (cmd == "paste")
	{
		QString error;
		const bool ok = PasteLook(error);
		reply = ok ? "pasted" : QtUtil::ToString(error);
		return ok;
	}
	if (cmd == "shader")
	{
		const int i = m_pShader->findData(QtUtil::ToQString(arg(1)));
		if (i < 0)
		{
			reply = "shader illum|mmdflat|mmdshade";
			return false;
		}
		OnShaderChosen(i);
		reply = "switching to " + arg(1);
		return true;
	}
	if (cmd == "outline")
	{
		const int m = arg(1) == "off" ? 0 : arg(1) == "inside" ? 1 : 2;
		OnOutlineMode(m);
		reply = "outline " + arg(1);
		return true;
	}
	if (cmd == "clearcvars")
	{
		ClearCvars();
		reply = "cvars cleared";
		return true;
	}
	if (cmd == "collapse")
	{
		// collapse <section index|parts> 0|1
		const bool on = arg(2) != "0";
		if (arg(1) == "parts")
			m_pPartsFrame->SetCollapsed(on);
		else if (atoi(arg(1).c_str()) >= 0 && atoi(arg(1).c_str()) < MmdLook::eSection_Count)
			m_pSections[atoi(arg(1).c_str())]->SetCollapsed(on);
		reply = "collapse " + arg(1);
		return true;
	}
	if (cmd == "probe")
	{
		// probe <param> [sub index]: the live value in the .mtl's engine material and in the materials the character's skin
		// attachments draw with (test aid: is the edit where the renderer reads it?)
		const int    sub = arg(2).empty() ? 0 : atoi(arg(2).c_str());
		IMaterial*   pMtl = gEnv->p3DEngine->GetMaterialManager()->FindMaterial(s->MtlGame().c_str());
		auto         value = [&](IMaterial* m) -> string {
			IMaterial* pSub = m && sub < m->GetSubMtlCount() ? m->GetSubMtl(sub) : nullptr;
			IRenderShaderResources* pRes = pSub ? pSub->GetShaderItem().m_pShaderResources : nullptr;
			if (!pRes)
				return "-";
			DynArrayRef<SShaderParam>& params = pRes->GetParameters();
			for (int i = 0; i < params.size(); ++i)
				if (!stricmp(params[i].m_Name, arg(1).c_str()))
					return string().Format("%g,%g,%g (%s %s)", params[i].m_Value.m_Color[0], params[i].m_Value.m_Color[1], params[i].m_Value.m_Color[2],
					                       pSub->GetShaderItem().m_pShader ? pSub->GetShaderItem().m_pShader->GetName() : "?", pSub->GetName());
			return string().Format("unset (%s)", pSub->GetShaderItem().m_pShader ? pSub->GetShaderItem().m_pShader->GetName() : "?");
		};
		reply = string().Format("mtl %p %s = %s;", (void*)pMtl, s->MtlGame().c_str(), value(pMtl).c_str());
		IEntity* pEntity = Entity();
		for (int slot = 0; pEntity && slot < pEntity->GetSlotCount(); ++slot)
			if (ICharacterInstance* pChar = pEntity->GetCharacter(slot))
				if (IAttachmentManager* pMan = pChar->GetIAttachmentManager())
					for (int a = 0; a < pMan->GetAttachmentCount(); ++a)
					{
						IAttachment*       pAtt = pMan->GetInterfaceByIndex(a);
						IAttachmentObject* pObj = pAtt ? pAtt->GetIAttachmentObject() : nullptr;
						if (!pObj || (pAtt->GetType() != CA_SKIN && pAtt->GetType() != CA_VCLOTH))
							continue;
						IMaterial* pBase = pObj->GetBaseMaterial(0);
						IMaterial* pRepl = pObj->GetReplacementMaterial(0);
						reply += string().Format(" %s: base %p%s = %s, repl %p = %s;", pAtt->GetName(), (void*)pBase, pBase == pMtl ? "(mtl)" : "", value(pBase).c_str(),
						                         (void*)pRepl, value(pRepl).c_str());
					}
		return true;
	}
	if (cmd == "size")
	{
		// size <w> <h>: the pane's floating window (captures of a narrow dock)
		QWidget* pTop = window();
		if (pTop && !pTop->inherits("CEditorMainFrame") && atoi(arg(1).c_str()) > 0)
			pTop->resize(atoi(arg(1).c_str()), atoi(arg(2).c_str()));
		reply = pTop ? QtUtil::ToString(QString("window %1 x %2").arg(pTop->width()).arg(pTop->height())) : string("no window");
		return true;
	}
	if (cmd == "dump")
	{
		QSaveFile f(QtUtil::ToQString(arg(1)));
		const QByteArray bytes = Dump().toUtf8();
		const bool ok = f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit();
		reply = ok ? "dump " + arg(1) : "cannot write " + arg(1);
		return ok;
	}
	reply = "usage: mmd_look open | bind <entity> | follow 0|1 | level character|skin|eyes|hair|clothes|other|<sub-material> | set <param> <v|r,g,b,a> | "
	        "drag <param> <from> <to> <ticks> | reset <param> | override <param> 0|1 | move <sub-material> <group|auto> | save | revert | undo | redo | "
	        "preset <name|file> | presetsave <name> | copy | paste | shader illum|mmdflat|mmdshade | outline off|inside|outside | clearcvars | "
	        "collapse <0..4|parts> 0|1 | dump <file>";
	return false;
}
