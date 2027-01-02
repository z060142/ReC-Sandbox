#include "StdAfx.h"
#include "CryMMDPlugin.h"
#include "MmdSelfTest.h"
#include "MmdShots.h"
#include "MmdPhysics.h"
#include "MmdModelComponent.h"
#include "MmdModelCommands.h"
#include "MmdToonLight.h"
#include "MmdRecorder.h"

#include <CryCore/StaticInstanceList.h>
#include <CryCore/Platform/platform_impl.inl>
#include <CrySystem/ConsoleRegistration.h>
#include <CrySchematyc/CoreAPI.h>
#include <CrySchematyc/Env/IEnvRegistry.h>
#include <CrySchematyc/Env/EnvPackage.h>

namespace CryMMD
{

// ---------------------------------------------------------------------------------------------
// Log capture

void CLogCapture::Start()
{
	std::lock_guard<std::mutex> guard(m_lock);
	if (m_active || !gEnv->pLog)
		return;
	m_lines.clear();
	gEnv->pLog->AddCallback(this);
	m_active = true;
}

void CLogCapture::Stop()
{
	bool wasActive = false;
	{
		std::lock_guard<std::mutex> guard(m_lock);
		wasActive = m_active;
		m_active = false;
	}
	if (wasActive && gEnv && gEnv->pLog)
		gEnv->pLog->RemoveCallback(this);
}

std::vector<SLogLine> CLogCapture::Take()
{
	std::lock_guard<std::mutex> guard(m_lock);
	std::vector<SLogLine> out;
	out.swap(m_lines);
	return out;
}

void CLogCapture::OnWriteToFile(const char* sText, bool bNewLine)
{
	if (!sText || !*sText)
		return;
	SLogLine line;
	line.text = sText;
	// CLog prefixes (CrySystem/Log.cpp:589-599): "$6[Warning] ", "$4[Error] ", "$4[Assert] ".
	if (strstr(sText, "[Error]") || strstr(sText, "[Assert]"))
		line.severity = 2;
	else if (strstr(sText, "[Warning]"))
		line.severity = 1;
	std::lock_guard<std::mutex> guard(m_lock);
	if (m_active && m_lines.size() < 20000)
		m_lines.push_back(std::move(line));
}

// ---------------------------------------------------------------------------------------------
// Helpers

std::vector<std::string> SplitList(const char* s, char sep)
{
	std::vector<std::string> out;
	if (!s)
		return out;
	std::string cur;
	for (const char* p = s; ; ++p)
	{
		if (*p == sep || *p == 0)
		{
			if (!cur.empty())
				out.push_back(cur);
			cur.clear();
			if (*p == 0)
				break;
		}
		else
			cur += *p;
	}
	return out;
}

bool IsLevelReady()
{
	CCryMMDPlugin* pPlugin = CCryMMDPlugin::Get();
	return pPlugin && pPlugin->IsLevelReady();
}

// ---------------------------------------------------------------------------------------------
// Console commands

// "none" (or "-" typed in the console) skips an optional positional argument. On the launcher
// command line a lone "-" would start a new pre-argument (CmdLine.cpp), so scripts pass "none".
static bool IsNone(const char* a)
{
	return !a || !*a || strcmp(a, "-") == 0 || stricmp(a, "none") == 0;
}

//! A list argument: "a,b,c", or "@<file>" with the items separated by commas, spaces or new lines
//! (long frame lists do not fit a console argument comfortably).
std::vector<std::string> ListArg(const char* value)
{
	if (!value || value[0] != '@')
		return SplitList(value);
	std::vector<std::string> out;
	FILE* f = fopen(value + 1, "rb");
	if (!f)
	{
		CryLogAlways("[CryMMD] cannot read list file '%s'", value + 1);
		return out;
	}
	std::string text;
	char        buf[4096];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
		text.append(buf, n);
	fclose(f);
	for (char& c : text)
		if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
			c = ',';
	return SplitList(text.c_str());
}

static void CmdSelfTest(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 2)
	{
		CryLogAlways("mmd_selftest <cdf> [anim|none] [out.json] [frames|none] [morph:Name,...]");
		return;
	}
	SSelfTestParams params;
	params.cdf = pArgs->GetArg(1);
	if (pArgs->GetArgCount() > 2 && !IsNone(pArgs->GetArg(2)))
		params.anim = pArgs->GetArg(2);
	if (pArgs->GetArgCount() > 3)
		params.outJson = pArgs->GetArg(3);
	if (pArgs->GetArgCount() > 4 && !IsNone(pArgs->GetArg(4)))
		params.frames = ListArg(pArgs->GetArg(4));
	for (int i = 5; i < pArgs->GetArgCount(); ++i)
	{
		const char* a = pArgs->GetArg(i);
		if (strncmp(a, "morph:", 6) == 0)
			params.probeMorphs = SplitList(a + 6);
	}
	if (params.outJson.empty())
		params.outJson = "%USER%/mmd_selftest.json";
	CryLogAlways("[CryMMD] queued mmd_selftest %s", params.cdf.c_str());
	CCryMMDPlugin::Get()->Enqueue(CreateSelfTestJob(params));
}

