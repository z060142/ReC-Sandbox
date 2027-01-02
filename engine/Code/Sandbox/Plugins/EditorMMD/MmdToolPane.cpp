#include "StdAfx.h"
#include "MmdToolPane.h"

#include "MmdImport.h"
#include "MmdLook.h"
#include "MmdRecordDialog.h"

#include <AssetSystem/AssetManager.h>

#include <Controls/QuestionDialog.h>
#include <FileDialogs/ExtensionFilter.h>
#include <FileDialogs/SystemFileDialog.h>
#include <IObjectManager.h>
#include <Objects/ISelectionGroup.h>
#include <IUndoManager.h>
#include <Objects/BaseObject.h>
#include <Objects/EntityObject.h>
#include <Material/Material.h>
#include <Material/MaterialManager.h>
#include <QtUtil.h>
#include <QtViewPane.h>
#include <Serialization/QPropertyTree/PropertyTree.h>
#include <ThreadingUtils.h>

#include <CryEntitySystem/IEntitySystem.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryRenderer/IShader.h>
#include <CrySerialization/IArchive.h>
#include <CryString/CryPath.h>
#include <CrySystem/ICryPluginManager.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QAbstractItemView>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPixmap>
#include <QSignalBlocker>
#include <QPointer>
#include <QPushButton>
#include <QRegExp>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QMenu>
#include <QPainter>
#include <QTimer>
#include <QToolButton>
#include <QWidgetAction>
#include <QTextStream>
#include <QVBoxLayout>

#include <ctime>

// Tools > MMD Tool. Unique: it follows the selection, a second one would show the same.
REGISTER_VIEWPANE_FACTORY(CMmdToolPane, "MMD Tool", "Tools", true)

namespace
{

CMmdToolPane* g_pPane = nullptr;

const float kFps = 30.0f;   // MMD frames per second

QString TimeText(float frame)
{
	const float s = std::max(0.0f, frame) / kFps;
	const int   m = int(s / 60.0f);
	return QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(double(s - 60.0f * float(m)), 5, 'f', 2, QChar('0'));
}

QString Unix(const QString& p) { return QDir::fromNativeSeparators(p); }

QString GameFolderOf(const std::string& game)
{
	const QString g = QString::fromUtf8(game.c_str());
	const int     slash = g.lastIndexOf('/');
	return slash < 0 ? QString() : g.left(slash);
}

//! "level CODE: message" lines of a converter report's diagnostics (warnings and errors only).
QStringList ReportWarnings(const QString& abs)
{
	QStringList out;
	QFile       f(abs);
	if (!f.open(QIODevice::ReadOnly))
		return out;
	const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
	for (const QJsonValue& v : doc.object().value("diagnostics").toArray())
	{
		const QJsonObject d = v.toObject();
		const QString     level = d.value("level").toString();
		if (level == "warning" || level == "error")
			out << level + " " + d.value("code").toString() + ": " + d.value("message").toString();
	}
	return out;
}

//! The editor's style sheet pads check boxes and buttons more than their size hint says: without a minimum width their text
//! is cut ("Secondary Motio") when the dock is narrow.
template<typename TWidget>
TWidget* Fit(TWidget* p, int extra)
{
	p->ensurePolished();
	p->setMinimumWidth(p->fontMetrics().width(p->text()) + extra);
	return p;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Construction

CMmdToolPane::CMmdToolPane(QWidget* pParent)
	: CDockableEditor(pParent)
{
	g_pPane = this;

	m_pEntityCombo = new QComboBox(this);
	m_pEntityCombo->setToolTip(tr("The MMD Model entities in the level. With Follow Selection the pane shows the selected one."));
	m_pEntityCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_pEntityCombo->setMinimumContentsLength(18);
	m_pFollow = new QCheckBox(this);
	m_pFollow->setChecked(true);
	m_pFollow->setToolTip(tr("Show the MMD Model entity selected in the level (Level Explorer or viewport)."));
	connect(m_pEntityCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, [this](int index)
	{
		if (index >= 0)
			Bind(EntityId(m_pEntityCombo->itemData(index).toUInt()));
	});
	connect(m_pFollow, &QCheckBox::toggled, this, [this](bool on)
	{
		m_follow = on;
		if (on)
			FollowSelection();
	});

	m_pHeader = new QLabel(this);
	m_pHeader->setWordWrap(true);

	QHBoxLayout* pTop = new QHBoxLayout();
	pTop->setContentsMargins(0, 0, 0, 0);
	pTop->setSpacing(8);
	pTop->addWidget(new QLabel(tr("Model Entity"), this));
	pTop->addWidget(m_pEntityCombo, 1);
	pTop->addWidget(Labeled(m_pFollow, tr("Follow Selection")));

	// upper part: model, playback, physics switches (scrolls in a short dock); lower part: the parameters
	QWidget*     pUpper = new QWidget(this);
	QVBoxLayout* pUpperLayout = new QVBoxLayout(pUpper);
	pUpperLayout->setContentsMargins(0, 0, 0, 0);
	pUpperLayout->setSpacing(6);
	pUpperLayout->addWidget(BuildModelGroup());
	pUpperLayout->addWidget(BuildPlaybackGroup());
	pUpperLayout->addWidget(BuildPhysicsGroup());
	pUpperLayout->addStretch(1);
	QScrollArea* pUpperScroll = new QScrollArea(this);
	pUpperScroll->setWidgetResizable(true);
	pUpperScroll->setFrameShape(QFrame::NoFrame);
	pUpperScroll->setWidget(pUpper);

	m_pSplitter = new QSplitter(Qt::Vertical, this);
	m_pSplitter->setChildrenCollapsible(false);
	m_pSplitter->addWidget(pUpperScroll);
	m_pSplitter->addWidget(BuildParamsGroup());
	m_pSplitter->setStretchFactor(0, 0);
	m_pSplitter->setStretchFactor(1, 1);

	m_pStatus = new QLabel(this);
	m_pStatus->setWordWrap(true);
	m_pStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
	// a fixed four lines (converter, last rebuild, warnings, motion error): the text changes when a rebuild starts and ends, and a
	// label that grew by a line squeezed the parameter box above it - a capture showed its rows at both places
	m_pStatus->setFixedHeight(4 * m_pStatus->fontMetrics().lineSpacing() + 4);
	m_pStatus->setAlignment(Qt::AlignLeft | Qt::AlignTop);

	m_pBody = new QWidget(this);
	QVBoxLayout* pBody = new QVBoxLayout(m_pBody);
	pBody->setContentsMargins(0, 0, 0, 0);
	pBody->addWidget(m_pSplitter, 1);

	QVBoxLayout* pMain = new QVBoxLayout();
	pMain->setContentsMargins(6, 6, 6, 6);
	pMain->setSpacing(6);
	pMain->addLayout(pTop);
	pMain->addWidget(m_pHeader);
	pMain->addWidget(m_pBody, 1);
	pMain->addWidget(m_pStatus);
	SetContent(pMain);

	GetIEditor()->RegisterNotifyListener(this);
	RefreshEntityList();
	FollowSelection();
	if (m_entityId == INVALID_ENTITYID && !m_listed.empty())
		Bind(m_listed.front());
	RefreshFromState(true);
	RefreshStatusLine();
}

CMmdToolPane::~CMmdToolPane()
{
	GetIEditor()->UnregisterNotifyListener(this);
	if (g_pPane == this)
		g_pPane = nullptr;
}

CMmdToolPane* CMmdToolPane::Instance()
{
	return g_pPane;
}

QWidget* CMmdToolPane::Labeled(QCheckBox* pCheck, const QString& text)
{
	QWidget*     pHost = new QWidget(this);
	QHBoxLayout* pLayout = new QHBoxLayout(pHost);
	pLayout->setContentsMargins(0, 0, 0, 0);
	pLayout->setSpacing(4);
	QLabel* pLabel = new QLabel(text, pHost);
	pLabel->setBuddy(pCheck);
	pLabel->setToolTip(pCheck->toolTip());
	pLabel->installEventFilter(this);
	pCheck->setText(QString());
	pLayout->addWidget(pCheck);
	pLayout->addWidget(pLabel);
	return pHost;
}

bool CMmdToolPane::eventFilter(QObject* pObject, QEvent* pEvent)
{
	if (pEvent->type() == QEvent::Wheel && (pObject == m_pMaterialCombo || pObject == m_pOutline || pObject == m_pAttachTarget || pObject == m_pAttachBone) && !static_cast<QWidget*>(pObject)->hasFocus())
	{
		pEvent->ignore();
		return true;
	}
	// closing the Drape panel ends a running preview
	if (pObject == m_pDrapePanel && pEvent->type() == QEvent::Close && (m_drapePhase == 1 || m_drapePhase == 2))
		OnDrapeCommand(CryMMD::EMmdDrapeCommand::Cancel);
	// the Parts menu stays open while check boxes are clicked (several parts in one go)
	if (pEvent->type() == QEvent::MouseButtonRelease)
		if (QMenu* pMenu = qobject_cast<QMenu*>(pObject))
			if (QAction* pAction = pMenu->actionAt(static_cast<QMouseEvent*>(pEvent)->pos()))
				if (pAction->isCheckable() && pAction->isEnabled())
				{
					pAction->trigger();
					return true;
				}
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

QWidget* CMmdToolPane::BuildModelGroup()
{
	m_pModelLabel = new QLabel(this);
	m_pModelLabel->setWordWrap(true);
	m_pModelLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	m_pDanceCombo = new QComboBox(this);
	m_pDanceCombo->setToolTip(tr("The dances imported for this model (its import record). Choosing one loads it at Start Frame."));
	connect(m_pDanceCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnDanceChosen);
	m_pImportPmx = new QPushButton(tr("Import PMX..."), this);
	m_pImportPmx->setToolTip(tr("Import an MMD model (.pmx or .pmd) as the Asset Browser drop does - next to this model's folder."));
	connect(m_pImportPmx, &QPushButton::clicked, this, [this]() { OnImportPmx(); });
	m_pImportVmd = new QPushButton(tr("Import VMD..."), this);
	m_pImportVmd->setToolTip(tr("Import a dance or a camera motion (.vmd), or a pose (.vpd), for this model; it is baked against the model and appears in the "
	                            "dance or the camera list."));
	m_pCameraCombo = new QComboBox(this);
	m_pCameraCombo->setToolTip(tr("The camera motions imported for this model (camera VMDs). It runs on the dance's clock and moves with the entity."));
	connect(m_pCameraCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnCameraChosen);
	m_pCameraView = new QPushButton(tr("Look through MMD Camera"), this);
	m_pCameraView->setCheckable(true);
	m_pCameraView->setToolTip(tr("Switch the level viewport between the MMD camera and the editor camera (console: mmd_camera 1 / 0). "
	                             "Choosing another camera in the viewport menu switches it off."));
	connect(m_pCameraView, &QPushButton::clicked, this, [this]() { OnCameraView(); });
	connect(m_pImportVmd, &QPushButton::clicked, this, [this]() { OnImportVmd(); });
	// light motion
	m_pLightCombo = new QComboBox(this);
	m_pLightCombo->setToolTip(tr("The light motions imported for this model (light VMDs, or the light keys of a camera VMD). While the dance plays "
	                             "the level's sun takes their direction and colour; Stop gives the level its own sun back."));
	connect(m_pLightCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnLightChosen);
	m_pLightOn = new QCheckBox(this);
	m_pLightOn->setToolTip(tr("Light > Enabled: off keeps the light motion assigned but uses the level's own sun (console: mmd_light on / off)."));
	connect(m_pLightOn, &QCheckBox::clicked, this, [this](bool on) { OnLightEnabled(on); });
	m_pLightInfo = new QLabel(this);

	// music
	m_pMusicCombo = new QComboBox(this);
	m_pMusicCombo->setToolTip(tr("The musics imported for this model (audio files dropped on the Asset Browser or Import Music...). The music "
	                             "follows the dance's clock: play, pause, scrub, seek, loop, Start Frame."));
	connect(m_pMusicCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnMusicChosen);
	m_pImportMusic = new QPushButton(tr("Import Music..."), this);
	m_pImportMusic->setToolTip(tr("Import an audio file (mp3, wav, m4a, flac, wma; whatever Windows decodes) as this model's music."));
	connect(m_pImportMusic, &QPushButton::clicked, this, [this]() { OnImportMusic(); });
	m_pMusicOffset = new QDoubleSpinBox(this);
	m_pMusicOffset->setRange(-100000.0, 100000.0);
	m_pMusicOffset->setDecimals(1);
	m_pMusicOffset->setSingleStep(1.0);
	m_pMusicOffset->setKeyboardTracking(false);
	m_pMusicOffset->setToolTip(tr("Dance frame at which the music starts (30 per second). Positive: the music starts later. The dance's readme usually names it."));
	connect(m_pMusicOffset, static_cast<void (QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged), this, [this](double) { OnMusicOffset(); });
	m_pMusicSeconds = new QLabel(this);
	m_pMusicVolume = new QSlider(Qt::Horizontal, this);
	m_pMusicVolume->setRange(0, 100);
	m_pMusicVolume->setToolTip(tr("Music volume"));
	connect(m_pMusicVolume, &QSlider::sliderReleased, this, &CMmdToolPane::OnMusicVolume);
	connect(m_pMusicVolume, &QSlider::valueChanged, this, [this](int) { if (!m_pMusicVolume->isSliderDown()) OnMusicVolume(); });
	m_pMusicMute = new QCheckBox(this);
	m_pMusicMute->setToolTip(tr("Silent; the music keeps its place, unmuting is in time."));
	connect(m_pMusicMute, &QCheckBox::clicked, this, [this]() { OnMusicVolume(); });
	m_pMusicInfo = new QLabel(this);
	m_pMusicInfo->setWordWrap(true);
	// re-align by ear: nudges apply at once while playing, Resync restarts the music at the dance's place, Save stores the
	// offset in the .mmdmusic
	static const float nudges[4] = { -5.0f, -1.0f, 1.0f, 5.0f };
	for (int i = 0; i < 4; ++i)
	{
		const float d = nudges[i];
		m_pNudge[i] = new QPushButton(d > 0 ? QString("+%1").arg(int(d)) : QString::number(int(d)), this);
		m_pNudge[i]->setToolTip(d > 0 ? tr("Music %1 frame(s) later (heard at once while playing)").arg(int(d))
		                              : tr("Music %1 frame(s) earlier (heard at once while playing)").arg(int(-d)));
		m_pNudge[i]->ensurePolished();
		m_pNudge[i]->setFixedWidth(m_pNudge[i]->fontMetrics().width("+5") + 22);
		connect(m_pNudge[i], &QPushButton::clicked, this, [this, d]() { OnMusicNudge(d); });
	}
	m_pMusicResync = new QPushButton(tr("Resync"), this);
	m_pMusicResync->setToolTip(tr("Restart the music at the dance's current place now (after a hitch or drift)."));
	connect(m_pMusicResync, &QPushButton::clicked, this, [this]() { Command(CryMMD::EMmdModelCommand::ResyncMusic); });
	m_pMusicSave = new QPushButton(tr("Save"), this);
	m_pMusicSave->setToolTip(tr("Store this offset in the music asset (.mmdmusic): it is used whenever the music is chosen, also after a restart."));
	connect(m_pMusicSave, &QPushButton::clicked, this, &CMmdToolPane::OnMusicSave);

	// material type
	m_pMaterialCombo = new QComboBox(this);
	m_pMaterialCombo->addItem(tr("Illum"), "illum");
	m_pMaterialCombo->addItem(tr("MmdFlat"), "mmdflat");
	m_pMaterialCombo->addItem(tr("MmdShade"), "mmdshade");
	m_pMaterialCombo->setToolTip(tr("Shader of every material of this model: Illum = the engine's standard shading; MmdFlat = MMD-style flat shading "
	                                "with outlines (unlit: the texture colour); MmdShade = the same with a two-tone shade toward the sun and "
	                                "shadows in a shade colour derived from the texture colour. Switching rewrites <model>.mtl as an import with that shader would (the PMX edge settings "
	                                "become the outline values); the previous file is kept as <model>.mtl.bak."));
	m_pMaterialCombo->setMinimumWidth(m_pMaterialCombo->fontMetrics().width("MmdShade") + 44);
	// a switch rewrites the .mtl: the mouse wheel passing over the pane must not do that (only a focused combo takes the wheel)
	m_pMaterialCombo->setFocusPolicy(Qt::StrongFocus);
	m_pMaterialCombo->installEventFilter(this);
	connect(m_pMaterialCombo, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnMaterialChosen);
	// outline mode: a compact combo where a check box was
	m_pOutline = new QComboBox(this);
	m_pOutline->addItem(tr("Off"));
	m_pOutline->addItem(tr("Inside"));
	m_pOutline->addItem(tr("Outside"));
	m_pOutline->setFocusPolicy(Qt::StrongFocus);   // no change by a passing mouse wheel (as the material combo)
	m_pOutline->installEventFilter(this);
	connect(m_pOutline, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnOutline);
	{
		m_pOutlineHost = new QWidget(this);
		QHBoxLayout* pRow = new QHBoxLayout(m_pOutlineHost);
		pRow->setContentsMargins(0, 0, 0, 0);
		pRow->setSpacing(4);
		QLabel* pLabel = new QLabel(tr("Outline"), m_pOutlineHost);
		pLabel->setBuddy(m_pOutline);
		pRow->addWidget(pLabel);
		pRow->addWidget(m_pOutline);
	}
	m_pMaterialInfo = new QLabel(this);
	m_pMaterialInfo->setWordWrap(true);
	// part switches: one compact drop-down; the list is read from the model each time it opens
	m_pParts = new QToolButton(this);
	m_pParts->setText(tr("Parts"));
	m_pParts->setPopupMode(QToolButton::InstantPopup);
	m_pParts->setStyleSheet("QToolButton::menu-indicator { image: none; width: 0px; }");   // the arrow is part of the text (it overlapped it)
	m_pParts->setToolButtonStyle(Qt::ToolButtonTextOnly);
	m_pPartsMenu = new QMenu(m_pParts);
	m_pPartsMenu->installEventFilter(this);
	m_pParts->setMenu(m_pPartsMenu);
	connect(m_pPartsMenu, &QMenu::aboutToShow, this, &CMmdToolPane::FillPartsMenu);

	// outside parent: Attach to [model] [bone] [Use Placement] - offset in the inspector (MMD Model > Attach)
	m_pAttachTarget = new QComboBox(this);
	m_pAttachTarget->setToolTip(tr("Make this model follow a bone of another MMD Model every frame (MMD's outside parent, 外部親): a prop in a hand, a hat on a "
	                               "head. (free): it stays where it is. Saved with the level; console mmd_attach."));
	m_pAttachTarget->setFocusPolicy(Qt::StrongFocus);   // no change by a passing mouse wheel
	m_pAttachTarget->installEventFilter(this);
	m_pAttachTarget->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLength);
	m_pAttachTarget->setMinimumContentsLength(12);
	connect(m_pAttachTarget, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnAttachTarget);
	m_pAttachBone = new QComboBox(this);
	m_pAttachBone->setToolTip(tr("The target's bone (PMX name, converted name in brackets). The hand bones are listed first; ダミー is where MMD models hold items."));
	m_pAttachBone->setFocusPolicy(Qt::StrongFocus);
	m_pAttachBone->installEventFilter(this);
	m_pAttachBone->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLength);
	m_pAttachBone->setMinimumContentsLength(14);
	m_pAttachBone->setMaxVisibleItems(24);
	connect(m_pAttachBone, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, &CMmdToolPane::OnAttachBone);
	m_pAttachHere = new QPushButton(tr("Use Placement"), this);
	m_pAttachHere->setToolTip(tr("Attach to the chosen bone keeping this model where it is now: place it by hand (attached: choose (free) first, move it, "
	                             "then this button), the offset is taken from the bone as it is in this frame. The offset values are in the "
	                             "inspector (MMD Model > Attach)."));
	connect(m_pAttachHere, &QPushButton::clicked, this, &CMmdToolPane::OnAttachHere);
	m_pAttachInfo = new QLabel(this);

	QGridLayout* pGrid = new QGridLayout();
	pGrid->addWidget(new QLabel(tr("Model"), this), 0, 0);
	pGrid->addWidget(m_pModelLabel, 0, 1, 1, 3);
	QHBoxLayout* pMaterialRow = new QHBoxLayout();
	pMaterialRow->setContentsMargins(0, 0, 0, 0);
	pMaterialRow->addWidget(m_pMaterialCombo);
	pMaterialRow->addSpacing(8);
	pMaterialRow->addWidget(m_pOutlineHost);
	pMaterialRow->addSpacing(8);
	pMaterialRow->addWidget(m_pParts);
	pMaterialRow->addSpacing(8);
	pMaterialRow->addWidget(m_pMaterialInfo, 1);
	pGrid->addWidget(new QLabel(tr("Material"), this), 1, 0);
	pGrid->addLayout(pMaterialRow, 1, 1, 1, 3);
	pGrid->addWidget(new QLabel(tr("Dance"), this), 2, 0);
	pGrid->addWidget(m_pDanceCombo, 2, 1);
	pGrid->addWidget(Fit(m_pImportVmd, 24), 2, 2);
	pGrid->addWidget(Fit(m_pImportPmx, 24), 2, 3);
	pGrid->addWidget(new QLabel(tr("Camera"), this), 3, 0);
	pGrid->addWidget(m_pCameraCombo, 3, 1);
	pGrid->addWidget(m_pCameraView, 3, 2, 1, 2);
	{
		QHBoxLayout* pLightRow = new QHBoxLayout();
		pLightRow->setContentsMargins(0, 0, 0, 0);
		pLightRow->setSpacing(4);
		pLightRow->addWidget(Labeled(m_pLightOn, tr("Enabled")));
		pLightRow->addWidget(m_pLightInfo, 1);
		pGrid->addWidget(new QLabel(tr("Light"), this), 4, 0);
		pGrid->addWidget(m_pLightCombo, 4, 1);
		pGrid->addLayout(pLightRow, 4, 2, 1, 2);
	}
	pGrid->addWidget(new QLabel(tr("Music"), this), 5, 0);
	pGrid->addWidget(m_pMusicCombo, 5, 1);
	pGrid->addWidget(Fit(m_pImportMusic, 24), 5, 2, 1, 2);
	QHBoxLayout* pMusicRow = new QHBoxLayout();
	pMusicRow->setContentsMargins(0, 0, 0, 0);
	pMusicRow->setSpacing(4);
	pMusicRow->addWidget(new QLabel(tr("Offset"), this));
	pMusicRow->addWidget(m_pMusicOffset);
	for (QPushButton* p : m_pNudge)
		pMusicRow->addWidget(p);
	pMusicRow->addSpacing(4);
	pMusicRow->addWidget(m_pMusicSeconds, 1);
	pMusicRow->addWidget(Fit(m_pMusicResync, 24));
	pMusicRow->addWidget(Fit(m_pMusicSave, 24));
	pGrid->addLayout(pMusicRow, 6, 1, 1, 3);
	QHBoxLayout* pVolumeRow = new QHBoxLayout();
	pVolumeRow->setContentsMargins(0, 0, 0, 0);
	pVolumeRow->addWidget(new QLabel(tr("Volume"), this));
	m_pMusicVolume->setMaximumWidth(160);
	pVolumeRow->addWidget(m_pMusicVolume, 1);
	pVolumeRow->addWidget(Labeled(m_pMusicMute, tr("Mute")));
	pVolumeRow->addSpacing(12);
	pVolumeRow->addWidget(m_pMusicInfo, 3);
	pGrid->addLayout(pVolumeRow, 7, 1, 1, 3);
	{
		QHBoxLayout* pAttachRow = new QHBoxLayout();
		pAttachRow->setContentsMargins(0, 0, 0, 0);
		pAttachRow->setSpacing(4);
		pAttachRow->addWidget(m_pAttachTarget, 2);
		pAttachRow->addWidget(m_pAttachBone, 3);
		pAttachRow->addWidget(Fit(m_pAttachHere, 24));
		pAttachRow->addWidget(m_pAttachInfo, 3);
		pGrid->addWidget(new QLabel(tr("Attach"), this), 8, 0);
		pGrid->addLayout(pAttachRow, 8, 1, 1, 3);
	}
	pGrid->setColumnStretch(1, 1);
	QGroupBox* pGroup = new QGroupBox(tr("Model, Material, Dance, Camera, Light and Music"), this);
	pGroup->setLayout(pGrid);
	return pGroup;
}

QWidget* CMmdToolPane::BuildPlaybackGroup()
{
	m_pPlay = new QPushButton(tr("Play"), this);
	m_pPlay->setToolTip(tr("Play / pause the dance in the viewport (no game mode needed). Play restarts the secondary motion at the current frame."));
	connect(m_pPlay, &QPushButton::clicked, this, &CMmdToolPane::OnPlayPause);
	m_pStop = new QPushButton(tr("Stop"), this);
	m_pStop->setToolTip(tr("Stop and go back to Start Frame."));
	connect(m_pStop, &QPushButton::clicked, this, &CMmdToolPane::OnStop);
	m_pLoop = new QCheckBox(this);
	m_pLoop->setToolTip(tr("At the end, go back to Start Frame instead of stopping."));
	connect(m_pLoop, &QCheckBox::clicked, this, &CMmdToolPane::OnLoop);
	m_pSpeed = new QDoubleSpinBox(this);
	m_pSpeed->setRange(0.0, 8.0);
	m_pSpeed->setSingleStep(0.1);
	m_pSpeed->setDecimals(2);
	m_pSpeed->setToolTip(tr("Playback speed; the secondary motion follows (slow motion swings slowly too)."));
	m_pSpeed->setMinimumWidth(m_pSpeed->fontMetrics().width("0.000") + 36);
	connect(m_pSpeed, &QDoubleSpinBox::editingFinished, this, &CMmdToolPane::OnSpeed);
	m_pStartFrame = new QSpinBox(this);
	m_pStartFrame->setRange(0, 100000);
	m_pStartFrame->setToolTip(tr("Frame the dance starts from in game mode, in the launcher, on Stop and when it loops."));
	m_pStartFrame->setMinimumWidth(m_pStartFrame->fontMetrics().width("000000") + 36);
	connect(m_pStartFrame, &QSpinBox::editingFinished, this, &CMmdToolPane::OnStartFrame);

	m_pScrub = new QSlider(Qt::Horizontal, this);
	m_pScrub->setRange(0, 0);
	m_pScrub->setToolTip(tr("Drag to scrub the dance (MMD frames, 30 per second). The secondary motion is reset at the frame you land on."));
	connect(m_pScrub, &QSlider::sliderPressed, this, &CMmdToolPane::OnScrubPressed);
	connect(m_pScrub, &QSlider::sliderMoved, this, &CMmdToolPane::OnScrubMoved);
	connect(m_pScrub, &QSlider::sliderReleased, this, &CMmdToolPane::OnScrubReleased);
	connect(m_pScrub, &QSlider::actionTriggered, this, [this](int action)
	{
		// a click in the groove or the keyboard (no drag): seek to where the slider goes
		if (action != QAbstractSlider::SliderMove && !m_updating && !m_scrubbing)
			QMetaObject::invokeMethod(this, [this]() { Command(CryMMD::EMmdModelCommand::Seek, float(m_pScrub->value())); }, Qt::QueuedConnection);
	});
	m_pFrame = new QSpinBox(this);
	m_pFrame->setRange(0, 0);
	m_pFrame->setToolTip(tr("Current frame; type one to go there."));
	m_pFrame->setMinimumWidth(m_pFrame->fontMetrics().width("000000") + 36);
	connect(m_pFrame, &QSpinBox::editingFinished, this, &CMmdToolPane::OnFrameEdited);
	m_pTime = new QLabel(this);
	m_pTime->setMinimumWidth(m_pTime->fontMetrics().width("00:00.00 / 00:00.00  (0000 frames)") + 8);

	QHBoxLayout* pRow1 = new QHBoxLayout();
	pRow1->addWidget(Fit(m_pPlay, 40));
	pRow1->addWidget(Fit(m_pStop, 40));
	pRow1->addSpacing(8);
	pRow1->addWidget(Labeled(m_pLoop, tr("Loop")));
	pRow1->addSpacing(8);
	pRow1->addWidget(new QLabel(tr("Speed"), this));
	pRow1->addWidget(m_pSpeed);
	pRow1->addSpacing(8);
	pRow1->addWidget(new QLabel(tr("Start Frame"), this));
	pRow1->addWidget(m_pStartFrame);
	pRow1->addStretch(1);
	// the dance to a video file (fixed frame rate, music in the file)
	m_pRecord = new QPushButton(tr("Record..."), this);
	m_pRecord->setToolTip(tr("Record the dance (this model's timeline, its whole group) to an MP4 with the music, or to PNG files: every frame is rendered "
	                         "at the chosen size and frame rate, however fast the machine is. What the viewport shows is recorded, without "
	                         "helpers or gizmos (console: mmd_record)."));
	connect(m_pRecord, &QPushButton::clicked, this, &CMmdToolPane::OnRecord);
	pRow1->addWidget(Fit(m_pRecord, 40));

	QHBoxLayout* pRow2 = new QHBoxLayout();
	pRow2->addWidget(new QLabel(tr("Frame"), this));
	pRow2->addWidget(m_pFrame);
	pRow2->addWidget(m_pScrub, 1);
	pRow2->addWidget(m_pTime);

	// group dance: one row - the group's state, this model's offset, Group / Leave
	m_pGroup = new QPushButton(tr("Group"), this);
	m_pGroup->setToolTip(tr("Group dance: give this model's dance, speed, loop and start frame to the selected MMD Models (to every MMD Model in the "
	                        "level when fewer than two are selected) and make them one group. Play, pause, stop, seek and the other transport "
	                        "controls then drive all of them, frame-locked; the music and the MMD camera of this model follow the same timeline. "
	                        "A member whose model has no bake of the dance gets one from the dance's VMD (a few seconds per model)."));
	connect(m_pGroup, &QPushButton::clicked, this, [this]() { OnGroup(false); });
	m_pLeaveGroup = new QPushButton(tr("Leave"), this);
	m_pLeaveGroup->setToolTip(tr("Take this model out of its group: it plays on its own again (its offset stays)."));
	connect(m_pLeaveGroup, &QPushButton::clicked, this, &CMmdToolPane::OnLeaveGroup);
	m_pGroupOffset = new QDoubleSpinBox(this);
	m_pGroupOffset->setRange(-6000.0, 6000.0);
	m_pGroupOffset->setDecimals(0);
	m_pGroupOffset->setSingleStep(5.0);
	m_pGroupOffset->setSuffix(tr(" f"));
	m_pGroupOffset->setToolTip(tr("Offset of this model in frames (30 per second): positive = it dances later (canon, delayed formation), negative = "
	                              "earlier. Before its start it holds the first pose, after its end the last pose."));
	m_pGroupOffset->setMinimumWidth(m_pGroupOffset->fontMetrics().width("-0000 f") + 36);
	connect(m_pGroupOffset, &QDoubleSpinBox::editingFinished, this, &CMmdToolPane::OnGroupOffset);
	m_pGroupInfo = new QLabel(this);
	m_pGroupInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
	QHBoxLayout* pRow3 = new QHBoxLayout();
	pRow3->addWidget(new QLabel(tr("Group"), this));
	pRow3->addWidget(m_pGroupInfo, 1);
	pRow3->addWidget(new QLabel(tr("Offset"), this));
	pRow3->addWidget(m_pGroupOffset);
	pRow3->addWidget(Fit(m_pGroup, 40));
	pRow3->addWidget(Fit(m_pLeaveGroup, 40));

	QVBoxLayout* pLayout = new QVBoxLayout();
	pLayout->addLayout(pRow1);
	pLayout->addLayout(pRow2);
	pLayout->addLayout(pRow3);
	QGroupBox* pGroup = new QGroupBox(tr("Playback"), this);
	pGroup->setLayout(pLayout);
	return pGroup;
}

QWidget* CMmdToolPane::BuildPhysicsGroup()
{
	m_pPhysOn = new QCheckBox(this);
	m_pPhysOn->setToolTip(tr("Off: the model plays exactly the baked animation (no physics, no simulated attachments)."));
	m_pHair = new QCheckBox(this);
	m_pHair->setToolTip(tr("Pendulum attachments other than jiggle: hair, ribbons, necktie, stethoscope."));
	m_pSheets = new QCheckBox(this);
	m_pSheets->setToolTip(tr("Pendulum rows (skirt). The cloth parts (cape) follow Secondary Motion only."));
	m_pJiggle = new QCheckBox(this);
	m_pJiggle->setToolTip(tr("Jiggle pendulums (breasts)."));
	m_pRopes = new QCheckBox(this);
	m_pRopes->setToolTip(tr("CryPhysics ropes (clock, belts). Off: they follow the animation."));
	for (QCheckBox* p : { m_pPhysOn, m_pHair, m_pSheets, m_pJiggle, m_pRopes })
		connect(p, &QCheckBox::clicked, this, &CMmdToolPane::OnPhysicsSwitch);
	m_pResetPhys = new QPushButton(tr("Reset Physics"), this);
	m_pResetPhys->setToolTip(tr("Restart the secondary motion at the current frame."));
	connect(m_pResetPhys, &QPushButton::clicked, this, [this]() { Command(CryMMD::EMmdModelCommand::ResetPhysics); });
	m_pRebuild = new QPushButton(tr("Rebuild Physics"), this);
	m_pRebuild->setToolTip(tr("Run the converter with the parameter file now and reload the model (also happens on Apply)."));
	connect(m_pRebuild, &QPushButton::clicked, this, [this]() { Command(CryMMD::EMmdModelCommand::Rebuild); });
	m_pSimInfo = new QLabel(this);
	// one line, elided with the full text as tooltip: a wrapping label grew the Physics box while a rebuild ran ("; rebuilding...")
	// and moved the parameter box below by a line every time (a capture showed the box drawn at both places)
	m_pSimInfo->setWordWrap(false);
	m_pSimInfo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	// drape bake: a compact button here, the settings in a small panel (the preview runs in the viewport)
	m_pDrape = new QPushButton(tr("Drape..."), this);
	m_pDrape->setToolTip(tr("Drape the model's cloth part (cape) before using it: the cloth settles on the body under gravity in the viewport "
	                        "(bind pose, dance stopped); Bake makes the settled shape the cape's new shape (<model>.drape.json, kept by "
	                        "Rebuild and Re-import; Remove Drape restores the authored shape)."));
	connect(m_pDrape, &QPushButton::clicked, this, &CMmdToolPane::OpenDrapePanel);

	QHBoxLayout* pRow = new QHBoxLayout();
	pRow->setSpacing(10);
	pRow->addWidget(Labeled(m_pPhysOn, tr("Secondary Motion")));
	pRow->addSpacing(12);
	pRow->addWidget(Labeled(m_pHair, tr("Hair and Pendulums")));
	pRow->addWidget(Labeled(m_pSheets, tr("Sheets (rows)")));
	pRow->addWidget(Labeled(m_pJiggle, tr("Jiggle")));
	pRow->addWidget(Labeled(m_pRopes, tr("Ropes")));
	pRow->addStretch(1);
	QHBoxLayout* pRow2 = new QHBoxLayout();
	pRow2->addWidget(Fit(m_pResetPhys, 24));
	pRow2->addWidget(Fit(m_pRebuild, 24));
	pRow2->addWidget(Fit(m_pDrape, 24));
	pRow2->addWidget(m_pSimInfo, 1);
	QVBoxLayout* pLayout = new QVBoxLayout();
	pLayout->addLayout(pRow);
	pLayout->addLayout(pRow2);
	QGroupBox* pGroup = new QGroupBox(tr("Physics"), this);
	pGroup->setLayout(pLayout);
	return pGroup;
}

QWidget* CMmdToolPane::BuildParamsGroup()
{
	m_pTree = new QPropertyTree(this);
	m_pTree->setAutoExpandDepth(1);
	connect(m_pTree, &QPropertyTree::signalChanged, this, &CMmdToolPane::OnParamsChanged);

	m_pApply = new QPushButton(tr("Apply"), this);
	m_pApply->setToolTip(tr("Write the changed values into <model>.physics.json; the model is rebuilt and reloaded (a few seconds)."));
	connect(m_pApply, &QPushButton::clicked, this, &CMmdToolPane::OnApply);
	m_pRevert = new QPushButton(tr("Revert"), this);
	m_pRevert->setToolTip(tr("Discard the changes in the pane and read the file again."));
	connect(m_pRevert, &QPushButton::clicked, this, &CMmdToolPane::OnRevert);
	m_pResetGroup = new QComboBox(this);
	m_pResetGroup->setToolTip(tr("What Reset to Converter Defaults resets."));
	m_pReset = new QPushButton(tr("Reset to Converter Defaults..."), this);
	m_pReset->setToolTip(tr("Put the chosen group (or all) back to the values the converter derives from the PMX. Asks first; Apply writes them."));
	connect(m_pReset, &QPushButton::clicked, this, [this]() { OnResetDefaults(); });
	m_pParamStatus = new QLabel(this);
	m_pParamStatus->setWordWrap(true);
	// two lines reserved: the status text changes every idle during a rebuild ("... (4.5 s)"); a label that grows and shrinks moves
	// the rows above it
	m_pParamStatus->setMinimumHeight(2 * m_pParamStatus->fontMetrics().lineSpacing() + 2);
	m_pParamStatus->setAlignment(Qt::AlignLeft | Qt::AlignTop);

	QHBoxLayout* pButtons = new QHBoxLayout();
	pButtons->addWidget(Fit(m_pApply, 60));
	pButtons->addWidget(Fit(m_pRevert, 40));
	pButtons->addStretch(1);
	QHBoxLayout* pResetRow = new QHBoxLayout();
	pResetRow->addWidget(new QLabel(tr("Defaults for"), this));
	pResetRow->addWidget(m_pResetGroup, 1);
	pResetRow->addWidget(Fit(m_pReset, 24));

	QVBoxLayout* pLayout = new QVBoxLayout();
	pLayout->addWidget(m_pTree, 1);
	pLayout->addLayout(pButtons);
	pLayout->addLayout(pResetRow);
	pLayout->addWidget(m_pParamStatus);
	m_pParamsBox = new QGroupBox(tr("Secondary-Motion Parameters"), this);
	m_pParamsBox->setLayout(pLayout);
	return m_pParamsBox;
}

// ---------------------------------------------------------------------------------------------
// Layout

void CMmdToolPane::SetLayout(const QVariantMap& state)
{
	CDockableEditor::SetLayout(state);
	if (state.contains("mmdSplitter"))
		m_pSplitter->restoreState(state.value("mmdSplitter").toByteArray());
	if (state.contains("mmdFollow"))
		m_pFollow->setChecked(state.value("mmdFollow").toBool());
}

QVariantMap CMmdToolPane::GetLayout() const
{
	QVariantMap state = CDockableEditor::GetLayout();
	state.insert("mmdSplitter", m_pSplitter->saveState());
	state.insert("mmdFollow", m_pFollow->isChecked());
	return state;
}

// ---------------------------------------------------------------------------------------------
// Binding

CryMMD::ICryMMDPlugin* CMmdToolPane::Plugin() const
{
	return gEnv && gEnv->pSystem && gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

IEntity* CMmdToolPane::Entity() const
{
	return m_entityId != INVALID_ENTITYID && gEnv->pEntitySystem ? gEnv->pEntitySystem->GetEntity(m_entityId) : nullptr;
}

CBaseObject* CMmdToolPane::EditorObject() const
{
	return m_entityId != INVALID_ENTITYID ? CEntityObject::FindFromEntityId(m_entityId) : nullptr;
}

void CMmdToolPane::OnEditorNotifyEvent(EEditorNotifyEvent event)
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
		m_haveState = false;
		m_listCountdown = 0;
		break;
	default:
		break;
	}
}

