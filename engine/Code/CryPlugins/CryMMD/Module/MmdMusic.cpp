// CryMMD runtime plugin - the dance's music. See MmdMusic.h.
// Engine side: files through CryPak, logging, the sync controller (MmdCore/MusicSync.h); the Windows calls are in MmdAudioWin.cpp.
#include "StdAfx.h"
#include "MmdMusic.h"

#include <CryString/CryPath.h>
#include <CrySystem/ITimer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace CryMMD
{
namespace
{

//! Largest frequency ratio a voice may use (speed 4 x the 0.5 % trim), set at voice creation.
const float kMaxRatio = 4.1f;

bool IsAbsolute(const char* p)
{
	return p && ((p[0] && p[1] == ':') || (p[0] == '/' && p[1] == '/') || (p[0] == '\\' && p[1] == '\\'));
}

bool ReadAll(const char* path, std::vector<uint8>& out)
{
	out.clear();
	if (IsAbsolute(path))
	{
		FILE*         f = nullptr;
		const wstring w = CryStringUtils::UTF8ToWStr(path);
		if (_wfopen_s(&f, w.c_str(), L"rb") != 0 || !f)
			return false;
		fseek(f, 0, SEEK_END);
		const long n = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (n > 0)
		{
			out.resize(size_t(n));
			if (fread(out.data(), 1, out.size(), f) != out.size())
				out.clear();
		}
		fclose(f);
		return !out.empty();
	}
	FILE* f = gEnv->pCryPak->FOpen(path, "rb");
	if (!f)
		return false;
	out.resize(gEnv->pCryPak->FGetSize(f));
	if (!out.empty() && gEnv->pCryPak->FReadRawAll(out.data(), out.size(), f) != out.size())
		out.clear();
	gEnv->pCryPak->FClose(f);
	return !out.empty();
}

//! A string value of a key of a small JSON object ("" when missing).
std::string JsonString(const std::string& text, const char* key)
{
	const std::string k = std::string("\"") + key + "\"";
	size_t            p = text.find(k);
	if (p == std::string::npos)
		return std::string();
	p = text.find(':', p + k.size());
	if (p == std::string::npos)
		return std::string();
	p = text.find_first_not_of(" \t\r\n", p + 1);
	if (p == std::string::npos || text[p] != '"')
		return std::string();
	std::string out;
	for (++p; p < text.size() && text[p] != '"'; ++p)
	{
		if (text[p] == '\\' && p + 1 < text.size())
			++p;
		out.push_back(text[p]);
	}
	return out;
}

double JsonNumber(const std::string& text, const char* key)
{
	const std::string k = std::string("\"") + key + "\"";
	size_t            p = text.find(k);
	if (p == std::string::npos)
		return std::numeric_limits<double>::quiet_NaN();
	p = text.find(':', p + k.size());
	if (p == std::string::npos)
		return std::numeric_limits<double>::quiet_NaN();
	const char* s = text.c_str() + p + 1;
	char*       end = nullptr;
	const double v = strtod(s, &end);
	return end == s ? std::numeric_limits<double>::quiet_NaN() : v;
}

std::string Lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](char c) { return char(tolower((unsigned char)c)); });
	return s;
}