static void CmdShots(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 3)
	{
		CryLogAlways("mmd_shots <cdf> <outdir> [prefix:name] [views:front,back,left,right,q34,face] [albedo:front,face]"
		             " [gbuffer:1@front,5@face] [morphs:Blink,A] [override:Blink] [anim:name] [frames:0,15|@file] [animviews:front,left]"
		             " [faceframes:10,20|@file] [faceviews:face,face34,face34r] [cam:name@tx,ty,tz@dx,dy,dz@dist@fov] [animalbedo:1] [follow:1] [light:neutral] [ev:15] [variant:label@cvar,v,cvar,v]..."
		             " [ref:<mtl|default>@x,y,z[@scale]]... [box:x,y,z@sx,sy,sz[@yaw][@mtl]]... [hour:12] [at:x,y] [settle:2.0] [dist:1] [shadow:0|1]");
		return;
	}
	SShotParams params;
	params.cdf = pArgs->GetArg(1);
	params.outDir = pArgs->GetArg(2);
	for (int i = 3; i < pArgs->GetArgCount(); ++i)
	{
		const char* a = pArgs->GetArg(i);
		const char* colon = strchr(a, ':');
		if (!colon)
			continue;
		const std::string key(a, colon - a);
		const char* value = colon + 1;
		if (key == "prefix")        params.prefix = value;
		else if (key == "views")    params.views = IsNone(value) ? std::vector<std::string>() : SplitList(value);
		else if (key == "albedo")   params.albedoViews = SplitList(value);
		else if (key == "morphs")   params.morphs = SplitList(value);
		else if (key == "override") params.overrideMorphs = SplitList(value);
		else if (key == "anim")     params.anim = value;
		else if (key == "frames")   params.animFrames = ListArg(value);
		else if (key == "faceframes") params.faceFrames = ListArg(value);
		else if (key == "faceviews") params.faceViews = SplitList(value);
		else if (key == "animalbedo") params.animAlbedo = atoi(value) != 0;
		else if (key == "follow")   params.follow = atoi(value) != 0;
		else if (key == "light")    params.neutralLight = stricmp(value, "neutral") == 0;
		else if (key == "ev")       params.ev = (float)atof(value);
		else if (key == "gbuffer")
		{
			for (const std::string& item : SplitList(value))
			{
				const size_t at = item.find('@');
				if (at != std::string::npos)
					params.gbufferViews.emplace_back(atoi(item.substr(0, at).c_str()), item.substr(at + 1));
			}
		}
		else if (key == "variant")
		{
			// variant:<label>@<cvar>,<value>,<cvar>,<value>... ('=' and ';' are console syntax: a token with
			// '=' is taken as a cvar assignment and ';' separates commands)
			const char* at = strchr(value, '@');
			if (at)
			{
				SShotVariant v;
				v.label.assign(value, at - value);
				const std::vector<std::string> kv = SplitList(at + 1);
				for (size_t k = 0; k + 1 < kv.size(); k += 2)
					v.cvars.emplace_back(kv[k], kv[k + 1]);
				params.variants.push_back(v);
			}
		}
		else if (key == "ref")
		{
			// ref:<material game path or "default">@x,y,z[@scale]
			const std::vector<std::string> parts = SplitList(value, '@');
			if (parts.size() >= 2)
			{
				SShotReference r;
				if (stricmp(parts[0].c_str(), "default") != 0)
					r.material = parts[0];
				const std::vector<std::string> xyz = SplitList(parts[1].c_str());
				if (xyz.size() == 3)
					r.offset = Vec3((float)atof(xyz[0].c_str()), (float)atof(xyz[1].c_str()), (float)atof(xyz[2].c_str()));
				if (parts.size() >= 3)
					r.scale = (float)atof(parts[2].c_str());
				params.references.push_back(r);
			}
		}
		else if (key == "box")
		{
			// box:x,y,z@sx,sy,sz[@yaw][@mtl] - a shadow-casting box (primitive_box) at an offset from the character, metres (
			// receiver tests: walls, roofs, near occluders)
			const std::vector<std::string> parts = SplitList(value, '@');
			if (parts.size() >= 2)
			{
				SShotReference r;
				r.geometry = "%ENGINE%/EngineAssets/Objects/primitive_box.cgf";
				r.castShadow = true;
				const std::vector<std::string> xyz = SplitList(parts[0].c_str());
				const std::vector<std::string> sc = SplitList(parts[1].c_str());
				if (xyz.size() == 3)
					r.offset = Vec3((float)atof(xyz[0].c_str()), (float)atof(xyz[1].c_str()), (float)atof(xyz[2].c_str()));
				if (sc.size() == 3)
					r.scale3 = Vec3((float)atof(sc[0].c_str()), (float)atof(sc[1].c_str()), (float)atof(sc[2].c_str()));
				if (parts.size() >= 3)
					r.yawDeg = (float)atof(parts[2].c_str());
				if (parts.size() >= 4)
					r.material = parts[3];
				params.references.push_back(r);
			}
		}
		else if (key == "cam")
		{
			// cam:<name>@tx,ty,tz@dx,dy,dz@dist[@fov]  (target in entity space, dir from target to camera)
			const std::vector<std::string> parts = SplitList(value, '@');
			if (parts.size() >= 4)
			{
				const std::vector<std::string> t = SplitList(parts[1].c_str());
				const std::vector<std::string> d = SplitList(parts[2].c_str());
				if (t.size() == 3 && d.size() == 3)
				{
					SShotCamera c;
					c.name = parts[0];
					c.target = Vec3((float)atof(t[0].c_str()), (float)atof(t[1].c_str()), (float)atof(t[2].c_str()));
					c.dir = Vec3((float)atof(d[0].c_str()), (float)atof(d[1].c_str()), (float)atof(d[2].c_str()));
					c.dist = (float)atof(parts[3].c_str());
					if (parts.size() >= 5)
						c.fovDeg = (float)atof(parts[4].c_str());
					params.cameras.push_back(c);
				}
			}
		}
		else if (key == "animviews") params.animViews = SplitList(value);
		else if (key == "hour")     params.hour = (float)atof(value);
		else if (key == "settle")   params.settleSec = (float)atof(value);
		else if (key == "shadow")   params.castShadow = atoi(value) != 0;
		else if (key == "dist")     params.distScale = (float)atof(value);
		else if (key == "at")
		{
			const std::vector<std::string> xy = SplitList(value);
			if (xy.size() == 2)
			{
				params.hasAt = true;
				params.atX = (float)atof(xy[0].c_str());
				params.atY = (float)atof(xy[1].c_str());
			}
		}
		else
			CryLogAlways("[CryMMD] mmd_shots: unknown option '%s'", a);
	}
	CryLogAlways("[CryMMD] queued mmd_shots %s -> %s", params.cdf.c_str(), params.outDir.c_str());
	CCryMMDPlugin::Get()->Enqueue(CreateShotsJob(params));
}