void CMmdToolPane::FollowSelection()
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

void CMmdToolPane::RefreshEntityList()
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
	const int at = m_pEntityCombo->findData(QVariant(uint(m_entityId)));
	m_pEntityCombo->setCurrentIndex(at);
	m_updating = false;
	if (m_entityId != INVALID_ENTITYID && at < 0)
		m_entityId = INVALID_ENTITYID;   // gone (deleted, level closed)
	if (m_entityId == INVALID_ENTITYID && !ids.empty())
		Bind(ids.front());
}

void CMmdToolPane::Bind(EntityId id)
{
	if (id == m_entityId && m_haveState)
		return;
	m_entityId = id;
	m_haveState = false;
	m_applyPending = false;
	m_updating = true;
	m_pEntityCombo->setCurrentIndex(m_pEntityCombo->findData(QVariant(uint(id))));
	m_updating = false;
	RefreshFromState(true);
}

void CMmdToolPane::Poll()
{
	if (!isVisible())
		return;
	if (--m_listCountdown <= 0)
	{
		m_listCountdown = 30;
		RefreshEntityList();
		RefreshStatusLine();
		// the .mtl changed on disk (Material Editor, a re-import, a rebuild): show its shader again
		if (!m_mtlBusy && !m_cdf.empty() && MmdParams::CParamDoc::FileStamp(QtUtil::ToString(m_modelFolderAbs + "/" + QFileInfo(QString::fromUtf8(m_cdf.c_str())).completeBaseName() + ".mtl").c_str()) != m_mtlStamp)
			RefreshMaterialType();
		if (m_haveState && m_state.music[0])
			ReadSavedMusicOffset();   // cheap: a small JSON file, every 30 idles
		// the parameter file changed on disk (an editor, the converter adding defaults, another pane): read it again when
		// nothing is edited here, else say so
		if (m_doc.Loaded() && MmdParams::CParamDoc::FileStamp(m_doc.Path()) != m_docStamp && !m_applyPending)
		{
			if (m_doc.DirtyCount() == 0)
				LoadParams(true);
			else
				SetParamStatus(tr("The file changed on disk. Revert reads it (your %1 unsaved change(s) here are dropped then).").arg(m_doc.DirtyCount()), "warning");
		}
	}
	RefreshFromState(false);
}

// ---------------------------------------------------------------------------------------------
// State -> widgets

