// mmdconv - headless MikuMikuDance converter for CRYENGINE 5.7.
//
//   mmdconv model  <in.pmx|in.pmd> --out <dir> [--name <ascii>] [--scale 0.08] [--asset-dir <game/relative/dir>]
//                  [--report <json>] [--flip-v] [--no-textures] [--textures bc7|bgra8] [--texture-threads <n>] [--ndjson]
//                  [--shader illum|mmdflat|mmdshade] [--reuse-textures <dir>] [--materials-only] [--drape-capture <capture.json>]
//                  [--timings] [--texture-cache <dir>] [--texture-streaming on|off] [--kind character|prop|stage]
//   mmdconv motion <in.vmd> --model <dir-or-.mmd.json> [--out <dir>] [--name <ascii>] [--report <json>]
//                  [--loop] [--no-hold] [--no-register] [--dump-pose <file>] [--dump-frames <first>:<last>[:<step>]] [--ndjson]
//   mmdconv camera <in.vmd> --model <dir-or-.mmd.json> --out <dir> [--name <ascii>] [--report <json>] [--ndjson]
//   mmdconv light  <in.vmd> --out <dir> [--model <dir-or-.mmd.json> | --asset-dir <game/dir>] [--name <ascii>] [--report <json>] [--ndjson]
//   mmdconv info   <in.pmx|in.pmd> (counts, assetName, bboxMin / bboxMax of the rest pose in PMX units)
//   mmdconv info   <in.vmd>        (kind, key counts per section, last frames, the light keys)
//
// Exit codes: 0 ok, 1 conversion failed, 2 bad command line, 4 written but with error diagnostics
// (for example a missing texture).
#include "MmdCore/Converter.h"
#include "MmdCore/FileIo.h"
#include "MmdCore/ImportRules.h"
#include "MmdCore/Json.h"
#include "MmdCore/ModelKind.h"
#include "MmdCore/MotionConverter.h"
#include "MmdCore/Pmx.h"
#include "MmdCore/Vmd.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
	#include <fcntl.h>
	#include <io.h>
	#define WIN32_LEAN_AND_MEAN
	#define NOMINMAX
	#include <windows.h>
#endif

namespace
{

void PrintUtf8(FILE* f, const std::string& s)
{
	std::fwrite(s.data(), 1, s.size(), f);
	std::fflush(f);
}

class CliListener : public mmd::IConvertListener
{
public:
	explicit CliListener(bool ndjson) : m_ndjson(ndjson) {}