static void CmdPhys(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 3)
	{
		CryLogAlways("mmd_phys <cdf> <out.json> [anim:name] [physics:0|1] [pendulums:1] [selfstep:0|1] [first:N] [last:N] [rest:N] [preroll:N]"
		             " [substeps:N] [dt:sec] [stepmode:ordered|world] [ropesub:N] [post:0|1] [limits:0|1] [latch:0|1] [steplog:N] [step:N] [clothstep:N] [frames:a,b|@file] [joints:a,b|@file] [dumppreroll:1]"
		             " [shots:<dir>] [prefix:name] [shotframes:a,b|@file] [views:front,back,q34] [cam:name@tx,ty,tz@dx,dy,dz@dist[@fov]]"
		             " [follow:0|1] [light:neutral|level] [ev:15] [hour:9] [settle:1] [fill:x] [fillradius:m] [helpers:1] [cvar:name,value]..."
		             " [stiffness:x] [damping:x] [gravity:x] [shadow:0|1]");
		return;
	}
	SPhysParams p;
	p.cdf = pArgs->GetArg(1);
	p.outJson = pArgs->GetArg(2);
	auto ints = [](const char* v)
	{
		std::vector<int> out;
		for (const std::string& s : ListArg(v))
			out.push_back(atoi(s.c_str()));
		return out;
	};
	for (int i = 3; i < pArgs->GetArgCount(); ++i)
	{
		const char* a = pArgs->GetArg(i);
		const char* colon = strchr(a, ':');
		if (!colon)
			continue;
		const std::string key(a, colon - a);
		const char* v = colon + 1;
		if (key == "anim")             p.anim = IsNone(v) ? "" : v;
		else if (key == "physics")     p.physics = atoi(v) != 0;
		else if (key == "pendulums")   p.pendulumsOnly = atoi(v) != 0;
		else if (key == "selfstep")    p.selfStep = atoi(v) != 0;
		else if (key == "first")       p.firstFrame = atoi(v);
		else if (key == "last")        p.lastFrame = atoi(v);
		else if (key == "rest")        p.restFrames = atoi(v);
		else if (key == "preroll")     p.preroll = atoi(v);
		else if (key == "substeps")    p.substeps = std::max(1, atoi(v));
		else if (key == "stepmode")    p.orderedStep = stricmp(v, "world") != 0;
		else if (key == "ropesub")     p.ropeSubsteps = std::max(0, atoi(v));
		else if (key == "post")        p.post = atoi(v) != 0;
		else if (key == "rowtiming")   p.rowTiming = atoi(v) != 0;
		else if (key == "startreset")  p.startReset = atoi(v) != 0;
		else if (key == "rowfps")      p.rowFps = atoi(v);
		else if (key == "drape")       p.drape = atoi(v) != 0 ? 1 : 0;
		else if (key == "split")       p.split = atoi(v) != 0;
		else if (key == "fps")         { p.fps = std::max(0, atoi(v)); if (p.fps > 0) p.frameDt = 1.0f / float(p.fps); }
		else if (key == "limits")      p.limits = atoi(v) != 0;
		else if (key == "steplog")     p.stepLog = atoi(v);
		else if (key == "latch")       p.latch = atoi(v) != 0;
		else if (key == "fill")        p.fill = (float)atof(v);
		else if (key == "shadow")      p.castShadow = atoi(v) != 0;
		else if (key == "fillradius")  p.fillRadius = (float)atof(v);
		else if (key == "dt")          p.frameDt = (float)atof(v);
		else if (key == "step")        p.sampleStep = atoi(v);
		else if (key == "clothstep")   p.clothStep = atoi(v);
		else if (key == "clothlog")    p.clothLog = atoi(v);
		else if (key == "vclothguard") p.vclothGuard = atoi(v) != 0;
		else if (key == "frames")      p.sampleFrames = ints(v);
		else if (key == "joints")      p.joints = ListArg(v);
		else if (key == "dumppreroll") p.dumpPreroll = atoi(v) != 0;
		else if (key == "shots")       p.shotDir = v;
		else if (key == "prefix")      p.shotPrefix = v;
		else if (key == "shotframes")  { p.shotFrames = ints(v); std::sort(p.shotFrames.begin(), p.shotFrames.end()); }
		else if (key == "views")       p.shotViews = SplitList(v);
		else if (key == "follow")      p.follow = atoi(v) != 0;
		else if (key == "followrot")   p.followRot = atoi(v) != 0;
		else if (key == "shothold")    p.shotHold = atoi(v) != 0;
		else if (key == "shotsample")  p.shotSample = atoi(v) != 0;
		else if (key == "rewind")      { const std::vector<int> r = ints(v); if (r.size() == 2) p.rewindAt = r[0], p.rewindTo = r[1]; }
		else if (key == "light")       p.neutralLight = stricmp(v, "neutral") == 0;
		else if (key == "ev")          p.ev = (float)atof(v);
		else if (key == "hour")        p.hour = (float)atof(v);
		else if (key == "settle")      p.settleSec = (float)atof(v);
		else if (key == "helpers")     { if (atoi(v)) p.cvars.emplace_back("p_draw_helpers", v); }
		else if (key == "stiffness")   p.ropeStiffness = (float)atof(v);
		else if (key == "damping")     p.ropeDamping = (float)atof(v);
		else if (key == "gravity")     p.ropeGravity = (float)atof(v);
		else if (key == "cvar")
		{
			const std::vector<std::string> kv = SplitList(v);
			if (kv.size() == 2)
				p.cvars.emplace_back(kv[0], kv[1]);
		}
		else if (key == "cam")
		{
			const std::vector<std::string> parts = SplitList(v, '@');
			if (parts.size() >= 4)
			{
				const std::vector<std::string> t = SplitList(parts[1].c_str());
				const std::vector<std::string> d = SplitList(parts[2].c_str());
				if (t.size() == 3 && d.size() == 3)
				{
					SPhysCamera c;
					c.name = parts[0];
					c.target = Vec3((float)atof(t[0].c_str()), (float)atof(t[1].c_str()), (float)atof(t[2].c_str()));
					c.dir = Vec3((float)atof(d[0].c_str()), (float)atof(d[1].c_str()), (float)atof(d[2].c_str()));
					c.dist = (float)atof(parts[3].c_str());
					if (parts.size() >= 5)
						c.fovDeg = (float)atof(parts[4].c_str());
					p.cameras.push_back(c);
				}
			}
		}
		else
			CryLogAlways("[CryMMD] mmd_phys: unknown option '%s'", a);
	}
	if (p.shotViews.empty())
		p.shotViews.push_back("front");
	CryLogAlways("[CryMMD] queued mmd_phys %s -> %s", p.cdf.c_str(), p.outJson.c_str());
	CCryMMDPlugin::Get()->Enqueue(CreatePhysJob(p));
}

//! mmd_jobs <file>: runs every line of a text file as a console command (lines starting with '#' and empty
//! lines are skipped). The launcher's command line is limited in length; a capture with many options
//! goes into a job file instead: GameLauncher ... +map example +mmd_jobs <path>/job.txt
static void CmdJobs(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 2)
	{
		CryLogAlways("mmd_jobs <file>");
		return;
	}
	FILE* f = nullptr;
	if (fopen_s(&f, pArgs->GetArg(1), "rb") != 0 || !f)
	{
		CryLogAlways("[CryMMD] mmd_jobs: cannot open %s", pArgs->GetArg(1));
		return;
	}
	std::string text;
	char        buf[4096];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
		text.append(buf, n);
	fclose(f);
	int count = 0;
	for (size_t pos = 0; pos < text.size();)
	{
		size_t end = text.find('\n', pos);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(pos, end - pos);
		pos = end + 1;
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
			line.pop_back();
		const size_t first = line.find_first_not_of(" \t");
		if (first == std::string::npos || line[first] == '#')
			continue;
		CryLogAlways("[CryMMD] mmd_jobs: %s", line.c_str() + first);
		gEnv->pConsole->ExecuteString(line.c_str() + first, false, false);
		++count;
	}
	CryLogAlways("[CryMMD] mmd_jobs: %d commands from %s", count, pArgs->GetArg(1));
}

//! mmd_exec <command ...>: a console command run when the job queue reaches it (between two captures).
class CExecJob : public CJob
{
public:
	explicit CExecJob(const std::string& cmd) : m_cmd(cmd) {}
	const char* Name() const override { return "mmd_exec"; }
	bool Update(float) override
	{
		CryLogAlways("[CryMMD] mmd_exec: %s", m_cmd.c_str());
		gEnv->pConsole->ExecuteString(m_cmd.c_str(), false, false);
		return true;
	}
private:
	std::string m_cmd;
};

//! mmd_wait <seconds> (real time) and mmd_recordwait (until the recording ends) - queued, for unattended runs
class CWaitJob : public CJob
{
public:
	CWaitJob(float seconds, bool forRecord) : m_seconds(seconds), m_forRecord(forRecord) {}
	const char* Name() const override { return m_forRecord ? "mmd_recordwait" : "mmd_wait"; }
	bool ManagesVClothMode() const override { return false; }
	bool Update(float) override
	{
		if (m_start.GetValue() == 0)
			m_start = gEnv->pTimer->GetAsyncTime();
		const float t = (gEnv->pTimer->GetAsyncTime() - m_start).GetSeconds();
		if (m_forRecord)
			return (++m_frames > 2 && !CMmdRecorder::Get().Active()) || (m_seconds > 0.0f && t > m_seconds);
		return t >= m_seconds;
	}
private:
	float      m_seconds;
	bool       m_forRecord;
	int        m_frames = 0;
	CTimeValue m_start;
};