void CMmdToolPane::RefreshFromState(bool force)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	CryMMD::SMmdModelState st;
	if (!pPlugin)
	{
		m_pHeader->setText(tr("The project does not load the CryMMD plugin (add CryMMD to the .cryproject plugins)."));
		m_pBody->setEnabled(false);
		return;
	}
	if (!pEntity || !pPlugin->GetModelState(*pEntity, st))
	{
		if (force || m_haveState)
		{
			m_pHeader->setText(m_listed.empty()
			                   ? tr("No MMD Model in the level. Drag an MMD Model asset into the viewport (or Import PMX... below).")
			                   : tr("Select an MMD Model entity, or pick one in the list."));
			m_pBody->setEnabled(false);
			m_pImportPmx->setEnabled(true);
		}
		m_haveState = false;
		return;
	}
	const bool first = !m_haveState || force;
	const CryMMD::SMmdModelState prev = m_state;
	m_state = st;
	m_haveState = true;
	m_pBody->setEnabled(true);
	if (first || strcmp(prev.cdf, st.cdf) != 0)
	{
		m_cdf = st.cdf;
		RefreshModel();
		LoadParams();
	}
	if (first || strcmp(prev.motion, st.motion) != 0 || strcmp(prev.animError, st.animError) != 0)
	{
		const QString motion = QString::fromUtf8(st.motion);
		int           at = m_danceCafs.indexOf(motion);
		if (at < 0)
			for (int i = 0; i < m_danceCafs.size(); ++i)
				if (QFileInfo(m_danceCafs[i]).completeBaseName() == QFileInfo(motion).completeBaseName())
					at = i;
		m_updating = true;
		m_pDanceCombo->setCurrentIndex(at);
		m_updating = false;
		RefreshStatusLine();
	}
	if (first || strcmp(prev.camera, st.camera) != 0 || strcmp(prev.cdf, st.cdf) != 0)
	{
		// a camera imported since the lists were read (drop on the Asset Browser, console): read the record again
		if (st.camera[0] && m_cameraFiles.indexOf(QString::fromUtf8(st.camera)) < 0)
		{
			const int dance = m_pDanceCombo->currentIndex();
			RefreshModel();
			m_updating = true;
			m_pDanceCombo->setCurrentIndex(dance < m_pDanceCombo->count() ? dance : -1);
			m_updating = false;
		}
		const int at = st.camera[0] ? m_cameraFiles.indexOf(QString::fromUtf8(st.camera)) : -1;
		m_updating = true;
		m_pCameraCombo->setCurrentIndex(st.camera[0] ? (at >= 0 ? at + 1 : -1) : 0);
		m_updating = false;
	}
	if (first || strcmp(prev.light, st.light) != 0 || strcmp(prev.cdf, st.cdf) != 0)
	{
		// a light imported since the lists were read: read the record again; another model's light: listed as it is
		if (st.light[0] && m_lightFiles.indexOf(QString::fromUtf8(st.light)) < 0)
		{
			const int dance = m_pDanceCombo->currentIndex(), cam = m_pCameraCombo->currentIndex();
			RefreshModel();
			m_updating = true;
			m_pDanceCombo->setCurrentIndex(dance < m_pDanceCombo->count() ? dance : -1);
			m_pCameraCombo->setCurrentIndex(cam < m_pCameraCombo->count() ? cam : -1);
			m_updating = false;
			if (m_lightFiles.indexOf(QString::fromUtf8(st.light)) < 0)
			{
				m_lightFiles << QString::fromUtf8(st.light);
				m_pLightCombo->addItem(QFileInfo(QString::fromUtf8(st.light)).completeBaseName() + "   (" + QFileInfo(QString::fromUtf8(st.light)).path() + ")");
			}
		}
		const int at = st.light[0] ? m_lightFiles.indexOf(QString::fromUtf8(st.light)) : -1;
		m_updating = true;
		m_pLightCombo->setCurrentIndex(st.light[0] ? (at >= 0 ? at + 1 : -1) : 0);
		m_updating = false;
	}
	if (first || strcmp(prev.music, st.music) != 0 || strcmp(prev.cdf, st.cdf) != 0)
	{
		// a music imported since the lists were read: read the record again
		if (st.music[0] && m_musicFiles.indexOf(QString::fromUtf8(st.music)) < 0)
		{
			const int dance = m_pDanceCombo->currentIndex(), cam = m_pCameraCombo->currentIndex();
			RefreshModel();
			m_updating = true;
			m_pDanceCombo->setCurrentIndex(dance < m_pDanceCombo->count() ? dance : -1);
			m_pCameraCombo->setCurrentIndex(cam < m_pCameraCombo->count() ? cam : -1);
			m_updating = false;
		}
		const int at = st.music[0] ? m_musicFiles.indexOf(QString::fromUtf8(st.music)) : -1;
		m_updating = true;
		m_pMusicCombo->setCurrentIndex(st.music[0] ? (at >= 0 ? at + 1 : -1) : 0);
		m_updating = false;
	}

	m_updating = true;
	m_pHeader->setText(tr("<b>%1</b> - %2").arg(QString::fromUtf8(pEntity->GetName()).toHtmlEscaped(),
	                                             st.loading ? tr("loading...") : st.running ? (st.playing ? tr("playing") : tr("paused")) : tr("not loaded")));
	m_pPlay->setText(st.playing ? tr("Pause") : tr("Play"));
	m_pPlay->setEnabled(st.frameCount > 0);
	m_pStop->setEnabled(st.frameCount > 0);
	m_pLoop->setChecked(st.loop);
	if (!m_pSpeed->hasFocus())
		m_pSpeed->setValue(double(st.speed));
	if (!m_pStartFrame->hasFocus())
	{
		m_pStartFrame->setMaximum(std::max(0, st.frameCount));
		m_pStartFrame->setValue(int(st.startFrame + 0.5f));
	}
	const int frame = int(std::floor(st.frame + 0.5f));
	if (m_pScrub->maximum() != st.frameCount)
		m_pScrub->setRange(0, std::max(0, st.frameCount));
	if (!m_scrubbing)
		m_pScrub->setValue(frame);
	if (m_pFrame->maximum() != st.frameCount)
		m_pFrame->setRange(0, std::max(0, st.frameCount));
	if (!m_pFrame->hasFocus())
		m_pFrame->setValue(m_scrubbing ? m_pScrub->value() : frame);
	m_pTime->setText(QString("%1 / %2  (%3 frames)").arg(TimeText(m_scrubbing ? float(m_pScrub->value()) : st.frame), TimeText(float(st.frameCount))).arg(st.frameCount));
	{
		// group row
		QString info;
		if (m_groupBusy)
			info = tr("baking the dance for the group...");
		else if (!st.group[0])
			info = tr("<span style='color:#909090'>none</span>");
		else
		{
			info = tr("<b>%1</b> - %2 models").arg(QString::fromUtf8(st.group).toHtmlEscaped()).arg(st.groupMembers);
			if (st.playing)
				info += st.groupSpread < 0.01f ? tr(", <span style='color:#6cc070'>in sync</span>")
				                               : tr(", <span style='color:#e0a040'>%1 frames apart</span>").arg(double(st.groupSpread), 0, 'f', 2);
		}
		m_pGroupInfo->setText(info);
		m_pGroupInfo->setToolTip(st.group[0] ? tr("Group '%1': transport here drives all %2 members. This model's own length %3 frames (dance + offset), "
		                                          "the group loops at %4.").arg(QString::fromUtf8(st.group)).arg(st.groupMembers).arg(st.ownFrames).arg(st.frameCount)
		                                     : tr("This model plays on its own. Group gives its dance to the selected MMD Models (or all in the level)."));
		if (!m_pGroupOffset->hasFocus())
			m_pGroupOffset->setValue(double(st.groupOffset));
		m_pGroup->setEnabled(!m_groupBusy && st.motion[0] && st.frameCount > 0);
		m_pLeaveGroup->setEnabled(!m_groupBusy && st.group[0] != 0);
	}
	m_pPhysOn->setChecked(st.physicsOn);
	RefreshPartsButton();
	RefreshAttach();
	m_pHair->setChecked((st.groups & CryMMD::eMmdModelGroup_Hair) != 0);
	m_pSheets->setChecked((st.groups & CryMMD::eMmdModelGroup_Sheets) != 0);
	m_pJiggle->setChecked((st.groups & CryMMD::eMmdModelGroup_Jiggle) != 0);
	m_pRopes->setChecked((st.groups & CryMMD::eMmdModelGroup_Ropes) != 0);
	for (QCheckBox* p : { m_pHair, m_pSheets, m_pJiggle, m_pRopes })
		p->setEnabled(st.physicsOn);
	m_pRebuild->setEnabled(!st.rebuilding);
	{
		// light row
		m_pLightOn->setChecked(st.lightEnabled);
		m_pLightOn->setEnabled(st.hasLight);
		QString info;
		if (st.lightError[0])
			info = tr("<span style='color:#e06060'>FAILED</span>");
		else if (!st.hasLight)
			info = tr("<span style='color:#909090'>none</span>");
		else if (st.lightDriving)
			info = tr("<span style='color:#6cc070'>drives the sun</span> x(%1 %2 %3)").arg(double(st.lightColorScale[0]), 0, 'f', 2)
			         .arg(double(st.lightColorScale[1]), 0, 'f', 2).arg(double(st.lightColorScale[2]), 0, 'f', 2);
		else if (st.lightOwner[0])
			info = tr("<span style='color:#d0a040'>waiting - %1 drives the sun</span>").arg(QString::fromUtf8(st.lightOwner));
		else
			info = tr("<span style='color:#909090'>%1</span>").arg(st.lightEnabled ? tr("level sun (Play to use)") : tr("off - level sun"));
		m_pLightInfo->setText(info);
		m_pLightCombo->setToolTip(st.lightError[0] ? tr("Light motion FAILED: %1").arg(QString::fromUtf8(st.lightError))
		                          : st.hasLight ? tr("%1 keys, to frame %2; sun direction now (%3 %4 %5)").arg(st.lightKeys).arg(st.lightLastFrame)
		                                            .arg(double(st.lightSunDir[0]), 0, 'f', 2).arg(double(st.lightSunDir[1]), 0, 'f', 2).arg(double(st.lightSunDir[2]), 0, 'f', 2)
		                                        : tr("No light motion. Import a light VMD (Import VMD..., or drop it on the Asset Browser) or drop an MMD Light asset on the entity."));
	}
	m_pCameraView->setEnabled(st.hasCamera);
	m_pCameraView->setChecked(st.cameraView);
	m_pCameraView->setText(st.cameraView ? tr("Editor Camera") : tr("Look through MMD Camera"));
	m_pCameraCombo->setToolTip(st.cameraError[0] ? tr("Camera motion FAILED: %1").arg(QString::fromUtf8(st.cameraError))
	                                             : st.hasCamera ? tr("%1 keys, to frame %2; view angle now %3 deg")
	                                                              .arg(st.cameraKeys).arg(st.cameraLastFrame).arg(double(st.cameraFovDeg), 0, 'f', 1) +
	                                                                (st.cameraOwner[0] ? tr("\nGame view: waiting - %1 has it (of the models whose camera is used in game, the first entity name in alphabetical order)")
	                                                                                     .arg(QString::fromUtf8(st.cameraOwner)) : QString())
	                                                            : tr("No camera motion. Import a camera VMD (Import VMD...) or drop an MMD Camera asset on the entity."));
	if (!m_pMusicOffset->hasFocus())
		m_pMusicOffset->setValue(double(st.musicOffset));
	if (m_musicSavedFor != st.music)
		ReadSavedMusicOffset();
	{
		const bool unsaved = m_musicSavable && std::abs(st.musicOffset - m_musicSavedOffset) > 1e-3f;
		m_pMusicSeconds->setText(tr("= %1 s").arg(double(st.musicOffset) / 30.0, 0, 'f', 3) +
		                         (unsaved ? tr("  <span style='color:#e0a040'>unsaved (saved: %1)</span>").arg(double(m_musicSavedOffset)) : QString()));
		m_pMusicSave->setEnabled(unsaved);
		m_pMusicSave->setText(unsaved || !m_musicSavable ? tr("Save") : tr("Saved"));
		m_pMusicSave->setToolTip(m_musicSavable ? tr("Store this offset in the music asset (%1): it is used whenever the music is chosen, also after a restart. "
		                                             "The level keeps the entity's own offset when you save the level.").arg(QString::fromUtf8(st.music))
		                                        : tr("The music is not a .mmdmusic asset (or it cannot be read): nothing to save the offset into."));
	}
	for (QPushButton* p : m_pNudge)
		p->setEnabled(st.music[0] != 0);
	m_pMusicResync->setEnabled(st.musicState == 2 && st.musicPlaying);
	if (!m_pOutline->view()->isVisible())
	{
		m_updating = true;
		m_pOutline->setCurrentIndex(clamp_tpl(st.outlineMode, 0, 2));
		m_updating = false;
	}
	if (!m_pMusicVolume->isSliderDown())
		m_pMusicVolume->setValue(int(st.musicVolume * 100.0f + 0.5f));
	m_pMusicMute->setChecked(st.musicMute);
	for (QWidget* p : { static_cast<QWidget*>(m_pMusicOffset), static_cast<QWidget*>(m_pMusicVolume), static_cast<QWidget*>(m_pMusicMute) })
		p->setEnabled(st.music[0] != 0);
	{
		static const char* const holds[] = { "", "paused", "held: speed outside 0.25-4", "the music has not started yet", "past the end of the music",
		                                     "", "waiting for the dance to move" };
		QString info;
		if (!st.music[0])
			info = tr("No music. Drop an audio file on the Asset Browser (or Import Music...), then pick it here.");
		else if (st.musicState == 1)
			info = tr("decoding...");
		else if (st.musicState == 3)
			info = tr("<span style='color:#e06c60'>Music FAILED: %1</span>").arg(QString::fromUtf8(st.musicFailure).toHtmlEscaped());
		else if (st.musicState == 2)
		{
			info = tr("%1, %2 Hz, %3 s - %4 at %5 s").arg(QString::fromUtf8(st.musicFormat)).arg(st.musicRate).arg(double(st.musicSeconds), 0, 'f', 1)
			       .arg(st.musicPlaying ? tr("playing") : tr("stopped")).arg(double(st.musicPosition), 0, 'f', 2);
			if (st.musicPlaying)
				info += tr(", %1 ms off the dance").arg(double(st.musicErrorMs), 0, 'f', 1);
			if (st.musicHold > 0 && st.musicHold < 7 && holds[st.musicHold][0])
				info += " (" + tr(holds[st.musicHold]) + ")";
			if (st.musicResyncs)
				info += tr("; %1 resync(s)").arg(st.musicResyncs);
		}
		m_pMusicInfo->setText(info);
	}
	RefreshDrapePanel();
	m_pSimInfo->setText(st.running ? tr("%1 pendulums, %2 rows, %3 cloth, %4 ropes - %5%6")
	                                 .arg(st.pendulums).arg(st.rows).arg(st.cloths).arg(st.ropes)
	                                 .arg(st.selfStepping ? tr("the component steps the ropes") : tr("the world steps the ropes (game mode)"))
	                                 .arg(st.rebuilding ? tr("; rebuilding...") : QString())
	                               : (st.rebuilding ? tr("rebuilding / reloading...") : QString()));
	if (m_pSimInfo->toolTip() != m_pSimInfo->text())
		m_pSimInfo->setToolTip(m_pSimInfo->text());
	m_updating = false;

	// Apply: waiting for the rebuild the file change starts, then its result
	if (m_applyPending)
	{
		const qint64 waited = QDateTime::currentMSecsSinceEpoch() - m_applyStartMs;
		if (st.rebuilding)
		{
			m_sawRebuilding = true;
			SetParamStatus(tr("Rebuilding: converter running / model reloading... (%1 s)").arg(double(waited) / 1000.0, 0, 'f', 1), "busy");
		}
		else if (st.rebuildSerial != m_applySerial)
		{
			m_applyPending = false;
			if (st.lastRebuildOk)
				SetParamStatus(tr("Applied: rebuilt in %1 s and reloaded at %2 - %3")
				               .arg(double(st.lastRebuildSeconds), 0, 'f', 1)
				               .arg(QDateTime::fromSecsSinceEpoch(st.lastRebuildTime).toString("HH:mm:ss"))
				               .arg(QString::fromUtf8(st.lastRebuild)), "ok");
			else
				SetParamStatus(tr("Saved, but the rebuild FAILED: %1").arg(QString::fromUtf8(st.lastRebuild)), "error");
			if (st.lastRebuildOk && m_rebakeAfterApply)
				RebakeDances();
			m_rebakeAfterApply = false;
			RefreshStatusLine();
		}
		else if (waited > 15000)
		{
			m_applyPending = false;
			SetParamStatus(tr("Saved, but no rebuild started within 15 s. Press Rebuild Physics (Physics > Rebuild on Save may be off)."), "warning");
		}
		else
			SetParamStatus(tr("Saved - waiting for the rebuild... (%1 s)").arg(double(waited) / 1000.0, 0, 'f', 1), "busy");
	}
	if (prev.rebuildSerial != st.rebuildSerial || prev.rebuilding != st.rebuilding)
		RefreshStatusLine();
}

void CMmdToolPane::RefreshModel()
{
	const QString cdfGame = QString::fromUtf8(m_cdf.c_str());
	m_modelFolderAbs = QFileInfo(MmdImport::GameToAbsolute(string(m_cdf.c_str()))).absolutePath();
	m_recordAbs = Unix(QFileInfo(MmdImport::GameToAbsolute(string(m_cdf.c_str()))).absolutePath() + "/" + QFileInfo(cdfGame).completeBaseName() + ".mmdmodel");
	m_paramAbs = Unix(m_modelFolderAbs + "/" + QFileInfo(cdfGame).completeBaseName() + ".physics.json");

	// dances: the import record's motions, else (a model not imported in Sandbox) the .caf files in anim/
	m_danceCafs.clear();
	m_updating = true;
	m_pDanceCombo->clear();
	QString source;
	QFile   rec(m_recordAbs);
	if (rec.open(QIODevice::ReadOnly))
	{
		const QJsonObject o = QJsonDocument::fromJson(rec.readAll()).object();
		source = o.value("source").toString();
		for (const QJsonValue& v : o.value("motions").toArray())
		{
			const QJsonObject m = v.toObject();
			m_danceCafs << m.value("caf").toString();
			const QString from = QFileInfo(m.value("source").toString()).fileName();
			// a VPD pose is a dance that holds one pose: same list, labelled
			const bool    pose = m.value("kind").toString() == "pose" || MmdImport::IsPoseFile(from);
			m_pDanceCombo->addItem((pose ? tr("[Pose] ") : QString()) + m.value("name").toString() + (from.isEmpty() ? QString() : "   (" + from + ")"));
		}
	}
	else
	{
		const QDir anim(m_modelFolderAbs + "/anim");
		for (const QString& f : anim.entryList(QStringList() << "*.caf", QDir::Files, QDir::Name))
		{
			m_danceCafs << GameFolderOf(m_cdf) + "/anim/" + f;
			m_pDanceCombo->addItem(QFileInfo(f).completeBaseName());
		}
	}
	m_pDanceCombo->setCurrentIndex(-1);
	// cameras: the record's camera motions, else the .mmdcam files in anim/
	m_cameraFiles.clear();
	m_pCameraCombo->clear();
	m_pCameraCombo->addItem(tr("(none)"));
	if (rec.isOpen() || rec.open(QIODevice::ReadOnly))
	{
		rec.seek(0);
		for (const QJsonValue& v : QJsonDocument::fromJson(rec.readAll()).object().value("cameras").toArray())
		{
			const QJsonObject m = v.toObject();
			m_cameraFiles << m.value("mmdcam").toString();
			const QString from = QFileInfo(m.value("source").toString()).fileName();
			m_pCameraCombo->addItem(m.value("name").toString() + (from.isEmpty() ? QString() : "   (" + from + ")"));
		}
	}
	else
	{
		const QDir anim(m_modelFolderAbs + "/anim");
		for (const QString& f : anim.entryList(QStringList() << "*.mmdcam", QDir::Files, QDir::Name))
		{
			m_cameraFiles << GameFolderOf(m_cdf) + "/anim/" + f;
			m_pCameraCombo->addItem(QFileInfo(f).completeBaseName());
		}
	}
	m_pCameraCombo->setCurrentIndex(-1);
	// lights: the record's light motions, then any other .mmdlight in anim/
	m_lightFiles.clear();
	m_pLightCombo->clear();
	m_pLightCombo->addItem(tr("(none)"));
	if (rec.isOpen() || rec.open(QIODevice::ReadOnly))
	{
		rec.seek(0);
		for (const QJsonValue& v : QJsonDocument::fromJson(rec.readAll()).object().value("lights").toArray())
		{
			const QJsonObject m = v.toObject();
			m_lightFiles << m.value("mmdlight").toString();
			const QString from = QFileInfo(m.value("source").toString()).fileName();
			m_pLightCombo->addItem(m.value("name").toString() + (from.isEmpty() ? QString() : "   (" + from + ")"));
		}
	}
	{
		const QDir anim(m_modelFolderAbs + "/anim");
		for (const QString& f : anim.entryList(QStringList() << "*.mmdlight", QDir::Files, QDir::Name))
		{
			const QString game = GameFolderOf(m_cdf) + "/anim/" + f;
			if (m_lightFiles.indexOf(game) >= 0)
				continue;
			m_lightFiles << game;
			m_pLightCombo->addItem(QFileInfo(f).completeBaseName());
		}
	}
	m_pLightCombo->setCurrentIndex(-1);
	// musics: the record's list, else the .mmdmusic files in audio/
	m_musicFiles.clear();
	m_pMusicCombo->clear();
	m_pMusicCombo->addItem(tr("(none)"));
	if (rec.isOpen() || rec.open(QIODevice::ReadOnly))
	{
		rec.seek(0);
		for (const QJsonValue& v : QJsonDocument::fromJson(rec.readAll()).object().value("musics").toArray())
		{
			const QJsonObject m = v.toObject();
			m_musicFiles << m.value("mmdmusic").toString();
			const QString from = QFileInfo(m.value("source").toString()).fileName();
			m_pMusicCombo->addItem(m.value("name").toString() + (from.isEmpty() ? QString() : "   (" + from + ")"));
		}
	}
	else
	{
		const QDir audio(m_modelFolderAbs + "/audio");
		for (const QString& f : audio.entryList(QStringList() << "*.mmdmusic", QDir::Files, QDir::Name))
		{
			m_musicFiles << GameFolderOf(m_cdf) + "/audio/" + f;
			m_pMusicCombo->addItem(QFileInfo(f).completeBaseName());
		}
	}
	m_pMusicCombo->setCurrentIndex(-1);
	m_updating = false;
	m_pModelLabel->setText(tr("<b>%1</b>   %2%3").arg(QFileInfo(cdfGame).completeBaseName().toHtmlEscaped(), cdfGame.toHtmlEscaped(),
	                                                 rec.exists() ? (source.isEmpty() ? QString() : tr("<br>from %1").arg(source.toHtmlEscaped()))
	                                                              : tr("<br>(no import record: not imported in Sandbox; dances = anim/*.caf)")));
	m_pImportVmd->setEnabled(rec.exists());
	m_pImportMusic->setEnabled(rec.exists());
	m_importWarnings = ReportWarnings(m_modelFolderAbs + "/" + QFileInfo(cdfGame).completeBaseName() + ".report.json");
	m_defaults.reset();
	m_pMaterialInfo->clear();
	RefreshMaterialType();
}

