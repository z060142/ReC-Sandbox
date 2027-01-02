// CryMMD runtime plugin - record a dance to a video file, see MmdRecorder.h.
#include "StdAfx.h"
#include "MmdRecorder.h"

#include "MmdModelComponent.h"
#include "MmdMusic.h"
#include "MmdVideoWin.h"

#include <CryRenderer/IRenderer.h>
#include <CrySystem/IConsole.h>

#include <algorithm>
#include <cmath>

namespace CryMMD
{
namespace
{

bool EndsWithI(const std::string& s, const char* ext)
{
	const size_t n = strlen(ext);
	return s.size() >= n && !stricmp(s.c_str() + s.size() - n, ext);
}

std::string Slashes(std::string s)
{
	std::replace(s.begin(), s.end(), '/', '\\');
	return s;
}

void EnsureFolderOf(const std::string& file)
{
	const size_t slash = file.find_last_of("\\/");
	if (slash != std::string::npos)
		gEnv->pCryPak->MakeDir(file.substr(0, slash).c_str());
}

} // namespace

CMmdRecorder::CMmdRecorder() = default;
CMmdRecorder::~CMmdRecorder()
{
	if (Active())
		Cancel("shutdown");
}

CMmdRecorder& CMmdRecorder::Get()
{
	static CMmdRecorder s_recorder;
	return s_recorder;
}

CMmdModelComponent* CMmdRecorder::Target() const
{
	IEntity* pEnt = m_target ? gEnv->pEntitySystem->GetEntity(m_target) : nullptr;
	return pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
}

std::vector<CMmdModelComponent*> CMmdRecorder::Members() const
{
	if (!m_group.empty())
		return CMmdModelComponent::GroupMembers(m_group.c_str());
	std::vector<CMmdModelComponent*> v;
	if (CMmdModelComponent* p = Target())
		v.push_back(p);
	return v;
}

void CMmdRecorder::SetCVar(const char* name, const char* value)
{
	ICVar* pVar = gEnv->pConsole->GetCVar(name);
	if (!pVar)
		return;
	m_cvars.push_back({ name, pVar->GetString() });
	pVar->SetFromString(value);   // Set(const char*) asserts on numeric cvars (t_FixedStep, r_auxGeom ...)
}

bool CMmdRecorder::Start(const SMmdRecordSettings& settings, std::string& message)
{
	if (Active())
	{
		message = "a recording is running (mmd_record cancel)";
		return false;
	}
	m_s = settings;
	m_s.fps = clamp_tpl(m_s.fps, 1, 240);
	m_s.width &= ~1;
	m_s.height &= ~1;
	if (m_s.width < 16 || m_s.height < 16 || m_s.width > 8192 || m_s.height > 8192)
	{
		message = "the size must be 16..8192";
		return false;
	}
	// the model: by name, else the first running one with a dance (one looking through its camera first; in game the one whose camera
	// has the view)
	CMmdModelComponent* pTarget = nullptr;
	if (m_s.entity[0])
	{
		IEntity* pEnt = gEnv->pEntitySystem->FindEntityByName(m_s.entity);
		pTarget = pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
		if (!pTarget)
		{
			message = string().Format("no MMD Model named '%s'", m_s.entity).c_str();
			return false;
		}
	}
	else
	{
		for (int pass = 0; pass < 2 && !pTarget; ++pass)
			for (CMmdModelComponent* p : CMmdModelComponent::Instances())
				if (p->IsRunning() && p->FrameCount() > 0 && (pass == 1 || (p->CameraView() && p->CameraOwner().empty())))
				{
					pTarget = p;
					break;
				}
	}
	// a prop without a dance records the model it is attached to (its timeline, music, camera)
	if (pTarget && pTarget->EndFrame() <= 0 && pTarget->AttachParams().target.c_str()[0])
		if (IEntity* pHolder = gEnv->pEntitySystem->FindEntityByName(pTarget->AttachParams().target.c_str()))
			if (CMmdModelComponent* pModel = pHolder->GetComponent<CMmdModelComponent>())
				pTarget = pModel;
	if (pTarget && pTarget->IsRunning() && pTarget->EndFrame() <= 0)
	{
		message = string().Format("%s has no dance: pick a dancing model", pTarget->GetEntity()->GetName()).c_str();
		return false;
	}
	if (!pTarget || !pTarget->IsRunning())
	{
		message = pTarget ? "the model is still loading" : "no MMD Model with a dance in the level";
		return false;
	}
	if (pTarget->IsRebuilding() || pTarget->DrapeActive())
	{
		message = "the model is rebuilding or in a drape preview";
		return false;
	}
	m_target = pTarget->GetEntityId();
	m_group = pTarget->GroupName();
	m_start = m_s.startFrame < 0.0f ? 0.0f : m_s.startFrame;
	m_end = float(pTarget->EndFrame());
	if (m_s.endFrame >= 0.0f)
		m_end = std::min(m_end, m_s.endFrame);
	if (m_end <= m_start)
	{
		message = string().Format("nothing to record: frames %.1f..%.1f", m_start, m_end).c_str();
		return false;
	}
	m_total = int(std::floor((m_end - m_start) * float(m_s.fps) / 30.0f + 1e-4f)) + 1;
	m_done = m_dupes = m_settleFrames = 0;
	m_sawReset = false;
	m_written.clear();
	m_seqAudio.clear();
	m_audioOut = 0;
	m_lastOk = false;

	// output: *.mp4 -> MP4; anything else -> PNG files <prefix>_000000.png
	m_out = Slashes(m_s.output);
	m_imageSeq = !EndsWithI(m_out, ".mp4");
	if (m_out.empty())
	{
		message = "no output file";
		return false;
	}
	if (m_imageSeq)
	{
		const size_t dot = m_out.find_last_of('.');
		const size_t slash = m_out.find_last_of('\\');
		m_prefix = (dot != std::string::npos && (slash == std::string::npos || dot > slash)) ? m_out.substr(0, dot) : m_out + "\\frame";
	}

	std::vector<CMmdModelComponent*> members = Members();

	// the view and the clock
	m_cvars.clear();
	char step[32];
	cry_sprintf(step, "%.9g", 1.0 / double(m_s.fps));
	SetCVar("t_FixedStep", step);
	SetCVar("sys_physics_enable_MT", "0");   // the physics thread would step by its own clock
	SetCVar("r_DisplayInfo", "0");
	SetCVar("r_auxGeom", "0");                // editor helpers, gizmos, labels, debug draw
	if (gEnv->pConsole->IsOpened())
		gEnv->pConsole->ShowConsole(false);
	m_hostPrepared = false;
	if (m_pHost)
	{
		char msg[256] = {};
		if (!m_pHost->PrepareView(m_s.width, m_s.height, msg, sizeof(msg)))
		{
			message = std::string("the editor view could not be prepared: ") + msg;
			m_pWriter.reset();
			Restore();
			return false;
		}
		m_hostPrepared = true;
	}
	else if (!gEnv->IsEditor())
	{
		// the launcher's window: the back buffer at the output size (ReadFrameBuffer would scale otherwise)
		ICVar* pW = gEnv->pConsole->GetCVar("r_Width");
		ICVar* pH = gEnv->pConsole->GetCVar("r_Height");
		if (pW && pH && (pW->GetIVal() != m_s.width || pH->GetIVal() != m_s.height))
		{
			SetCVar("r_Width", std::to_string(m_s.width).c_str());
			SetCVar("r_Height", std::to_string(m_s.height).c_str());
		}
	}
	m_wasPlaying = pTarget->IsPlaying();
	m_savedFrame = pTarget->PendingFrame();
	const int preRoll = std::max(1, int(std::ceil(m_s.preRollSeconds * float(m_s.fps))));
	for (CMmdModelComponent* p : members)
		p->SetRecordMode(true, preRoll);
	m_pixels.assign(size_t(m_s.width) * size_t(m_s.height), 0u);
	m_phase = EPhase::Prepare;
	m_wait = 4;   // a few frames for the new size and the fixed step
	m_startTicks = CryGetTicks();
	m_message = string().Format("preparing: frames %.1f..%.1f of %s%s, %d x %d at %d fps = %d frames", m_start, m_end, pTarget->GetEntity()->GetName(),
	                            m_group.empty() ? "" : (" (group " + m_group + ")").c_str(), m_s.width, m_s.height, m_s.fps, m_total).c_str();
	message = m_message;
	return true;
}

bool CMmdRecorder::MusicPending() const
{
	// a music still decoding on the model or a group member (it was just assigned): wait for it, the file's audio needs it
	std::vector<CMmdModelComponent*> v = Members();
	if (CMmdModelComponent* p = Target())
		v.push_back(p);
	for (CMmdModelComponent* p : v)
		if (p->MusicPlayer().State() == CMmdMusicPlayer::EState::Decoding)
			return true;
	return false;
}

void CMmdRecorder::OpenOutput()
{
	// the music of the timeline: the model's, else a group member's
	m_music.clear();
	m_musicRate = m_musicCh = 0;
	std::vector<CMmdModelComponent*> members = Members();
	CMmdModelComponent* pTarget = Target();
	std::vector<CMmdModelComponent*> withMusic = { pTarget };
	withMusic.insert(withMusic.end(), members.begin(), members.end());
	std::string musicNote = "no music";
	for (CMmdModelComponent* p : withMusic)
	{
		CMmdMusicPlayer& mp = p->MusicPlayer();
		if (mp.State() == CMmdMusicPlayer::EState::Ready && mp.Pcm().channels > 0)
		{
			m_music = mp.Pcm().samples;
			m_musicRate = mp.Pcm().sampleRate;
			m_musicCh = mp.Pcm().channels;
			const float offset = (float)p->MusicParams().offsetFrames;
			m_musicBase = (double(m_start) - double(offset)) / 30.0;
			musicNote = string().Format("music %s (offset %.2f frames, video 0 s = music %.3f s)", mp.AudioPath().c_str(), offset, m_musicBase).c_str();
			break;
		}
	}
	m_outRate = m_musicRate == 44100 || m_musicRate == 48000 ? m_musicRate : 48000;
	m_outCh = m_musicCh >= 2 ? 2 : 1;

	// the file
	std::string fallback;
	if (!m_imageSeq)
	{
		EnsureFolderOf(m_out);
		VideoWin::SWriterSettings ws;
		ws.width = m_s.width;
		ws.height = m_s.height;
		ws.fps = m_s.fps;
		ws.audioRate = m_music.empty() ? 0 : m_outRate;
		ws.audioChannels = m_outCh;
		std::string err;
		m_pWriter = VideoWin::CMp4Writer::Create(m_out.c_str(), ws, err);
		if (!m_pWriter)
		{
			// Media Foundation unusable here: the image sequence next to the file
			fallback = "MP4 not possible (" + err + "): writing PNG files instead";
			CryLogAlways("[CryMMD] record: %s", fallback.c_str());
			m_imageSeq = true;
			m_prefix = m_out.substr(0, m_out.size() - 4);
		}
	}
	if (m_imageSeq)
		EnsureFolderOf(m_prefix);

	m_message = string().Format("recording %s: frames %.1f..%.1f of %s%s, %d x %d at %d fps = %d frames; %s%s%s", m_imageSeq ? "PNG" : "MP4", m_start, m_end,
	                            pTarget->GetEntity()->GetName(), m_group.empty() ? "" : (" (group " + m_group + ")").c_str(), m_s.width, m_s.height, m_s.fps,
	                            m_total, musicNote.c_str(), fallback.empty() ? "" : "; ", fallback.c_str()).c_str();
	CryLogAlways("[CryMMD] record: %s -> %s", m_message.c_str(), m_imageSeq ? (m_prefix + "_*.png").c_str() : m_out.c_str());
}

bool CMmdRecorder::Grab()
{
	return gEnv->pRenderer && gEnv->pRenderer->ReadFrameBuffer(m_pixels.data(), m_s.width, m_s.height, true, EReadTextureFormat::RGBA8);
}

void CMmdRecorder::FeedAudio(int64_t until)
{
	if (m_music.empty() || until <= m_audioOut)
		return;
	const int64_t n = until - m_audioOut;
	std::vector<int16_t> buf(size_t(n) * m_outCh);
	const int64_t srcFrames = int64_t(m_music.size()) / m_musicCh;
	const bool    sameRate = m_outRate == m_musicRate;
	auto sampleAt = [&](int64_t i, int c) -> float {
		if (i < 0 || i >= srcFrames)
			return 0.0f;
		const int16_t* f = &m_music[size_t(i) * m_musicCh];
		if (m_outCh == 1 && m_musicCh > 1)
			return 0.5f * (float(f[0]) + float(f[1]));
		return float(f[std::min(c, m_musicCh - 1)]);
	};
	for (int64_t k = 0; k < n; ++k)
	{
		const int64_t i = m_audioOut + k;
		const double  src = (double(i) / m_outRate + m_musicBase) * m_musicRate;
		for (int c = 0; c < m_outCh; ++c)
		{
			float v;
			if (sameRate)
				v = sampleAt((int64_t)std::llround(src), c);
			else
			{
				const int64_t i0 = (int64_t)std::floor(src);
				const float   t = float(src - double(i0));
				v = sampleAt(i0, c) * (1.0f - t) + sampleAt(i0 + 1, c) * t;
			}
			buf[size_t(k) * m_outCh + c] = int16_t(clamp_tpl(v, -32768.0f, 32767.0f));
		}
	}
	m_audioOut = until;
	if (m_pWriter)
		m_pWriter->AddAudio(buf.data(), n);
	else
		m_seqAudio.insert(m_seqAudio.end(), buf.begin(), buf.end());
}

bool CMmdRecorder::WriteFrame(int index)
{
	if (m_pWriter)
	{
		if (!m_pWriter->AddFrame(reinterpret_cast<const uint8_t*>(m_pixels.data())))
			return false;
	}
	else
	{
		char        name[16];
		cry_sprintf(name, "_%06d.png", index);
		std::string err;
		const std::string path = m_prefix + name;
		if (!VideoWin::WritePng(path.c_str(), reinterpret_cast<const uint8_t*>(m_pixels.data()), m_s.width, m_s.height, err))
		{
			m_message = path + ": " + err;
			return false;
		}
		m_written.push_back(path);
	}
	// the audio up to the end of this frame
	FeedAudio((int64_t(index) + 1) * m_outRate / m_s.fps);
	return true;
}

void CMmdRecorder::Tick()
{
	if (m_phase == EPhase::Idle)
		return;
	CMmdModelComponent* pTarget = Target();
	if (!pTarget || !pTarget->IsRunning())
	{
		Cancel("the model is gone or reloading");
		return;
	}
	if (m_phase == EPhase::Prepare)
	{
		if (--m_wait > 0)
			return;
		if (MusicPending() && m_wait > -20 * m_s.fps)
			return;   // at most ~20 s
		OpenOutput();
		// the timeline from a reset at the start frame; the models hold there for the pre-roll, then play
		pTarget->GroupCommand(EMmdModelCommand::Pause, 0.0f);
		pTarget->GroupCommand(EMmdModelCommand::Seek, m_start);
		pTarget->GroupCommand(EMmdModelCommand::Play, 0.0f);
		m_phase = EPhase::Settle;
		return;
	}
	// the values below belong to the frame drawn last (this frame's models have not run yet)
	const float shown = pTarget->ShownFrame();
	const bool  holding = pTarget->IsResetting() || pTarget->PreRollLeft() > 0;
	if (holding)
		m_sawReset = true;
	if (m_phase == EPhase::Settle)
	{
		if (++m_settleFrames > int(m_s.preRollSeconds * m_s.fps) + 20 * m_s.fps)
		{
			Finish(false, "the model did not start playing at the start frame");
			return;
		}
		if (!m_sawReset || holding || std::fabs(shown - m_start) > 0.01f)
			return;
		m_phase = EPhase::Capture;
		CryLogAlways("[CryMMD] record: settled after %d frames, capturing", m_settleFrames);
	}
	if (holding)
	{
		Finish(false, "a reset happened while recording (the model was moved, reloaded or a physics switch changed)");
		return;
	}
	const float expected = m_start + float(m_done) * 30.0f / float(m_s.fps);
	if (shown < expected - 0.01f)
		return;   // not there yet (should not happen with the fixed step)
	if (!Grab())
	{
		Finish(false, "the frame could not be read back (IRenderer::ReadFrameBuffer)");
		return;
	}
	m_lastShown = shown;
	while (m_done < m_total && m_start + float(m_done) * 30.0f / float(m_s.fps) <= shown + 0.01f)
	{
		if (std::fabs(m_start + float(m_done) * 30.0f / float(m_s.fps) - shown) > 0.01f)
			++m_dupes;   // a frame the clock skipped: the next drawn one stands in for it
		if (!WriteFrame(m_done))
		{
			Finish(false, m_pWriter ? "encoder: " + m_pWriter->Error() : m_message);
			return;
		}
		++m_done;
		if (m_done % std::max(1, m_total / 10) == 0)
			CryLogAlways("[CryMMD] record: %d / %d frames (timeline %.2f)", m_done, m_total, shown);
	}
	if (m_done >= m_total)
		Finish(true, "");
}

void CMmdRecorder::Restore()
{
	for (CMmdModelComponent* p : Members())
		p->SetRecordMode(false, 0);
	if (CMmdModelComponent* p = Target())
		p->SetRecordMode(false, 0);
	for (auto it = m_cvars.rbegin(); it != m_cvars.rend(); ++it)
		if (ICVar* pVar = gEnv->pConsole->GetCVar(it->first.c_str()))
			pVar->SetFromString(it->second.c_str());
	m_cvars.clear();
	if (m_hostPrepared && m_pHost)
		m_pHost->RestoreView();
	m_hostPrepared = false;
	m_pixels.clear();
	m_pixels.shrink_to_fit();
}

void CMmdRecorder::Finish(bool ok, const std::string& why)
{
	const double secs = gEnv->pTimer->TicksToSeconds(CryGetTicks() - m_startTicks);
	std::string  result;
	if (ok && m_pWriter)
	{
		std::string err;
		ok = m_pWriter->Finish(err);
		if (!ok)
			result = "the MP4 could not be finished: " + err;
	}
	else if (m_pWriter)
		m_pWriter->Abort();
	m_pWriter.reset();
	if (ok && m_imageSeq && !m_music.empty())
	{
		SMmdPcm pcm;
		pcm.sampleRate = m_outRate;
		pcm.channels = m_outCh;
		pcm.samples.swap(m_seqAudio);
		const std::string wav = m_prefix + "_audio.wav";
		if (MmdWriteWav(wav.c_str(), pcm))
			m_written.push_back(wav);
	}
	if (!ok)
	{
		for (const std::string& f : m_written)
			DeleteFileA(f.c_str());
		if (result.empty())
			result = why;
	}
	else
		result = string().Format("done: %d frames (%.2f s of video) in %.1f s%s -> %s", m_total, double(m_total) / m_s.fps, secs,
		                         m_dupes ? string().Format(", %d frames repeated (the clock skipped them)", m_dupes).c_str() : "",
		                         m_imageSeq ? (m_prefix + "_*.png" + (m_music.empty() ? "" : " + " + m_prefix + "_audio.wav")).c_str() : m_out.c_str()).c_str();
	m_written.clear();
	m_seqAudio.clear();
	m_lastOk = ok;
	m_message = ok ? result : "failed: " + result;
	CryLogAlways("[CryMMD] record: %s", m_message.c_str());
	m_phase = EPhase::Idle;
	Restore();
	// the transport as it was (paused models stay paused at their frame)
	if (CMmdModelComponent* p = Target())
	{
		p->GroupCommand(EMmdModelCommand::Pause, 0.0f);
		p->GroupCommand(EMmdModelCommand::Seek, m_savedFrame);
		if (m_wasPlaying)
			p->GroupCommand(EMmdModelCommand::Play, 0.0f);
	}
	// the seek above made the light motion live; in edit mode it is as before the recording
	for (CMmdModelComponent* p : Members())
		p->RestoreRecordLight();
	if (CMmdModelComponent* p = Target())
		p->RestoreRecordLight();
}

void CMmdRecorder::Cancel(const char* why)
{
	if (!Active())
		return;
	Finish(false, std::string("cancelled") + (why && *why ? std::string(" (") + why + ")" : std::string()));
}

void CMmdRecorder::Fill(SMmdRecordState& out) const
{
	out = SMmdRecordState();
	out.active = Active();
	out.capturing = m_phase == EPhase::Capture;
	out.lastOk = m_lastOk;
	out.imageSequence = m_imageSeq;
	out.framesDone = m_done;
	out.framesTotal = m_total;
	out.timelineFrame = m_lastShown;
	cry_strcpy(out.output, m_imageSeq ? (m_prefix + "_000000.png").c_str() : m_out.c_str());
	cry_strcpy(out.message, m_message.c_str());
}

// ---------------------------------------------------------------------------------------------
// Console

void CmdRecordVideo(IConsoleCmdArgs* a)
{
	CMmdRecorder& r = CMmdRecorder::Get();
	const char*   first = a->GetArgCount() > 1 ? a->GetArg(1) : "";
	if (!stricmp(first, "cancel"))
	{
		r.Cancel("mmd_record cancel");
		return;
	}
	if (!*first || !stricmp(first, "status"))
	{
		SMmdRecordState st;
		r.Fill(st);
		CryLogAlways("[CryMMD] record: %s, %d / %d frames: %s", st.active ? "running" : "idle", st.framesDone, st.framesTotal, st.message);
		if (!*first)
			CryLogAlways("mmd_record <file.mp4 | prefix.png | folder> [fps] [w h] [start end] [entity:name] [preroll:s] | cancel | status");
		return;
	}
	SMmdRecordSettings s;
	cry_strcpy(s.output, first);
	std::vector<std::string> nums;
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* arg = a->GetArg(i);
		if (!strnicmp(arg, "entity:", 7))
			cry_strcpy(s.entity, arg + 7);
		else if (!strnicmp(arg, "preroll:", 8))
			s.preRollSeconds = std::max(0.0f, float(atof(arg + 8)));
		else
			nums.push_back(arg);
	}
	// positional: fps, then w h, then start end
	if (nums.size() >= 1)
		s.fps = atoi(nums[0].c_str());
	if (nums.size() >= 3)
	{
		s.width = atoi(nums[1].c_str());
		s.height = atoi(nums[2].c_str());
	}
	if (nums.size() >= 5)
	{
		s.startFrame = float(atof(nums[3].c_str()));
		s.endFrame = float(atof(nums[4].c_str()));
	}
	std::string msg;
	if (!r.Start(s, msg))
		CryLogAlways("[CryMMD] record: not started: %s", msg.c_str());
}