static void CmdWait(IConsoleCmdArgs* pArgs)
{
	const bool rec = !stricmp(pArgs->GetArg(0), "mmd_recordwait");
	const float s = pArgs->GetArgCount() > 1 ? float(atof(pArgs->GetArg(1))) : (rec ? 0.0f : 1.0f);
	CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CWaitJob(s, rec)));
}

static void CmdExec(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 2)
	{
		CryLogAlways("mmd_exec <command ...>");
		return;
	}
	std::string cmd;
	for (int i = 1; i < pArgs->GetArgCount(); ++i)
		cmd += std::string(i > 1 ? " " : "") + pArgs->GetArg(i);
	CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CExecJob(cmd)));
}

//! mmd_frametime <seconds> <label> [cam:px,py,pz@tx,ty,tz] [fov:deg] [warm:s]: frame time of the next seconds (after `warm`
//! seconds), from a fixed camera: CPU frame (real frame time) and GPU frame mean / p50 / p95 / max, logged as one line (for example the cost of
//! the per-object shadow maps). The GPU numbers were a constant 16.667 ms - the renderer only times the GPU while its pipeline
//! profiler runs (CRenderPipelineProfiler::IsEnabled: r_profiler or r_DisplayInfo 3), else it reports its default frame summary. The
//! job switches the profiler on for its run (IRenderer::EnablePipelineProfiler, no overlay) and reads the profiler's whole-frame GPU
//! time and its main sections (scene, forward, transparent, shadows, per-object shadows, lighting, VFX).
class CFrameTimeJob : public CJob
{
public:
	CFrameTimeJob(float sec, const std::string& label, bool hasCam, const Vec3& pos, const Vec3& target, float fov, float warm)
		: m_sec(sec), m_label(label), m_hasCam(hasCam), m_pos(pos), m_target(target), m_fov(fov), m_warm(warm) {}
	const char* Name() const override { return "mmd_frametime"; }
	void UpdateCamera() override
	{
		if (!m_hasCam)
			return;
		CCamera cam = gEnv->pSystem->GetViewCamera();
		cam.SetMatrix(Matrix34(Matrix33::CreateRotationVDir((m_target - m_pos).GetNormalizedSafe(Vec3(0, 1, 0))), m_pos));
		cam.SetFrustum(cam.GetViewSurfaceX(), cam.GetViewSurfaceZ(), DEG2RAD(m_fov), 0.03f, 1000.0f, cam.GetPixelAspectRatio());
		gEnv->pSystem->SetViewCamera(cam);
	}
	bool Update(float) override
	{
		if (m_start.GetValue() == 0)
		{
			m_start = gEnv->pTimer->GetAsyncTime();
			gEnv->pRenderer->EnablePipelineProfiler(true);   // GPU timestamps only while the profiler runs
			CMmdModelComponent::CpuStats() = CMmdModelComponent::SCpuStats();
		}
		const float t = (gEnv->pTimer->GetAsyncTime() - m_start).GetSeconds();
		if (t >= m_warm)
		{
			m_cpu.push_back(gEnv->pTimer->GetRealFrameTime() * 1000.0f);
			const RPProfilerStats* pFrame = gEnv->pRenderer->GetRPPStats(eRPPSTATS_OverallFrame);
			m_gpu.push_back(pFrame ? pFrame->gpuTime : 0.0f);
			for (int i = 0; i < kSections; ++i)
				if (const RPProfilerStats* pStat = gEnv->pRenderer->GetRPPStats(kSectionIds[i]))
					m_section[i] += pStat->gpuTime;
			IRenderer::SRenderTimes rt = {};
			gEnv->pRenderer->GetRenderTimes(rt);
			m_rtWork += rt.fTimeProcessedRT * 1000.0;
			m_mtWait += rt.fWaitForRender * 1000.0;
			m_rtWaitGpu += rt.fWaitForGPU_RT * 1000.0;
			CMmdModelComponent::SCpuStats& cs = CMmdModelComponent::CpuStats();
			m_mmdUpdate += 1000.0 * gEnv->pTimer->TicksToSeconds(cs.update);
			m_mmdStep += 1000.0 * gEnv->pTimer->TicksToSeconds(cs.step);
			m_mmdBefore += 1000.0 * gEnv->pTimer->TicksToSeconds(cs.beforeSystem);
			int general = 0, shadow = 0;
			gEnv->pRenderer->GetCurrentNumberOfDrawCalls(general, shadow);
			m_draws += general;
			m_shadowDraws += shadow;
		}
		CMmdModelComponent::CpuStats() = CMmdModelComponent::SCpuStats();   // per frame
		if (t < m_warm + m_sec)
			return false;
		gEnv->pRenderer->EnablePipelineProfiler(false);
		auto stats = [](std::vector<float> v, char* out, size_t n)
		{
			if (v.empty())
			{
				cry_sprintf(out, n, "n/a");
				return;
			}
			std::sort(v.begin(), v.end());
			double sum = 0;
			for (float x : v)
				sum += x;
			cry_sprintf(out, n, "mean %.3f p50 %.3f p95 %.3f max %.3f", sum / v.size(), v[v.size() / 2], v[std::min(v.size() - 1, v.size() * 95 / 100)], v.back());
		};
		char c[160], g[160];
		stats(m_cpu, c, sizeof(c));
		stats(m_gpu, g, sizeof(g));
		ShadowMapFrustum** pCustom = nullptr;
		int                nCustom = 0;
		gEnv->p3DEngine->GetCustomShadowMapFrustums(pCustom, nCustom);
		const double n = (double)std::max<size_t>(1, m_cpu.size());
		CryLogAlways("[CryMMD] frametime %s: %d frames, cpu ms %s | gpu ms %s | draw calls %.0f, shadow-gen draw calls %.0f | per-object frustums %d",
		             m_label.c_str(), (int)m_cpu.size(), c, g, m_draws / n, m_shadowDraws / n, nCustom);
		char sections[256] = "";
		for (int i = 0; i < kSections; ++i)
			cry_sprintf(sections + strlen(sections), sizeof(sections) - strlen(sections), "%s%s %.3f", i ? ", " : "", kSectionNames[i], m_section[i] / n);
		CryLogAlways("[CryMMD] frametime %s: gpu ms per section (mean): %s", m_label.c_str(), sections);
		CryLogAlways("[CryMMD] frametime %s: threads ms (mean): render thread work %.3f, render thread waits for GPU %.3f, main waits for render %.3f | "
		             "MMD Models main thread: entity updates %.3f (of which own physics steps %.3f), BeforeSystem %.3f",
		             m_label.c_str(), m_rtWork / n, m_rtWaitGpu / n, m_mtWait / n, m_mmdUpdate / n, m_mmdStep / n, m_mmdBefore / n);
		return true;
	}
private:
	static constexpr int kSections = 7;
	static constexpr ERenderPipelineProfilerStats kSectionIds[kSections] = { eRPPSTATS_SceneOverall, eRPPSTATS_SceneForward, eRPPSTATS_SceneTransparent,
		                                                                       eRPPSTATS_ShadowsOverall, eRPPSTATS_ShadowsSunCustom, eRPPSTATS_LightingOverall, eRPPSTATS_VfxOverall };
	static constexpr const char* kSectionNames[kSections] = { "scene", "forward", "transparent", "shadows", "per-object shadows", "lighting", "vfx" };
	double             m_section[kSections] = {};
	double             m_rtWork = 0, m_mtWait = 0, m_rtWaitGpu = 0, m_mmdUpdate = 0, m_mmdStep = 0, m_mmdBefore = 0;
	float              m_sec, m_fov, m_warm;
	std::string        m_label;
	bool               m_hasCam;
	Vec3               m_pos, m_target;
	CTimeValue         m_start;
	std::vector<float> m_cpu, m_gpu;
	double             m_draws = 0, m_shadowDraws = 0;
};