void CMmdToolPane::RefreshStatusLine()
{
	QStringList tried;
	const QString conv = MmdImport::FindConverter(&tried);
	QString       line = conv.isEmpty()
	                     ? tr("<span style='color:#e06c60'>Converter NOT found</span> (set the cvar mmd_Mmdconv or MMDCONV; looked at %1)").arg(tried.join("; ").toHtmlEscaped())
	                     : tr("Converter: %1").arg(Unix(conv).toHtmlEscaped());
	QStringList tips;
	if (m_haveState)
	{
		const CryMMD::SMmdModelState& st = m_state;
		if (st.lastRebuildTime > 0)
		{
			// one line: the full message (e.g. the list of copied files) goes into the tooltip
			const QString full = QString::fromUtf8(st.lastRebuild);
			const QString shown = m_pStatus->fontMetrics().elidedText(full, Qt::ElideRight, std::max(120, m_pStatus->width() - 220));
			line += tr("<br>Last rebuild %1 (%2 s): %3%4")
			        .arg(QDateTime::fromSecsSinceEpoch(st.lastRebuildTime).toString("HH:mm:ss"))
			        .arg(double(st.lastRebuildSeconds), 0, 'f', 1)
			        .arg(st.lastRebuildOk ? QString() : QString("<span style='color:#e06c60'>FAILED</span> "))
			        .arg(shown.toHtmlEscaped());
			if (shown != full)
				tips << tr("Last rebuild: %1").arg(full);
		}
		else if (st.rebuilding)
			line += tr("<br>Rebuild running...");
		else
			line += tr("<br>No rebuild in this session.");
		const QStringList rebuildDiags = QString::fromUtf8(st.rebuildDiags).split('\n', QString::SkipEmptyParts);
		QStringList       danceWarnings;
		const int         dance = m_pDanceCombo->currentIndex();
		if (dance >= 0 && dance < m_danceCafs.size())
		{
			QString rep = MmdImport::GameToAbsolute(QtUtil::ToString(m_danceCafs[dance]));
			rep.replace(QRegExp("\\.caf$"), ".report.json");
			danceWarnings = ReportWarnings(rep);
		}
		line += tr("<br>Warnings: model import %1, dance %2, last rebuild %3 (hover for the list)")
		        .arg(m_importWarnings.size()).arg(danceWarnings.size()).arg(rebuildDiags.size());
		if (st.animError[0])
			line += tr("<br><span style='color:#e06c60'>Motion: %1</span>").arg(QString::fromUtf8(st.animError).toHtmlEscaped());
		if (!m_importWarnings.isEmpty())
			tips << tr("Model import:") << m_importWarnings;
		if (!danceWarnings.isEmpty())
			tips << tr("Dance:") << danceWarnings;
		if (!rebuildDiags.isEmpty())
			tips << tr("Last rebuild:") << rebuildDiags;
	}
	m_pStatus->setText(line);
	m_pStatus->setToolTip(tips.isEmpty() ? tr("No warnings.") : tips.join("\n"));
}

// ---------------------------------------------------------------------------------------------
// Commands

template<typename TFunc>
void CMmdToolPane::UndoableEdit(const char* szWhat, TFunc func)
{
	CBaseObject* pObject = EditorObject();
	if (pObject)
	{
		// the object's snapshot includes its components: one Ctrl+Z restores the property (CineCam Grade does the same)
		CUndo undo(szWhat);
		pObject->StoreUndo(szWhat);
		func();
		pObject->SetModified(false, false);
	}
	else
		func();   // a runtime entity (mmd_spawn): nothing to undo or to save
	if (pObject)
		pObject->UpdateUIVars();
}

// ---------------------------------------------------------------------------------------------
// Outside parent

namespace
{
//! Hand / head bones first (PMX names), the ones a prop goes on most often.
const char* const kAttachFirst[] = { "右ダミー", "左ダミー", "右手首", "左手首", "右手先", "左手先", "頭", "首", "上半身2", "上半身", "下半身", "センター" };
}

void CMmdToolPane::FillAttachBones(const QString& targetCdf)
{
	m_attachBonesFor = targetCdf;
	m_pAttachBone->clear();
	if (targetCdf.isEmpty())
		return;
	QFile f(MmdImport::GameToAbsolute(QtUtil::ToString(QFileInfo(targetCdf).path() + "/" + QFileInfo(targetCdf).completeBaseName() + ".mmd.json")));
	if (!f.open(QIODevice::ReadOnly))
	{
		m_pAttachBone->addItem(tr("(no sidecar: type the bone in the inspector)"), QString());
		return;
	}
	const QJsonArray joints = QJsonDocument::fromJson(f.readAll()).object().value("joints").toArray();
	QList<QPair<QString, QString>> all;   // label, joint
	for (const QJsonValue& v : joints)
	{
		const QJsonObject j = v.toObject();
		if (j.value("kind").toString() != "bone")
			continue;
		const QString jp = j.value("originalName").toString(), en = j.value("originalNameEn").toString(), ce = j.value("name").toString();
		QString label = jp.isEmpty() ? ce : jp;
		if (!en.isEmpty() && en != jp)
			label += " / " + en;
		all.push_back({ label + "  [" + ce + "]", ce });
	}
	QStringList first;
	for (const char* sz : kAttachFirst)
		first << QString::fromUtf8(sz);
	for (const QString& want : first)
		for (const auto& e : all)
			if (e.first.startsWith(want + "  [") || e.first.startsWith(want + " / "))
				m_pAttachBone->addItem(e.first, e.second);
	if (m_pAttachBone->count())
		m_pAttachBone->insertSeparator(m_pAttachBone->count());
	for (const auto& e : all)
		m_pAttachBone->addItem(e.first, e.second);
}

void CMmdToolPane::RefreshAttach()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	CryMMD::SMmdAttachState a;
	if (!pPlugin || !pEntity || !pPlugin->GetModelAttach(*pEntity, a))
		return;
	// targets: the other MMD Models with a character (a stage has no bones)
	QStringList names;
	for (EntityId id : m_listed)
		if (IEntity* pE = gEnv->pEntitySystem->GetEntity(id))
			if (pE != pEntity && !QString::fromUtf8(pPlugin->GetModelFile(*pE)).endsWith(".cgf", Qt::CaseInsensitive))
				names << QString::fromUtf8(pE->GetName());
	const QString target = QString::fromUtf8(a.target);
	if (a.attached && !names.contains(target))
		names << target;   // saved, but no such model now: still shown
	const bool wasUpdating = m_updating;
	m_updating = true;
	if (names != m_attachTargets)
	{
		m_attachTargets = names;
		m_pAttachTarget->clear();
		m_pAttachTarget->addItem(tr("(free)"), QString());
		for (const QString& n : names)
			m_pAttachTarget->addItem(n, n);
	}
	if (!m_pAttachTarget->view()->isVisible())
		m_pAttachTarget->setCurrentIndex(a.attached ? std::max(0, m_pAttachTarget->findData(target)) : 0);
	// bones of the chosen target
	QString targetCdf;
	const QString shownTarget = m_pAttachTarget->currentData().toString();
	if (!shownTarget.isEmpty())
		if (IEntity* pT = gEnv->pEntitySystem->FindEntityByName(shownTarget.toUtf8().constData()))
			targetCdf = QString::fromUtf8(pPlugin->GetModelFile(*pT));
	if (targetCdf != m_attachBonesFor)
		FillAttachBones(targetCdf);
	if (!m_pAttachBone->view()->isVisible())
		m_pAttachBone->setCurrentIndex(a.attached ? m_pAttachBone->findData(QString::fromUtf8(a.bone)) : -1);
	m_pAttachBone->setEnabled(!shownTarget.isEmpty());
	m_pAttachHere->setEnabled(!shownTarget.isEmpty());
	m_updating = wasUpdating;
	QString info;
	if (!m_attachMessage.isEmpty())
		info = "<span style='color:#e0a040'>" + m_attachMessage.toHtmlEscaped() + "</span>";
	else if (!a.attached)
		info = tr("<span style='color:#909090'>free</span>");
	else if (!a.following)
		info = "<span style='color:#e0a040'>" + tr("not following: %1").arg(QString::fromUtf8(a.message)).toHtmlEscaped() + "</span>";
	else
		info = tr("offset %1, %2, %3 m  %4, %5, %6°").arg(double(a.position[0]), 0, 'f', 3).arg(double(a.position[1]), 0, 'f', 3).arg(double(a.position[2]), 0, 'f', 3)
		       .arg(double(a.rotation[0]), 0, 'f', 0).arg(double(a.rotation[1]), 0, 'f', 0).arg(double(a.rotation[2]), 0, 'f', 0);
	if (m_pAttachInfo->text() != info)
		m_pAttachInfo->setText(info);
	m_pAttachInfo->setToolTip(a.attached ? tr("Follows %1 : %2 every frame. Offset (MMD Model > Attach in the inspector): position in metres and rotation in "
	                                          "degrees in the bone's frame.").arg(target, QString::fromUtf8(a.bone))
	                                     : tr("Not attached. Choose a model and a bone; dropping a prop asset on a character in the viewport puts it in the right hand."));
}

void CMmdToolPane::SetAttach(const QString& target, const QString& bone, const float* offset6, bool keepPlacement, const char* szUndo)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (!pPlugin || !pEntity)
		return;
	bool ok = false;
	char msg[256] = {};
	UndoableEdit(szUndo, [&]() {
		ok = pPlugin->SetModelAttach(*pEntity, target.toUtf8().constData(), bone.toUtf8().constData(), offset6, keepPlacement, msg, sizeof(msg));
	});
	m_attachMessage = ok ? QString() : QString::fromUtf8(msg);
	RefreshAttach();
}

void CMmdToolPane::OnAttachTarget(int index)
{
	if (m_updating)
		return;
	// another model: its default hand bone, no offset; (free) detaches where the model is now
	SetAttach(m_pAttachTarget->itemData(index).toString(), QString(), nullptr, false, "MMD attach");
}

void CMmdToolPane::OnAttachBone(int index)
{
	if (m_updating || index < 0)
		return;
	CryMMD::SMmdAttachState a;
	IEntity* pEntity = Entity();
	if (!pEntity || !Plugin()->GetModelAttach(*pEntity, a))
		return;
	// the same offset on the other bone
	const float off[6] = { a.position[0], a.position[1], a.position[2], a.rotation[0], a.rotation[1], a.rotation[2] };
	SetAttach(m_pAttachTarget->currentData().toString(), m_pAttachBone->itemData(index).toString(), off, false, "MMD attach bone");
}

void CMmdToolPane::OnAttachHere()
{
	SetAttach(m_pAttachTarget->currentData().toString(), m_pAttachBone->currentData().toString(), nullptr, true, "MMD attach (keep placement)");
}

// ---------------------------------------------------------------------------------------------
// Part switches

namespace
{
std::vector<CryMMD::SMmdPart> ReadParts(CryMMD::ICryMMDPlugin* pPlugin, IEntity* pEntity)
{
	std::vector<CryMMD::SMmdPart> parts;
	if (!pPlugin || !pEntity)
		return parts;
	const int n = pPlugin->GetModelParts(*pEntity, nullptr, 0);
	parts.resize(size_t(std::max(0, std::min(n, 1024))));
	if (!parts.empty())
		parts.resize(size_t(std::max(0, std::min(pPlugin->GetModelParts(*pEntity, parts.data(), int(parts.size())), int(parts.size())))));
	return parts;
}
}

// ---------------------------------------------------------------------------------------------
// Drape bake

CryMMD::SMmdDrapeSettings CMmdToolPane::DrapeSettingsFromUi() const
{
	CryMMD::SMmdDrapeSettings s;
	if (m_pDrapePanel)
	{
		s.settleSeconds = float(m_pDrapeSettle->value());
		s.gravityScale = float(m_pDrapeGravity->value());
		s.collarHold = float(m_pDrapeHold->value());
		s.marginCm = float(m_pDrapeMargin->value());
		s.armsDownDeg = float(m_pDrapeArms->value());
	}
	return s;
}

void CMmdToolPane::OpenDrapePanel()
{
	if (!m_pDrapePanel)
	{
		// a small tool window that stays while the preview runs (the pane's rows stay as they are)
		m_pDrapePanel = new QWidget(this, Qt::Tool);
		m_pDrapePanel->setWindowTitle(tr("Drape"));
		m_pDrapePanel->setAttribute(Qt::WA_DeleteOnClose, false);
		const CryMMD::SMmdDrapeSettings d;
		auto spin = [this](double lo, double hi, double step, double value, int decimals, const QString& suffix, const QString& tip) {
			QDoubleSpinBox* p = new QDoubleSpinBox(m_pDrapePanel);
			p->setRange(lo, hi);
			p->setSingleStep(step);
			p->setDecimals(decimals);
			p->setValue(value);
			p->setSuffix(suffix);
			p->setToolTip(tip);
			p->setKeyboardTracking(false);
			return p;
		};
		m_pDrapeSettle = spin(1, 60, 1, d.settleSeconds, 1, tr(" s"), tr("Simulated time before the shape is taken. The last 40 % damp the cloth so it comes to rest."));
		m_pDrapeGravity = spin(0, 5, 0.1, d.gravityScale, 2, tr(" x"), tr("Gravity on the cloth, times the cloth's own gravity factor. More: hangs lower and tighter."));
		m_pDrapeHold = spin(0, 1, 0.05, d.collarHold, 2, tr(" x"), tr("How strongly the cloth is pulled to its authored shape while it settles (times its normal pull). "
		                                                              "0: only the pinned collar holds and gravity and the body shape it; 1: as in a dance."));
		m_pDrapeMargin = spin(0, 5, 0.1, d.marginCm, 2, tr(" cm"), tr("Added to the body colliders the cloth lies on: keeps the settled cloth off the coat / arms."));
		m_pDrapeArms = spin(0, 80, 5, d.armsDownDeg, 0, tr(" deg"), tr("Upper arms lowered from the bind pose while the cloth settles (a dance spends most of its time "
		                                                                 "with the arms down; 0 = bind pose). Only for a cloth that no arm bone moves (refused otherwise)."));
		for (QDoubleSpinBox* p : { m_pDrapeSettle, m_pDrapeGravity, m_pDrapeHold, m_pDrapeMargin, m_pDrapeArms })
			connect(p, static_cast<void (QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged), this, [this](double) {
				// a running preview takes new settings at once (it starts over from the bind shape)
				if (m_drapePhase == 1 || m_drapePhase == 2)
					OnDrapeCommand(CryMMD::EMmdDrapeCommand::Restart);
			});
		m_pDrapeStatus = new QLabel(m_pDrapePanel);
		m_pDrapeStatus->setWordWrap(true);
		m_pDrapeStatus->setMinimumWidth(300);
		m_pDrapeStatus->setFixedHeight(6 * m_pDrapeStatus->fontMetrics().lineSpacing() + 4);   // the panel keeps its size while the text changes
		m_pDrapeStatus->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		m_pDrapeStart = new QPushButton(tr("Start"), m_pDrapePanel);
		m_pDrapeStart->setToolTip(tr("Bind pose, dance stopped; the cloth starts from its current shape and settles with these settings (watch the viewport)."));
		m_pDrapeBake = new QPushButton(tr("Bake"), m_pDrapePanel);
		m_pDrapeBake->setToolTip(tr("Make the settled shape the cloth's shape: written to <model>.drape.json, the model is rebuilt and reloaded."));
		m_pDrapeCancel = new QPushButton(tr("Cancel"), m_pDrapePanel);
		m_pDrapeCancel->setToolTip(tr("End the preview; nothing changes."));
		m_pDrapeRemove = new QPushButton(tr("Remove Drape"), m_pDrapePanel);
		m_pDrapeRemove->setToolTip(tr("Delete <model>.drape.json and rebuild: the authored (spread) shape comes back."));
		connect(m_pDrapeStart, &QPushButton::clicked, this, [this]() {
			OnDrapeCommand(m_drapePhase == 1 || m_drapePhase == 2 ? CryMMD::EMmdDrapeCommand::Restart : CryMMD::EMmdDrapeCommand::Start);
		});
		connect(m_pDrapeBake, &QPushButton::clicked, this, [this]() { OnDrapeCommand(CryMMD::EMmdDrapeCommand::Bake); });
		connect(m_pDrapeCancel, &QPushButton::clicked, this, [this]() { OnDrapeCommand(CryMMD::EMmdDrapeCommand::Cancel); });
		connect(m_pDrapeRemove, &QPushButton::clicked, this, [this]() { OnDrapeCommand(CryMMD::EMmdDrapeCommand::Remove); });
		QFormLayout* pForm = new QFormLayout();
		pForm->addRow(tr("Settle time"), m_pDrapeSettle);
		pForm->addRow(tr("Gravity"), m_pDrapeGravity);
		pForm->addRow(tr("Collar hold"), m_pDrapeHold);
		pForm->addRow(tr("Collider margin"), m_pDrapeMargin);
		pForm->addRow(tr("Arms down"), m_pDrapeArms);
		QHBoxLayout* pButtons = new QHBoxLayout();
		for (QPushButton* p : { m_pDrapeStart, m_pDrapeBake, m_pDrapeCancel, m_pDrapeRemove })
			pButtons->addWidget(Fit(p, 24));
		QVBoxLayout* pLayout = new QVBoxLayout(m_pDrapePanel);
		pLayout->addLayout(pForm);
		pLayout->addWidget(m_pDrapeStatus);
		pLayout->addLayout(pButtons);
		m_pDrapePanel->installEventFilter(this);   // closing the window ends a running preview (Cancel)
	}
	m_pDrapePanel->setWindowTitle(tr("Drape - %1").arg(Entity() ? QString::fromUtf8(Entity()->GetName()) : tr("(no model)")));
	if (!m_pDrapePanel->isVisible())
	{
		m_pDrapePanel->adjustSize();
		m_pDrapePanel->move(m_pDrape->mapToGlobal(QPoint(0, m_pDrape->height() + 4)));
	}
	m_pDrapePanel->show();
	m_pDrapePanel->raise();
	RefreshDrapePanel();
}

void CMmdToolPane::StartDrapeOn(EntityId id)
{
	RefreshEntityList();
	Bind(id);
	OpenDrapePanel();
	OnDrapeCommand(CryMMD::EMmdDrapeCommand::Start);
}

void CMmdToolPane::OnDrapeCommand(CryMMD::EMmdDrapeCommand cmd)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (!pPlugin || !pEntity)
		return;
	if (cmd == CryMMD::EMmdDrapeCommand::Remove)
	{
		CQuestionDialog dlg;
		dlg.SetupQuestion(tr("Remove Drape"), tr("Delete the baked drape of this model and rebuild it with the authored cloth shape?"));
		if (dlg.Execute() != QDialogButtonBox::Yes)
			return;
	}
	const CryMMD::SMmdDrapeSettings s = DrapeSettingsFromUi();
	const bool ok = pPlugin->DrapeCommand(*pEntity, cmd, (cmd == CryMMD::EMmdDrapeCommand::Start || cmd == CryMMD::EMmdDrapeCommand::Restart) ? &s : nullptr);
	CryMMD::SMmdDrapeState st;
	pPlugin->GetDrapeState(*pEntity, st);
	CryLogAlways("[EditorMMD] drape %d on %s: %s - %s", int(cmd), pEntity->GetName(), ok ? "ok" : "refused", st.message);
	RefreshDrapePanel();
}

