// CryMMD runtime plugin - record a dance to a video file.
//
// Offline, fixed step: while a recording runs t_FixedStep is 1 / fps, so every captured frame advances the MMD clock (and the
// secondary motion, which steps with the frame time) by exactly that much however long the frame took to render. The models of the
// recorded timeline (the model, or its group) start from a reset at the start frame and hold there for a pre-roll (hair and cloth
// settle, not recorded), then play; the frame drawn is read back from the presented back buffer at the start of the next frame
// (IRenderer::ReadFrameBuffer) and handed to Media Foundation (MP4: H.264 + the model's music as AAC, aligned by its offset) or
// written as PNG (+ WAV). Overlays are off while it runs (r_auxGeom 0: editor helpers, gizmos, debug text; r_DisplayInfo 0; the
// console closed); the editor plugin (IMmdRecordHost) puts its viewport at the output size.
#pragma once

#include "../Interface/ICryMMDPlugin.h"

#include <memory>
#include <string>
#include <vector>

struct IConsoleCmdArgs;

namespace CryMMD
{

namespace VideoWin { class CMp4Writer; }
class CMmdModelComponent;

class CMmdRecorder
{
public:
	CMmdRecorder();
	~CMmdRecorder();

	bool Start(const SMmdRecordSettings& settings, std::string& message);
	void Cancel(const char* why);
	//! Plugin UpdateBeforeSystem, before the MMD Models of this frame: reads the frame drawn last and drives the transport.
	void Tick();
	void Fill(SMmdRecordState& out) const;
	void SetHost(IMmdRecordHost* pHost) { m_pHost = pHost; }
	bool Active() const                 { return m_phase != EPhase::Idle; }

	static CMmdRecorder& Get();

private:
	enum class EPhase { Idle, Prepare, Settle, Capture };

	CMmdModelComponent* Target() const;
	std::vector<CMmdModelComponent*> Members() const;
	bool  MusicPending() const;
	void  OpenOutput();
	bool  Grab();
	bool  WriteFrame(int index);
	void  FeedAudio(int64_t untilFrames);
	void  Finish(bool ok, const std::string& message);
	void  Restore();
	void  SetCVar(const char* name, const char* value);

	EPhase               m_phase = EPhase::Idle;
	IMmdRecordHost*      m_pHost = nullptr;
	SMmdRecordSettings   m_s;
	EntityId             m_target = 0;
	std::string          m_group;
	float                m_start = 0, m_end = 0;
	int                  m_total = 0, m_done = 0, m_dupes = 0, m_wait = 0, m_settleFrames = 0;
	bool                 m_sawReset = false;
	float                m_lastShown = 0;
	bool                 m_imageSeq = false;
	std::string          m_out, m_prefix, m_message;
	bool                 m_lastOk = false;
	std::vector<uint32>  m_pixels;
	std::unique_ptr<VideoWin::CMp4Writer> m_pWriter;
	std::vector<std::string> m_written;   //!< PNG / WAV files of this run (deleted on cancel)
	// music
	std::vector<int16_t> m_music;          //!< the source PCM (copy)
	int                  m_musicRate = 0, m_musicCh = 0;
	double               m_musicBase = 0;  //!< music seconds at video time 0
	int                  m_outRate = 0, m_outCh = 0;
	int64_t              m_audioOut = 0;
	std::vector<int16_t> m_seqAudio;       //!< PNG sequence: the whole audio, written as WAV at the end
	// restored at the end
	std::vector<std::pair<std::string, std::string>> m_cvars;
	bool                 m_wasPlaying = false;
	float                m_savedFrame = 0;
	bool                 m_hostPrepared = false;
	int64                m_startTicks = 0;
};

//! mmd_record <file.mp4|prefix.png|folder> [fps] [w h] [start end] [entity:name] [preroll:s] | cancel | status
void CmdRecordVideo(IConsoleCmdArgs* a);
//! mmd_recordcheck <file.mp4> [frames:a,b,...] [out:prefix] [music:<audio file> offset:<frames> start:<frame>]
void CmdRecordCheck(IConsoleCmdArgs* a);

} // namespace CryMMD