static void CmdFrameTime(IConsoleCmdArgs* pArgs)
{
	if (pArgs->GetArgCount() < 3)
	{
		CryLogAlways("mmd_frametime <seconds> <label> [cam:px,py,pz@tx,ty,tz] [fov:deg] [warm:s]");
		return;
	}
	bool  hasCam = false;
	Vec3  pos(ZERO), target(ZERO);
	float fov = 40.0f, warm = 2.0f;
	for (int i = 3; i < pArgs->GetArgCount(); ++i)
	{
		const char* a = pArgs->GetArg(i);
		if (!strncmp(a, "cam:", 4))
		{
			const std::vector<std::string> parts = SplitList(a + 4, '@');
			if (parts.size() == 2)
			{
				const std::vector<std::string> p = SplitList(parts[0].c_str()), t = SplitList(parts[1].c_str());
				if (p.size() == 3 && t.size() == 3)
				{
					pos = Vec3((float)atof(p[0].c_str()), (float)atof(p[1].c_str()), (float)atof(p[2].c_str()));
					target = Vec3((float)atof(t[0].c_str()), (float)atof(t[1].c_str()), (float)atof(t[2].c_str()));
					hasCam = true;
				}
			}
		}
		else if (!strncmp(a, "fov:", 4))
			fov = (float)atof(a + 4);
		else if (!strncmp(a, "warm:", 5))
			warm = (float)atof(a + 5);
	}
	CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CFrameTimeJob((float)atof(pArgs->GetArg(1)), pArgs->GetArg(2), hasCam, pos, target, fov, warm)));
}

static void CmdQuit(IConsoleCmdArgs*)
{
	CryLogAlways("[CryMMD] quit requested; will quit after the queued jobs");
	CCryMMDPlugin::Get()->RequestQuit();
}

// ---------------------------------------------------------------------------------------------
// Plugin

static CCryMMDPlugin* s_pInstance = nullptr;

CCryMMDPlugin* CCryMMDPlugin::Get()
{
	return s_pInstance;
}

CCryMMDPlugin::~CCryMMDPlugin()
{
	m_jobs.clear();
	if (gEnv && gEnv->pConsole)
	{
		gEnv->pConsole->RemoveCommand("mmd_selftest");
		gEnv->pConsole->RemoveCommand("mmd_shots");
		gEnv->pConsole->RemoveCommand("mmd_phys");
		gEnv->pConsole->RemoveCommand("mmd_quit");
		gEnv->pConsole->RemoveCommand("mmd_jobs");
		gEnv->pConsole->RemoveCommand("mmd_exec");
		gEnv->pConsole->RemoveCommand("mmd_wait");
		gEnv->pConsole->RemoveCommand("mmd_recordwait");
		gEnv->pConsole->RemoveCommand("mmd_frametime");
		gEnv->pConsole->UnregisterVariable("mmd_Mmdconv");
		gEnv->pConsole->UnregisterVariable("mmd_drape");
		gEnv->pConsole->UnregisterVariable("mmd_PartClothMaterials");
		gEnv->pConsole->UnregisterVariable("mmd_ModelUpdates");
		gEnv->pConsole->UnregisterVariable("mmd_RealTimeClock");
		gEnv->pConsole->UnregisterVariable("mmd_DebugText");
		gEnv->pConsole->UnregisterVariable("mmd_RopeKeepLength");
		gEnv->pConsole->UnregisterVariable("mmd_RopeStretchLog");
		gEnv->pConsole->UnregisterVariable("mmd_JointLog");
		gEnv->pConsole->UnregisterVariable("mmd_JointLogPrefix");
		gEnv->pConsole->UnregisterVariable("mmd_PerObjectShadow");
		gEnv->pConsole->UnregisterVariable("mmd_PerObjectShadowSize");
		gEnv->pConsole->UnregisterVariable("mmd_PerObjectShadowBoxScale");
		gEnv->pConsole->UnregisterVariable("mmd_PerObjectShadowBias");
		gEnv->pConsole->UnregisterVariable("mmd_PerObjectShadowSlopeBias");
		UnregisterMmdModelCommands();
		UnregisterMmdToonLightCommands();
		RestoreVClothMode();
		// not CMmdMusicPlayer::ShutdownEngine() here: this destructor can run under the loader lock (module unload), where
		// releasing XAudio2 waits for its thread forever (launcher quit hang); see ESYSTEM_EVENT_FULL_SHUTDOWN
	}
	if (gEnv && gEnv->pSchematyc)
		gEnv->pSchematyc->GetEnvRegistry().DeregisterPackage(CCryMMDPlugin::GetCID());
	if (gEnv && gEnv->pSystem)
		gEnv->pSystem->GetISystemEventDispatcher()->RemoveListener(this);
	if (s_pInstance == this)
		s_pInstance = nullptr;
}