const char* ContentType(const std::string& ext)
{
	if (ext == "mp3") return "audio/mpeg";
	if (ext == "wav" || ext == "wave") return "audio/wav";
	if (ext == "m4a" || ext == "mp4") return "audio/mp4";
	if (ext == "aac") return "audio/aac";
	if (ext == "flac") return "audio/flac";
	if (ext == "wma") return "audio/x-ms-wma";
	if (ext == "ogg") return "audio/ogg";
	if (ext == "opus") return "audio/opus";
	return nullptr;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Resolve / decode / write

bool MmdResolveMusic(const char* pathIn, std::string& audioPath, double& offsetFrames, std::string& error)
{
	offsetFrames = std::numeric_limits<double>::quiet_NaN();
	const std::string path = pathIn ? pathIn : "";
	if (Lower(PathUtil::GetExt(path.c_str())) != "mmdmusic")
	{
		audioPath = path;
		return !path.empty();
	}
	std::vector<uint8> bytes;
	if (!ReadAll(path.c_str(), bytes))
	{
		error = "cannot read " + path;
		return false;
	}
	const std::string text(bytes.begin(), bytes.end());
	const std::string audio = JsonString(text, "audio");
	if (audio.empty())
	{
		error = path + " names no \"audio\" file";
		return false;
	}
	offsetFrames = JsonNumber(text, "offsetFrames");
	audioPath = IsAbsolute(audio.c_str()) ? audio : std::string(PathUtil::Make(PathUtil::GetPathWithoutFilename(path.c_str()), audio.c_str()).c_str());
	return true;
}

bool MmdDecodeAudio(const char* path, SMmdPcm& out, std::string& error, double maxSeconds)
{
	out = SMmdPcm();
	std::vector<uint8> bytes;
	if (!ReadAll(path, bytes))
	{
		error = std::string("cannot read ") + path;
		return false;
	}
	const string ext = PathUtil::GetExt(path);
	return AudioWin::Decode(bytes.data(), bytes.size(), PathUtil::GetFile(path), ContentType(Lower(ext.c_str())), out, error, maxSeconds);
}

bool MmdWriteWav(const char* absPath, const SMmdPcm& pcm)
{
	FILE* f = fopen(absPath, "wb");
	if (!f)
		return false;
	const uint32 dataBytes = uint32(pcm.samples.size() * sizeof(int16_t));
	auto u32 = [f](uint32 v) { fwrite(&v, 4, 1, f); };
	auto u16 = [f](uint16 v) { fwrite(&v, 2, 1, f); };
	fwrite("RIFF", 1, 4, f);
	u32(36 + dataBytes);
	fwrite("WAVEfmt ", 1, 8, f);
	u32(16);
	u16(1);
	u16(uint16(pcm.channels));
	u32(uint32(pcm.sampleRate));
	u32(uint32(pcm.sampleRate * pcm.channels * 2));
	u16(uint16(pcm.channels * 2));
	u16(16);
	fwrite("data", 1, 4, f);
	u32(dataBytes);
	fwrite(pcm.samples.data(), 1, dataBytes, f);
	fclose(f);
	return true;
}

// ---------------------------------------------------------------------------------------------
// Player

CMmdMusicPlayer::CMmdMusicPlayer() = default;

CMmdMusicPlayer::~CMmdMusicPlayer()
{
	Unload();
}

void CMmdMusicPlayer::ShutdownEngine()
{
	AudioWin::ShutdownEngine();
}

void CMmdMusicPlayer::JoinDecode()
{
	if (m_decodeThread.joinable())
		m_decodeThread.join();
}

void CMmdMusicPlayer::Unload()
{
	DestroyVoice();
	JoinDecode();
	m_pcm = SMmdPcm();
	m_decoded = SMmdPcm();
	m_state = EState::None;
	m_path.clear();
	m_audioPath.clear();
	m_error.clear();
	m_ctl.Reset();
	m_ctl.SetDuration(0.0);
	m_last = mmd::music::Output();
	m_maxAbsError = 0.0;
}

void CMmdMusicPlayer::Load(const char* pathIn)
{
	Unload();
	m_path = pathIn ? pathIn : "";
	if (m_path.empty())
		return;
	double off = 0.0;
	if (!MmdResolveMusic(m_path.c_str(), m_audioPath, off, m_error))
	{
		m_state = EState::Failed;
		CryLogAlways("[CryMMD] music '%s': %s", m_path.c_str(), m_error.c_str());
		return;
	}
	m_descOffset = off;
	m_state = EState::Decoding;
	m_decodeDone = 0;
	const std::string audio = m_audioPath;
	m_decodeThread = std::thread([this, audio]() {
		std::string err;
		SMmdPcm     pcm;
		const bool  ok = MmdDecodeAudio(audio.c_str(), pcm, err);
		m_decoded = std::move(pcm);
		m_decodeError = err;
		m_decodeDone = ok ? 1 : -1;
	});
}

void CMmdMusicPlayer::SetVolume(float volume, bool mute)
{
	m_volume = clamp_tpl(volume, 0.0f, 1.0f);
	m_mute = mute;
	if (m_pVoice)
		m_pVoice->SetVolume(m_mute ? 0.0f : m_volume);
}

double CMmdMusicPlayer::Position() const
{
	if (!m_pVoice || m_pcm.sampleRate <= 0)
		return 0.0;
	return m_voiceBase + double(m_pVoice->SamplesPlayed()) / m_pcm.sampleRate;
}

void CMmdMusicPlayer::DestroyVoice()
{
	m_pVoice.reset();   // synchronous: the audio thread no longer reads our buffers afterwards
	m_silence.clear();
}

void CMmdMusicPlayer::StopVoice()
{
	DestroyVoice();
	m_ctl.Reset();
}

void CMmdMusicPlayer::StartVoice(double at, double ratio)
{
	DestroyVoice();
	const int     rate = m_pcm.sampleRate;
	const int64_t frames = PcmFrames(m_pcm);
	int64_t       begin = mmd::music::SampleAt(at, rate);
	int64_t       silent = 0;
	if (begin < 0)
	{
		silent = -begin;
		begin = 0;
	}
	if (begin >= frames)
		return;
	std::string err;
	m_pVoice = AudioWin::CVoice::Create(rate, m_pcm.channels, kMaxRatio, err);
	if (!m_pVoice)
	{
		if (m_error != err)
			CryLogAlways("[CryMMD] music: %s", err.c_str());
		m_error = err;
		return;
	}
	if (silent > 0)
	{
		m_silence.assign(size_t(silent) * m_pcm.channels, 0);
		m_pVoice->Submit(m_silence.data(), silent, 0, false);
	}
	m_pVoice->Submit(m_pcm.samples.data(), frames, begin, true);
	m_voiceBase = double(begin - silent) / rate;
	m_ratio = ratio;
	m_pVoice->SetRatio(float(ratio));
	m_pVoice->SetVolume(m_mute ? 0.0f : m_volume);
	if (!m_pVoice->Start())
	{
		m_error = "XAudio2 voice did not start";
		DestroyVoice();
	}
}

void CMmdMusicPlayer::Sync(double shownFrame, bool playing, double speed, double dt, const char* traceExtra)
{
	if (m_state == EState::Decoding && m_decodeDone != 0)
	{
		JoinDecode();
		if (m_decodeDone > 0)
		{
			m_pcm = std::move(m_decoded);
			m_state = EState::Ready;
			m_ctl.SetDuration(PcmSeconds(m_pcm));
			m_ctl.Reset();
			// the engine's start (launcher: ~40 ms) must not delay the first note
			std::string err;
			if (!AudioWin::EnsureEngine(err))
				CryLogAlways("[CryMMD] music: %s", err.c_str());
			CryLogAlways("[CryMMD] music %s: %s, %d Hz, %d channel(s), %.3f s, first sample stamped %.4f s", m_audioPath.c_str(), m_pcm.format.c_str(),
			             m_pcm.sampleRate, m_pcm.channels, PcmSeconds(m_pcm), m_pcm.firstTimestamp);
		}
		else
		{
			m_error = m_decodeError;
			m_state = EState::Failed;
			CryLogAlways("[CryMMD] music %s: %s", m_audioPath.c_str(), m_error.c_str());
		}
		m_decoded = SMmdPcm();
	}
	if (m_state != EState::Ready)
		return;

	// a voice that played the song to its end is gone
	if (m_pVoice && m_pVoice->BuffersQueued() == 0)
		DestroyVoice();

	mmd::music::Input in;
	in.shownFrame = shownFrame;
	in.playing = playing;
	in.speed = speed;
	in.dt = dt;
	in.voiceRunning = m_pVoice != nullptr;
	in.position = in.voiceRunning ? Position() : 0.0;
	mmd::music::Output o = m_ctl.Step(in);
	bool requested = false;
	if (m_resyncRequested)
	{
		// Resync / an offset change: restart the running voice at the target now instead of waiting for the controller's
		// thresholds; a voice that is not running starts at the target anyway
		m_resyncRequested = false;
		if (o.action == mmd::music::Action::None && in.voiceRunning)
		{
			o.action = mmd::music::Action::Resync;
			o.at = o.target;
			m_ctl.Restarted();
			requested = true;
		}
	}
	m_last = o;
	const char* act = "none";
	switch (o.action)
	{
	case mmd::music::Action::Start:
		act = "start";
		StartVoice(o.at, o.ratio);
		break;
	case mmd::music::Action::Resync:
		act = requested ? "resync-requested" : "resync";
		CryLogAlways("[CryMMD] music: %sresync at frame %.2f (audio %+.1f ms off the dance)", requested ? "requested " : "", shownFrame,
		             (in.position - o.target) * 1000.0);
		StartVoice(o.at, o.ratio);
		break;
	case mmd::music::Action::Stop:
		act = "stop";
		DestroyVoice();
		break;
	default:
		if (m_pVoice && std::fabs(o.ratio - m_ratio) > 1e-7)
		{
			m_pVoice->SetRatio(float(o.ratio));
			m_ratio = o.ratio;
		}
		break;
	}
	if (in.voiceRunning && o.action == mmd::music::Action::None)
		m_maxAbsError = std::max(m_maxAbsError, std::fabs(o.error));
	if (m_pRecorder)
	{
		static const char* const holds[] = { "", "paused", "speed", "before", "after", "stall", "jump" };
		char line[768];
		cry_sprintf(line,
			"{\"fid\": %d, \"t\": %.6f, \"f\": %.6f, \"playing\": %d, \"speed\": %.4g, \"dt\": %.6f, \"run\": %d, \"P\": %.6f, \"T\": %.6f, \"e\": %.6f, "
			"\"ef\": %.6f, \"ratio\": %.6f, \"act\": \"%s\", \"at\": %.6f, \"hold\": \"%s\"%s}\n",
			gEnv->nMainFrameID, double(gEnv->pTimer->GetAsyncTime().GetMilliSecondsAsInt64()) / 1000.0, shownFrame, playing ? 1 : 0, speed, dt, in.voiceRunning ? 1 : 0,
			in.position, o.target, in.voiceRunning ? o.error : 0.0, o.filtered, o.ratio, act, o.at, holds[int(o.hold)], traceExtra ? traceExtra : "");
		m_pRecorder->OnMusicSample(line);
	}
}

std::string CMmdMusicPlayer::Describe() const
{
	char b[640];
	switch (m_state)
	{
	case EState::None:
		return "music none";
	case EState::Decoding:
		cry_sprintf(b, "music %s decoding", m_audioPath.c_str());
		return b;
	case EState::Failed:
		return "music FAILED: " + m_error;
	default:
		break;
	}
	static const char* const holds[] = { "", "paused", "held: speed outside 0.25-4", "before the music starts", "after the end", "stalled", "jumped" };
	char vol[32];
	cry_sprintf(vol, m_mute ? "muted" : "volume %.2f", m_volume);
	cry_sprintf(b, "music %s (%s %.2f s, %d Hz) %s at %.3f s (target %.3f s, error %+.1f ms, max %.1f ms), offset %.2f frames, %s, ratio %.4f, "
	               "starts %d, resyncs %d, trimmed updates %d",
	            m_audioPath.c_str(), m_pcm.format.c_str(), PcmSeconds(m_pcm), m_pcm.sampleRate, Running() ? "playing" : "stopped",
	            Running() ? Position() : m_last.target, m_last.target, m_last.error * 1000.0, m_maxAbsError * 1000.0, m_ctl.Offset(), vol, m_last.ratio,
	            m_ctl.Starts(), m_ctl.HardResyncs(), m_ctl.TrimUpdates());
	std::string s = b;
	if (m_last.hold != mmd::music::Hold::None)
		s += std::string(" | ") + holds[int(m_last.hold)];
	return s;
}

} // namespace CryMMD
