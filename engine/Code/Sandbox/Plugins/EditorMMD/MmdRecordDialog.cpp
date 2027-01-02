#include "StdAfx.h"
#include "MmdRecordDialog.h"

#include <ICryMMDPlugin.h>

#include <QtUtil.h>

#include <CrySystem/ICryPluginManager.h>

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

namespace
{

CryMMD::ICryMMDPlugin* Plugin()
{
	return gEnv && gEnv->pSystem && gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

const struct
{
	const char* label;
	int         w, h;
} kSizes[] = {
	{ "1920 x 1080 (Full HD)", 1920, 1080 },
	{ "1280 x 720 (HD)", 1280, 720 },
	{ "2560 x 1440", 2560, 1440 },
	{ "3840 x 2160 (4K)", 3840, 2160 },
	{ "1080 x 1920 (portrait)", 1080, 1920 },
	{ "Custom", 0, 0 },
};

} // namespace

CMmdRecordDialog::CMmdRecordDialog(QWidget* pParent, const QString& entity, const QString& defaultName, int frames)
	: QDialog(pParent)
	, m_entity(entity)
{
	setWindowTitle(tr("Record %1 to Video").arg(entity));
	setAttribute(Qt::WA_DeleteOnClose);

	m_pRange = new QComboBox(this);
	m_pRange->addItem(tr("Whole dance"));
	m_pRange->addItem(tr("Frames"));
	m_pFrom = new QSpinBox(this);
	m_pTo = new QSpinBox(this);
	m_pFrom->setRange(0, 1000000);
	m_pTo->setRange(0, 1000000);
	m_pTo->setValue(frames);
	m_pFrom->setToolTip(tr("First timeline frame (30 per second)."));
	m_pTo->setToolTip(tr("Last timeline frame."));

	m_pSize = new QComboBox(this);
	for (const auto& s : kSizes)
		m_pSize->addItem(tr(s.label));
	m_pWidth = new QSpinBox(this);
	m_pHeight = new QSpinBox(this);
	m_pWidth->setRange(16, 8192);
	m_pHeight->setRange(16, 8192);
	m_pWidth->setSingleStep(2);
	m_pHeight->setSingleStep(2);
	m_pWidth->setMinimumWidth(m_pWidth->fontMetrics().width("00000") + 36);
	m_pHeight->setMinimumWidth(m_pHeight->fontMetrics().width("00000") + 36);
	m_pWidth->setValue(1920);
	m_pHeight->setValue(1080);
	m_pFps = new QSpinBox(this);
	m_pFps->setRange(1, 240);
	m_pFps->setValue(60);
	m_pFps->setSuffix(tr(" fps"));
	m_pFps->setMinimumWidth(m_pFps->fontMetrics().width("000 fps") + 36);
	m_pFps->setToolTip(tr("Frames per second of the video. The dance (30 per second in MMD) is interpolated, the physics steps with the same rate."));
	m_pFormat = new QComboBox(this);
	m_pFormat->addItem(tr("MP4 (H.264 + AAC music)"));
	m_pFormat->addItem(tr("PNG files + WAV music"));
	m_pFile = new QLineEdit(this);
	QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
	if (dir.isEmpty())
		dir = QDir::homePath();
	m_pFile->setText(QDir::toNativeSeparators(dir + "/" + defaultName + ".mp4"));
	m_pBrowse = new QPushButton(tr("..."), this);

	m_pStart = new QPushButton(tr("Record"), this);
	m_pStart->setDefault(true);
	m_pCancel = new QPushButton(tr("Close"), this);
	m_pProgress = new QProgressBar(this);
	m_pProgress->setRange(0, 1);
	m_pProgress->setValue(0);
	m_pStatus = new QLabel(this);
	m_pStatus->setWordWrap(true);
	m_pStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
	m_pStatus->setText(tr("The viewport renders every frame at the chosen size and rate (slower or faster than real time); the music goes into the file. "
	                      "What the viewport shows is recorded: look through the MMD camera first for the dance's camera work."));

	QGridLayout* pGrid = new QGridLayout();
	int          row = 0;
	QHBoxLayout* pRange = new QHBoxLayout();
	pRange->addWidget(m_pRange);
	pRange->addWidget(m_pFrom);
	pRange->addWidget(new QLabel(tr("to"), this));
	pRange->addWidget(m_pTo);
	pRange->addStretch(1);
	pGrid->addWidget(new QLabel(tr("Range"), this), row, 0);
	pGrid->addLayout(pRange, row++, 1);
	QHBoxLayout* pSize = new QHBoxLayout();
	pSize->addWidget(m_pSize);
	pSize->addWidget(m_pWidth);
	pSize->addWidget(new QLabel(tr("x"), this));
	pSize->addWidget(m_pHeight);
	pSize->addSpacing(8);
	pSize->addWidget(m_pFps);
	pSize->addStretch(1);
	pGrid->addWidget(new QLabel(tr("Size"), this), row, 0);
	pGrid->addLayout(pSize, row++, 1);
	QHBoxLayout* pFile = new QHBoxLayout();
	pFile->addWidget(m_pFormat);
	pFile->addWidget(m_pFile, 1);
	pFile->addWidget(m_pBrowse);
	pGrid->addWidget(new QLabel(tr("Output"), this), row, 0);
	pGrid->addLayout(pFile, row++, 1);
	pGrid->setColumnStretch(1, 1);
	QHBoxLayout* pButtons = new QHBoxLayout();
	pButtons->addWidget(m_pProgress, 1);
	pButtons->addWidget(m_pStart);
	pButtons->addWidget(m_pCancel);
	QVBoxLayout* pMain = new QVBoxLayout(this);
	pMain->addLayout(pGrid);
	pMain->addWidget(m_pStatus);
	pMain->addLayout(pButtons);
	resize(640, sizeHint().height());

	connect(m_pRange, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this, [this](int) { UpdateUi(); });
	connect(m_pSize, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this, [this](int i)
	{
		if (i >= 0 && kSizes[i].w > 0)
		{
			m_pWidth->setValue(kSizes[i].w);
			m_pHeight->setValue(kSizes[i].h);
		}
		UpdateUi();
	});
	connect(m_pFormat, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this, [this](int i)
	{
		// the file name follows the format: name.mp4 <-> name.png (PNG: name_000000.png, name_000001.png, ...)
		QString f = m_pFile->text();
		const QFileInfo fi(f);
		f = QDir::toNativeSeparators(fi.path() + "/" + fi.completeBaseName() + (i == 0 ? ".mp4" : ".png"));
		m_pFile->setText(f);
	});
	connect(m_pBrowse, &QPushButton::clicked, this, &CMmdRecordDialog::OnBrowse);
	connect(m_pStart, &QPushButton::clicked, this, &CMmdRecordDialog::OnStart);
	connect(m_pCancel, &QPushButton::clicked, this, &CMmdRecordDialog::OnCancel);
	m_pTimer = new QTimer(this);
	connect(m_pTimer, &QTimer::timeout, this, &CMmdRecordDialog::Poll);
	m_pTimer->start(200);
	UpdateUi();
}

void CMmdRecordDialog::UpdateUi()
{
	const bool frames = m_pRange->currentIndex() == 1;
	m_pFrom->setVisible(frames);
	m_pTo->setVisible(frames);
	const bool custom = kSizes[std::max(0, m_pSize->currentIndex())].w == 0;
	m_pWidth->setEnabled(custom);
	m_pHeight->setEnabled(custom);
	for (QWidget* w : std::initializer_list<QWidget*> { m_pRange, m_pFrom, m_pTo, m_pSize, m_pFps, m_pFormat, m_pFile, m_pBrowse })
		w->setEnabled(!m_running && (w != m_pWidth && w != m_pHeight));
	m_pWidth->setEnabled(!m_running && custom);
	m_pHeight->setEnabled(!m_running && custom);
	m_pStart->setEnabled(!m_running);
	m_pCancel->setText(m_running ? tr("Cancel") : tr("Close"));
}

void CMmdRecordDialog::OnBrowse()
{
	const bool png = m_pFormat->currentIndex() == 1;
	const QString f = QFileDialog::getSaveFileName(this, tr("Record to"), m_pFile->text(), png ? tr("PNG sequence (*.png)") : tr("MP4 video (*.mp4)"));
	if (!f.isEmpty())
		m_pFile->setText(QDir::toNativeSeparators(f));
}

bool CMmdRecordDialog::StartWith(const QString& file, int fps, int width, int height, int startFrame, int endFrame, QString& error)
{
	if (!file.isEmpty())
	{
		m_pFormat->setCurrentIndex(file.endsWith(".mp4", Qt::CaseInsensitive) ? 0 : 1);
		m_pFile->setText(QDir::toNativeSeparators(file));
	}
	if (fps > 0)
		m_pFps->setValue(fps);
	if (width > 0 && height > 0)
	{
		m_pSize->setCurrentIndex(m_pSize->count() - 1);
		for (int i = 0; i < m_pSize->count(); ++i)
			if (kSizes[i].w == width && kSizes[i].h == height)
				m_pSize->setCurrentIndex(i);
		m_pWidth->setValue(width);
		m_pHeight->setValue(height);
	}
	if (startFrame >= 0 && endFrame > startFrame)
	{
		m_pRange->setCurrentIndex(1);
		m_pFrom->setValue(startFrame);
		m_pTo->setValue(endFrame);
	}
	OnStart();
	if (!m_running)
		error = m_pStatus->text();
	return m_running;
}

void CMmdRecordDialog::OnStart()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	if (!pPlugin || m_running)
		return;
	CryMMD::SMmdRecordSettings s;
	cry_strcpy(s.output, QtUtil::ToString(QDir::toNativeSeparators(m_pFile->text().trimmed())).c_str());
	cry_strcpy(s.entity, QtUtil::ToString(m_entity).c_str());
	s.fps = m_pFps->value();
	s.width = m_pWidth->value() & ~1;
	s.height = m_pHeight->value() & ~1;
	if (m_pRange->currentIndex() == 1)
	{
		s.startFrame = float(m_pFrom->value());
		s.endFrame = float(m_pTo->value());
	}
	if (QFileInfo::exists(m_pFile->text()) && m_pFormat->currentIndex() == 0)
		CryLogAlways("[EditorMMD] record: %s exists and is replaced when the recording finishes", s.output);
	char msg[512] = {};
	m_running = pPlugin->StartRecord(s, msg, sizeof(msg));
	m_pStatus->setText(QString::fromUtf8(msg));
	m_pProgress->setRange(0, 1);
	m_pProgress->setValue(0);
	UpdateUi();
}

void CMmdRecordDialog::OnCancel()
{
	if (!m_running)
	{
		close();
		return;
	}
	if (CryMMD::ICryMMDPlugin* pPlugin = Plugin())
		pPlugin->CancelRecord();
	Poll();
}

void CMmdRecordDialog::Poll()
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	if (!pPlugin)
		return;
	CryMMD::SMmdRecordState st;
	pPlugin->GetRecordState(st);
	if (m_running)
	{
		m_pProgress->setRange(0, std::max(1, st.framesTotal));
		m_pProgress->setValue(st.framesDone);
		m_pProgress->setFormat(st.capturing || !st.active ? QString("%1 / %2").arg(st.framesDone).arg(st.framesTotal) : tr("settling..."));
		m_pStatus->setText(QString::fromUtf8(st.message));
		if (!st.active)
		{
			m_running = false;
			const QString msg = QString::fromUtf8(st.message);
			m_pStatus->setText(st.lastOk ? msg : QString("<span style='color:#e06c60'>%1</span>").arg(msg.toHtmlEscaped()));
			UpdateUi();
		}
	}
}

QString CMmdRecordDialog::StatusText() const
{
	return m_pStatus->text();
}