bool CCryMMDPlugin::Initialize(SSystemGlobalEnvironment& env, const SSystemInitParams& initParams)
{
	s_pInstance = this;
	gEnv->pSystem->GetISystemEventDispatcher()->RegisterListener(this, "CCryMMDPlugin");
	EnableUpdate(EUpdateStep::BeforeSystem, true);
	EnableUpdate(EUpdateStep::MainUpdate, true);
	EnableUpdate(EUpdateStep::BeforeFinalizeCamera, true);
	EnableUpdate(EUpdateStep::BeforeRender, true);   // models attached to a bone follow the pose drawn in this frame

	REGISTER_COMMAND("mmd_selftest", CmdSelfTest, VF_NULL,
		"mmd_selftest <cdf> [anim|none] [out.json] [frames|none] [morph:Name,...]\n"
		"Loads the character through ICharacterManager and writes skeleton, attachments, skins, morph frames,\n"
		"bbox and (with an animation) sampled joint transforms and morph-joint weights to JSON.");
	REGISTER_COMMAND("mmd_shots", CmdShots, VF_NULL,
		"mmd_shots <cdf> <outdir> [key:value ...]\n"
		"Spawns the character in the loaded level and saves engine screenshots from fixed cameras.");
	REGISTER_COMMAND("mmd_phys", CmdPhys, VF_NULL,
		"mmd_phys <cdf> <out.json> [key:value ...]\n"
		"Physicalises the character (ropes on CryPhysics), steps it with a fixed time step while seeking the animation\n"
		"frame by frame, and writes joints, rope points and collider parts to JSON; optional screenshots.");
	REGISTER_COMMAND("mmd_quit", CmdQuit, VF_NULL, "Quit once all queued mmd_* jobs have finished.");
	REGISTER_COMMAND("mmd_wait", CmdWait, VF_NULL, "mmd_wait <seconds>\nQueued: waits (real time) before the next queued mmd_* job.");
	REGISTER_COMMAND("mmd_recordwait", CmdWait, VF_NULL, "mmd_recordwait [timeout s]\nQueued: waits until the running recording (mmd_record) has finished.");
	REGISTER_COMMAND("mmd_exec", CmdExec, VF_NULL, "mmd_exec <command ...>\nRuns the command when the mmd_* job queue reaches it (between captures).");
	REGISTER_COMMAND("mmd_frametime", CmdFrameTime, VF_NULL,
		"mmd_frametime <seconds> <label> [cam:px,py,pz@tx,ty,tz] [fov:deg] [warm:s]\nQueued: logs CPU / GPU frame time statistics over the seconds, from a fixed camera.");
	REGISTER_COMMAND("mmd_jobs", CmdJobs, VF_NULL, "mmd_jobs <file>\nRuns every line of the file as a console command (job lists longer than the command line).");
	RegisterMmdModelCommands();
	RegisterMmdToonLightCommands();
	REGISTER_STRING("mmd_Mmdconv", "", VF_NULL,
		"mmdconv.exe used by Rebuild Physics of the MMD Model component. Empty (default) = found automatically, first hit of:\n"
		"the MMDCONV environment variable, mmdconv.exe next to the running executable, <engine root>/../mmd-build/Release/\n"
		"mmdconv.exe (the plugin README's out-of-tree build). The path used is logged at the first rebuild.");
	REGISTER_INT("mmd_drape", 1, VF_NULL,
		"Cape drape pre-bake (CDF <MMDDrape>): 1 = applied to models that carry drape data, 0 = off.\n"
		"An MMD Model resets its secondary motion when this changes; mmd_phys takes it at the start of a job (or drape:0|1).");
	REGISTER_INT("mmd_PartClothMaterials", 1, VF_NULL,
		"Part switches (MMD Model > Parts): 1 = a cloth part switched off also hides its materials in the other skins (the band of the\n"
		"garment the converter left in the body: collar, straps); 0 = only the VCloth attachment is hidden. Read when a part switch is applied.");
	REGISTER_INT("mmd_RealTimeClock", 1, VF_NULL,
		"Clock of the MMD Model's dance: 1 = the unsmoothed frame time (wall clock, clamped by t_MaxStep,\n"
		"scaled by t_Scale) when t_FixedStep is 0 - the dance and its music stay on real time; 0 = the engine's smoothed frame time\n"
		"(t_Smoothing lets it wander +-30 ms from the wall clock in Sandbox, which the music cannot follow without audible pitch\n"
		"changes). With t_FixedStep the fixed step is used either way (captures unchanged).");
	REGISTER_INT("mmd_ModelUpdates", 1, VF_NULL,
		"Character updates per display frame of an MMD Model:\n"
		"0 = one (ropes drawn one frame after their step, pendulums / rows once per frame),\n"
		"1 = two, the second at the same pose (the latch of the mmd_phys reference captures; ropes drawn in the frame of their\n"
		"    step, pendulums and rows at half step each),\n"
		"2 = two, the first at the half frame (pendulums / rows at half step without the held pose; ropes half a frame late).");
	REGISTER_INT("mmd_DebugText", 0, VF_NULL,
		"Engine setup / debug text of MMD characters: 0 (default) = hidden - the red\n"
		"\"Capsule for '...' starts inside of proxy\" / \"not aligned with X-Axis\" labels the pendulum and row simulation draws for\n"
		"characters in an editor mode are not drawn (the simulation is the same either way); 1 = drawn, as the Character Tool shows\n"
		"them (diagnostics: which hair / ribbon pendulum meets which body proxy). Takes effect with the next character update.");
	REGISTER_INT("mmd_RopeKeepLength", 1, VF_NULL,
		"Rope bones of MMD characters at their bind length (MmdRopeLength.h): 1 (default) = every CryPhysics rope bone is drawn at\n"
		"its bind length in the direction the rope gives it (in game mode the world steps the ropes without the plugin's\n"
		"post-stabilisation and single frames stretched a segment up to 3.3x); 0 = drawn as physics wrote it (comparison).\n"
		"Takes effect with the next character update.");
	REGISTER_INT("mmd_RopeStretchLog", 0, VF_NULL,
		"1 = every MMD Model logs, once per frame, the largest rope-bone length ratio of the last update: as physics wrote it (raw) and\n"
		"as drawn (shown), and the largest change in metres of a first rope bone's distance from its parent (root) - '[CryMMD] ropestretch' lines (measurements).");
	REGISTER_STRING("mmd_JointLog", "", VF_NULL,
		"File path: every running MMD Model appends, once per update, the shown frame's model-space positions of the joints whose name\n"
		"starts with mmd_JointLogPrefix, and LowerBody with its rotation, as CSV lines (secondary-motion measurements); empty = off.");
	REGISTER_STRING("mmd_JointLogPrefix", "Skirt_", VF_NULL, "Joint name prefix logged by mmd_JointLog.");
	REGISTER_INT("mmd_PerObjectShadow", 1, VF_NULL,
		"No self shadow on MMD characters: give an MMD character its own sun shadow map\n"
		"(engine per-object shadow) so it leaves the sun cascades - which is all the MmdFlat shader samples - and cannot shadow\n"
		"itself; its ground shadow comes from that map, and MmdFlat characters read each other's maps (r_ShadowsPerObjectForward 1).\n"
		"0 = never (stock cascades: self shadow, unless MmdFlat's Self Shadow Skip is raised), 1 = (default) models whose\n"
		"materials use MmdFlat, 2 = every MMD model (Illum models keep their self shadow through the screen mask).\n"
		"With 1 / 2 the plugin sets e_ShadowsPerObject from 0 to 1 the first time it is needed (logged) and leaves it alone\n"
		"once anyone else changed it.");
	REGISTER_INT("mmd_PerObjectShadowSize", 1024, VF_NULL,
		"Texture size of an MMD character's own sun shadow map (mmd_PerObjectShadow; rounded down to a power of two, x e_ShadowsPerObjectResolutionScale).\n"
		"default 1024 (was 2048): about 1.6 mm texels on a standing character, which MmdShade's smooth self-shadow field covers\n"
		"out to ~1.1 cm (hair strands merge); at 2048 it reaches only ~6 mm.");
	REGISTER_FLOAT("mmd_PerObjectShadowBoxScale", 1.2f, VF_NULL,
		"Scale of the character's bounding box that its own shadow map covers (>= 1; swinging hair / cape / skirt can leave the box of the bones).");
	REGISTER_FLOAT("mmd_PerObjectShadowBias", 0.001f, VF_NULL,
		"Constant depth bias of the character's own shadow map (the stock 'Per Entity Shadows' default).");
	REGISTER_FLOAT("mmd_PerObjectShadowSlopeBias", 0.01f, VF_NULL,
		"Slope depth bias of the character's own shadow map (the stock 'Per Entity Shadows' default).");
	return true;
}