void CMmdToolPane::RefreshDrapePanel()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	CryMMD::SMmdDrapeState st;
	const bool             have = pPlugin && pEntity && pPlugin->GetDrapeState(*pEntity, st);
	m_drapePhase = have ? st.phase : 0;
	if (m_pDrape)
	{
		m_pDrape->setEnabled(have && st.hasCloth);
		const QString text = !have || !st.hasCloth ? tr("Drape...") : st.phase == 1 || st.phase == 2 ? tr("Draping...") : st.phase == 3 ? tr("Baking...")
		                     : st.hasDrapeFile ? tr("Drape (baked)...") : tr("Drape...");
		if (m_pDrape->text() != text)
			m_pDrape->setText(text);
		if (have && !st.hasCloth && m_pDrape->toolTip().indexOf(tr("no cloth part")) < 0)
			m_pDrape->setToolTip(tr("This model has no cloth part (VCloth) to drape."));
	}
	if (!m_pDrapePanel || !m_pDrapePanel->isVisible())
		return;
	static const char* const phases[] = { "not running", "settling", "settled - Bake takes this shape", "baking: converter running / model reloading" };
	QString text;
	if (!have)
		text = tr("No MMD Model bound.");
	else if (!st.hasCloth)
		text = tr("This model has no cloth part (VCloth) to drape.");
	else
	{
		text = tr("%1").arg(tr(phases[clamp_tpl(st.phase, 0, 3)]));
		if (st.phase == 1 || st.phase == 2)
			text += tr(" - %1 / %2 s, cloth moving %3 cm/s").arg(double(st.elapsed), 0, 'f', 1).arg(double(st.settings.settleSeconds), 0, 'f', 1)
			        .arg(double(st.speedCmPerS), 0, 'f', 1);
		text += st.hasDrapeFile ? tr("\nThis model has a baked drape.") : tr("\nThe cloth has its authored shape.");
		if (st.message[0])
			text += "\n" + QString::fromUtf8(st.message);
	}
	if (m_pDrapeStatus->text() != text)
		m_pDrapeStatus->setText(text);
	const bool running = have && (st.phase == 1 || st.phase == 2);
	m_pDrapeStart->setText(running ? tr("Restart") : tr("Start"));
	m_pDrapeStart->setEnabled(have && st.hasCloth && st.phase != 3);
	m_pDrapeBake->setEnabled(running);
	m_pDrapeCancel->setEnabled(running);
	m_pDrapeRemove->setEnabled(have && st.hasDrapeFile && st.phase != 3);
}

void CMmdToolPane::FillPartsMenu()
{
	m_pPartsMenu->clear();
	for (QMenu* pOld : m_pPartsMenu->findChildren<QMenu*>(QString(), Qt::FindDirectChildrenOnly))
		delete pOld;   // the Materials submenu of the last opening (clear() leaves it)
	const std::vector<CryMMD::SMmdPart> parts = ReadParts(Plugin(), Entity());
	if (parts.empty())
	{
		m_pPartsMenu->addAction(tr("(the model is loading)"))->setEnabled(false);
		return;
	}
	auto add = [this](QMenu* pMenu, const CryMMD::SMmdPart& p, bool checkedWhenOff, const QString& tip) {
		QAction* pAction = pMenu->addAction(QString::fromUtf8(p.label));
		pAction->setCheckable(true);
		pAction->setChecked(checkedWhenOff ? p.off : !p.off);
		pAction->setToolTip(tip);
		const std::string key = p.key;
		connect(pAction, &QAction::toggled, this, [this, key, checkedWhenOff](bool checked) { OnPartToggled(key, checkedWhenOff ? checked : !checked); });
	};
	int cloths = 0, toggles = 0, mats = 0, off = 0;
	for (const auto& p : parts)
	{
		cloths += p.kind == 0;
		toggles += p.kind == 1;
		mats += p.kind == 2;
		off += p.off;
	}
	m_pPartsMenu->setToolTipsVisible(true);
	if (cloths)
	{
		m_pPartsMenu->addAction(tr("Cloth parts (checked = shown)"))->setEnabled(false);
		for (const auto& p : parts)
			if (p.kind == 0)
				add(m_pPartsMenu, p, false, tr("A VCloth part. Off: not drawn, no shadow or outline, not simulated; its materials are hidden in the body too. "
				                               "Back on, it starts again from the body."));
	}
	if (toggles)
	{
		if (cloths)
			m_pPartsMenu->addSeparator();
		m_pPartsMenu->addAction(tr("PMX hide morphs (checked = applied)"))->setEnabled(false);
		for (const auto& p : parts)
			if (p.kind == 1)
				add(m_pPartsMenu, p, true, tr("A material morph of the PMX that hides (or swaps) materials. Checked: applied, whatever the dance keys."));
	}
	m_pPartsMenu->addSeparator();
	QMenu* pMats = m_pPartsMenu->addMenu(tr("Materials (%1)").arg(mats));
	pMats->installEventFilter(this);
	pMats->setToolTipsVisible(true);
	for (const auto& p : parts)
		if (p.kind == 2)
			add(pMats, p, false, tr("Unchecked: this material is not drawn (no shadow, no outline) in any skin of this model."));
	m_pPartsMenu->addSeparator();
	QAction* pAll = m_pPartsMenu->addAction(tr("Show All"));
	pAll->setEnabled(off > 0);
	connect(pAll, &QAction::triggered, this, [this]() { OnPartToggled(std::string(), false); });
}

void CMmdToolPane::OnPartToggled(const std::string& key, bool off)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (!pPlugin || !pEntity)
		return;
	// one undo step per switch; key "" = every part shown again
	UndoableEdit("MMD Model part", [&]() {
		if (key.empty())
		{
			for (const auto& p : ReadParts(pPlugin, pEntity))
				if (p.off)
					pPlugin->SetModelPart(*pEntity, p.key, false);
		}
		else
			pPlugin->SetModelPart(*pEntity, key.c_str(), off);
	});
	RefreshPartsButton();
}

void CMmdToolPane::RefreshPartsButton()
{
	const std::vector<CryMMD::SMmdPart> parts = ReadParts(Plugin(), Entity());
	QStringList offNames;
	for (const auto& p : parts)
		if (p.off)
			offNames << QString::fromUtf8(p.label) + (p.kind == 1 ? tr(" (applied)") : QString());
	const QString text = (offNames.isEmpty() ? tr("Parts") : tr("Parts (%1 off)").arg(offNames.size())) + QString(" ") + QChar(0x25BE);
	if (m_pParts->text() != text)
		m_pParts->setText(text);
	const QString tip = (parts.empty() ? tr("Switch parts of the model on and off (cloth parts, the PMX's hide morphs, materials).")
	                                   : offNames.isEmpty() ? tr("Switch parts of the model on and off: cloth parts, the PMX's hide morphs, single materials. All shown.")
	                                                        : tr("Off: %1").arg(offNames.join(", "))) +
	                    tr("\nSaved with the entity (MMD Model > Parts); console mmd_part.");
	if (m_pParts->toolTip() != tip)
		m_pParts->setToolTip(tip);
	m_pParts->setEnabled(!parts.empty());
}

void CMmdToolPane::Command(CryMMD::EMmdModelCommand cmd, float value, unsigned groups)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (!pPlugin || !pEntity)
		return;
	using C = CryMMD::EMmdModelCommand;
	// the music Offset / Volume / Mute are saved properties too (Music > Offset / Volume / Mute): an undo step marks the level
	// modified, so Save keeps them (before, only the Save button of the offset did)
	const bool setting = cmd == C::SetSpeed || cmd == C::SetLoop || cmd == C::SetStartFrame || cmd == C::SetPhysics || cmd == C::SetOutline || cmd == C::SetGroupOffset ||
	                     cmd == C::SetMusicOffset || cmd == C::SetMusicVolume || cmd == C::SetMusicMute;
	if (setting)
		UndoableEdit("MMD Model setting", [&]() { pPlugin->ModelCommand(*pEntity, cmd, value, groups); });
	else
	{
		// transport: the runtime and Playing / Frame, no undo step (as a play head)
		pPlugin->ModelCommand(*pEntity, cmd, value, groups);
		if (cmd != C::ResetPhysics && cmd != C::Rebuild)
			if (CBaseObject* pObject = EditorObject())
				pObject->UpdateUIVars();
	}
	RefreshFromState(false);
}

void CMmdToolPane::OnPlayPause()
{
	Command(m_state.playing ? CryMMD::EMmdModelCommand::Pause : CryMMD::EMmdModelCommand::Play);
}

void CMmdToolPane::OnStop()
{
	Command(CryMMD::EMmdModelCommand::Stop);
}

void CMmdToolPane::OnScrubPressed()
{
	m_scrubbing = true;
	m_scrubWasPlaying = m_state.playing;
	if (m_scrubWasPlaying)
		Command(CryMMD::EMmdModelCommand::Pause);
}

void CMmdToolPane::OnScrubMoved(int frame)
{
	// every position the handle passes seeks there (the component resets the secondary motion at each)
	if (CryMMD::ICryMMDPlugin* pPlugin = Plugin())
		if (IEntity* pEntity = Entity())
			pPlugin->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::Seek, float(frame));
	m_pFrame->setValue(frame);
	m_pTime->setText(QString("%1 / %2  (%3 frames)").arg(TimeText(float(frame)), TimeText(float(m_state.frameCount))).arg(m_state.frameCount));
}

void CMmdToolPane::OnScrubReleased()
{
	m_scrubbing = false;
	Command(CryMMD::EMmdModelCommand::Seek, float(m_pScrub->value()));
	if (m_scrubWasPlaying)
		Command(CryMMD::EMmdModelCommand::Play);
}

void CMmdToolPane::OnFrameEdited()
{
	if (m_updating)
		return;
	if (std::abs(float(m_pFrame->value()) - m_state.frame) >= 0.5f)
		Command(CryMMD::EMmdModelCommand::Seek, float(m_pFrame->value()));
	m_pFrame->clearFocus();
}

void CMmdToolPane::OnLoop(bool on)
{
	if (!m_updating)
		Command(CryMMD::EMmdModelCommand::SetLoop, on ? 1.0f : 0.0f);
}

void CMmdToolPane::OnSpeed()
{
	if (!m_updating && std::abs(float(m_pSpeed->value()) - m_state.speed) > 1e-4f)
		Command(CryMMD::EMmdModelCommand::SetSpeed, float(m_pSpeed->value()));
}

void CMmdToolPane::OnStartFrame()
{
	if (!m_updating && std::abs(float(m_pStartFrame->value()) - m_state.startFrame) >= 0.5f)
		Command(CryMMD::EMmdModelCommand::SetStartFrame, float(m_pStartFrame->value()));
}

void CMmdToolPane::OnPhysicsSwitch()
{
	if (m_updating)
		return;
	const unsigned groups = (m_pHair->isChecked() ? CryMMD::eMmdModelGroup_Hair : 0u) | (m_pSheets->isChecked() ? CryMMD::eMmdModelGroup_Sheets : 0u) |
	                        (m_pJiggle->isChecked() ? CryMMD::eMmdModelGroup_Jiggle : 0u) | (m_pRopes->isChecked() ? CryMMD::eMmdModelGroup_Ropes : 0u);
	Command(CryMMD::EMmdModelCommand::SetPhysics, m_pPhysOn->isChecked() ? 1.0f : 0.0f, groups);
}

// ---------------------------------------------------------------------------------------------
// Group dance

namespace
{

QJsonObject ReadJsonAbs(const QString& abs)
{
	QFile f(abs);
	return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

} // namespace

void CMmdToolPane::OnGroup(bool allInLevel)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pBound = Entity();
	if (!pPlugin || !pBound || m_groupBusy || !m_state.motion[0])
		return;
	// members: the selected MMD Models (+ this one); fewer than two selected -> every MMD Model in the level
	std::vector<EntityId> members;
	members.push_back(pBound->GetId());
	if (!allInLevel)
		if (const ISelectionGroup* pSel = GetIEditor()->GetISelectionGroup())
			for (int i = 0; i < pSel->GetCount(); ++i)
				if (CBaseObject* pObj = pSel->GetObject(i))
					if (IEntity* pEnt = pObj->GetIEntity())
					{
						CryMMD::SMmdModelState st;
						if (pPlugin->GetModelState(*pEnt, st) && std::find(members.begin(), members.end(), pEnt->GetId()) == members.end())
							members.push_back(pEnt->GetId());
					}
	if (members.size() < 2)
	{
		members.assign(1, pBound->GetId());
		std::vector<EntityId> all(size_t(std::max(0, pPlugin->ListModelEntities(nullptr, 0))));
		if (!all.empty())
			all.resize(size_t(pPlugin->ListModelEntities(all.data(), int(all.size()))));
		for (EntityId id : all)
			if (std::find(members.begin(), members.end(), id) == members.end())
				members.push_back(id);
	}
	// the group name: this model's, else the first "Group<n>" no other model uses
	std::string group = m_state.group;
	if (group.empty())
	{
		std::vector<EntityId> all(size_t(std::max(0, pPlugin->ListModelEntities(nullptr, 0))));
		if (!all.empty())
			all.resize(size_t(pPlugin->ListModelEntities(all.data(), int(all.size()))));
		for (int n = 1; group.empty(); ++n)
		{
			const std::string candidate = "Group" + std::to_string(n);
			bool used = false;
			for (EntityId id : all)
			{
				IEntity*               pEnt = gEnv->pEntitySystem->GetEntity(id);
				CryMMD::SMmdModelState st;
				used |= pEnt && std::find(members.begin(), members.end(), id) == members.end() && pPlugin->GetModelState(*pEnt, st) && !stricmp(st.group, candidate.c_str());
			}
			if (!used)
				group = candidate;
		}
	}
	// the dance: its name and source VMD from this model's import record
	const QString caf = QString::fromUtf8(m_state.motion);
	const QString danceName = QFileInfo(caf).completeBaseName();
	QString       source;
	bool          loop = false;
	for (const QJsonValue& v : ReadJsonAbs(m_recordAbs).value("motions").toArray())
	{
		const QJsonObject m = v.toObject();
		if (m.value("caf").toString().compare(caf, Qt::CaseInsensitive) == 0 || m.value("name").toString() == danceName)
		{
			source = m.value("source").toString();
			loop = m.value("loop").toBool();
		}
	}
	// per member: the same .caf for the same model, else <its model>/anim/<name>.caf when it exists, else a bake
	struct SBake
	{
		size_t member;
		string record;
	};
	std::vector<std::string> cafs(members.size());
	std::vector<SBake>       bakes;
	QStringList              problems;
	for (size_t i = 0; i < members.size(); ++i)
	{
		IEntity*               pEnt = gEnv->pEntitySystem->GetEntity(members[i]);
		CryMMD::SMmdModelState st;
		if (!pEnt || !pPlugin->GetModelState(*pEnt, st))
			continue;
		const QString cdf = QString::fromUtf8(st.cdf[0] ? st.cdf : pPlugin->GetModelFile(*pEnt));
		if (cdf.compare(QString::fromUtf8(m_state.cdf), Qt::CaseInsensitive) == 0)
		{
			cafs[i] = m_state.motion;
			continue;
		}
		const QString own = GameFolderOf(QtUtil::ToString(cdf).c_str()) + "/anim/" + danceName + ".caf";
		if (QFileInfo::exists(MmdImport::GameToAbsolute(QtUtil::ToString(own))))
		{
			cafs[i] = QtUtil::ToString(own).c_str();
			continue;
		}
		const string record = PathUtil::ReplaceExtension(QtUtil::ToString(cdf), "mmdmodel");
		if (source.isEmpty() || !QFileInfo::exists(source))
			problems << tr("%1: no bake of '%2' for %3, and the dance's VMD %4 is not available").arg(QString::fromUtf8(pEnt->GetName()), danceName,
			                                                                                           QFileInfo(cdf).completeBaseName(), source.isEmpty() ? tr("(unknown)") : source);
		else if (!QFileInfo::exists(MmdImport::GameToAbsolute(record)))
			problems << tr("%1: %2 was not imported in Sandbox (no import record): import the VMD onto it").arg(QString::fromUtf8(pEnt->GetName()), QFileInfo(cdf).completeBaseName());
		else
		{
			// one bake per model, shared by the members showing it
			bool queued = false;
			for (const SBake& b : bakes)
				queued |= b.record == record;
			if (!queued)
				bakes.push_back({ i, record });
			cafs[i] = QtUtil::ToString(own).c_str();   // filled once the bake is installed
		}
	}
	CryLogAlways("[EditorMMD] MMD Tool: group '%s' of %d models, dance %s, %d bake(s) needed", group.c_str(), int(members.size()), m_state.motion, int(bakes.size()));
	if (bakes.empty())
	{
		FinishGroup(members, cafs, group, problems, 0);
		return;
	}
	m_groupBusy = true;
	RefreshFromState(false);
	std::vector<string> records;
	for (const SBake& b : bakes)
		records.push_back(b.record);
	QPointer<CMmdToolPane> self(this);
	ThreadingUtils::AsyncQueue([self, records, source, danceName, loop, members, cafs, group, problems]()
	{
		QStringList          errors = problems;
		std::vector<CAsset*> assets;
		int                  baked = 0;
		for (const string& record : records)
		{
			const MmdImport::SMotionPlan plan = MmdImport::PrepareMotion(source, record, danceName, loop);
			if (!plan.ok)
			{
				errors << QObject::tr("bake of %1 for %2 FAILED: %3").arg(danceName, QtUtil::ToQString(record), plan.error);
				continue;
			}
			QStringList                warnings;
			const std::vector<CAsset*> a = MmdImport::InstallMotion(plan, warnings);
			assets.insert(assets.end(), a.begin(), a.end());
			++baked;
			CryLogAlways("[EditorMMD] MMD Tool: group dance %s baked for %s (%d warning(s))", QtUtil::ToString(danceName).c_str(), record.c_str(), warnings.size());
		}
		ThreadingUtils::PostOnMainThread([self, assets, members, cafs, group, errors, baked]() mutable
		{
			CAssetManager::GetInstance()->MergeAssets(assets);
			if (!self)
				return;
			self->m_groupBusy = false;
			self->FinishGroup(members, cafs, group, errors, baked);
		});
	});
}

void CMmdToolPane::FinishGroup(const std::vector<EntityId>& members, const std::vector<std::string>& cafs, const std::string& group, const QStringList& problems, int baked)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pBound = Entity();
	if (!pPlugin || !pBound)
		return;
	const CryMMD::SMmdModelState lead = m_state;
	int                          joined = 0;
	{
		CUndo undo("Group MMD dance");
		for (size_t i = 0; i < members.size(); ++i)
		{
			IEntity*               pEnt = gEnv->pEntitySystem->GetEntity(members[i]);
			CryMMD::SMmdModelState st;
			if (!pEnt || cafs[i].empty() || !pPlugin->GetModelState(*pEnt, st))
				continue;
			const string caf = cafs[i].c_str();
			if (!QFileInfo::exists(MmdImport::GameToAbsolute(caf)))
				continue;   // the bake failed (listed in problems)
			CBaseObject* pObj = CEntityObject::FindFromEntityId(members[i]);
			if (pObj)
				pObj->StoreUndo("Group MMD dance");
			pPlugin->SetModelGroup(*pEnt, group.c_str());
			if (stricmp(st.motion, caf.c_str()))
				pPlugin->SetModelMotion(*pEnt, caf.c_str(), false);
			if (pObj)
			{
				pObj->SetModified(false, false);
				pObj->UpdateUIVars();
			}
			++joined;
		}
	}
	// transport of this model for the whole group (the commands run on every member), then the same frame and play state
	pPlugin->ModelCommand(*pBound, CryMMD::EMmdModelCommand::SetSpeed, lead.speed);
	pPlugin->ModelCommand(*pBound, CryMMD::EMmdModelCommand::SetLoop, lead.loop ? 1.0f : 0.0f);
	pPlugin->ModelCommand(*pBound, CryMMD::EMmdModelCommand::SetStartFrame, lead.startFrame);
	pPlugin->ModelCommand(*pBound, CryMMD::EMmdModelCommand::Seek, lead.frame);
	if (lead.playing)
		pPlugin->ModelCommand(*pBound, CryMMD::EMmdModelCommand::Play);
	CryLogAlways("[EditorMMD] MMD Tool: group '%s': %d of %d models joined, %d dance bake(s)%s%s", group.c_str(), joined, int(members.size()), baked,
	             problems.isEmpty() ? "" : "; problems: ", QtUtil::ToString(problems.join("; ")).c_str());
	if (!problems.isEmpty())
		MmdImport::ReportWarnings(tr("Group %1").arg(QString::fromUtf8(group.c_str())), problems);
	RefreshFromState(true);
}

void CMmdToolPane::OnLeaveGroup()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (!pPlugin || !pEntity)
		return;
	UndoableEdit("Leave MMD group", [&]() { pPlugin->SetModelGroup(*pEntity, ""); });
	RefreshFromState(false);
}

void CMmdToolPane::OnGroupOffset()
{
	if (!m_updating && std::abs(float(m_pGroupOffset->value()) - m_state.groupOffset) > 1e-3f)
		Command(CryMMD::EMmdModelCommand::SetGroupOffset, float(m_pGroupOffset->value()));
	m_pGroupOffset->clearFocus();
}

void CMmdToolPane::OnDanceChosen(int index)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (m_updating || !pPlugin || !pEntity || index < 0 || index >= m_danceCafs.size())
		return;
	const string caf = QtUtil::ToString(m_danceCafs[index]);
	const bool   play = m_state.playing;
	UndoableEdit("Set MMD dance", [&]() { pPlugin->SetModelMotion(*pEntity, caf.c_str(), play); });
	CryLogAlways("[EditorMMD] MMD Tool: %s dance %s", pEntity->GetName(), caf.c_str());
	RefreshFromState(false);
}

