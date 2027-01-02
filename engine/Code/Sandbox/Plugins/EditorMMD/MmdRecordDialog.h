// EditorMMD - MMD Tool > Record...: record the dance to a video file.
//
// A small non-modal dialog: range (whole dance / frames), resolution, frame rate, output file (MP4 or PNG sequence), Start, a
// progress bar and Cancel. The recording itself is the runtime's (CryMMD::ICryMMDPlugin::StartRecord, mmd_record): fixed step, so
// the file does not depend on how fast the machine renders; this dialog only fills the settings and polls the progress.
#pragma once

#include <QDialog>
#include <QString>

class QComboBox;
class QSpinBox;
class QLineEdit;
class QPushButton;
class QProgressBar;
class QLabel;
class QTimer;

class CMmdRecordDialog : public QDialog
{
public:
	//! `entity`: the model whose timeline is recorded (its group with it); `defaultName`: file name suggestion without extension.
	CMmdRecordDialog(QWidget* pParent, const QString& entity, const QString& defaultName, int frames);

	//! Console (mmd_tool record): fill the fields and start. False with the reason.
	bool StartWith(const QString& file, int fps, int width, int height, int startFrame, int endFrame, QString& error);
	QString StatusText() const;

private:
	void OnStart();
	void OnCancel();
	void OnBrowse();
	void Poll();
	void UpdateUi();

	QString       m_entity;
	QComboBox*    m_pRange = nullptr;
	QSpinBox*     m_pFrom = nullptr;
	QSpinBox*     m_pTo = nullptr;
	QComboBox*    m_pSize = nullptr;
	QSpinBox*     m_pWidth = nullptr;
	QSpinBox*     m_pHeight = nullptr;
	QSpinBox*     m_pFps = nullptr;
	QComboBox*    m_pFormat = nullptr;
	QLineEdit*    m_pFile = nullptr;
	QPushButton*  m_pBrowse = nullptr;
	QPushButton*  m_pStart = nullptr;
	QPushButton*  m_pCancel = nullptr;
	QProgressBar* m_pProgress = nullptr;
	QLabel*       m_pStatus = nullptr;
	QTimer*       m_pTimer = nullptr;
	bool          m_running = false;
};