void CCryMMDPlugin::OnSystemEvent(ESystemEvent event, UINT_PTR wparam, UINT_PTR lparam)
{
	switch (event)
	{
	case ESYSTEM_EVENT_REGISTER_SCHEMATYC_ENV:
		// the MMD Model component (CRY_STATIC_AUTO_REGISTER_FUNCTION in MmdModelComponent.cpp)
		if (gEnv->pSchematyc)
			gEnv->pSchematyc->GetEnvRegistry().RegisterPackage(
				stl::make_unique<Schematyc::CEnvPackage>(
					CCryMMDPlugin::GetCID(), "CryMMDComponents", "CryMMD", "MMD Model component",
					[](Schematyc::IEnvRegistrar& registrar) { Detail::CStaticAutoRegistrar<Schematyc::IEnvRegistrar&>::InvokeStaticCallbacks(registrar); }));
		break;
	case ESYSTEM_EVENT_LEVEL_GAMEPLAY_START:
	case ESYSTEM_EVENT_LEVEL_LOAD_END:
		m_levelReady = true;
		break;
	case ESYSTEM_EVENT_LEVEL_UNLOAD:
	case ESYSTEM_EVENT_LEVEL_LOAD_START:
		CMmdRecorder::Get().Cancel("the level is unloaded");
		m_levelReady = false;
		break;
	case ESYSTEM_EVENT_FULL_SHUTDOWN:
	case ESYSTEM_EVENT_FAST_SHUTDOWN:
		CMmdMusicPlayer::ShutdownEngine();   // the music's XAudio2 engine (kept while a voice is alive)
		break;
	default:
		break;
	}
}

// ---------------------------------------------------------------------------------------------
// ICryMMDPlugin (EditorMMD: the MMD Model object class, motion drops, re-import)

IEntityComponent* CCryMMDPlugin::AddModelComponent(IEntity& entity, const char* cdf, const char* motion, bool playing)
{
	CMmdModelComponent* p = entity.GetOrCreateComponent<CMmdModelComponent>();
	if (!p)
		return nullptr;
	p->GetComponentFlags().Add(EEntityComponentFlags::UserAdded);
	p->Configure(cdf, motion, playing);
	return p;
}

bool CCryMMDPlugin::SetModelMotion(IEntity& entity, const char* motion, bool play)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	p->SetMotion(motion, play);
	return true;
}

const char* CCryMMDPlugin::GetModelFile(IEntity& entity)
{
	const CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	return p ? p->ModelProperty() : "";
}

int CCryMMDPlugin::ReloadModel(const char* cdf)
{
	int n = 0;
	for (CMmdModelComponent* p : CMmdModelComponent::Instances())
		if (cdf && !stricmp(p->ModelProperty(), cdf))
		{
			p->ReloadFromDisk();
			++n;
		}
	return n;
}

bool CCryMMDPlugin::GetModelState(IEntity& entity, SMmdModelState& out)
{
	const CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
	{
		out = SMmdModelState();
		return false;
	}
	p->FillState(out);
	return true;
}

bool CCryMMDPlugin::ModelCommand(IEntity& entity, EMmdModelCommand command, float value, unsigned groups)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	if (CMmdModelComponent::IsGroupTransport(command))
		p->GroupCommand(command, value);   // every member of its group (the model alone without one)
	else
		p->Command(command, value, groups);
	return true;
}

bool CCryMMDPlugin::SetModelGroup(IEntity& entity, const char* group)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	p->SetGroup(group);
	return true;
}

int CCryMMDPlugin::GetModelParts(IEntity& entity, SMmdPart* out, int maxCount)
{
	const CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return 0;
	const auto& parts = p->Parts().Parts();
	for (int i = 0; out && i < maxCount && i < int(parts.size()); ++i)
	{
		const CMmdParts::SPart& s = parts[size_t(i)];
		out[i] = SMmdPart();
		out[i].kind = int(s.kind);
		out[i].off = s.off;
		cry_strcpy(out[i].key, s.key.c_str());
		cry_strcpy(out[i].label, s.label.c_str());
	}
	return int(parts.size());
}

bool CCryMMDPlugin::SetModelPart(IEntity& entity, const char* key, bool off)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	string msg;
	return p && key && p->SetPartOff(key, off, msg);
}

bool CCryMMDPlugin::DrapeCommand(IEntity& entity, EMmdDrapeCommand command, const SMmdDrapeSettings* settings)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	return p && p->DrapeCommand(command, settings);
}

bool CCryMMDPlugin::GetDrapeState(IEntity& entity, SMmdDrapeState& out)
{
	const CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	out = SMmdDrapeState();
	if (!p)
		return false;
	p->FillDrapeState(out);
	return true;
}

int CCryMMDPlugin::SetMaterialParams(const char* mtl, const SMmdMaterialParam* params, int count)
{
	if (!mtl || !*mtl || !params || count <= 0 || !gEnv->p3DEngine)
		return 0;
	// the engine material of that name (what a new load gets), then every MMD Model showing the .mtl: its skins' own materials,
	// their clones and hulls
	IMaterial*              pMtl = gEnv->p3DEngine->GetMaterialManager()->FindMaterial(mtl);
	std::vector<IMaterial*> done;
	int                     written = 0;
	if (pMtl)
	{
		for (int i = 0; i < pMtl->GetSubMtlCount(); ++i)
			written += WriteShaderParams(pMtl->GetSubMtl(i), params, count, i);
		done.push_back(pMtl);
	}
	for (CMmdModelComponent* p : CMmdModelComponent::Instances())
		p->OnMaterialParams(mtl, params, count, done);
	return written;
}

void CCryMMDPlugin::GetToonKeyOverrides(char* out, int outSize)
{
	if (!out || outSize <= 0)
		return;
	out[0] = 0;
	std::vector<CMmdToonLightComponent*> keys;
	for (CMmdToonLightComponent* p : CMmdToonLightComponent::All())
		if (p->IsActive() && p->m_type == EMmdToonLightType::Key && p->GetEntity())
			keys.push_back(p);
	if (keys.empty())
		return;
	// the one SubmitAll uses: the first enabled key by entity name (case-insensitive)
	std::sort(keys.begin(), keys.end(), [](const CMmdToonLightComponent* a, const CMmdToonLightComponent* b) {
		const int c = stricmp(a->GetEntity()->GetName(), b->GetEntity()->GetName());
		return c != 0 ? c < 0 : a->GetEntityId() < b->GetEntityId();
	});
	const SMmdToonKeyParams& k = keys.front()->m_key;
	string list;
	auto add = [&list](const char* label, float v) { list += string().Format("%s%s %.3g", list.empty() ? "" : ", ", label, v); };
	if (k.bShadeStrength)
		add("Shade Strength", (float)k.shadeStrength);
	if (k.bStatDepth)
		add("Stat Depth", (float)k.statDepth);
	if (k.bStatSaturation)
		add("Stat Saturation", (float)k.statSaturation);
	if (k.bStatHue)
		add("Stat Hue", (float)k.statHue);
	if (k.bShadeMode)
		list += string().Format("%sShade Mode %s", list.empty() ? "" : ", ", k.shadeMode == EMmdToonShadeMode::Natural ? "Natural" : "Toon");
	if (!list.empty())
		cry_strcpy(out, outSize, string().Format("%s: %s", keys.front()->GetEntity()->GetName(), list.c_str()).c_str());
}