void CMmdToolPane::OnCameraChosen(int index)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (m_updating || !pPlugin || !pEntity || index < 0 || index > m_cameraFiles.size())
		return;
	const string cam = index == 0 ? string() : QtUtil::ToString(m_cameraFiles[index - 1]);
	UndoableEdit("Set MMD camera", [&]() { pPlugin->SetModelCamera(*pEntity, cam.c_str()); });
	CryLogAlways("[EditorMMD] MMD Tool: %s camera %s", pEntity->GetName(), cam.empty() ? "(none)" : cam.c_str());
	RefreshFromState(false);
}

void CMmdToolPane::OnLightChosen(int index)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (m_updating || !pPlugin || !pEntity || index < 0 || index > m_lightFiles.size())
		return;
	const string light = index == 0 ? string() : QtUtil::ToString(m_lightFiles[index - 1]);
	UndoableEdit("Set MMD light", [&]() { pPlugin->SetModelLight(*pEntity, light.c_str()); });
	CryLogAlways("[EditorMMD] MMD Tool: %s light %s", pEntity->GetName(), light.empty() ? "(none)" : light.c_str());
	RefreshFromState(false);
}

void CMmdToolPane::OnLightEnabled(bool on)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (m_updating || !pPlugin || !pEntity)
		return;
	UndoableEdit(on ? "Enable MMD light" : "Disable MMD light", [&]() { pPlugin->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetLightEnabled, on ? 1.0f : 0.0f); });
	RefreshFromState(false);
}

void CMmdToolPane::OnMusicChosen(int index)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	if (m_updating || !pPlugin || !pEntity || index < 0 || index > m_musicFiles.size())
		return;
	const string music = index == 0 ? string() : QtUtil::ToString(m_musicFiles[index - 1]);
	UndoableEdit("Set MMD music", [&]() { pPlugin->SetModelMusic(*pEntity, music.c_str(), true); });
	CryLogAlways("[EditorMMD] MMD Tool: %s music %s", pEntity->GetName(), music.empty() ? "(none)" : music.c_str());
	RefreshFromState(false);
}

void CMmdToolPane::OnMusicOffset()
{
	if (!m_updating && std::abs(float(m_pMusicOffset->value()) - m_state.musicOffset) > 1e-3f)
		Command(CryMMD::EMmdModelCommand::SetMusicOffset, float(m_pMusicOffset->value()));
}

void CMmdToolPane::OnMusicNudge(float frames)
{
	if (m_updating || !m_state.music[0])
		return;
	// the spin box's signal sends the command (and the component restarts a playing music at the new place at once)
	m_pMusicOffset->setValue(double(m_state.musicOffset + frames));
}

void CMmdToolPane::ReadSavedMusicOffset()
{
	const std::string music = m_haveState ? m_state.music : "";
	m_musicSavedFor = music;
	m_musicSavable = false;
	m_musicSavedOffset = 0.0f;
	if (music.empty() || !QString::fromUtf8(music.c_str()).endsWith(".mmdmusic", Qt::CaseInsensitive))
		return;
	QFile f(MmdImport::GameToAbsolute(string(music.c_str())));
	if (!f.open(QIODevice::ReadOnly))
		return;
	const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
	if (o.value("schema").toString() != "mmd-music")
		return;
	m_musicSavable = true;
	m_musicSavedOffset = float(o.value("offsetFrames").toDouble(0.0));
}

void CMmdToolPane::OnMusicSave()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	IEntity*               pEntity = Entity();
	ReadSavedMusicOffset();
	if (!pPlugin || !pEntity || !m_musicSavable)
		return;
	const float   offset = m_state.musicOffset;
	const QString musicGame = QString::fromUtf8(m_state.music);
	const QString abs = MmdImport::GameToAbsolute(string(m_state.music));
	auto          writeOffset = [offset](const QString& path, const std::function<bool(QJsonObject&)>& edit) {
		QFile in(path);
		if (!in.open(QIODevice::ReadOnly))
			return false;
		QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
		in.close();
		if (o.isEmpty() || !edit(o))
			return false;
		QSaveFile out(path);
		if (!out.open(QIODevice::WriteOnly))
			return false;
		out.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
		return out.commit();
	};
	if (!writeOffset(abs, [offset](QJsonObject& o) { o["offsetFrames"] = double(offset); return true; }))
	{
		m_pMusicInfo->setText(tr("<span style='color:#e06c60'>Could not write %1</span>").arg(abs.toHtmlEscaped()));
		return;
	}
	// the import record's list too (it shows the offset of each music)
	if (QFileInfo::exists(m_recordAbs))
		writeOffset(m_recordAbs, [offset, musicGame](QJsonObject& o) {
			QJsonArray list = o.value("musics").toArray();
			bool       found = false;
			for (int i = 0; i < list.size(); ++i)
			{
				QJsonObject m = list[i].toObject();
				if (m.value("mmdmusic").toString().compare(musicGame, Qt::CaseInsensitive) == 0)
				{
					m["offsetFrames"] = double(offset);
					list[i] = m;
					found = true;
				}
			}
			o["musics"] = list;
			return found;
		});
	// the entity's own Offset is the level's; one undo step marks the level changed, so saving the level keeps it too
	UndoableEdit("MMD music offset", [&]() { pPlugin->ModelCommand(*pEntity, CryMMD::EMmdModelCommand::SetMusicOffset, offset); });
	CryLogAlways("[EditorMMD] MMD Tool: music offset %.2f frames saved to %s", offset, QtUtil::ToString(abs).c_str());
	ReadSavedMusicOffset();
	RefreshFromState(false);
}

bool CMmdToolPane::ConverterBaseArgs(QStringList& args, QString& error) const
{
	return ConverterArgsFor(m_cdf, QString::fromUtf8(m_state.sourcePmx), args, error);
}

bool CMmdToolPane::ConverterArgsFor(const std::string& cdf, const QString& pmx, QStringList& args, QString& error)
{
	const QString name = QFileInfo(QString::fromUtf8(cdf.c_str())).completeBaseName();
	const QString folderAbs = QFileInfo(MmdImport::GameToAbsolute(string(cdf.c_str()))).absolutePath();
	MmdParams::CJsonSpanDoc side;
	{
		QFile f(folderAbs + "/" + name + ".mmd.json");
		std::string why;
		if (!f.open(QIODevice::ReadOnly) || !side.Parse(f.readAll().toStdString(), why))
			error = tr("cannot read %1.mmd.json next to the model").arg(name);
	}
	if (pmx.isEmpty() || !QFileInfo(pmx).exists())
		error = tr("the source PMX is unknown or missing ('%1'; the import record or the component's Source PMX names it)").arg(pmx);
	if (!error.isEmpty())
		return false;
	const auto    rootNode = side.Root();
	const QString assetDir = QString::fromUtf8(side.String(side.Member(rootNode, "assetDir")).c_str());
	const int     scaleNode = side.Member(rootNode, "unitScale");
	const QString scale = scaleNode >= 0 ? QString::fromUtf8(side.Node(scaleNode).str.c_str()) : QString();
	const int     flipNode = side.Member(rootNode, "uvFlipV");
	const bool    flip = flipNode >= 0 && side.Node(flipNode).b;
	args << "model" << pmx << "--name" << name << "--asset-dir" << (assetDir.isEmpty() ? GameFolderOf(cdf) : assetDir);
	if (!scale.isEmpty())
		args << "--scale" << scale;
	if (flip)
		args << "--flip-v";
	return true;
}

void CMmdToolPane::SwitchMaterialShader(const std::string& cdf, const QString& sourcePmx, const QString& shader, std::function<void(const QString& error)> done)
{
	const QString conv = MmdImport::FindConverter();
	QStringList   args;
	QString       error;
	if (conv.isEmpty())
		error = tr("the converter (mmdconv.exe) was not found");
	else
		ConverterArgsFor(cdf, sourcePmx, args, error);
	if (!error.isEmpty())
	{
		done(error);
		return;
	}
	const QString folderAbs = QFileInfo(MmdImport::GameToAbsolute(string(cdf.c_str()))).absolutePath();
	args << "--out" << folderAbs << "--shader" << shader << "--materials-only" << "--ndjson";
	CryLogAlways("[EditorMMD] MMD Tool: %s materials -> %s", cdf.c_str(), QtUtil::ToString(shader).c_str());
	auto shaderName = [](const QString& s) { return string(s == "mmdshade" ? "MmdShade" : s == "mmdflat" ? "MmdFlat" : "Illum"); };
	ThreadingUtils::AsyncQueue([args, cdf, done, shader, shaderName]()
	{
		const MmdImport::SConvertRun run = MmdImport::Convert(args);
		const QString error = !run.processError.isEmpty() ? run.processError : (run.exitCode != 0 && run.exitCode != 4) ? run.FirstError() : QString();   // 4: written, other diagnostics
		ThreadingUtils::PostOnMainThread([error, cdf, done, shader, shaderName]()
		{
			if (!error.isEmpty())
			{
				CryLogAlways("[EditorMMD] MMD Tool: material switch FAILED: %s", QtUtil::ToString(error).c_str());
				done(error);
				return;
			}
			// the editor's material object re-reads the file: the engine material (and every entity using it) changes at once
			bool reloaded = false;
			if (CMaterialManager* pManager = GetIEditor()->GetMaterialManager())
				if (CMaterial* pMtl = pManager->LoadMaterial(PathUtil::ReplaceExtension(string(cdf.c_str()), "mtl"), false))
				{
					pMtl->Reload();
					pMtl->SetModified(false);   // else the editor saves its own copy of the .mtl over the converter's on the next level change
					reloaded = true;
				}
			// the skins draw the material the editor object reloaded - else (a second engine material of that name) load the
			// models again
			const string wanted = shaderName(shader);
			auto drawnShader = [&cdf]() {
				IMaterial* pDrawn = MmdLook::RenderedMaterial(cdf);
				IMaterial* pSub = pDrawn && pDrawn->GetSubMtlCount() > 0 ? pDrawn->GetSubMtl(0) : pDrawn;
				return string(pSub && pSub->GetShaderItem().m_pShader ? pSub->GetShaderItem().m_pShader->GetName() : "");
			};
			if (stricmp(drawnShader().c_str(), wanted.c_str()) != 0)
			{
				CryLogAlways("[EditorMMD] MMD Tool: the model still draws %s after the material reload - reading the .mtl into the drawn material", drawnShader().c_str());
				MmdLook::ReloadDrawnMaterial(cdf);
				reloaded = stricmp(drawnShader().c_str(), wanted.c_str()) == 0;
			}
			if (!reloaded)
				MmdImport::ReloadModelEntities(string(cdf.c_str()));
			CryLogAlways("[EditorMMD] MMD Tool: materials of %s written and %s", cdf.c_str(),
			             reloaded ? "reloaded" : "the model reloaded (material not open in the editor)");
			done(QString());
		});
	});
}

void CMmdToolPane::RefreshMaterialType()
{
	const QString mtlAbs = m_cdf.empty() ? QString() : m_modelFolderAbs + "/" + QFileInfo(QString::fromUtf8(m_cdf.c_str())).completeBaseName() + ".mtl";
	m_mtlType = -1;
	m_mtlStamp = mtlAbs.isEmpty() ? 0 : MmdParams::CParamDoc::FileStamp(QtUtil::ToString(mtlAbs).c_str());
	QFile f(mtlAbs);
	if (!mtlAbs.isEmpty() && f.open(QIODevice::ReadOnly))
	{
		const QString text = QString::fromUtf8(f.readAll());
		const int     flat = text.count("Shader=\"MmdFlat\"", Qt::CaseInsensitive);
		const int     shade = text.count("Shader=\"MmdShade\"", Qt::CaseInsensitive);
		const int     all = text.count("Shader=\"", Qt::CaseSensitive);
		m_mtlType = flat + shade == 0 ? 0 : flat == all ? 1 : shade == all ? 3 : 2;
	}
	m_updating = true;
	m_pMaterialCombo->setCurrentIndex(m_mtlType == 0 ? 0 : m_mtlType == 1 ? 1 : m_mtlType == 3 ? 2 : -1);
	m_updating = false;
	m_pMaterialCombo->setEnabled(m_mtlType >= 0 && !m_mtlBusy);
	const bool flat = m_mtlType >= 1;   // MmdFlat, MmdShade or mixed
	m_pOutline->setEnabled(flat);
	const QString outlineTip = flat ? tr("Edge lines (Rendering > Outline of the MMD Model component); the PMX edge settings of each material give "
	                                     "colour and width.\nInside: a line inside the silhouette, drawn from the depth on screen (no extra draw).\n"
	                                     "Outside: the MMD edge, a band outside the silhouette (the model is drawn a second time).")
	                                : tr("Outlines are drawn by MmdFlat / MmdShade materials only: set Material to one of them first.");
	m_pOutlineHost->setToolTip(outlineTip);
	m_pOutline->setToolTip(outlineTip);
	for (QLabel* pLabel : m_pOutlineHost->findChildren<QLabel*>())
	{
		pLabel->setToolTip(outlineTip);
		pLabel->setEnabled(flat);
	}
	if (m_mtlType == 2 && !m_mtlBusy)
		m_pMaterialInfo->setText(tr("mixed (some materials edited by hand)"));
	else if (m_mtlType < 0 && !m_cdf.empty())
		m_pMaterialInfo->setText(tr("no .mtl next to the model"));
}

void CMmdToolPane::OnMaterialChosen(int index)
{
	if (m_updating || m_mtlBusy || index < 0 || m_cdf.empty())
		return;
	const QString shader = m_pMaterialCombo->itemData(index).toString();
	if ((shader == "illum" && m_mtlType == 0) || (shader == "mmdflat" && m_mtlType == 1) || (shader == "mmdshade" && m_mtlType == 3))
		return;
	m_mtlBusy = true;
	m_pMaterialCombo->setEnabled(false);
	m_pMaterialInfo->setText(tr("writing the materials..."));
	const std::string forCdf = m_cdf;
	const QString     label = m_pMaterialCombo->itemText(index);
	const qint64      startMs = QDateTime::currentMSecsSinceEpoch();
	QPointer<CMmdToolPane> self(this);
	SwitchMaterialShader(m_cdf, QString::fromUtf8(m_state.sourcePmx), shader, [self, forCdf, label, startMs](const QString& error)
	{
		if (!self)
			return;
		self->m_mtlBusy = false;
		if (!error.isEmpty())
		{
			self->m_pMaterialInfo->setText(tr("<span style='color:#e06c60'>Not switched: %1</span>").arg(error.toHtmlEscaped()));
			self->RefreshMaterialType();
			return;
		}
		if (forCdf == self->m_cdf)
		{
			self->m_pMaterialInfo->setText(tr("%1 (%2 s; previous file kept as .mtl.bak)").arg(label)
			                               .arg(double(QDateTime::currentMSecsSinceEpoch() - startMs) / 1000.0, 0, 'f', 1));
			self->RefreshMaterialType();
		}
	});
}

void CMmdToolPane::OnOutline(int mode)
{
	if (!m_updating)
		Command(CryMMD::EMmdModelCommand::SetOutline, float(clamp_tpl(mode, 0, 2)));
}

void CMmdToolPane::OnMusicVolume()
{
	if (m_updating)
		return;
	const float v = float(m_pMusicVolume->value()) / 100.0f;
	if (std::abs(v - m_state.musicVolume) > 1e-3f)
		Command(CryMMD::EMmdModelCommand::SetMusicVolume, v);
	if (m_pMusicMute->isChecked() != m_state.musicMute)
		Command(CryMMD::EMmdModelCommand::SetMusicMute, m_pMusicMute->isChecked() ? 1.0f : 0.0f);
}

void CMmdToolPane::OnImportMusic(const QString& fileIn)
{
	if (m_cdf.empty())
		return;
	QString file = fileIn;
	if (file.isEmpty())
	{
		CSystemFileDialog::RunParams rp;
		rp.title = tr("Import music");
		QStringList exts;
		for (const string& e : MmdImport::MusicExtensions())
			exts << QtUtil::ToQString(e);
		rp.extensionFilters << CExtensionFilter(tr("Audio (*.%1)").arg(exts.join(" *.")), exts);
		file = CSystemFileDialog::RunImportFile(rp, this);
		if (file.isEmpty())
			return;
	}
	// with no file given (the button) the music dialog asks name and offset, this model preselected (the drop folder)
	const string folder = QtUtil::ToString(GameFolderOf(m_cdf));
	const string record = fileIn.isEmpty() ? string() : PathUtil::ReplaceExtension(m_cdf.c_str(), "mmdmodel").c_str();
	m_importBusy = true;
	m_pImportMusic->setEnabled(false);
	m_pStatus->setText(tr("Importing music %1 ...").arg(QFileInfo(file).fileName()));
	QPointer<CMmdToolPane> self(this);
	MmdImport::ImportFileAsync(file, folder, record, [self](int assets)
	{
		if (!self)
			return;
		self->m_importBusy = false;
		self->m_pImportMusic->setEnabled(true);
		self->RefreshModel();   // the new music in the list
		self->RefreshFromState(true);
		self->RefreshStatusLine();
		CryLogAlways("[EditorMMD] MMD Tool: music import done, %d asset(s)", assets);
	});
}

void CMmdToolPane::OnCameraView()
{
	// runtime switch, not saved, no undo step; MmdCameraSync moves the viewport on the next idle
	Command(CryMMD::EMmdModelCommand::SetCameraView, m_state.cameraView ? 0.0f : 1.0f);
}

void CMmdToolPane::OnImportPmx(const QString& fileIn)
{
	QString file = fileIn;
	if (file.isEmpty())
	{
		CSystemFileDialog::RunParams rp;
		rp.title = tr("Import MMD model");
		rp.extensionFilters << CExtensionFilter(tr("MMD model (*.pmx *.pmd)"), "pmx", "pmd");
		file = CSystemFileDialog::RunImportFile(rp, this);
		if (file.isEmpty())
			return;
	}
	// next to the bound model's folder (objects/<x>/<model> -> objects/<x>/<new>); without one: objects/mmd_import
	const QString modelFolder = GameFolderOf(m_cdf);
	const string  folder = modelFolder.contains('/') ? QtUtil::ToString(modelFolder.left(modelFolder.lastIndexOf('/'))) : string();
	m_importBusy = true;
	m_pImportPmx->setEnabled(false);
	m_pStatus->setText(tr("Importing %1 ...").arg(QFileInfo(file).fileName()));
	QPointer<CMmdToolPane> self(this);
	MmdImport::ImportFileAsync(file, folder, string(), [self](int assets)
	{
		if (!self)
			return;
		self->m_importBusy = false;
		self->m_pImportPmx->setEnabled(true);
		self->RefreshEntityList();
		self->RefreshStatusLine();
		CryLogAlways("[EditorMMD] MMD Tool: PMX import done, %d asset(s)", assets);
	});
}

void CMmdToolPane::OnImportVmd(const QString& fileIn)
{
	if (m_cdf.empty())
		return;
	QString file = fileIn;
	if (file.isEmpty())
	{
		CSystemFileDialog::RunParams rp;
		rp.title = tr("Import MMD dance");
		rp.extensionFilters << CExtensionFilter(tr("MMD motion or pose (*.vmd, *.vpd)"), QStringList() << "vmd" << "vpd");
		rp.extensionFilters << CExtensionFilter(tr("MMD motion (*.vmd)"), "vmd");
		rp.extensionFilters << CExtensionFilter(tr("MMD pose (*.vpd)"), "vpd");
		file = CSystemFileDialog::RunImportFile(rp, this);
		if (file.isEmpty())
			return;
	}
	// from the pane the target is this model; with no file given (the button) the stock dance dialog still asks the name and
	// Loop, with this model preselected (the drop folder is the model's folder)
	const string folder = QtUtil::ToString(GameFolderOf(m_cdf));
	const string record = fileIn.isEmpty() ? string() : PathUtil::ReplaceExtension(m_cdf.c_str(), "mmdmodel").c_str();
	m_importBusy = true;
	m_pImportVmd->setEnabled(false);
	m_pStatus->setText(tr("Importing dance %1 ...").arg(QFileInfo(file).fileName()));
	QPointer<CMmdToolPane> self(this);
	MmdImport::ImportFileAsync(file, folder, record, [self](int assets)
	{
		if (!self)
			return;
		self->m_importBusy = false;
		self->m_pImportVmd->setEnabled(true);
		self->RefreshModel();   // the new dance in the list
		self->RefreshFromState(true);
		self->RefreshStatusLine();
		CryLogAlways("[EditorMMD] MMD Tool: VMD import done, %d asset(s)", assets);
	});
}

// ---------------------------------------------------------------------------------------------
// Parameters

void CMmdToolPane::SetParamStatus(const QString& text, const char* szTone)
{
	QString color;
	if (!strcmp(szTone, "error"))
		color = "#e06c60";
	else if (!strcmp(szTone, "warning"))
		color = "#e0b040";
	else if (!strcmp(szTone, "ok"))
		color = "#7fc07f";
	else if (!strcmp(szTone, "busy"))
		color = "#70a8e0";
	m_pParamStatus->setText(color.isEmpty() ? text.toHtmlEscaped() : QString("<span style='color:%1'>%2</span>").arg(color, text.toHtmlEscaped()));
	m_pParamStatus->setProperty("mmdTone", QString(szTone));
	m_pParamStatus->setProperty("mmdText", text);
}

