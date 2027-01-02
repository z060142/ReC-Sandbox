// CryMMD runtime plugin - the dance's music: decoded with Media Foundation, played with XAudio2, slaved to the MMD
// Model's clock.
//
// CryAudio is not used for this on purpose: it has no way to start a sound mid-file, to seek or to report a play position
//, so a dance that is sought, scrubbed or looped could not stay in time with it.
//
// The player lives on the main thread (the MMD Model component's entity update); only the decode runs on a worker thread.
#pragma once

#include "MmdAudioWin.h"
#include "../Core/MmdCore/MusicSync.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace CryMMD
{

//! Decoded music: 16-bit interleaved PCM.
using SMmdPcm = AudioWin::SDecoded;
inline int64_t PcmFrames(const SMmdPcm& p)  { return p.channels > 0 ? int64_t(p.samples.size()) / p.channels : 0; }
inline double  PcmSeconds(const SMmdPcm& p) { return p.sampleRate > 0 ? double(PcmFrames(p)) / p.sampleRate : 0.0; }

//! The audio file a music reference names: a `.mmdmusic` descriptor (its "audio" entry, next to it) or an audio file itself.
//! `offsetFrames` gets the descriptor's suggested offset (NaN when none). Game path or absolute path.
bool MmdResolveMusic(const char* path, std::string& audioPath, double& offsetFrames, std::string& error);

//! Decodes a whole audio file (game path through CryPak, or absolute) with Media Foundation into 16-bit PCM. Any thread.
//! `maxSeconds` > 0 stops early (a probe).
bool MmdDecodeAudio(const char* path, SMmdPcm& out, std::string& error, double maxSeconds = 0.0);

//! Writes PCM as a 16-bit WAV file (absolute path) - the decoder check of the tests.
bool MmdWriteWav(const char* absPath, const SMmdPcm& pcm);

//! One line per update for mmd_musicrecord.
struct IMmdMusicRecorder
{
	virtual ~IMmdMusicRecorder() {}
	virtual void OnMusicSample(const char* jsonLine) = 0;
};

class CMmdMusicPlayer
{
public:
	enum class EState { None, Decoding, Ready, Failed };

	CMmdMusicPlayer();
	~CMmdMusicPlayer();
	CMmdMusicPlayer(const CMmdMusicPlayer&) = delete;
	CMmdMusicPlayer& operator=(const CMmdMusicPlayer&) = delete;

	//! Load `path` (.mmdmusic or an audio file; "" unloads). The decode runs on a worker thread; Sync plays once it is done.
	void Load(const char* path);
	void Unload();
	void SetOffset(double offsetFrames) { m_ctl.SetOffset(offsetFrames); }
	void SetVolume(float volume, bool mute);
	//! Restart the running voice at the shown frame's music time on the next Sync (Resync button, offset changes).
	void RequestResync() { m_resyncRequested = true; }

	//! Once per entity update: the frame the drawn pose shows and whether the clock may move (playing, not in a reset).
	//! `traceExtra`: more JSON members (", \"k\": v ...") for the recorder line, or null.
	void Sync(double shownFrame, bool playing, double speed, double dt, const char* traceExtra = nullptr);
	//! Stop the voice (pause from outside, game mode switch); the next advancing update starts it at the shown frame.
	void StopVoice();

	EState             State() const      { return m_state; }
	const std::string& Error() const      { return m_error; }
	const std::string& AudioPath() const  { return m_audioPath; }
	const std::string& LoadedPath() const { return m_path; }
	double             Seconds() const    { return PcmSeconds(m_pcm); }
	int                SampleRate() const { return m_pcm.sampleRate; }
	int                Channels() const   { return m_pcm.channels; }
	const std::string& Format() const     { return m_pcm.format; }
	//! The decoded music (empty until State() is Ready).
	const SMmdPcm&     Pcm() const        { return m_pcm; }
	//! The descriptor's suggested offset (NaN when none).
	double             DescriptorOffset() const { return m_descOffset; }
	bool               Running() const    { return m_pVoice != nullptr; }
	//! Music time the voice is at (s; valid when Running).
	double             Position() const;
	const mmd::music::Output& Last() const { return m_last; }
	int                HardResyncs() const { return m_ctl.HardResyncs(); }
	int                TrimUpdates() const { return m_ctl.TrimUpdates(); }
	int                Starts() const      { return m_ctl.Starts(); }
	double             MaxAbsError() const { return m_maxAbsError; }
	//! One line of state for mmd_status / the pane.
	std::string        Describe() const;

	void SetRecorder(IMmdMusicRecorder* p) { m_pRecorder = p; }
	IMmdMusicRecorder* Recorder() const    { return m_pRecorder; }

	//! Plugin shutdown: the XAudio2 engine shared by every player.
	static void ShutdownEngine();

private:
	void StartVoice(double at, double ratio);
	void DestroyVoice();
	void JoinDecode();

	EState                 m_state = EState::None;
	std::string            m_path, m_audioPath, m_error;
	double                 m_descOffset = 0.0;
	SMmdPcm                m_pcm;
	std::thread            m_decodeThread;
	std::atomic<int>       m_decodeDone { 0 };   //!< 1 ok, -1 failed
	SMmdPcm                m_decoded;
	std::string            m_decodeError;

	mmd::music::Controller m_ctl;
	mmd::music::Output     m_last;
	std::unique_ptr<AudioWin::CVoice> m_pVoice;
	double                 m_voiceBase = 0.0;    //!< music time of the voice's first sample (negative with silence first)
	std::vector<int16_t>   m_silence;
	float                  m_volume = 1.0f;
	bool                   m_mute = false;
	double                 m_ratio = 1.0;
	double                 m_maxAbsError = 0.0;
	IMmdMusicRecorder*     m_pRecorder = nullptr;
	bool                   m_resyncRequested = false;
};

} // namespace CryMMD