int CCryMMDPlugin::ListModelEntities(EntityId* out, int maxCount)
{
	int n = 0;
	for (CMmdModelComponent* p : CMmdModelComponent::Instances())
	{
		if (out && n < maxCount)
			out[n] = p->GetEntityId();
		++n;
	}
	return n;
}

bool CCryMMDPlugin::SetModelCamera(IEntity& entity, const char* mmdcam)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	p->SetCameraMotion(mmdcam);
	return true;
}

bool CCryMMDPlugin::SetModelLight(IEntity& entity, const char* mmdlight)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	p->SetLightMotion(mmdlight);
	return true;
}

bool CCryMMDPlugin::SetModelMusic(IEntity& entity, const char* music, bool useSuggestedOffset)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	p->SetMusic(music, useSuggestedOffset);
	return true;
}

bool CCryMMDPlugin::ProbeMusic(const char* absPath, SMmdMusicProbe& out)
{
	out = SMmdMusicProbe();
	SMmdPcm     pcm;
	std::string err;
	out.ok = MmdDecodeAudio(absPath, pcm, err);
	out.sampleRate = pcm.sampleRate;
	out.channels = pcm.channels;
	out.seconds = (float)PcmSeconds(pcm);
	cry_strcpy(out.format, pcm.format.c_str());
	cry_strcpy(out.error, err.c_str());
	return out.ok;
}

void CCryMMDPlugin::Enqueue(std::unique_ptr<CJob> job)
{
	if (job)
		m_jobs.push_back(std::move(job));
}

//! ca_VClothMode is one cvar for every character. For MMD Model components: 0 in a frame with a zero game frame time
//! (VCloth divides by the previous substep), 2 (forced skinning) in the render of a reset's new pose or
//! while a model's secondary motion is off, else the value it had. mmd_phys / mmd_shots jobs manage it themselves.
void CCryMMDPlugin::UpdateVClothGuard()
{
	if (!m_jobs.empty() && m_jobs.front()->ManagesVClothMode())
		return;
	bool anyCloth = false, force = false;
	for (CMmdModelComponent* p : CMmdModelComponent::Instances())
		if (p->HasCloth())
		{
			anyCloth = true;
			force |= p->WantsClothForcedSkinning();
		}
	const bool zero = gEnv->pTimer->GetFrameTime(ITimer::ETIMER_GAME) < 1e-4f;
	const int  desired = !anyCloth ? -1 : zero ? 0 : force ? 2 : -1;
	ICVar*     pVar = gEnv->pConsole->GetCVar("ca_VClothMode");
	if (!pVar)
		return;
	if (desired >= 0)
	{
		if (m_vclothSaved < 0)
			m_vclothSaved = pVar->GetIVal();
		if (pVar->GetIVal() != desired)
			pVar->Set(desired);
	}
	else
		RestoreVClothMode();
}

void CCryMMDPlugin::RestoreVClothMode()
{
	if (m_vclothSaved < 0 || !gEnv || !gEnv->pConsole)
		return;
	if (ICVar* pVar = gEnv->pConsole->GetCVar("ca_VClothMode"))
		pVar->Set(m_vclothSaved);
	m_vclothSaved = -1;
}

void CCryMMDPlugin::UpdateBeforeSystem()
{
	// the recorder reads the frame drawn last before the models move on
	CMmdRecorder::Get().Tick();
	// before ICharacterManager::Update starts this frame's character updates: MMD Models with two updates per frame seek here
	CMmdModelComponent::BeforeSystemAll();
}

void CCryMMDPlugin::MainUpdate(float frameTime)
{
	UpdateVClothGuard();
	if (!m_jobs.empty())
	{
		if (m_jobs.front()->Update(frameTime))
		{
			CryLogAlways("[CryMMD] job '%s' finished", m_jobs.front()->Name());
			m_jobs.pop_front();
		}
		return;
	}

	if (m_quitRequested && !m_quitIssued && !CMmdRecorder::Get().Active())
	{
		// A few frames of grace so the last screenshot/log line is flushed.
		if (++m_quitDelayFrames > 5)
		{
			m_quitIssued = true;
			CryLogAlways("[CryMMD] all jobs done, quitting");
			gEnv->pConsole->ExecuteString("quit", false, true);
		}
	}
}

void CCryMMDPlugin::UpdateBeforeFinalizeCamera()
{
	// game mode / launcher: an MMD Model looking through its camera owns the view (a job's own camera, below, wins over it)
	CMmdModelComponent::FinalizeCameraAll();
	if (!m_jobs.empty())
		m_jobs.front()->UpdateCamera();
}

void CCryMMDPlugin::UpdateBeforeRender()
{
	// after SyncAllAnimations (game / launcher) or the editor's system update: the pose of this frame is final
	CMmdModelComponent::ApplyAttachmentsAll();
	// the light motion's sun for this frame (after the time of day's own update, before the 3D engine renders)
	CMmdModelComponent::ApplyLightAll();
	// the MMD Toon Lights of this frame (camera final) for MmdShade
	CMmdToonLightComponent::SubmitAll();
}

bool CCryMMDPlugin::SetModelAttach(IEntity& entity, const char* target, const char* bone, const float* offset6, bool keepPlacement, char* message, int messageSize)
{
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	string msg = p ? "" : "the entity has no MMD Model";
	const bool ok = p && p->SetAttach(target, bone, offset6, keepPlacement, msg);
	if (message && messageSize > 0)
		cry_strcpy(message, messageSize, msg.c_str());
	if (p)
		CryLogAlways("[CryMMD] model %s: %s", entity.GetName(), msg.c_str());
	return ok;
}

bool CCryMMDPlugin::GetModelAttach(IEntity& entity, SMmdAttachState& out)
{
	out = SMmdAttachState();
	CMmdModelComponent* p = entity.GetComponent<CMmdModelComponent>();
	if (!p)
		return false;
	const SMmdAttachParams& a = p->AttachParams();
	out.attached = a.target.c_str()[0] != 0;
	out.following = p->AttachFollowing();
	out.staticMesh = p->IsStaticMesh();
	for (int i = 0; i < 3; ++i)
	{
		out.position[i] = a.position[i];
		out.rotation[i] = a.rotation[i];
	}
	cry_strcpy(out.target, a.target.c_str());
	cry_strcpy(out.bone, a.bone.c_str());
	cry_strcpy(out.message, p->AttachMessage().c_str());
	return true;
}

bool CCryMMDPlugin::StartRecord(const SMmdRecordSettings& settings, char* message, int messageSize)
{
	std::string msg;
	const bool  ok = CMmdRecorder::Get().Start(settings, msg);
	if (message && messageSize > 0)
		cry_strcpy(message, messageSize, msg.c_str());
	if (!ok)
		CryLogAlways("[CryMMD] record: not started: %s", msg.c_str());
	return ok;
}

void CCryMMDPlugin::CancelRecord()
{
	CMmdRecorder::Get().Cancel("cancelled by the user");
}

void CCryMMDPlugin::GetRecordState(SMmdRecordState& out)
{
	CMmdRecorder::Get().Fill(out);
}

void CCryMMDPlugin::SetRecordHost(IMmdRecordHost* pHost)
{
	CMmdRecorder::Get().SetHost(pHost);
}

CRYREGISTER_SINGLETON_CLASS(CCryMMDPlugin)

} // namespace CryMMD