void CMmdToolPane::UpdateParamButtons()
{
	const int dirty = m_doc.Loaded() ? m_doc.DirtyCount() : 0;
	m_pApply->setEnabled(dirty > 0 && !m_applyPending);
	m_pApply->setText(dirty > 0 ? tr("Apply (%1)").arg(dirty) : tr("Apply"));
	m_pRevert->setEnabled(m_doc.Loaded());
	m_pReset->setEnabled(m_doc.Loaded() && !m_defaultsBusy);
}

void CMmdToolPane::LoadParams(bool keepStatus)
{
	// no detach before a successful load - QPropertyTree::detach + attach builds a new form widget, and after a rebind to
	// another model that form showed its rows with the value column collapsed at the left ("ed", "tor", "Shape" in earlier
	// pane shot, reproduced on every rebind). attach() with the same document only reverts: the rows are updated in place.
	// the same holds for a model without the file (a prop or stage has no secondary motion): the tree stays attached to the
	// (now empty) document instead of a detach, whose re-attach to the next model built the clipped form again (pane shots).
	m_docError.clear();
	const bool hasFile = !m_paramAbs.isEmpty() && QFileInfo::exists(m_paramAbs);
	const bool ok = hasFile && m_doc.Load(QtUtil::ToString(m_paramAbs).c_str(), m_docError);
	if (!hasFile)
		m_doc.Load(std::string(), m_docError), m_docError.clear();   // empty document (Load of nothing resets it)
	m_docStamp = MmdParams::CParamDoc::FileStamp(QtUtil::ToString(m_paramAbs).c_str());
	m_pParamsBox->setTitle(tr("Secondary-Motion Parameters - %1").arg(QFileInfo(m_paramAbs).fileName()));
	m_updating = true;
	m_pResetGroup->clear();
	m_pResetGroup->addItem(tr("All groups"), QString());
	if (ok)
	{
		for (const auto& g : m_doc.Groups())
			m_pResetGroup->addItem(QString::fromUtf8(g.second.c_str()), QString::fromUtf8(g.first.c_str()));
	}
	m_pTree->attach(Serialization::SStruct(m_doc));   // the same document: rows updated in place (an empty one shows none)
	m_updating = false;
	if (m_paramAbs.isEmpty())
		SetParamStatus(tr("No model."), "");
	else if (!hasFile)
		SetParamStatus(tr("No secondary motion: this model has no physics parameters (%1 does not exist).").arg(QFileInfo(m_paramAbs).fileName()), "");
	else if (!ok)
		SetParamStatus(QString::fromUtf8(m_docError.c_str()), "error");
	else if (!keepStatus)
		SetParamStatus(tr("%1 values from the file. Edit, then Apply.").arg(int(m_doc.Fields().size())));
	// keys the file lacks get the converter's values (computed once per model in the background)
	if (ok && m_doc.MissingKeys() > 0)
	{
		if (m_defaults && m_defaultsFor == m_cdf)
			FillMissing();
		else
			StartDefaults(std::string(), false);
	}
	UpdateParamButtons();
}

void CMmdToolPane::OnParamsChanged()
{
	const int dirty = m_doc.DirtyCount();
	if (!m_applyPending)
		SetParamStatus(dirty ? tr("%1 unsaved change(s). Apply writes them and rebuilds the model.").arg(dirty) : tr("No unsaved changes."), dirty ? "warning" : "");
	UpdateParamButtons();
}

void CMmdToolPane::RebakeDances()
{
	// after a simulator switch, every dance of the import record is baked again from its VMD against the rebuilt model (the
	// re-import path, MmdImport::RebakeMotions); a model without a record (converted outside Sandbox) keeps its .caf files
	const QString recordAbs = m_recordAbs;
	if (!QFileInfo::exists(recordAbs))
	{
		CryLogAlways("[EditorMMD] MMD Tool: simulator switched; no import record (%s) - dances not baked again", QtUtil::ToString(recordAbs).c_str());
		SetParamStatus(tr("Applied. No import record: the dances were not baked again (import the VMD again if it looks wrong)."), "warning");
		return;
	}
	string recordGame = string(m_cdf.c_str());
	recordGame = PathUtil::ReplaceExtension(recordGame, MmdImport::kModelExt);
	m_rebakeBusy = true;
	SetParamStatus(tr("Simulator switched: baking the dances again..."), "busy");
	CryLogAlways("[EditorMMD] MMD Tool: simulator switched - baking the dances of %s again", recordGame.c_str());
	QPointer<CMmdToolPane> self(this);
	const string           cdf = string(m_cdf.c_str());
	const qint64           startMs = QDateTime::currentMSecsSinceEpoch();
	ThreadingUtils::AsyncQueue([self, recordGame, cdf, startMs]()
	{
		QStringList                warnings;
		const std::vector<CAsset*> assets = MmdImport::RebakeMotions(recordGame, warnings);
		ThreadingUtils::PostOnMainThread([self, assets, warnings, cdf, startMs]() mutable
		{
			CAssetManager::GetInstance()->MergeAssets(assets);
			MmdImport::ReloadModelEntities(cdf);   // the shown dance is read again
			CryLogAlways("[EditorMMD] MMD Tool: dances baked again for %s: %d asset(s), %d warning(s), %.1f s", cdf.c_str(), int(assets.size()), warnings.size(),
			             double(QDateTime::currentMSecsSinceEpoch() - startMs) / 1000.0);
			for (const QString& w : warnings)
				CryLogAlways("[EditorMMD]   %s", QtUtil::ToString(w).c_str());
			if (!self)
				return;
			self->m_rebakeBusy = false;
			self->SetParamStatus(warnings.isEmpty() ? QObject::tr("Applied: simulator switched, rebuilt, dances baked again (%1 s).").arg(double(QDateTime::currentMSecsSinceEpoch() - startMs) / 1000.0, 0, 'f', 1)
			                                        : QObject::tr("Applied; dances baked again with %1 warning(s): %2").arg(warnings.size()).arg(warnings.join("; ")),
			                     warnings.isEmpty() ? "ok" : "warning");
			self->UpdateParamButtons();
		});
	});
}

void CMmdToolPane::OnApply()
{
	if (!m_doc.Loaded() || m_applyPending || m_rebakeBusy)
		return;
	int         changed = 0;
	std::string error;
	// a simulator switch changes the model's attachments; its dances are baked again once the rebuild is in
	bool systemSwitched = false;
	for (const MmdParams::SField* f : m_doc.Fields())
		systemSwitched |= f->Dirty() && f->path.size() > 10 && f->path.compare(f->path.size() - 10, 10, ".ce.System") == 0;
	if (!m_doc.Apply(changed, error))
	{
		SetParamStatus(tr("Not written: %1").arg(QString::fromUtf8(error.c_str())), "error");
		return;
	}
	m_docStamp = m_doc.Stamp();
	m_pTree->revert();
	if (changed == 0)
	{
		SetParamStatus(tr("Nothing to apply."));
		UpdateParamButtons();
		return;
	}
	CryLogAlways("[EditorMMD] MMD Tool: %d value(s) written to %s", changed, QtUtil::ToString(m_paramAbs).c_str());
	m_applyPending = true;
	m_rebakeAfterApply = systemSwitched;
	m_sawRebuilding = false;
	m_applySerial = m_state.rebuildSerial;
	m_applyStartMs = QDateTime::currentMSecsSinceEpoch();
	if (!m_state.autoRebuild)
		Command(CryMMD::EMmdModelCommand::Rebuild);   // Rebuild on Save is off: Apply still means "use it"
	SetParamStatus(tr("Saved %1 value(s) - waiting for the rebuild...").arg(changed), "busy");
	UpdateParamButtons();
}

void CMmdToolPane::OnRevert()
{
	LoadParams(true);
	SetParamStatus(tr("Read the file again (%1 values).").arg(int(m_doc.Fields().size())));
}

void CMmdToolPane::OnResetDefaults(bool skipQuestion, const std::string& groupIn, bool groupGiven)
{
	if (!m_doc.Loaded() || m_defaultsBusy)
		return;
	const std::string group = groupGiven ? groupIn : QtUtil::ToString(m_pResetGroup->currentData().toString()).c_str();
	QString           label = tr("all groups");
	for (int i = 0; i < m_pResetGroup->count(); ++i)
		if (m_pResetGroup->itemData(i).toString() == QString::fromUtf8(group.c_str()))
			label = m_pResetGroup->itemText(i);
	if (!skipQuestion)
	{
		const QString text = tr("Reset %1 to the values the converter derives from the PMX?\n\nThis discards your edits of these values in the pane "
		                        "(the file changes only when you press Apply).").arg(label);
		if (CQuestionDialog::SQuestion(tr("Reset to Converter Defaults"), text) != QDialogButtonBox::Yes)
			return;
	}
	if (m_defaults && m_defaultsFor == m_cdf)
	{
		FinishReset(group, QString());
		return;
	}
	StartDefaults(group, true);
}

void CMmdToolPane::StartDefaults(const std::string& group, bool reset)
{
	if (m_defaultsBusy)
		return;
	// the converter's defaults: mmdconv model into a scratch folder without a parameter file, the rebuild's arguments
	QString     sidecarError;
	QStringList args;
	if (!ConverterBaseArgs(args, sidecarError))
	{
		if (reset)
			FinishReset(group, sidecarError);
		else
			CryLogAlways("[EditorMMD] MMD Tool: keys missing in the parameter file stay hidden - converter defaults not available: %s", QtUtil::ToString(sidecarError).c_str());
		return;
	}
	const QString name = QFileInfo(QString::fromUtf8(m_cdf.c_str())).completeBaseName();
	const QString scratch = MmdImport::ToolScratch(name);
	args << "--out" << scratch << "--no-textures" << "--ndjson";
	m_defaultsBusy = true;
	UpdateParamButtons();
	if (reset)
		SetParamStatus(tr("Running the converter for the defaults (a few seconds)..."), "busy");
	const std::string forCdf = m_cdf;
	QPointer<CMmdToolPane> self(this);
	ThreadingUtils::AsyncQueue([self, args, scratch, name, group, forCdf, reset]()
	{
		if (scratch.contains("/mmd_tool/"))
			QDir(scratch).removeRecursively();   // ours only (below %USER%/mmd_tool): no old parameter file in --out
		QDir().mkpath(scratch);
		const MmdImport::SConvertRun run = MmdImport::Convert(args);
		std::shared_ptr<MmdParams::CParamDoc> doc = std::make_shared<MmdParams::CParamDoc>();
		std::string                           error;
		if (run.processError.isEmpty() && run.exitCode == 0)
			doc->Load(QtUtil::ToString(scratch + "/" + name + ".physics.json").c_str(), error);
		else
			error = QtUtil::ToString(run.processError.isEmpty() ? run.FirstError() : run.processError).c_str();
		QDir(scratch).removeRecursively();   // the defaults are in memory now; the converted model (MB) is not kept
		ThreadingUtils::PostOnMainThread([self, doc, error, group, forCdf, reset]()
		{
			if (!self)
				return;
			self->m_defaultsBusy = false;
			if (error.empty() && doc->Loaded() && forCdf == self->m_cdf)
			{
				self->m_defaults.reset(new MmdParams::CParamDoc(std::move(*doc)));   // parsed before the scratch was removed
				self->m_defaultsFor = forCdf;
				if (reset)
					self->FinishReset(group, QString());
				else
					self->FillMissing();
			}
			else if (reset)
				self->FinishReset(group, QString::fromUtf8(error.empty() ? "the model changed meanwhile" : error.c_str()));
			else
				CryLogAlways("[EditorMMD] MMD Tool: converter defaults for the keys missing in the parameter file not available: %s", error.empty() ? "the model changed meanwhile" : error.c_str());
			self->UpdateParamButtons();
		});
	});
}

void CMmdToolPane::FinishReset(const std::string& group, const QString& error)
{
	if (!error.isEmpty() || !m_defaults)
	{
		SetParamStatus(tr("Converter defaults not available: %1").arg(error.isEmpty() ? tr("unknown") : error), "error");
		return;
	}
	const int n = m_doc.ResetTo(*m_defaults, group);
	m_pTree->revert();
	SetParamStatus(n ? tr("%1 value(s) set to the converter's defaults (%2 unsaved change(s) in all). Apply writes them.").arg(n).arg(m_doc.DirtyCount())
	                 : tr("Already the converter's defaults (%1 unsaved change(s) in all).").arg(m_doc.DirtyCount()),
	               n ? "warning" : "ok");
	CryLogAlways("[EditorMMD] MMD Tool: reset '%s' to the converter defaults: %d value(s)", group.empty() ? "all" : group.c_str(), n);
	UpdateParamButtons();
}

void CMmdToolPane::FillMissing()
{
	// a parameter file written by an older converter lacks keys added since (RelativeDamping, DampingRatio,
	// OneStepPerFrame); they are shown with the converter's values and written only when changed or reset (the converter never
	// rewrites the file)
	if (!m_doc.Loaded() || !m_defaults || m_defaultsFor != m_cdf || m_doc.MissingKeys() == 0)
		return;
	const int n = m_doc.AddMissing(*m_defaults);
	if (n == 0)
		return;
	m_updating = true;
	m_pTree->revert();
	m_updating = false;
	SetParamStatus(tr("%1 values from the file; %2 newer key(s) not in the file shown with the converter's values (\"(default)\"): written when changed or "
	                  "reset.").arg(int(m_doc.Fields().size()) - n).arg(n));
	CryLogAlways("[EditorMMD] MMD Tool: %d converter-default key(s) not in %s shown", n, m_doc.Path().c_str());
}

// ---------------------------------------------------------------------------------------------
// Automation (console mmd_tool)

bool CMmdToolPane::SaveShot(const QString& path, QString& error)
{
	// the whole screen area of the Sandbox main window (the 3D viewport is drawn by D3D: a screen grab, not a widget render),
	// plus the pane alone (<path>_pane.png)
	QWidget* pMain = nullptr;
	for (QWidget* w : QApplication::topLevelWidgets())
		if (w->isVisible() && w->inherits("QMainWindow") && (!pMain || w->width() * w->height() > pMain->width() * pMain->height()))
			pMain = w;
	QScreen* pScreen = QGuiApplication::primaryScreen();
	if (!pScreen)
	{
		error = "no screen";
		return false;
	}
	const QRect r = pMain ? pMain->frameGeometry() : pScreen->geometry();
	const QPixmap all = pScreen->grabWindow(0, r.x(), r.y(), r.width(), r.height());
	QDir().mkpath(QFileInfo(path).absolutePath());
	if (!all.save(path, "PNG"))
	{
		error = "cannot write " + path;
		return false;
	}
	const QPoint  p = mapToGlobal(QPoint(0, 0));
	const QPixmap pane = pScreen->grabWindow(0, p.x(), p.y(), width(), height());
	QString       panePath = path;
	panePath.replace(QRegExp("\\.png$", Qt::CaseInsensitive), "_pane.png");
	pane.save(panePath, "PNG");
	return true;
}

// ---------------------------------------------------------------------------------------------
// Record

void CMmdToolPane::OnRecord()
{
	IEntity* pEnt = Entity();
	if (!pEnt)
		return;
	if (m_recordDialog)
	{
		m_recordDialog->raise();
		m_recordDialog->activateWindow();
		return;
	}
	const QString name = QString::fromUtf8(pEnt->GetName()) + (m_state.animName[0] ? "_" + QString::fromUtf8(m_state.animName) : QString());
	m_recordDialog = new CMmdRecordDialog(this, QString::fromUtf8(pEnt->GetName()), name, m_state.frameCount);
	m_recordDialog->show();
}

QString CMmdToolPane::TreeCheck() const
{
	// the value widgets (children of the tree's form widgets that are not forms themselves) all start at the tree's splitter, nested
	// groups included, and the splitter sits between 20 % and 80 % of the tree (the clipped state had the value column at the left)
	const int        treeW = m_pTree->width();
	std::vector<int> xs;
	for (QWidget* w : m_pTree->findChildren<QWidget*>())
	{
		QWidget* form = w->parentWidget();
		if (!form || !w->isVisible() || strcmp(form->metaObject()->className(), "PropertyTree::CFormWidget") != 0 ||
		    !strcmp(w->metaObject()->className(), "PropertyTree::CFormWidget"))
			continue;
		xs.push_back(w->mapTo(m_pTree, QPoint(0, 0)).x());
	}
	std::vector<int> sorted = xs;
	std::sort(sorted.begin(), sorted.end());
	const int split = sorted.empty() ? 0 : sorted[sorted.size() / 2];
	int       off = 0, worst = 0;
	for (int x : xs)
		if (std::abs(x - split) > 4)
		{
			++off;
			worst = std::max(worst, std::abs(x - split));
		}
	// no visible value widget while the document has fields: the collapsed form (seen: labels cut, fields of zero width)
	const bool none = xs.empty() && m_doc.Loaded() && !m_doc.Fields().empty();
	const bool ok = !none && (xs.empty() || (off == 0 && (treeW < 50 || (split >= treeW / 5 && split <= treeW * 4 / 5))));
	return QString("%1 rows %2, off the value column %3 (worst %4 px), value column at %5 of %6 px")
	       .arg(ok ? "ok" : "FAIL").arg(int(xs.size())).arg(off).arg(worst).arg(split).arg(treeW);
}