namespace
{

//! The lag (s) of `got` against `want` (mono, same rate) that correlates best within +-maxLag; coarse on 1/12 of the rate, then exact.
double BestLag(const std::vector<float>& got, const std::vector<float>& want, int rate, double maxLagS, double& corr)
{
	const int dec = 12;
	auto decimate = [dec](const std::vector<float>& v) {
		std::vector<float> o(v.size() / dec);
		for (size_t i = 0; i < o.size(); ++i)
		{
			float s = 0;
			for (int k = 0; k < dec; ++k)
				s += std::fabs(v[i * dec + k]);   // envelope: robust against the AAC filter's phase
			o[i] = s;
		}
		return o;
	};
	auto score = [](const std::vector<float>& g, const std::vector<float>& w, int lag, int len, int base) {
		double sgw = 0, sgg = 0, sww = 0;
		for (int i = 0; i < len; ++i)
		{
			const int gi = base + i + lag, wi = base + i;
			if (gi < 0 || gi >= int(g.size()) || wi < 0 || wi >= int(w.size()))
				continue;
			sgw += g[gi] * w[wi];
			sgg += g[gi] * g[gi];
			sww += w[wi] * w[wi];
		}
		return sgg > 0 && sww > 0 ? sgw / std::sqrt(sgg * sww) : 0.0;
	};
	const std::vector<float> gd = decimate(got), wd = decimate(want);
	const int maxLag = int(maxLagS * rate / dec);
	const int len = int(wd.size()) - 2 * maxLag;
	int       best = 0;
	double    bestS = -2;
	for (int lag = -maxLag; lag <= maxLag; ++lag)
	{
		const double s = score(gd, wd, lag, len, maxLag);
		if (s > bestS)
		{
			bestS = s;
			best = lag;
		}
	}
	// refine on the samples
	int    bestF = best * dec;
	double bestFS = -2;
	const int lenF = int(want.size()) - 2 * maxLag * dec;
	for (int lag = best * dec - dec; lag <= best * dec + dec; ++lag)
	{
		const double s = score(got, want, lag, lenF, maxLag * dec);
		if (s > bestFS)
		{
			bestFS = s;
			bestF = lag;
		}
	}
	corr = bestFS;
	return double(bestF) / rate;
}

} // namespace