	void OnProgress(const char* stage, std::size_t done, std::size_t total) override
	{
		if (!m_ndjson)
			return;
		mmd::JsonWriter j(false);
		j.BeginObject().Key("t").String("progress").Key("stage").String(stage).Key("done").UInt(done).Key("of").UInt(total).EndObject();
		PrintUtf8(stdout, j.Str() + "\n");
	}
	void OnDiagnostic(const mmd::Diagnostic& d) override
	{
		if (m_ndjson)
		{
			mmd::JsonWriter j(false);
			j.BeginObject().Key("t").String("diag").Key("level").String(mmd::SeverityName(d.severity)).Key("code").String(d.code).Key("msg").String(d.message);
			if (!d.where.empty())
				j.Key("where").String(d.where);
			j.EndObject();
			PrintUtf8(stdout, j.Str() + "\n");
		}
		else if (d.severity != mmd::Severity::Info || d.code == "MMD-TIME")
		{
			PrintUtf8(stderr, std::string(mmd::SeverityName(d.severity)) + " " + d.code + ": " + d.message + (d.where.empty() ? "" : " [" + d.where + "]") + "\n");
		}
	}

private:
	bool m_ndjson;
};

int Usage(const char* msg)
{
	if (msg)
		PrintUtf8(stderr, std::string("mmdconv: ") + msg + "\n");
	PrintUtf8(stderr,
	          "usage:\n"
	          "  mmdconv model <in.pmx | in.pmd> --out <dir> [--name <ascii>] [--scale 0.08] [--asset-dir <game/relative/dir>]\n"
	          "                [--report <json>] [--flip-v] [--no-textures] [--textures bc7|bgra8] [--texture-threads <n>] [--ndjson]\n"
	          "                [--shader illum|mmdflat|mmdshade] [--reuse-textures <dir>] [--materials-only] [--drape-capture <capture.json>]\n"
	          "                [--timings] [--texture-cache <dir>] [--texture-streaming on|off] [--kind character|prop|stage]\n"
	          "                (--textures: bc7 = default, block compressed; bgra8 = uncompressed)\n"
	          "                (--shader: illum = default; mmdflat = MmdFlat materials with the PMX edge as outline parameters;\n"
	          "                 mmdshade = the same with the shaded MmdShade shader)\n"
	          "                (--reuse-textures: folder of an earlier conversion of this model; a texture whose source and settings\n"
	          "                 are unchanged is copied from there instead of encoded again; may be the --out folder)\n"
	          "                (--materials-only: write only <name>.mtl into --out, as this conversion would; the old one is kept as .mtl.bak)\n"
	          "                (--drape-capture: turn a drape capture of the MMD Tool into <name>.drape.json in --out; nothing else is written)\n"
	          "                (--texture-streaming: on = default, BC7 files stream by distance as RC's assets; off = every mip resident)\n"
	          "                (--timings: wall time per phase as MMD-TIME diagnostics; not written into the report)\n"
	          "                (--texture-cache: folder of encoded textures shared by all conversions; a texture encoded once with the\n"
	          "                 same source and settings is linked or copied from there; least recently used entries beyond 8 GB are removed)\n"
	          "                (--kind: character / prop = an MMD Model (.cdf; a prop is attached to a character's bone in the editor);\n"
	          "                 stage = one static mesh <name>.cgf, no bones, physics or morphs; mmdconv info suggests one)\n"
	          "  mmdconv motion <in.vmd> --model <dir-or-.mmd.json> [--out <dir>] [--name <ascii>] [--report <json>]\n"
	          "                [--loop] [--no-hold] [--no-register] [--dump-pose <file>] [--dump-frames <first>:<last>[:<step>]] [--ndjson]\n"
	          "  mmdconv camera <in.vmd> --model <dir-or-.mmd.json> --out <dir> [--name <ascii>] [--report <json>] [--ndjson]\n"
	          "  mmdconv light  <in.vmd> --out <dir> [--model <dir-or-.mmd.json> | --asset-dir <game/dir>] [--name <ascii>] [--report <json>] [--ndjson]\n"
	          "                (the light keys of any VMD -> <name>.mmdlight: colour and direction, linear between keys)\n"
	          "  mmdconv info  <in.pmx | in.pmd | in.vmd>\n");
	return 2;
}

//! `info` on a VMD - what the importer would make of it, the key counts and the light keys.
int RunInfoVmd(const std::string& path)
{
	auto bytes = mmd::ReadFileBytes(path);
	if (!bytes)
	{
		PrintUtf8(stderr, "error " + bytes.GetError().code + ": " + bytes.GetError().message + "\n");
		return 1;
	}
	const mmd::VmdClass c = mmd::ClassifyVmd(bytes.Value().data(), bytes.Value().size());
	mmd::CollectingListener l;
	auto                    m = mmd::ParseVmd(bytes.Value().data(), bytes.Value().size(), &l);
	if (!m)
	{
		PrintUtf8(stderr, "error " + m.GetError().code + ": " + m.GetError().message + "\n");
		return 1;
	}
	const mmd::VmdMotion& v = m.Value();
	mmd::JsonWriter       j;
	j.BeginObject();
	j.Key("header").String(v.header);
	j.Key("modelName").String(v.modelName);
	j.Key("kind").String(mmd::VmdKindName(c.kind));
	j.Key("boneKeys").UInt(v.bones.size());
	j.Key("morphKeys").UInt(v.morphs.size());
	j.Key("cameraKeys").UInt(v.cameras.size());
	j.Key("lightKeys").UInt(v.lights.size());
	j.Key("selfShadowKeys").UInt(v.shadows.size());
	j.Key("showIkKeys").UInt(v.showIk.size());
	j.Key("lastFrameBody").UInt(v.LastFrameBody());
	j.Key("lastFrameAll").UInt(v.LastFrameAll());
	std::uint32_t lastLight = 0;
	for (const mmd::VmdLightKey& k : v.lights)
		lastLight = k.frame > lastLight ? k.frame : lastLight;
	j.Key("lastFrameLight").UInt(lastLight);
	j.Key("lights").BeginArray();
	for (const mmd::VmdLightKey& k : v.lights)
	{
		j.BeginObject();
		j.Key("frame").UInt(k.frame);
		{ const float a[3] = { k.color.x, k.color.y, k.color.z }; j.Key("color").Vec(a, 3); }
		{ const float a[3] = { k.direction.x, k.direction.y, k.direction.z }; j.Key("direction").Vec(a, 3); }
		j.EndObject();
	}
	j.EndArray();
	j.EndObject();
	PrintUtf8(stdout, j.Str() + "\n");
	return 0;
}

int RunInfo(const std::string& path)
{
	{
		std::string ext = path.size() >= 4 ? path.substr(path.size() - 4) : std::string();
		for (char& ch : ext)
			ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
		if (ext == ".vmd")
			return RunInfoVmd(path);
	}
	mmd::CollectingListener l;
	auto                    m = mmd::LoadPmxFile(path, &l);
	if (!m)
	{
		PrintUtf8(stderr, "error " + m.GetError().code + ": " + m.GetError().message + "\n");
		return 1;
	}
	const mmd::PmxModel& p = m.Value();
	mmd::JsonWriter      j;
	j.BeginObject();
	j.Key("version").Float(p.header.version);
	if (p.header.pmd)
		j.Key("format").String("pmd");
	j.Key("name").String(p.name);
	j.Key("nameEn").String(p.nameEn);
	j.Key("assetName").String(mmd::DefaultAssetName(path, p));
	j.Key("vertices").UInt(p.vertices.size());
	// bounding box of the rest pose in PMX units (the editor's import dialog shows the height at the chosen scale)
	float lo[3] = { 0, 0, 0 }, hi[3] = { 0, 0, 0 };
	for (std::size_t i = 0; i < p.vertices.size(); ++i)
	{
		const float v[3] = { p.vertices[i].position.x, p.vertices[i].position.y, p.vertices[i].position.z };
		for (int a = 0; a < 3; ++a)
		{
			lo[a] = i ? (v[a] < lo[a] ? v[a] : lo[a]) : v[a];
			hi[a] = i ? (v[a] > hi[a] ? v[a] : hi[a]) : v[a];
		}
	}
	j.Key("bboxMin").Vec(lo, 3);
	j.Key("bboxMax").Vec(hi, 3);
	j.Key("triangles").UInt(p.indices.size() / 3);
	j.Key("textures").UInt(p.textures.size());
	j.Key("materials").UInt(p.materials.size());
	j.Key("bones").UInt(p.bones.size());
	j.Key("morphs").UInt(p.morphs.size());
	j.Key("displayFrames").UInt(p.displayFrames.size());
	j.Key("rigidBodies").UInt(p.rigidBodies.size());
	j.Key("joints").UInt(p.joints.size());
	j.Key("softBodies").UInt(p.softBodies.size());
	{
		// character / prop / stage at the default scale (the dialog re-evaluates the size at its own scale)
		std::vector<std::string> names;
		for (const mmd::PmxBone& b : p.bones)
			names.push_back(b.name);
		const mmd::ModelKindGuess g = mmd::GuessModelKind(names, lo, hi, 0.08f);
		j.Key("kind").String(mmd::ModelKindName(g.kind));
		j.Key("kindReason").String(g.reason);
		j.Key("humanoidBones").Int(g.humanoidBones);
	}
	j.EndObject();
	PrintUtf8(stdout, j.Str() + "\n");
	return 0;
}

void PrintResult(bool ndjson, bool ok, bool hasErrors, const std::vector<mmd::OutputFile>& files)
{
	if (ndjson)
	{
		mmd::JsonWriter j(false);
		j.BeginObject().Key("t").String("result").Key("ok").Bool(ok).Key("errors").Bool(hasErrors).Key("files").BeginArray();
		for (const auto& f : files)
			j.BeginObject().Key("path").String(f.path).Key("type").String(f.assetType).EndObject();
		j.EndArray().EndObject();
		PrintUtf8(stdout, j.Str() + "\n");
	}
	else if (ok)
	{
		for (const auto& f : files)
			PrintUtf8(stdout, f.path + (f.assetType.empty() ? "" : "  (" + f.assetType + ")") + "\n");
	}
}

bool ParseInt(const std::string& s, int& out)
{
	char*      end = nullptr;
	const long v = std::strtol(s.c_str(), &end, 10);
	if (s.empty() || !end || *end != 0)
		return false;
	out = static_cast<int>(v);
	return true;
}

int RunMotion(const std::vector<std::string>& args)
{
	mmd::MotionOptions opt;
	opt.inputVmd = args[1];
	bool ndjson = false;
	for (std::size_t i = 2; i < args.size(); ++i)
	{
		const std::string& a = args[i];
		auto next = [&](std::string& dst) {
			if (i + 1 >= args.size())
				return false;
			dst = args[++i];
			return true;
		};
		std::string v;
		if (a == "--model") { if (!next(opt.model)) return Usage("--model needs a value"); }
		else if (a == "--out") { if (!next(opt.outputDir)) return Usage("--out needs a value"); }
		else if (a == "--name") { if (!next(opt.name)) return Usage("--name needs a value"); }
		else if (a == "--report") { if (!next(opt.reportPath)) return Usage("--report needs a value"); }
		else if (a == "--dump-pose") { if (!next(opt.dumpPosePath)) return Usage("--dump-pose needs a value"); }
		else if (a == "--dump-frames")
		{
			if (!next(v))
				return Usage("--dump-frames needs a value");
			std::vector<std::string> parts;
			std::size_t              o = 0;
			for (;;)
			{
				const std::size_t c = v.find(':', o);
				parts.push_back(v.substr(o, c == std::string::npos ? std::string::npos : c - o));
				if (c == std::string::npos)
					break;
				o = c + 1;
			}
			if (parts.size() < 2 || parts.size() > 3 || !ParseInt(parts[0], opt.dumpFirst) || !ParseInt(parts[1], opt.dumpLast) ||
			    (parts.size() == 3 && !ParseInt(parts[2], opt.dumpStep)) || opt.dumpFirst < 0 || opt.dumpStep < 1)
				return Usage("--dump-frames expects <first>:<last>[:<step>] (last -1 = end)");
		}
		else if (a == "--loop") opt.loop = true;
		else if (a == "--no-hold") opt.holdLastFrame = false;
		else if (a == "--no-register") opt.registerInChrparams = false;
		else if (a == "--ndjson") ndjson = true;
		else return Usage(("unknown option " + a).c_str());
	}
	if (opt.model.empty())
		return Usage("--model is required");
	if (opt.outputDir.empty() && opt.dumpPosePath.empty())
		return Usage("--out or --dump-pose is required");
	CliListener             listener(ndjson);
	const mmd::MotionResult r = mmd::ConvertMotion(opt, listener);
	PrintResult(ndjson, r.ok, r.hasErrors, r.files);
	if (!r.ok)
		return 1;
	return r.hasErrors ? 4 : 0;
}

int RunCamera(const std::vector<std::string>& args)
{
	mmd::CameraOptions opt;
	opt.inputVmd = args[1];
	bool ndjson = false;
	for (std::size_t i = 2; i < args.size(); ++i)
	{
		const std::string& a = args[i];
		auto next = [&](std::string& dst) {
			if (i + 1 >= args.size())
				return false;
			dst = args[++i];
			return true;
		};
		if (a == "--model") { if (!next(opt.model)) return Usage("--model needs a value"); }
		else if (a == "--out") { if (!next(opt.outputDir)) return Usage("--out needs a value"); }
		else if (a == "--name") { if (!next(opt.name)) return Usage("--name needs a value"); }
		else if (a == "--report") { if (!next(opt.reportPath)) return Usage("--report needs a value"); }
		else if (a == "--ndjson") ndjson = true;
		else return Usage(("unknown option " + a).c_str());
	}
	if (opt.model.empty())
		return Usage("--model is required");
	if (opt.outputDir.empty())
		return Usage("--out is required");
	CliListener             listener(ndjson);
	const mmd::CameraResult r = mmd::ConvertCamera(opt, listener);
	PrintResult(ndjson, r.ok, r.hasErrors, r.files);
	if (!r.ok)
		return 1;
	return r.hasErrors ? 4 : 0;
}

int RunLight(const std::vector<std::string>& args)
{
	mmd::LightOptions opt;
	opt.inputVmd = args[1];
	bool ndjson = false;
	for (std::size_t i = 2; i < args.size(); ++i)
	{
		const std::string& a = args[i];
		auto next = [&](std::string& dst) {
			if (i + 1 >= args.size())
				return false;
			dst = args[++i];
			return true;
		};
		if (a == "--model") { if (!next(opt.model)) return Usage("--model needs a value"); }
		else if (a == "--asset-dir") { if (!next(opt.assetDir)) return Usage("--asset-dir needs a value"); }
		else if (a == "--out") { if (!next(opt.outputDir)) return Usage("--out needs a value"); }
		else if (a == "--name") { if (!next(opt.name)) return Usage("--name needs a value"); }
		else if (a == "--report") { if (!next(opt.reportPath)) return Usage("--report needs a value"); }
		else if (a == "--ndjson") ndjson = true;
		else return Usage(("unknown option " + a).c_str());
	}
	if (opt.outputDir.empty())
		return Usage("--out is required");
	CliListener            listener(ndjson);
	const mmd::LightResult r = mmd::ConvertLight(opt, listener);
	PrintResult(ndjson, r.ok, r.hasErrors, r.files);
	if (!r.ok)
		return 1;
	return r.hasErrors ? 4 : 0;
}

int Run(const std::vector<std::string>& args)
{
	if (args.size() < 2)
		return Usage(nullptr);
	if (args[0] == "info")
		return RunInfo(args[1]);
	if (args[0] == "motion")
		return RunMotion(args);
	if (args[0] == "camera")
		return RunCamera(args);
	if (args[0] == "light")
		return RunLight(args);
	if (args[0] != "model")
		return Usage("unknown command");

	mmd::ConvertOptions opt;
	opt.inputPmx = args[1];
	bool ndjson = false;
	for (std::size_t i = 2; i < args.size(); ++i)
	{
		const std::string& a = args[i];
		auto next = [&](std::string& dst) {
			if (i + 1 >= args.size())
				return false;
			dst = args[++i];
			return true;
		};
		std::string v;
		if (a == "--out") { if (!next(opt.outputDir)) return Usage("--out needs a value"); }
		else if (a == "--name") { if (!next(opt.assetName)) return Usage("--name needs a value"); }
		else if (a == "--asset-dir") { if (!next(opt.assetDir)) return Usage("--asset-dir needs a value"); }
		else if (a == "--report") { if (!next(opt.reportPath)) return Usage("--report needs a value"); }
		else if (a == "--scale")
		{
			if (!next(v))
				return Usage("--scale needs a value");
			char*        end = nullptr;
			const double s = std::strtod(v.c_str(), &end);
			if (!end || *end != 0 || !(s > 0.0))
				return Usage("--scale must be a positive number");
			opt.scale = static_cast<float>(s);
		}
		else if (a == "--flip-v") opt.flipV = true;
		else if (a == "--no-textures") opt.writeTextures = false;
		else if (a == "--textures")
		{
			if (!next(v))
				return Usage("--textures needs a value (bc7 or bgra8)");
			if (v == "bc7")
				opt.textureFormat = mmd::TextureFormat::Bc7;
			else if (v == "bgra8")
				opt.textureFormat = mmd::TextureFormat::Bgra8;
			else
				return Usage("--textures must be bc7 or bgra8");
		}
		else if (a == "--shader")
		{
			if (!next(v))
				return Usage("--shader needs a value (illum, mmdflat or mmdshade)");
			if (v == "illum")
				opt.mmdFlat = opt.mmdShade = false;
			else if (v == "mmdflat")
			{
				opt.mmdFlat = true;
				opt.mmdShade = false;
			}
			else if (v == "mmdshade")
				opt.mmdFlat = opt.mmdShade = true;
			else
				return Usage("--shader must be illum, mmdflat or mmdshade");
		}
		else if (a == "--texture-threads")
		{
			if (!next(v))
				return Usage("--texture-threads needs a value");
			char*      end = nullptr;
			const long n = std::strtol(v.c_str(), &end, 10);
			if (!end || *end != 0 || n < 0 || n > 64)
				return Usage("--texture-threads must be 0 (one per hardware thread) .. 64");
			opt.textureThreads = static_cast<int>(n);
		}
		else if (a == "--reuse-textures") { if (!next(opt.reuseTexturesDir)) return Usage("--reuse-textures needs a value"); }
		else if (a == "--materials-only") opt.materialsOnly = true;
		else if (a == "--drape-capture") { if (!next(opt.drapeCapture)) return Usage("--drape-capture needs a value"); }
		else if (a == "--timings") opt.timings = true;
		else if (a == "--texture-streaming")
		{
			if (!next(v) || (v != "on" && v != "off"))
				return Usage("--texture-streaming must be on or off");
			opt.streamTextures = v == "on";
		}
		else if (a == "--texture-cache") { if (!next(opt.textureCacheDir)) return Usage("--texture-cache needs a value"); }
		else if (a == "--kind")
		{
			mmd::ModelKind k;
			if (!next(v) || !mmd::ParseModelKind(v, k))
				return Usage("--kind must be character, prop or stage");
			opt.stage = k == mmd::ModelKind::Stage;   // a prop converts exactly like a character (it is an MMD Model too)
		}
		else if (a == "--ndjson") ndjson = true;
		else return Usage(("unknown option " + a).c_str());
	}
	if (opt.outputDir.empty())
		return Usage("--out is required");

	CliListener              listener(ndjson);
	const mmd::ConvertResult r = mmd::ConvertModel(opt, listener);
	if (ndjson)
	{
		mmd::JsonWriter j(false);
		j.BeginObject().Key("t").String("result").Key("ok").Bool(r.ok).Key("errors").Bool(r.hasErrors).Key("files").BeginArray();
		for (const auto& f : r.files)
			j.BeginObject().Key("path").String(f.path).Key("type").String(f.assetType).EndObject();
		j.EndArray().EndObject();
		PrintUtf8(stdout, j.Str() + "\n");
	}
	else if (r.ok)
	{
		for (const auto& f : r.files)
			PrintUtf8(stdout, f.path + (f.assetType.empty() ? "" : "  (" + f.assetType + ")") + "\n");
	}
	if (!r.ok)
		return 1;
	return r.hasErrors ? 4 : 0;
}

} // namespace

#if defined(_WIN32)
//! a console-less child (Sandbox's import, the runtime's Rebuild Physics) is a candidate for Windows' power throttling
//! (EcoQoS: efficiency cores at low clock), which made the BC7 encoding about 3x slower (437 s vs 130 s; 62 s vs
//! 21 s from a background shell). The converter opts itself out, so every caller gets full speed (documented: ControlMask
//! EXECUTION_SPEED, StateMask 0 = never throttled; looked up at run time, absent before Windows 8).
void OptOutOfPowerThrottling()
{
	typedef BOOL(WINAPI * TSetProcessInformation)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
	const auto pSet = reinterpret_cast<TSetProcessInformation>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation"));
	if (!pSet)
		return;
	PROCESS_POWER_THROTTLING_STATE state = {};
	state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
	state.StateMask = 0;
	pSet(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}

int wmain(int argc, wchar_t** argv)
{
	OptOutOfPowerThrottling();
	std::vector<std::string> args;
	for (int i = 1; i < argc; ++i)
		args.push_back(mmd::WideToUtf8(argv[i]));
	return Run(args);
}
#else
int main(int argc, char** argv)
{
	std::vector<std::string> args(argv + 1, argv + argc);
	return Run(args);
}
#endif
