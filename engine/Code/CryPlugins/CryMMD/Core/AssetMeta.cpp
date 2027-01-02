#include "MmdCore/AssetMeta.h"

#include "MmdCore/FileIo.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>

namespace mmd
{

std::string XmlEscape(const std::string& s)
{
	std::string o;
	for (char c : s)
	{
		switch (c)
		{
		case '&': o += "&amp;"; break;
		case '<': o += "&lt;"; break;
		case '>': o += "&gt;"; break;
		case '"': o += "&quot;"; break;
		default: o.push_back(c);
		}
	}
	return o;
}

//! Deterministic GUID from a string (two FNV-1a 64 hashes), formatted like the asset system's GUIDs.
std::string GuidFromString(const std::string& s)
{
	std::uint64_t h1 = 0xcbf29ce484222325ull, h2 = 0x84222325cbf29ce4ull;
	for (char c : s)
	{
		h1 = (h1 ^ static_cast<std::uint8_t>(c)) * 0x100000001b3ull;
		h2 = (h2 ^ static_cast<std::uint8_t>(c)) * 0x100000001b3ull;
		h2 ^= h2 >> 29;
	}
	char buf[40];
	std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%012llx", static_cast<unsigned>(h1 >> 32), static_cast<unsigned>((h1 >> 16) & 0xFFFF),
	              static_cast<unsigned>(h1 & 0xFFFF), static_cast<unsigned>(h2 >> 48), static_cast<unsigned long long>(h2 & 0xFFFFFFFFFFFFull));
	return buf;
}

//! Looks for "<...>/Assets/<rest>" below a folder holding a *.cryproject; returns "<rest>" (lower-case
//! is not forced; CryPak is case-insensitive on Windows) or empty.
std::string DetectAssetDir(const std::string& outputDirUtf8)
{
	std::error_code       ec;
	std::filesystem::path p = std::filesystem::absolute(PathFromUtf8(outputDirUtf8), ec).lexically_normal();
	std::vector<std::wstring> parts;
	for (std::filesystem::path cur = p; !cur.empty() && cur.has_relative_path(); cur = cur.parent_path())
	{
		std::filesystem::path parent = cur.parent_path();
		bool                  hasProject = false;
		if (std::filesystem::is_directory(parent, ec))
			for (const auto& e : std::filesystem::directory_iterator(parent, ec))
				if (e.path().extension() == L".cryproject")
					hasProject = true;
		if (hasProject)
		{
			std::string rel;
			for (auto it = parts.rbegin(); it != parts.rend(); ++it)
				rel += (rel.empty() ? "" : "/") + WideToUtf8(*it);
			return rel; // the first component under the project folder is the asset folder itself
		}
		parts.push_back(cur.filename().wstring());
		if (cur == parent)
			break;
	}
	return std::string();
}

std::string CryAssetXml(const std::string& type, const std::string& guidSeed, const std::vector<std::string>& files,
                        const std::vector<std::pair<std::string, std::string>>& details, const std::vector<std::string>& deps)
{
	std::string x = "<AssetMetadata version=\"0\" type=\"" + type + "\" guid=\"" + GuidFromString(guidSeed) + "\" source=\"\">\n <Files>\n";
	for (const std::string& f : files)
		x += "  <File path=\"" + XmlEscape(f) + "\"/>\n";
	x += " </Files>\n";
	if (details.empty())
		x += " <Details />\n";
	else
	{
		x += " <Details>\n";
		for (const auto& d : details)
			x += "  <Detail name=\"" + d.first + "\">" + XmlEscape(d.second) + "</Detail>\n";
		x += " </Details>\n";
	}
	if (!deps.empty())
	{
		x += " <Dependencies>\n";
		for (const std::string& d : deps)
			x += "  <Path usageCount=\"1\">" + XmlEscape(d) + "</Path>\n";
		x += " </Dependencies>\n";
	}
	x += "</AssetMetadata>\n";
	return x;
}

} // namespace mmd
