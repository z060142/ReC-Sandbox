#include "StdAfx.h"
#include "MmdRebuild.h"

#include <CryCore/CryCrc32.h>
#include <CryCore/Platform/CryWindows.h>
#include <CryString/CryPath.h>
#include <CryString/StringUtils.h>
#include <CrySystem/File/ICryPak.h>
#include <CrySystem/IProjectManager.h>

#include <cstdio>

namespace CryMMD
{
namespace
{

std::wstring Wide(const std::string& s)
{
	const wstring w = CryStringUtils::UTF8ToWStrSafe(s.c_str());
	return std::wstring(w.c_str());
}

std::string Narrow(const wchar_t* w)
{
	return CryStringUtils::WStrToUTF8(w).c_str();
}

std::string Join(const std::string& a, const std::string& b)
{
	if (a.empty())
		return b;
	return (a.back() == '/' || a.back() == '\\') ? a + b : a + "/" + b;
}

bool ReadAll(const std::string& path, std::string& out)
{
	out.clear();
	FILE* f = _wfopen(Wide(path).c_str(), L"rb");
	if (!f)
		return false;
	char buf[65536];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
		out.append(buf, n);
	fclose(f);
	return true;
}

//! True when both paths name the same file (hard links of one file: the converter links unchanged textures).
bool SameFileObject(const std::string& a, const std::string& b)
{
	auto info = [](const std::string& p, BY_HANDLE_FILE_INFORMATION& i) {
		HANDLE h = CreateFileW(Wide(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE)
			return false;
		const bool ok = GetFileInformationByHandle(h, &i) != 0;
		CloseHandle(h);
		return ok;
	};
	BY_HANDLE_FILE_INFORMATION ia, ib;
	return info(a, ia) && info(b, ib) && ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh &&
	       ia.nFileIndexLow == ib.nFileIndexLow;
}

bool SameBytes(const std::string& a, const std::string& b)
{
	if (SameFileObject(a, b))
		return true;
	WIN32_FILE_ATTRIBUTE_DATA da, db;
	const bool ha = GetFileAttributesExW(Wide(a).c_str(), GetFileExInfoStandard, &da) != 0;
	const bool hb = GetFileAttributesExW(Wide(b).c_str(), GetFileExInfoStandard, &db) != 0;
	if (!ha || !hb)
		return ha == hb;
	if (da.nFileSizeHigh != db.nFileSizeHigh || da.nFileSizeLow != db.nFileSizeLow)
		return false;
	std::string x, y;
	return ReadAll(a, x) && ReadAll(b, y) && x == y;
}

bool CopyOver(const std::string& from, const std::string& to)
{
	// a new file, never written over the old one: the old one may be a hard link of the texture cache or of another folder's file
	// (CopyFileW over an existing file writes into it)
	DeleteFileW(Wide(to).c_str());
	return CopyFileW(Wide(from).c_str(), Wide(to).c_str(), FALSE) != 0;
}

//! the shared texture cache of the converter (mmd_TextureCache, registered by EditorMMD; "%USER%/mmd_texcache" without it,
//! empty = off), as an absolute path; empty when off.
std::string TextureCacheDir()
{
	std::string v = "%USER%/mmd_texcache";
	if (ICVar* pVar = gEnv->pConsole->GetCVar("mmd_TextureCache"))
		v = pVar->GetString() ? pVar->GetString() : "";
	while (!v.empty() && (v.back() == ' ' || v.back() == '/' || v.back() == '\\'))
		v.pop_back();
	if (v.empty() || v == "0")
		return std::string();
	if (v[0] == '%')
	{
		CryPathString abs;
		gEnv->pCryPak->AdjustFileName((v + "/x").c_str(), abs, ICryPak::FLAGS_FOR_WRITING | ICryPak::FLAGS_NO_LOWCASE);
		v = abs.c_str();
		v = v.substr(0, v.find_last_of("/\\"));
		const bool absolute = v.size() > 1 && (v[1] == ':' || v[0] == '/' || v[0] == '\\');
		if (!absolute && gEnv->pSystem->GetIProjectManager())
			v = Join(gEnv->pSystem->GetIProjectManager()->GetCurrentProjectDirectoryAbsolute(), v);
	}
	return v;
}

void MakeDirs(const std::string& path)
{
	std::string cur;
	for (size_t i = 0; i <= path.size(); ++i)
	{
		if (i == path.size() || path[i] == '/' || path[i] == '\\')
		{
			if (!cur.empty() && cur.back() != ':')
				CreateDirectoryW(Wide(cur).c_str(), nullptr);
		}
		if (i < path.size())
			cur += path[i];
	}
}

//! Files (relative, forward slashes) below dir; subfolders only when recursive.
void ListFiles(const std::string& dir, const std::string& rel, bool recursive, std::vector<std::string>& out)
{
	WIN32_FIND_DATAW fd;
	HANDLE           h = FindFirstFileW(Wide(Join(Join(dir, rel), "*")).c_str(), &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		const std::string n = Narrow(fd.cFileName);
		if (n == "." || n == "..")
			continue;
		const std::string r = rel.empty() ? n : rel + "/" + n;
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			if (recursive)
				ListFiles(dir, r, true, out);
		}
		else
			out.push_back(r);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
}

bool EndsWith(const std::string& s, const char* suffix)
{
	const size_t n = strlen(suffix);
	return s.size() >= n && _stricmp(s.c_str() + s.size() - n, suffix) == 0;
}

//! A sidecar with the texture "output" fields emptied (the only place the key occurs), so the
//! sidecar of a rebuild can be compared with the deployed one.
std::string NormalizeSidecar(const std::string& text)
{
	std::string out;
	out.reserve(text.size());
	const std::string key = "\"output\": \"";
	size_t            pos = 0;
	for (;;)
	{
		const size_t at = text.find(key, pos);
		if (at == std::string::npos)
		{
			out.append(text, pos, std::string::npos);
			break;
		}
		out.append(text, pos, at + key.size() - pos);
		const size_t end = text.find('"', at + key.size());
		if (end == std::string::npos)
		{
			pos = text.size();
			break;
		}
		pos = end; // keep the closing quote, drop the value
	}
	return out;
}

//! Value text after "key": in the first part of the sidecar (strings without quotes).
std::string SidecarValue(const std::string& text, const char* key)
{
	const std::string k = std::string("\"") + key + "\":";
	const size_t      at = text.find(k);
	if (at == std::string::npos || at > 16384)
		return std::string();
	size_t b = at + k.size();
	while (b < text.size() && (text[b] == ' ' || text[b] == '\t'))
		++b;
	if (b < text.size() && text[b] == '"')
	{
		const size_t e = text.find('"', b + 1);
		return e == std::string::npos ? std::string() : text.substr(b + 1, e - b - 1);
	}
	size_t e = b;
	while (e < text.size() && text[e] != ',' && text[e] != '\n' && text[e] != '\r' && text[e] != '}')
		++e;
	return text.substr(b, e - b);
}

//! The texture format the deployed model was written with: "bc7" when any texture is BC7 (toon ramps and sizes that
//! are not multiples of 4 stay BGRA8 in a BC7 conversion), "bgra8" when there are textures and none is, "" when unknown.
//! From the texture record (its encode keys "mmdtex1 <FORMAT> ..."), else from the .dds headers (models imported by an older version).
std::string DeployedTextureFormat(const std::string& assetAbs, const std::string& name)
{
	std::string record;
	if (ReadAll(Join(assetAbs, "textures/" + name + ".textures.json"), record))
	{
		if (record.find("\"mmdtex1 BC7 ") != std::string::npos)
			return "bc7";
		if (record.find("\"mmdtex1 BGRA8 ") != std::string::npos)
			return "bgra8";
	}
	std::vector<std::string> files;
	ListFiles(Join(assetAbs, "textures"), "", false, files);
	bool any = false;
	for (const std::string& f : files)
	{
		if (!EndsWith(f, ".dds"))
			continue;
		FILE* fp = _wfopen(Wide(Join(Join(assetAbs, "textures"), f)).c_str(), L"rb");
		if (!fp)
			continue;
		unsigned char h[132] = {};
		const size_t  n = fread(h, 1, sizeof(h), fp);
		fclose(fp);
		if (n < 128 || memcmp(h, "DDS ", 4) != 0)
			continue;
		any = true;
		// DX10 FourCC at 84, DXGI format at 128: 98 / 99 = BC7 (unorm / sRGB)
		if (n == sizeof(h) && memcmp(h + 84, "DX10", 4) == 0 && (h[128] == 98 || h[128] == 99) && !h[129] && !h[130] && !h[131])
			return "bc7";
	}
	return any ? "bgra8" : "";
}

} // namespace

CMmdRebuild::~CMmdRebuild()
{
	if (m_process)
	{
		// the converter writes only into the scratch folder; leave it running, just stop watching it
		CloseHandle(m_process);
		m_process = nullptr;
	}
}

std::string CMmdRebuild::AbsoluteForWriting(const char* gamePath)
{
	std::string s;
	if (gamePath && *gamePath != '%')
	{
		// a game path: the project's asset folder (loose files; CryPak's own answer is relative to the working directory)
		const char* szAssets = gEnv->pSystem->GetIProjectManager() ? gEnv->pSystem->GetIProjectManager()->GetCurrentAssetDirectoryAbsolute() : "";
		s = Join(szAssets ? szAssets : "", gamePath);
	}
	else
	{
		CryPathString abs;
		gEnv->pCryPak->AdjustFileName(gamePath, abs, ICryPak::FLAGS_FOR_WRITING | ICryPak::FLAGS_NO_LOWCASE);
		s = abs.c_str();
		const bool absolute = s.size() > 1 && (s[1] == ':' || s[0] == '/' || s[0] == '\\');
		if (!absolute && gEnv->pSystem->GetIProjectManager())
			s = Join(gEnv->pSystem->GetIProjectManager()->GetCurrentProjectDirectoryAbsolute(), s);
	}
	for (char& c : s)
		if (c == '\\')
			c = '/';
	return s;
}

unsigned long long CMmdRebuild::FileStamp(const std::string& absPath)
{
	WIN32_FILE_ATTRIBUTE_DATA d;
	if (!GetFileAttributesExW(Wide(absPath).c_str(), GetFileExInfoStandard, &d))
		return 0;
	const unsigned long long t = (unsigned long long(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
	return t ^ ((unsigned long long(d.nFileSizeHigh) << 32) | d.nFileSizeLow) * 0x9E3779B97F4A7C15ull;
}

std::string CMmdRebuild::FindConverter()
{
	// lookup order (README "MMD Model component"): cvar mmd_Mmdconv (if set), MMDCONV, next to the executable, the README's
	// out-of-tree build <engine root>/../mmd-build/Release (engine root = the executable's folder two levels up, bin/win_x64)
	auto exists = [](const std::string& p) { return !p.empty() && GetFileAttributesW(Wide(p).c_str()) != INVALID_FILE_ATTRIBUTES; };
	std::vector<std::string> tried;
	std::string found;
	auto test = [&](const std::string& p, const char* from) {
		if (!found.empty() || p.empty())
			return;
		tried.push_back(std::string(from) + " " + p);
		if (exists(p))
			found = p;
	};
	if (ICVar* pVar = gEnv->pConsole->GetCVar("mmd_Mmdconv"))
		if (pVar->GetString() && pVar->GetString()[0])
			test(pVar->GetString(), "mmd_Mmdconv");
	wchar_t env[1024];
	const DWORD n = GetEnvironmentVariableW(L"MMDCONV", env, 1024);
	if (n > 0 && n < 1024)
		test(Narrow(env), "MMDCONV");
	wchar_t exe[MAX_PATH];
	if (GetModuleFileNameW(nullptr, exe, MAX_PATH))
	{
		std::string dir = Narrow(exe);
		for (char& c : dir)
			if (c == '\\')
				c = '/';
		size_t slash = dir.find_last_of('/');
		if (slash != std::string::npos)
		{
			dir.resize(slash);
			test(dir + "/mmdconv.exe", "executable folder");
			for (int up = 0; up < 3 && (slash = dir.find_last_of('/')) != std::string::npos; ++up)
				dir.resize(slash);   // bin/win_x64/<exe> -> engine root -> its parent
			test(dir + "/mmd-build/Release/mmdconv.exe", "out-of-tree build");
		}
	}
	static std::string s_logged = "?";
	if (found != s_logged)
	{
		s_logged = found;
		if (found.empty())
		{
			std::string list;
			for (const std::string& t : tried)
				list += (list.empty() ? "" : "; ") + t;
			CryLogAlways("[CryMMD] mmdconv.exe not found (tried: %s) - set mmd_Mmdconv to the converter for Rebuild Physics", list.c_str());
		}
		else
			CryLogAlways("[CryMMD] rebuild uses %s (%s)", found.c_str(), tried.back().c_str());
	}
	return found;
}

bool CMmdRebuild::Start(const SMmdRebuildRequest& request)
{
	if (m_state == EState::Running)
		return false;
	m_req = request;
	m_result = SMmdRebuildResult();
	m_fullRun = false;
	m_startTicks = CryGetTicks();
	m_name = PathUtil::GetFileName(request.cdf.c_str()).c_str();
	m_assetDir = PathUtil::GetPathWithoutFilename(request.cdf.c_str()).c_str();
	while (!m_assetDir.empty() && (m_assetDir.back() == '/' || m_assetDir.back() == '\\'))
		m_assetDir.pop_back();
	m_assetAbs = AbsoluteForWriting(request.cdf.c_str());
	{
		const size_t slash = m_assetAbs.find_last_of('/');
		m_assetAbs = slash == std::string::npos ? std::string() : m_assetAbs.substr(0, slash);
	}
	auto fail = [&](const std::string& why) { m_result.ok = false; m_result.message = why; m_state = EState::Idle; return false; };
	if (request.mmdconv.empty())
		return fail("no mmdconv.exe (set mmd_Mmdconv, or the MMDCONV environment variable)");
	if (request.pmx.empty() || GetFileAttributesW(Wide(request.pmx).c_str()) == INVALID_FILE_ATTRIBUTES)
		return fail("source PMX not found: '" + request.pmx + "' (component property Source PMX, mmd_source, or the \"source\" of the import record <model>.mmdmodel)");
	std::string sidecar;
	if (!ReadAll(Join(m_assetAbs, m_name + ".mmd.json"), sidecar))
		return fail("no sidecar " + Join(m_assetAbs, m_name + ".mmd.json"));
	// the import's options as the converter recorded them in the deployed sidecar (scale, V flip, asset dir): a model imported
	// with a non-default scale / flip V keeps them
	m_sidecarAssetDir = SidecarValue(sidecar, "assetDir");
	m_scale = SidecarValue(sidecar, "unitScale");
	m_flipV = SidecarValue(sidecar, "uvFlipV") == "true";
	if (m_sidecarAssetDir.empty())
		m_sidecarAssetDir = m_assetDir;
	// the material shader the model was imported with: a rebuild keeps it (the import record does not hold it)
	{
		std::string mtl;
		const bool read = ReadAll(Join(m_assetAbs, m_name + ".mtl"), mtl);
		m_mmdShade = read && mtl.find("Shader=\"MmdShade\"") != std::string::npos;
		m_mmdFlat = read && (m_mmdShade || mtl.find("Shader=\"MmdFlat\"") != std::string::npos);
	}
	// the texture format it was imported with: kept unless mmd_TextureFormat names one
	m_deployedFormat = DeployedTextureFormat(m_assetAbs, m_name);

	// per model path, not per name: two folders holding a model of the same name do not share it
	{
		std::string key = request.cdf;
		for (char& c : key)
			c = c == '\\' ? '/' : char(tolower((unsigned char)c));
		char tag[16];
		cry_sprintf(tag, "_%08x", CCrc32::Compute(key.c_str()));
		m_scratch = AbsoluteForWriting(("%USER%/mmd_rebuild/" + m_name + tag + "/x").c_str());
		m_scratch = m_scratch.substr(0, m_scratch.find_last_of('/'));
	}
	m_restarts = 0;
	if (!Begin())
		return fail(m_result.message);
	return true;
}

bool CMmdRebuild::Begin()
{
	m_fullRun = false;
	MakeDirs(m_scratch);
	// a clean scratch: an earlier run's outputs must not be taken for this run's (the converter copies unchanged textures from
	// the asset folder, --reuse-textures)
	std::vector<std::string> old;
	ListFiles(m_scratch, "", true, old);
	for (const std::string& f : old)
		DeleteFileW(Wide(Join(m_scratch, f)).c_str());
	m_inputStamp = FileStamp(Join(m_assetAbs, m_name + ".physics.json"));
	// <name>.drape.json (a baked drape) is an input like the parameter file
	// <name>.mmdlook.json (the MMD Material tool's tuning) is read by the converter whenever it writes the .mtl
	for (const char* ext : { ".physics.json", ".chrparams", ".drape.json", ".mmdlook.json" })
	{
		const std::string src = Join(m_assetAbs, m_name + ext);
		if (GetFileAttributesW(Wide(src).c_str()) != INVALID_FILE_ATTRIBUTES && !CopyOver(src, Join(m_scratch, m_name + ext)))
		{
			m_result.message = "cannot copy " + src + " into " + m_scratch;
			return false;
		}
	}
	m_capturePass = !m_req.drapeCapture.empty();
	if (!(m_capturePass ? LaunchDrapeCapture() : LaunchConverter()))
		return false;
	m_state = EState::Running;
	CryLogAlways("[CryMMD] rebuild %s: mmdconv started into %s", m_name.c_str(), m_scratch.c_str());
	return true;
}

std::shared_ptr<CMmdRebuild> CMmdRebuild::ForModel(const std::string& cdf)
{
	static std::vector<std::pair<std::string, std::weak_ptr<CMmdRebuild>>> s_runs;
	std::string key = cdf;
	for (char& c : key)
		c = c == '\\' ? '/' : char(tolower((unsigned char)c));
	std::shared_ptr<CMmdRebuild> found;
	for (auto it = s_runs.begin(); it != s_runs.end();)
	{
		std::shared_ptr<CMmdRebuild> p = it->second.lock();
		if (!p)
		{
			it = s_runs.erase(it);
			continue;
		}
		if (it->first == key)
			found = p;
		++it;
	}
	if (!found)
	{
		found = std::make_shared<CMmdRebuild>();
		s_runs.emplace_back(key, found);
	}
	return found;
}

bool CMmdRebuild::LaunchConverter()
{
	// one run with textures: a texture whose source and settings match the deployed one's record is copied from the
	// asset folder, not encoded again, so only a changed texture costs encoding time
	std::string cmd = "\"" + m_req.mmdconv + "\" model \"" + m_req.pmx + "\" --out \"" + m_scratch + "\" --name " + m_name +
	                  " --asset-dir " + m_sidecarAssetDir + " --reuse-textures \"" + m_assetAbs + "\" --ndjson";
	if (!m_scale.empty())
		cmd += " --scale " + m_scale;
	if (m_flipV)
		cmd += " --flip-v";
	if (m_mmdFlat)
		cmd += m_mmdShade ? " --shader mmdshade" : " --shader mmdflat";
	// texture streaming (mmd_TextureStreaming, registered by EditorMMD; the converter's default, streamed, without it)
	if (ICVar* pStream = gEnv->pConsole->GetCVar("mmd_TextureStreaming"))
		if (pStream->GetIVal() == 0)
			cmd += " --texture-streaming off";
	const std::string cache = TextureCacheDir();
	if (!cache.empty())
		cmd += " --texture-cache \"" + cache + "\"";
	// texture format: mmd_TextureFormat when it names one (EditorMMD registers the cvar), else the format the deployed textures
	// were written with (a model imported as BGRA8 stays BGRA8), else the converter's default (BC7)
	std::string useFormat;
	if (ICVar* pFormat = gEnv->pConsole->GetCVar("mmd_TextureFormat"))
	{
		string format = pFormat->GetString() ? pFormat->GetString() : "";
		format.Trim();
		format.MakeLower();
		if (format == "bc7" || format == "bgra8")
			useFormat = format.c_str();
		else if (!format.empty())
			CryLogAlways("[CryMMD] rebuild: mmd_TextureFormat '%s' is neither bc7 nor bgra8 - ignored", format.c_str());
	}
	if (useFormat.empty() && !m_deployedFormat.empty())
	{
		useFormat = m_deployedFormat;
		CryLogAlways("[CryMMD] rebuild %s: textures kept as %s (as deployed; mmd_TextureFormat is empty)", m_name.c_str(), useFormat.c_str());
	}
	if (!useFormat.empty())
		cmd += " --textures " + useFormat;
	return LaunchProcess(cmd, "conv.log");
}

bool CMmdRebuild::LaunchDrapeCapture()
{
	std::string cmd = "\"" + m_req.mmdconv + "\" model \"" + m_req.pmx + "\" --out \"" + m_scratch + "\" --name " + m_name + " --asset-dir " +
	                  m_sidecarAssetDir + " --no-textures --ndjson --drape-capture \"" + m_req.drapeCapture + "\"";
	if (!m_scale.empty())
		cmd += " --scale " + m_scale;
	if (m_flipV)
		cmd += " --flip-v";
	return LaunchProcess(cmd, "drape.log");
}

bool CMmdRebuild::LaunchProcess(const std::string& cmd, const char* logName)
{
	const std::wstring logPath = Wide(Join(m_scratch, logName));
	SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
	HANDLE hLog = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = hLog;
	si.hStdError = hLog;
	si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	PROCESS_INFORMATION pi = {};
	std::wstring        wcmd = Wide(cmd);
	const BOOL ok = CreateProcessW(nullptr, &wcmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, Wide(m_scratch).c_str(), &si, &pi);
	if (hLog != INVALID_HANDLE_VALUE)
		CloseHandle(hLog);
	if (!ok)
	{
		m_result.message = "CreateProcess failed for " + cmd;
		return false;
	}
	CloseHandle(pi.hThread);
	m_process = pi.hProcess;
	CryLogAlways("[CryMMD] rebuild: %s", cmd.c_str());
	return true;
}

void CMmdRebuild::CollectDiags(const std::string& logPath)
{
	std::string text;
	if (!ReadAll(logPath, text))
		return;
	// one NDJSON object per line, written by mmdconv --ndjson: {"t":"diag","level":"warning","code":"..","msg":".."}
	auto field = [](const std::string& line, const char* key) {
		const std::string k = std::string("\"") + key + "\":\"";
		size_t            p = line.find(k);
		if (p == std::string::npos)
			return std::string();
		std::string out;
		for (p += k.size(); p < line.size() && line[p] != '"'; ++p)
		{
			if (line[p] == '\\' && p + 1 < line.size())
				++p;
			out.push_back(line[p]);
		}
		return out;
	};
	size_t start = 0;
	while (start < text.size() && m_result.diags.size() < 50)
	{
		size_t end = text.find('\n', start);
		if (end == std::string::npos)
			end = text.size();
		const std::string line = text.substr(start, end - start);
		start = end + 1;
		if (line.find("\"t\":\"diag\"") == std::string::npos)
			continue;
		const std::string level = field(line, "level");
		const std::string code = field(line, "code");
		// warnings and errors; the drape bake's own lines (what moved) too
		if (level != "warning" && level != "error" && code.compare(0, 9, "MMD-DRAPE") != 0)
			continue;
		m_result.diags.push_back(level + " " + code + ": " + field(line, "msg"));
	}
}

void CMmdRebuild::Finish(bool ok, const std::string& message)
{
	m_result.diags.clear();
	CollectDiags(Join(m_scratch, "drape.log"));   // the drape capture pass, when there was one
	CollectDiags(Join(m_scratch, "conv.log"));
	m_result.ok = ok;
	m_result.message = message;
	m_result.fullRun = m_fullRun;
	m_result.seconds = gEnv->pTimer->TicksToSeconds(CryGetTicks() - m_startTicks);
	m_state = EState::Idle;
	++m_generation;
	CryLogAlways("[CryMMD] rebuild %s: %s (%.2f s, run %d)", m_name.c_str(), message.c_str(), m_result.seconds, m_generation);
}

CMmdRebuild::EState CMmdRebuild::Poll()
{
	if (m_state != EState::Running || !m_process)
		return m_state;
	if (WaitForSingleObject(m_process, 0) != WAIT_OBJECT_0)
		return EState::Running;
	DWORD code = 1;
	GetExitCodeProcess(m_process, &code);
	CloseHandle(m_process);
	m_process = nullptr;
	// physics.json saved again while the converter ran: its output belongs to the older file - start over with the new one
	// (syncing would also copy the converter's older physics.json over the newer save)
	if (FileStamp(Join(m_assetAbs, m_name + ".physics.json")) != m_inputStamp && m_restarts < 20)
	{
		++m_restarts;
		CryLogAlways("[CryMMD] rebuild %s: %s.physics.json was saved again during the run - starting over with the new file", m_name.c_str(), m_name.c_str());
		m_result = SMmdRebuildResult();
		if (!Begin())
			Finish(false, m_result.message);
		return m_state;
	}
	if (m_capturePass)
	{
		// the drape capture pass wrote <name>.drape.json into the scratch; the normal pass applies it
		m_capturePass = false;
		if (code != 0 && code != 4)
		{
			Finish(false, "the drape bake failed (mmdconv exit code " + std::to_string(code) + ", log " + Join(m_scratch, "drape.log") + ")");
			return m_state;
		}
		CryLogAlways("[CryMMD] rebuild %s: drape capture turned into %s.drape.json - converting with it", m_name.c_str(), m_name.c_str());
		if (!LaunchConverter())
			Finish(false, m_result.message);
		return m_state;
	}
	if (code != 0 && code != 4)
	{
		Finish(false, "mmdconv failed with exit code " + std::to_string(code) + " (log " + Join(m_scratch, "conv.log") + ")");
		return m_state;
	}
	{
		// sidecar identical apart from the texture outputs -> the physics files (and any changed texture) are all that changed:
		// the material and the sidecar stay as deployed (as the --no-textures fast path in older versions)
		std::string a, b;
		ReadAll(Join(m_assetAbs, m_name + ".mmd.json"), a);
		ReadAll(Join(m_scratch, m_name + ".mmd.json"), b);
		m_fullRun = NormalizeSidecar(a) != NormalizeSidecar(b);
		if (m_fullRun)
			CryLogAlways("[CryMMD] rebuild %s: the sidecar changed beyond the textures (joints / sheets): every output is synced", m_name.c_str());
	}
	SyncFiles(m_fullRun);
	return m_state;
}

bool CMmdRebuild::SyncFiles(bool fullRun)
{
	std::vector<std::string> files;
	ListFiles(m_scratch, "", true, files); // textures/: an unchanged one is the deployed file's copy (same bytes, skipped)
	int differ = 0, failed = 0;
	for (const std::string& f : files)
	{
		if (EndsWith(f, ".log") || EndsWith(f, ".mmdlook.json"))
			continue;   // the look is an input (a save in the editor during the run must not be replaced by the older copy)
		if (!fullRun && (EndsWith(f, ".mtl") || EndsWith(f, ".mtl.cryasset") || EndsWith(f, ".mmd.json") || EndsWith(f, ".report.json")))
			continue; // the sidecar did not change: material and sidecar stay as deployed (user edits of the .mtl survive)
		if (EndsWith(f, ".report.json"))
			continue; // diagnostics only, differs by run
		const std::string src = Join(m_scratch, f), dst = Join(m_assetAbs, f);
		// the editor's asset system keeps the .cryasset of an asset it knows up to date itself (it rewrites it when the
		// asset changes): only a new one is copied
		if (EndsWith(f, ".cryasset") && GetFileAttributesW(Wide(dst).c_str()) != INVALID_FILE_ATTRIBUTES)
			continue;
		if (SameBytes(src, dst))
			continue;
		++differ;
		if (f.find('/') != std::string::npos)
			MakeDirs(dst.substr(0, dst.find_last_of('/')));
		if (!CopyOver(src, dst))
		{
			++failed;
			CryLogAlways("[CryMMD] rebuild %s: cannot copy %s -> %s", m_name.c_str(), src.c_str(), dst.c_str());
			continue;
		}
		m_result.copied.push_back(f);
		if (EndsWith(f, ".cdf") || EndsWith(f, ".mmdmorph.xml"))
			m_result.cdfChanged = true;   // the material morph data is read when the model loads
		else if (EndsWith(f, ".chr") || EndsWith(f, ".skin") || EndsWith(f, ".chrparams"))
			m_result.modelChanged = true;
	}
	std::string list;
	for (const std::string& f : m_result.copied)
		list += (list.empty() ? "" : ", ") + f;
	if (failed)
		Finish(false, std::to_string(failed) + " file(s) could not be copied (locked?); copied: " + list);
	else if (m_result.copied.empty())
		Finish(true, "no change (converter output identical to the deployed files)");
	else
		Finish(true, std::string(fullRun ? "full conversion, " : "") + "copied " + list);
	return failed == 0;
}

} // namespace CryMMD
