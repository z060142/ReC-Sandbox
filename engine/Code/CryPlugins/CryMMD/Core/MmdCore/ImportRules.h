// MmdCore - rules of the editor import, header only and without dependencies: EditorMMD (Sandbox plugin) and the
// unit tests share them.
//
// ClassifyVmd   what a VMD file is before anything is asked (dance / camera / nothing to import / not a VMD / truncated), with
//               the same section layout and bounds checks as ParseVmd (VmdReader.cpp): a file ClassifyVmd accepts parses, a
//               file it refuses does not.
// StaleImportFiles   which files of the previous import of a model a re-import removes: only files the previous import's own
//               manifest lists, that this import did not write, that are plain relative paths inside the model folder and
//               not protected (the import record, physics.json, chrparams, anim/, audio/). No manifest: nothing.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace mmd
{

// ---------------------------------------------------------------------------------------------------------------------
// VMD classification

enum class VmdKind
{
	Motion,     //!< bone or morph keys: a dance
	Camera,     //!< camera keys, no bone or morph keys: a camera motion (lights > 0: its light keys are a light motion too)
	Empty,      //!< valid, but no bone, morph, camera or light keys (self-shadow only, or nothing)
	NotVmd,     //!< no VMD header
	Truncated,  //!< a section's count runs past the end of the file
	Light,      //!< light keys only: a light motion
};

struct VmdClass
{
	VmdKind       kind = VmdKind::NotVmd;
	std::uint32_t bones = 0, morphs = 0, cameras = 0, lights = 0;
	int           version = 0;      //!< 2 = "0002" (20-byte model name), 1 = "file" (10 bytes)
	std::string   reason;           //!< one line for the user when kind is NotVmd / Truncated / Empty
};

inline const char* VmdKindName(VmdKind k)
{
	switch (k)
	{
	case VmdKind::Motion:    return "motion";
	case VmdKind::Camera:    return "camera";
	case VmdKind::Empty:     return "empty";
	case VmdKind::NotVmd:    return "not-vmd";
	case VmdKind::Truncated: return "truncated";
	case VmdKind::Light:     return "light";
	}
	return "?";
}

inline VmdClass ClassifyVmd(const std::uint8_t* data, std::size_t size)
{
	VmdClass c;
	if (size < 30)
	{
		c.reason = "not a VMD file (" + std::to_string(size) + " bytes, shorter than the 30-byte VMD header)";
		return c;
	}
	std::size_t n = 0;
	while (n < 30 && data[n] != 0)
		++n;
	const std::string header(reinterpret_cast<const char*>(data), n);
	std::size_t       pos = 30;
	if (header == "Vocaloid Motion Data 0002")
	{
		c.version = 2;
		pos += 20;
	}
	else if (header == "Vocaloid Motion Data file")
	{
		c.version = 1;
		pos += 10;
	}
	else
	{
		c.reason = "not a VMD file (no 'Vocaloid Motion Data' header)";
		return c;
	}
	auto truncated = [&](const char* section, std::uint64_t count, std::size_t at) {
		c.kind = VmdKind::Truncated;
		c.reason = std::string("the VMD file is truncated: the ") + section + " section lists " + std::to_string(count) + " keys but the file ends at byte " +
		           std::to_string(size) + " (section starts at byte " + std::to_string(at) + ")";
		return c;
	};
	if (pos > size)
		return truncated("header", 0, 30);
	auto count = [&](std::uint32_t& v) {
		if (size - pos < 4)
			return false;
		v = std::uint32_t(data[pos]) | (std::uint32_t(data[pos + 1]) << 8) | (std::uint32_t(data[pos + 2]) << 16) | (std::uint32_t(data[pos + 3]) << 24);
		pos += 4;
		return true;
	};
	// fixed-size sections in file order; the first is required, every later one optional (older files end early), as ParseVmd
	struct SSection { const char* name; std::size_t bytes; std::uint32_t* out; };
	std::uint32_t shadows = 0;
	const SSection sections[] = { { "bone", 111, &c.bones }, { "morph", 23, &c.morphs }, { "camera", 61, &c.cameras },
		                          { "light", 28, &c.lights }, { "self-shadow", 9, &shadows } };
	bool all = true;
	for (std::size_t i = 0; i < sizeof(sections) / sizeof(sections[0]); ++i)
	{
		const std::size_t at = pos;
		if (!count(*sections[i].out))
		{
			if (i == 0)
			{
				c.kind = VmdKind::Truncated;
				c.reason = "the VMD file is truncated: it has no bone section";
				return c;
			}
			all = false;
			break;
		}
		if ((size - pos) / sections[i].bytes < *sections[i].out)
			return truncated(sections[i].name, *sections[i].out, at);
		pos += std::size_t(*sections[i].out) * sections[i].bytes;
	}
	// show / IK: variable size (frame, show, IK count, 21 bytes per IK state)
	std::uint32_t showIk = 0;
	if (all && count(showIk))
	{
		const std::size_t at = pos - 4;
		for (std::uint32_t i = 0; i < showIk; ++i)
		{
			if (size - pos < 9)
				return truncated("show/IK", showIk, at);
			pos += 5;
			std::uint32_t ik = 0;
			count(ik);
			if ((size - pos) / 21 < ik)
				return truncated("show/IK", showIk, at);
			pos += std::size_t(ik) * 21;
		}
	}
	if (c.bones || c.morphs)
		c.kind = VmdKind::Motion;
	else if (c.cameras)
		c.kind = VmdKind::Camera;
	else if (c.lights)
		c.kind = VmdKind::Light;
	else
	{
		c.kind = VmdKind::Empty;
		c.reason = "the VMD has no bone, morph, camera or light keys - nothing to import";
	}
	return c;
}

// ---------------------------------------------------------------------------------------------------------------------
// Stale files of a re-import

//! Forward slashes, no leading "./".
inline std::string NormalizeImportPath(std::string p)
{
	std::replace(p.begin(), p.end(), '\\', '/');
	while (p.size() >= 2 && p[0] == '.' && p[1] == '/')
		p.erase(0, 2);
	return p;
}

inline std::string LowerAscii(std::string s)
{
	for (char& ch : s)
		if (ch >= 'A' && ch <= 'Z')
			ch = char(ch - 'A' + 'a');
	return s;
}

//! A path a manifest may name: relative, inside the model folder (no drive, no leading slash, no "." / ".." / empty segment).
inline bool IsSafeImportPath(const std::string& raw)
{
	const std::string p = NormalizeImportPath(raw);
	if (p.empty() || p[0] == '/' || p.find(':') != std::string::npos)
		return false;
	std::size_t start = 0;
	for (;;)
	{
		const std::size_t slash = p.find('/', start);
		const std::string seg = p.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
		if (seg.empty() || seg == "." || seg == "..")
			return false;
		if (slash == std::string::npos)
			return true;
		start = slash + 1;
	}
}

//! Never removed by a re-import, whatever a manifest says: the import record and its sidecar, the user's physics.json,
//! mmdlook.json and chrparams (any name), and the dances / cameras (anim/) and music (audio/) - separate imports with their own records.
inline bool IsProtectedImportFile(const std::string& raw)
{
	const std::string p = LowerAscii(NormalizeImportPath(raw));
	auto ends = [&p](const char* s) { const std::size_t n = std::strlen(s); return p.size() >= n && p.compare(p.size() - n, n, s) == 0; };
	if (p.compare(0, 5, "anim/") == 0 || p.compare(0, 6, "audio/") == 0)
		return true;
	return ends(".mmdmodel") || ends(".mmdmodel.cryasset") || ends(".physics.json") || ends(".mmdlook.json") || ends(".chrparams");
}

struct StalePlan
{
	bool                     hadManifest = false;
	std::vector<std::string> remove;        //!< to delete, data files before their sidecars (.cryasset last)
	std::vector<std::string> protectedKept; //!< listed and not written again, but protected
	std::vector<std::string> unsafe;        //!< manifest entries that are not plain relative paths (ignored)
};

//! `previous`: the previous record's manifest (`hadManifest` false: the record had none -> nothing is removed); `written`: every
//! file this import wrote. Comparison is case-insensitive (Windows file system).
inline StalePlan StaleImportFiles(bool hadManifest, const std::vector<std::string>& previous, const std::vector<std::string>& written)
{
	StalePlan plan;
	plan.hadManifest = hadManifest;
	if (!hadManifest)
		return plan;
	std::set<std::string> now;
	for (const std::string& w : written)
		now.insert(LowerAscii(NormalizeImportPath(w)));
	std::set<std::string> seen;
	std::vector<std::string> data, sidecars;
	for (const std::string& raw : previous)
	{
		const std::string p = NormalizeImportPath(raw);
		const std::string key = LowerAscii(p);
		if (!seen.insert(key).second)
			continue;
		if (!IsSafeImportPath(p))
		{
			plan.unsafe.push_back(raw);
			continue;
		}
		if (now.count(key))
			continue;
		if (IsProtectedImportFile(p))
		{
			plan.protectedKept.push_back(p);
			continue;
		}
		const bool sidecar = key.size() > 9 && key.compare(key.size() - 9, 9, ".cryasset") == 0;
		(sidecar ? sidecars : data).push_back(p);
	}
	std::sort(data.begin(), data.end());
	std::sort(sidecars.begin(), sidecars.end());
	plan.remove = data;
	plan.remove.insert(plan.remove.end(), sidecars.begin(), sidecars.end());
	return plan;
}

} // namespace mmd