bool CMmdToolPane::Automation(const std::vector<string>& a, string& reply)
{
	using C = CryMMD::EMmdModelCommand;
	const string cmd = a.empty() ? string() : a[0];
	auto arg = [&](size_t i) { return i < a.size() ? a[i] : string(); };
	if (cmd == "bind")
	{
		IEntity* pEnt = gEnv->pEntitySystem->FindEntityByName(arg(1).c_str());
		if (!pEnt)
		{
			reply = "no entity " + arg(1);
			return false;
		}
		RefreshEntityList();
		Bind(pEnt->GetId());
	}
	else if (cmd == "play") { if (!m_state.playing) OnPlayPause(); }
	else if (cmd == "pause") { if (m_state.playing) OnPlayPause(); }
	else if (cmd == "stop") OnStop();
	else if (cmd == "loop") { m_pLoop->setChecked(arg(1) == "1"); OnLoop(arg(1) == "1"); }
	else if (cmd == "speed") { m_pSpeed->setValue(atof(arg(1).c_str())); OnSpeed(); }
	else if (cmd == "start") { m_pStartFrame->setValue(atoi(arg(1).c_str())); OnStartFrame(); }
	else if (cmd == "scrub")
	{
		// the slider gesture: press, move through the frames, release
		const int to = atoi(arg(1).c_str());
		OnScrubPressed();
		const int from = m_pScrub->value();
		const int steps = 10;
		for (int s = 1; s <= steps; ++s)
		{
			const int f = from + (to - from) * s / steps;
			m_pScrub->setValue(f);
			OnScrubMoved(f);
		}
		OnScrubReleased();
	}
	else if (cmd == "frame") { m_pFrame->setValue(atoi(arg(1).c_str())); OnFrameEdited(); }
	else if (cmd == "group") OnGroup(arg(1) == "all");   // group [all] - the Group button (all: every MMD Model, ignoring the selection)
	else if (cmd == "leave") OnLeaveGroup();
	else if (cmd == "offset") { m_pGroupOffset->setValue(atof(arg(1).c_str())); OnGroupOffset(); }
	else if (cmd == "physics")
	{
		// physics <on 0|1> <HSJR as 0/1, e.g. 1101>
		const string g = arg(2);
		m_pPhysOn->setChecked(arg(1) == "1");
		if (g.size() == 4)
		{
			m_pHair->setChecked(g[0] == '1');
			m_pSheets->setChecked(g[1] == '1');
			m_pJiggle->setChecked(g[2] == '1');
			m_pRopes->setChecked(g[3] == '1');
		}
		OnPhysicsSwitch();
	}
	else if (cmd == "dance")
	{
		int at = -1;
		for (int i = 0; i < m_danceCafs.size(); ++i)
			if (QFileInfo(m_danceCafs[i]).completeBaseName() == QtUtil::ToQString(arg(1)))
				at = i;
		if (at < 0)
		{
			reply = "no dance " + arg(1);
			return false;
		}
		m_pDanceCombo->setCurrentIndex(at);
		OnDanceChosen(at);
	}
	else if (cmd == "camera")
	{
		// camera <name> | none
		int at = arg(1) == "none" ? 0 : -1;
		for (int i = 0; i < m_cameraFiles.size() && at < 0; ++i)
			if (QFileInfo(m_cameraFiles[i]).completeBaseName() == QtUtil::ToQString(arg(1)))
				at = i + 1;
		if (at < 0)
		{
			reply = "no camera " + arg(1);
			return false;
		}
		m_pCameraCombo->setCurrentIndex(at);
		OnCameraChosen(at);
	}
	else if (cmd == "light")
	{
		// light <name> | none | on | off 
		if (arg(1) == "on" || arg(1) == "off")
		{
			m_pLightOn->setChecked(arg(1) == "on");
			OnLightEnabled(arg(1) == "on");
		}
		else
		{
			int at = arg(1) == "none" ? 0 : -1;
			for (int i = 0; i < m_lightFiles.size() && at < 0; ++i)
				if (QFileInfo(m_lightFiles[i]).completeBaseName() == QtUtil::ToQString(arg(1)))
					at = i + 1;
			if (at < 0)
			{
				reply = "no light " + arg(1);
				return false;
			}
			m_pLightCombo->setCurrentIndex(at);
			OnLightChosen(at);
		}
	}
	else if (cmd == "music")
	{
		// music <name> | none
		int at = arg(1) == "none" ? 0 : -1;
		for (int i = 0; i < m_musicFiles.size() && at < 0; ++i)
			if (QFileInfo(m_musicFiles[i]).completeBaseName() == QtUtil::ToQString(arg(1)))
				at = i + 1;
		if (at < 0)
		{
			reply = "no music " + arg(1);
			return false;
		}
		m_pMusicCombo->setCurrentIndex(at);
		OnMusicChosen(at);
	}
	else if (cmd == "musicoffset")
	{
		m_pMusicOffset->setValue(atof(arg(1).c_str()));
		OnMusicOffset();
	}
	else if (cmd == "nudge") OnMusicNudge(float(atof(arg(1).c_str())));
	else if (cmd == "resync") Command(C::ResyncMusic);
	else if (cmd == "musicsave") OnMusicSave();
	else if (cmd == "material")
	{
		// material illum | mmdflat | mmdshade
		const int at = m_pMaterialCombo->findData(QtUtil::ToQString(arg(1)));
		if (at < 0)
		{
			reply = "material illum|mmdflat|mmdshade";
			return false;
		}
		m_pMaterialCombo->setCurrentIndex(at);
		OnMaterialChosen(at);
	}
	else if (cmd == "outline")
	{
		if (!m_pOutline->isEnabled())
		{
			reply = "outline is disabled (not MmdFlat)";
			return false;
		}
		const int mode = arg(1) == "inside" || arg(1) == "1" ? 1 : arg(1) == "outside" || arg(1) == "2" ? 2 : 0;
		m_pOutline->setCurrentIndex(mode);
		OnOutline(mode);
	}
	else if (cmd == "attach")
	{
		// attach <target|none> [bone|-] [here]  (as the Attach row: one undo step)
		if (arg(1).empty())
		{
			reply = "attach <target|none> [bone|-] [here]";
			return false;
		}
		const QString target = arg(1) == "none" ? QString() : QtUtil::ToQString(arg(1));
		const QString bone = arg(2).empty() || arg(2) == "-" ? QString() : QtUtil::ToQString(arg(2));
		const bool    here = arg(3) == "here" || arg(2) == "here";
		SetAttach(target, here && arg(2) == "here" ? QString() : bone, nullptr, here, here ? "MMD attach (keep placement)" : "MMD attach");
		if (!m_attachMessage.isEmpty())
		{
			reply = QtUtil::ToString(m_attachMessage);
			return false;
		}
	}
	else if (cmd == "part")
	{
		// part <key|all> on|off  (as a click in the Parts menu: one undo step)
		if (arg(1).empty() || (arg(2) != "on" && arg(2) != "off"))
		{
			reply = "part <key|all> on|off";
			return false;
		}
		OnPartToggled(arg(1) == "all" ? std::string() : std::string(arg(1).c_str()), arg(2) == "off");
	}
	else if (cmd == "drape")
	{
		// drape open|close|start|restart|bake|cancel|remove | drape set <settle> <gravity> <hold> <marginCm> <armsDeg> | drape grab <file.png>
		const string what = arg(1);
		if (what == "open")
			OpenDrapePanel();
		else if (what == "close")
		{
			if (m_pDrapePanel)
				m_pDrapePanel->close();
		}
		else if (what == "set")
		{
			OpenDrapePanel();
			QDoubleSpinBox* boxes[] = { m_pDrapeSettle, m_pDrapeGravity, m_pDrapeHold, m_pDrapeMargin, m_pDrapeArms };
			for (size_t i = 0; i < 5; ++i)
				if (!arg(2 + i).empty())
				{
					const QSignalBlocker block(boxes[i]);   // one restart below, not one per box
					boxes[i]->setValue(atof(arg(2 + i).c_str()));
				}
			if (m_drapePhase == 1 || m_drapePhase == 2)
				OnDrapeCommand(CryMMD::EMmdDrapeCommand::Restart);
		}
		else if (what == "grab")
		{
			// the panel rendered into an image (PrintWindow of the editor's windows catches it too; this one needs no desktop)
			if (!m_pDrapePanel || !m_pDrapePanel->isVisible() || !m_pDrapePanel->grab().save(QtUtil::ToQString(arg(2))))
			{
				reply = "drape grab: the panel is not open, or the file cannot be written";
				return false;
			}
		}
		else
		{
			const CryMMD::EMmdDrapeCommand c = what == "start" ? CryMMD::EMmdDrapeCommand::Start : what == "restart" ? CryMMD::EMmdDrapeCommand::Restart
			                                   : what == "bake" ? CryMMD::EMmdDrapeCommand::Bake : what == "cancel" ? CryMMD::EMmdDrapeCommand::Cancel
			                                   : what == "remove" ? CryMMD::EMmdDrapeCommand::Remove : CryMMD::EMmdDrapeCommand(-1);
			if (int(c) < 0)
			{
				reply = "drape open|close|start|restart|bake|cancel|remove|set <settle> <gravity> <hold> <margin> <arms>|grab <file>";
				return false;
			}
			OpenDrapePanel();
			if (c == CryMMD::EMmdDrapeCommand::Remove)
			{
				// automation: no question dialog
				CryMMD::ICryMMDPlugin* pPlugin = Plugin();
				if (pPlugin && Entity())
					pPlugin->DrapeCommand(*Entity(), c, nullptr);
				RefreshDrapePanel();
			}
			else
				OnDrapeCommand(c);
		}
	}
	else if (cmd == "partsmenu")
	{
		// partsmenu 1|0 - open / close the Parts menu (screenshots)
		// partsmenu <file.png>: the menu and its Materials submenu rendered into an image (a popup closes when the editor is not the
		// active application, so a desktop capture misses it); partsmenu 1|0: open / close it (popup, not showMenu: showMenu runs its
		// own event loop and would hold this console command until the menu closes)
		if (arg(1) == "0")
			m_pPartsMenu->hide();
		else if (arg(1) == "1")
			m_pPartsMenu->popup(m_pParts->mapToGlobal(QPoint(0, m_pParts->height())));
		else
		{
			// open it as a click would, grab it once it is laid out, then the Materials submenu (rendered closed) beside it
			m_pPartsMenu->popup(m_pParts->mapToGlobal(QPoint(0, m_pParts->height())));
			const QString file = QtUtil::ToQString(arg(1));
			QTimer::singleShot(600, this, [this, file]() {
				std::vector<QPixmap> pix;
				pix.push_back(m_pPartsMenu->grab());
				if (QMenu* pSub = m_pPartsMenu->findChild<QMenu*>())
				{
					pSub->ensurePolished();
					pSub->resize(pSub->sizeHint());
					pix.push_back(pSub->grab());
				}
				m_pPartsMenu->hide();
				int w = 0, h = 0;
				for (const QPixmap& p : pix)
				{
					w += p.width() + 8;
					h = std::max(h, p.height());
				}
				QPixmap all(std::max(1, w), std::max(1, h));
				all.fill(QColor(30, 30, 30));
				QPainter painter(&all);
				int x = 0;
				for (const QPixmap& p : pix)
				{
					painter.drawPixmap(x, 0, p);
					x += p.width() + 8;
				}
				painter.end();
				CryLogAlways("[EditorMMD] parts menu image %s: %s", QtUtil::ToString(file).c_str(), all.save(file) ? "saved" : "FAILED");
			});
		}
	}
	else if (cmd == "musicvolume")
	{
		m_pMusicVolume->setValue(int(atof(arg(1).c_str()) * 100.0 + 0.5));
		OnMusicVolume();
	}
	else if (cmd == "musicmute")
	{
		m_pMusicMute->setChecked(arg(1) == "1");
		OnMusicVolume();
	}
	else if (cmd == "importmusic") OnImportMusic(QtUtil::ToQString(arg(1)));
	else if (cmd == "look")
	{
		// look 0|1 - the button's switch
		if ((arg(1) == "1") != m_state.cameraView)
			OnCameraView();
	}
	else if (cmd == "set")
	{
		MmdParams::SField* f = m_doc.Find(arg(1).c_str());
		if (!f)
		{
			reply = "no field " + arg(1);
			return false;
		}
		const string v = arg(2);
		switch (f->desc->type)
		{
		case MmdParams::EFieldType::Float: f->f = float(atof(v.c_str())); break;
		case MmdParams::EFieldType::Int: f->i = atoi(v.c_str()); break;
		case MmdParams::EFieldType::Bool: f->b = v == "1" || v == "true"; break;
		default: f->s = v.c_str(); break;
		}
		m_pTree->revert();
		OnParamsChanged();
	}
	else if (cmd == "apply") OnApply();
	else if (cmd == "rebuild") Command(CryMMD::EMmdModelCommand::Rebuild);   // the Rebuild button
	else if (cmd == "revert") OnRevert();
	else if (cmd == "reset")
	{
		// reset <group id | all> [yes]   - without "yes" the confirmation dialog is shown (answered by the test's UI Automation)
		const string g = arg(1) == "all" ? string() : arg(1);
		for (int i = 0; i < m_pResetGroup->count(); ++i)
			if (m_pResetGroup->itemData(i).toString() == QtUtil::ToQString(g))
				m_pResetGroup->setCurrentIndex(i);
		const bool yes = arg(2) == "yes";
		QMetaObject::invokeMethod(this, [this, yes, g]() { OnResetDefaults(yes, g.c_str(), true); }, Qt::QueuedConnection);
	}
	else if (cmd == "importpmx") OnImportPmx(QtUtil::ToQString(arg(1)));
	else if (cmd == "importvmd") OnImportVmd(QtUtil::ToQString(arg(1)));
	else if (cmd == "expand")
	{
		m_pTree->setAutoExpandDepth(atoi(arg(1).c_str()));
		m_pTree->detach();
		m_pTree->attach(Serialization::SStruct(m_doc));
	}
	else if (cmd == "treecheck")
	{
		// regression check of the clipped parameter labels (reply "ok ..." / "FAIL ...")
		reply = QtUtil::ToString(TreeCheck());
		CryLogAlways("[EditorMMD] MMD Tool treecheck: %s", reply.c_str());
		return reply.compare(0, 2, "ok") == 0;
	}
	else if (cmd == "record")
	{
		// record [file] [fps] [w h] [start end] - the dialog's fields, then Record (the dialog stays open with the progress)
		OnRecord();
		if (!m_recordDialog)
		{
			reply = "no record dialog (no model?)";
			return false;
		}
		if (a.size() > 1)
		{
			QString err;
			const bool started = m_recordDialog->StartWith(QtUtil::ToQString(arg(1)), atoi(arg(2).c_str()), atoi(arg(3).c_str()), atoi(arg(4).c_str()),
			                                               a.size() > 6 ? atoi(arg(5).c_str()) : -1, a.size() > 6 ? atoi(arg(6).c_str()) : -1, err);
			if (!started)
			{
				reply = QtUtil::ToString(err);
				return false;
			}
		}
	}
	else if (cmd == "recordcancel")
	{
		if (Plugin())
			Plugin()->CancelRecord();
	}
	else if (cmd == "splitter")
	{
		QList<int> sizes;
		sizes << atoi(arg(1).c_str()) << atoi(arg(2).c_str());
		m_pSplitter->setSizes(sizes);
	}
	else if (cmd == "size")
	{
		// the pane's window (floating) or the pane, for screenshots
		window()->resize(atoi(arg(1).c_str()), atoi(arg(2).c_str()));
	}
	else if (cmd == "scrolltree")
	{
		// scroll the parameter tree to a fraction of its height (screenshots of the lower groups)
		if (QScrollArea* pArea = m_pTree->findChild<QScrollArea*>())
			pArea->verticalScrollBar()->setValue(int(float(pArea->verticalScrollBar()->maximum()) * float(atof(arg(1).c_str()))));
	}
	else if (cmd == "shot")
	{
		QString error;
		if (!SaveShot(QtUtil::ToQString(arg(1)), error))
		{
			reply = QtUtil::ToString(error);
			return false;
		}
	}
	else if (cmd == "dump")
	{
		QFile out(QtUtil::ToQString(arg(1)));
		if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
		{
			reply = "cannot write " + arg(1);
			return false;
		}
		QTextStream t(&out);
		t.setCodec("UTF-8");
		const CryMMD::SMmdModelState& st = m_state;
		IEntity*                      pEnt = Entity();
		t << "entity=" << (pEnt ? pEnt->GetName() : "") << "\n";
		t << "entities=" << m_pEntityCombo->count() << "\n";
		t << "header=" << m_pHeader->text() << "\n";
		t << "cdf=" << st.cdf << "\nmotion=" << st.motion << "\nanim=" << st.animName << "\n";
		t << "running=" << st.running << "\nplaying=" << st.playing << "\nloop=" << st.loop << "\nspeed=" << st.speed << "\n";
		t << "frame=" << st.frame << "\nframeCount=" << st.frameCount << "\nstartFrame=" << st.startFrame << "\n";
		t << "physicsOn=" << st.physicsOn << "\ngroups=" << st.groups << "\nrebuilding=" << st.rebuilding << "\nrebuildSerial=" << st.rebuildSerial << "\n";
		t << "lastRebuild=" << QString::fromUtf8(st.lastRebuild) << "\nlastRebuildOk=" << st.lastRebuildOk << "\n";
		t << "ui.play=" << m_pPlay->text() << "\nui.loop=" << m_pLoop->isChecked() << "\nui.speed=" << m_pSpeed->value() << "\n";
		t << "ui.start=" << m_pStartFrame->value() << "\nui.scrub=" << m_pScrub->value() << "/" << m_pScrub->maximum() << "\nui.frame=" << m_pFrame->value() << "\n";
		t << "ui.time=" << m_pTime->text() << "\n";
		t << "group=" << st.group << "\ngroupOffset=" << st.groupOffset << "\ngroupMembers=" << st.groupMembers << "\ngroupSpread=" << st.groupSpread
		  << "\nownFrames=" << st.ownFrames << "\nui.group=" << m_pGroupInfo->text() << "\nui.groupOffset=" << m_pGroupOffset->value() << "\n";
		t << "ui.physics=" << m_pPhysOn->isChecked() << m_pHair->isChecked() << m_pSheets->isChecked() << m_pJiggle->isChecked() << m_pRopes->isChecked() << "\n";
		t << "ui.dance=" << m_pDanceCombo->currentText() << "\n";
		for (int i = 0; i < m_pDanceCombo->count(); ++i)
			t << "ui.dances[" << i << "]=" << m_pDanceCombo->itemText(i) << "\n";
		t << "ui.model=" << m_pModelLabel->text() << "\n";
		t << "camera=" << st.camera << "\nhasCamera=" << st.hasCamera << "\ncameraView=" << st.cameraView << "\ncameraKeys=" << st.cameraKeys
		  << "\ncameraLastFrame=" << st.cameraLastFrame << "\ncameraFovDeg=" << st.cameraFovDeg << "\ncameraError=" << st.cameraError << "\ncameraOwner=" << st.cameraOwner << "\n";
		t << "ui.camera=" << m_pCameraCombo->currentText() << "\nui.cameraView=" << m_pCameraView->text() << "/" << m_pCameraView->isChecked() << "\n";
		t << "light=" << st.light << "\nhasLight=" << st.hasLight << "\nlightEnabled=" << st.lightEnabled << "\nlightDriving=" << st.lightDriving << "\nlightOwner=" << st.lightOwner
		  << "\nlightKeys=" << st.lightKeys << "\nlightLastFrame=" << st.lightLastFrame << "\nlightSunDir=" << st.lightSunDir[0] << " " << st.lightSunDir[1] << " "
		  << st.lightSunDir[2] << "\nlightColorScale=" << st.lightColorScale[0] << " " << st.lightColorScale[1] << " " << st.lightColorScale[2]
		  << "\nlightError=" << st.lightError << "\n";
		t << "ui.light=" << m_pLightCombo->currentText() << "\nui.lightOn=" << m_pLightOn->isChecked() << "\nui.lightInfo=" << m_pLightInfo->text() << "\n";
		for (int i = 0; i < m_pLightCombo->count(); ++i)
			t << "ui.lights[" << i << "]=" << m_pLightCombo->itemText(i) << "\n";
		for (int i = 0; i < m_pCameraCombo->count(); ++i)
			t << "ui.cameras[" << i << "]=" << m_pCameraCombo->itemText(i) << "\n";
		t << "music=" << st.music << "\nmusicState=" << st.musicState << "\nmusicOffset=" << st.musicOffset << "\nmusicVolume=" << st.musicVolume
		  << "\nmusicMute=" << st.musicMute << "\nmusicPlaying=" << st.musicPlaying << "\nmusicPosition=" << st.musicPosition << "\nmusicErrorMs="
		  << st.musicErrorMs << "\nmusicMaxErrorMs=" << st.musicMaxErrorMs << "\nmusicResyncs=" << st.musicResyncs << "\nmusicHold=" << st.musicHold
		  << "\nmusicFailure=" << st.musicFailure << "\nmusicFormat=" << st.musicFormat << "\n";
		t << "ui.music=" << m_pMusicCombo->currentText() << "\nui.musicOffset=" << m_pMusicOffset->value() << " " << m_pMusicSeconds->text()
		  << "\nui.musicVolume=" << m_pMusicVolume->value() << "\nui.musicMute=" << m_pMusicMute->isChecked() << "\nui.musicInfo=" << m_pMusicInfo->text() << "\n";
		for (int i = 0; i < m_pMusicCombo->count(); ++i)
			t << "ui.musics[" << i << "]=" << m_pMusicCombo->itemText(i) << "\n";
		t << "ui.simInfo=" << m_pSimInfo->text() << "\n";
		t << "ui.parts=" << m_pParts->text() << " enabled " << m_pParts->isEnabled() << "\n";
		t << "ui.attach=" << m_pAttachTarget->currentText() << " | " << m_pAttachBone->currentText() << " | " << m_pAttachInfo->text() << " ("
		  << m_pAttachBone->count() << " bones listed)\n";
		t << "ui.drape=" << m_pDrape->text() << " enabled " << m_pDrape->isEnabled() << " panel " << (m_pDrapePanel && m_pDrapePanel->isVisible()) << " phase " << m_drapePhase
		  << (m_pDrapeStatus ? " status " + m_pDrapeStatus->text().replace("\n", " | ") : QString()) << "\n";
		t << "ui.geometry physics=" << (m_pSimInfo->parentWidget() ? m_pSimInfo->parentWidget()->geometry().height() : -1) << " params=" << m_pParamsBox->geometry().y()
		  << "," << m_pParamsBox->geometry().height() << " apply=" << m_pApply->geometry().y() << " status=" << m_pParamStatus->geometry().height() << "\n";
		for (const auto& p : ReadParts(Plugin(), Entity()))
			t << "part " << p.kind << " " << p.key << " off=" << p.off << " [" << QString::fromUtf8(p.label) << "]\n";
		t << "mtlType=" << m_mtlType << "\nmtlBusy=" << m_mtlBusy << "\nui.material=" << m_pMaterialCombo->currentText() << "\nui.materialInfo="
		  << m_pMaterialInfo->text() << "\noutline=" << st.outlineMode << "\nmmdFlat=" << st.mmdFlat << "\nui.outline=" << m_pOutline->currentIndex()
		  << " enabled " << m_pOutline->isEnabled() << "\n";
		t << "musicSavable=" << m_musicSavable << "\nmusicSavedOffset=" << m_musicSavedOffset << "\nui.musicSave=" << m_pMusicSave->text()
		  << " enabled " << m_pMusicSave->isEnabled() << "\nui.resync enabled=" << m_pMusicResync->isEnabled() << "\n";
		t << "ui.paramStatus=" << m_pParamStatus->property("mmdText").toString() << "\n";
		t << "ui.treecheck=" << TreeCheck() << "\n";
		t << "ui.record=" << m_pRecord->text() << " enabled " << m_pRecord->isEnabled() << " dialog " << (m_recordDialog ? m_recordDialog->StatusText() : QString("-")) << "\n";
		t << "ui.paramTone=" << m_pParamStatus->property("mmdTone").toString() << "\n";
		t << "ui.apply=" << m_pApply->text() << " enabled " << m_pApply->isEnabled() << "\n";
		t << "ui.status=" << m_pStatus->text() << "\n";
		t << "ui.statusTip=" << m_pStatus->toolTip().replace('\n', " | ") << "\n";
		for (int i = 0; i < m_pResetGroup->count(); ++i)
			t << "ui.groups[" << m_pResetGroup->itemData(i).toString() << "]=" << m_pResetGroup->itemText(i) << "\n";
		t << "params.file=" << m_paramAbs << "\nparams.count=" << int(m_doc.Fields().size()) << "\nparams.dirty=" << m_doc.DirtyCount() << "\n";
		for (const MmdParams::SField* f : m_doc.Fields())
			t << "p " << QString::fromUtf8(f->path.c_str()) << "=" << QString::fromUtf8(f->Token().c_str()) << (f->Dirty() ? " *" : "")
			  << "  [" << QString::fromUtf8(f->label.c_str()) << "]" << (f->choices.empty() ? QString() : " {" + QString::fromUtf8(f->choices.c_str()) + "}") << "\n";
	}
	else
	{
		reply = "unknown: " + cmd;
		return false;
	}
	reply = "ok";
	return true;
}