void CmdRecordCheck(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_recordcheck <file.mp4> [frames:a,b,...] [out:prefix] [music:<audio file> base:<music seconds at video 0>]");
		return;
	}
	const std::string file = a->GetArg(1);
	std::vector<int64_t> frames;
	std::string out, music;
	double      base = 0;
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* arg = a->GetArg(i);
		if (!strnicmp(arg, "frames:", 7))
		{
			for (const char* p = arg + 7; *p;)
			{
				frames.push_back(atoll(p));
				const char* c = strchr(p, ',');
				p = c ? c + 1 : p + strlen(p);
			}
		}
		else if (!strnicmp(arg, "out:", 4))
			out = arg + 4;
		else if (!strnicmp(arg, "music:", 6))
			music = arg + 6;
		else if (!strnicmp(arg, "base:", 5))
			base = atof(arg + 5);
	}
	VideoWin::SMediaInfo info;
	std::string          err;
	if (!VideoWin::ProbeMedia(file.c_str(), true, info, err))
	{
		CryLogAlways("[CryMMD] recordcheck %s: %s", file.c_str(), err.c_str());
		return;
	}
	CryLogAlways("[CryMMD] recordcheck %s: duration %.4f s; video %s %dx%d %.3f fps, %lld frames, first %.4f s, last %.4f s; audio %s %s %d Hz x %d, first sample %.4f s",
	             file.c_str(), info.durationS, info.hasVideo ? info.videoSubtype.c_str() : "none", info.width, info.height, info.fps, (long long)info.videoFrames,
	             info.firstVideoS, info.lastVideoS, info.hasAudio ? "yes" : "NO", info.audioSubtype.c_str(), info.audioRate, info.audioChannels, info.firstAudioS);
	if (!frames.empty())
	{
		std::sort(frames.begin(), frames.end());
		if (out.empty())
			out = file.substr(0, file.size() - 4) + "_frame";
		EnsureFolderOf(out);
		const int n = VideoWin::ExtractFrames(file.c_str(), frames, out.c_str(), err);
		CryLogAlways("[CryMMD] recordcheck: %d of %d frames written as %s_<index>.png%s%s", n, int(frames.size()), out.c_str(), err.empty() ? "" : ": ", err.c_str());
	}
	if (!music.empty() && info.hasAudio)
	{
		int                  rate = 0, ch = 0;
		std::vector<int16_t> got;
		SMmdPcm              src;
		if (!VideoWin::DecodeAudioStream(file.c_str(), rate, ch, got, err) || !MmdDecodeAudio(music.c_str(), src, err))
		{
			CryLogAlways("[CryMMD] recordcheck: audio decode failed: %s", err.c_str());
			return;
		}
		// mono, the source resampled to the file's rate (linear)
		const int64_t gotFrames = int64_t(got.size()) / ch;
		const int64_t srcFrames = PcmFrames(src);
		auto mono = [](const int16_t* f, int c) { float s = 0; for (int k = 0; k < c; ++k) s += f[k]; return s / c; };
		CryLogAlways("[CryMMD] recordcheck: audio in the file %.4f s (%lld frames at %d Hz); video %.4f s", double(gotFrames) / rate, (long long)gotFrames, rate,
		             info.fps > 0 ? double(info.videoFrames) / info.fps : 0.0);
		const double win = 1.0, maxLag = 0.15;
		// the windows lie inside both the file's audio and the music (the music may end before the dance)
		const double durS = std::min(double(gotFrames) / rate, PcmSeconds(src) - base);
		for (double at : { 2.0, durS * 0.5, durS - 3.0 })
		{
			if (at < 0.5 || at + win + maxLag > durS)
				continue;
			const int64_t g0 = int64_t((at - maxLag) * rate);
			const int     n = int((win + 2 * maxLag) * rate);
			std::vector<float> g(n), w(n);
			for (int i = 0; i < n; ++i)
			{
				const int64_t gi = g0 + i;
				g[i] = gi >= 0 && gi < gotFrames ? mono(&got[size_t(gi) * ch], ch) : 0.0f;
				const double  st = (double(gi) / rate + base) * src.sampleRate;
				const int64_t si = (int64_t)std::floor(st);
				const float   t = float(st - double(si));
				const float   a0 = si >= 0 && si < srcFrames ? mono(&src.samples[size_t(si) * src.channels], src.channels) : 0.0f;
				const float   a1 = si + 1 >= 0 && si + 1 < srcFrames ? mono(&src.samples[size_t(si + 1) * src.channels], src.channels) : 0.0f;
				w[i] = a0 * (1 - t) + a1 * t;
			}
			double       corr = 0;
			const double lag = BestLag(g, w, rate, maxLag, corr);
			CryLogAlways("[CryMMD] recordcheck: at video %.2f s the music is %+.2f ms off the timeline (positive = late), correlation %.3f (1/fps = %.2f ms)", at, lag * 1000.0,
			             corr, info.fps > 0 ? 1000.0 / info.fps : 0.0);
		}
	}
}

} // namespace CryMMD
