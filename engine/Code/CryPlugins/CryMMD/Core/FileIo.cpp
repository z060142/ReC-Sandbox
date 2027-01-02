#include "MmdCore/FileIo.h"

#include <cstdio>
#include <fstream>
#include <system_error>

namespace mmd
{

namespace
{
void AppendUtf8(std::string& out, std::uint32_t cp)
{
	if (cp < 0x80)
	{
		out.push_back(static_cast<char>(cp));
	}
	else if (cp < 0x800)
	{
		out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
	else if (cp < 0x10000)
	{
		out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
	else
	{
		out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
}

//! Decodes one UTF-8 sequence; returns false on malformed input.
bool DecodeUtf8(const std::string& s, std::size_t& i, std::uint32_t& cp)
{
	const auto c0 = static_cast<std::uint8_t>(s[i]);
	int        extra = 0;
	if (c0 < 0x80) { cp = c0; extra = 0; }
	else if ((c0 & 0xE0) == 0xC0) { cp = c0 & 0x1Fu; extra = 1; }
	else if ((c0 & 0xF0) == 0xE0) { cp = c0 & 0x0Fu; extra = 2; }
	else if ((c0 & 0xF8) == 0xF0) { cp = c0 & 0x07u; extra = 3; }
	else return false;
	for (int k = 1; k <= extra; ++k)
	{
		if (i + static_cast<std::size_t>(k) >= s.size())
			return false;
		const auto c = static_cast<std::uint8_t>(s[i + static_cast<std::size_t>(k)]);
		if ((c & 0xC0) != 0x80)
			return false;
		cp = (cp << 6) | (c & 0x3Fu);
	}
	if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
		return false;
	if (cp >= 0xD800 && cp <= 0xDFFF)
		return false;
	i += static_cast<std::size_t>(extra) + 1;
	return true;
}

bool EqualsIgnoreAsciiCase(const std::wstring& a, const std::wstring& b)
{
	if (a.size() != b.size())
		return false;
	for (std::size_t i = 0; i < a.size(); ++i)
	{
		wchar_t ca = a[i], cb = b[i];
		if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca - L'A' + L'a');
		if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb - L'A' + L'a');
		if (ca != cb)
			return false;
	}
	return true;
}
} // namespace

const char* SeverityName(Severity s)
{
	switch (s)
	{
	case Severity::Info:    return "info";
	case Severity::Warning: return "warning";
	case Severity::Error:   return "error";
	}
	return "info";
}

std::string Utf16LeToUtf8(const std::uint8_t* data, std::size_t byteCount, bool* pValid)
{
	std::string out;
	bool        valid = (byteCount % 2) == 0;
	const std::size_t n = byteCount / 2;
	for (std::size_t i = 0; i < n; ++i)
	{
		std::uint32_t u = static_cast<std::uint32_t>(data[2 * i]) | (static_cast<std::uint32_t>(data[2 * i + 1]) << 8);
		if (u >= 0xD800 && u <= 0xDBFF)
		{
			if (i + 1 < n)
			{
				const std::uint32_t lo = static_cast<std::uint32_t>(data[2 * i + 2]) | (static_cast<std::uint32_t>(data[2 * i + 3]) << 8);
				if (lo >= 0xDC00 && lo <= 0xDFFF)
				{
					u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
					++i;
				}
				else
				{
					u = 0xFFFD;
					valid = false;
				}
			}
			else
			{
				u = 0xFFFD;
				valid = false;
			}
		}
		else if (u >= 0xDC00 && u <= 0xDFFF)
		{
			u = 0xFFFD;
			valid = false;
		}
		AppendUtf8(out, u);
	}
	if (pValid)
		*pValid = valid;
	return out;
}

bool IsValidUtf8(const std::string& s)
{
	std::size_t   i = 0;
	std::uint32_t cp = 0;
	while (i < s.size())
		if (!DecodeUtf8(s, i, cp))
			return false;
	return true;
}

std::wstring Utf8ToWide(const std::string& s)
{
	std::wstring  out;
	std::size_t   i = 0;
	std::uint32_t cp = 0;
	while (i < s.size())
	{
		if (!DecodeUtf8(s, i, cp))
		{
			cp = 0xFFFD;
			++i;
		}
		if (cp >= 0x10000)
		{
			cp -= 0x10000;
			out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
			out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
		}
		else
		{
			out.push_back(static_cast<wchar_t>(cp));
		}
	}
	return out;
}

std::string WideToUtf8(const std::wstring& s)
{
	std::vector<std::uint8_t> bytes;
	bytes.reserve(s.size() * 2);
	for (wchar_t c : s)
	{
		const auto u = static_cast<std::uint16_t>(c);
		bytes.push_back(static_cast<std::uint8_t>(u & 0xFF));
		bytes.push_back(static_cast<std::uint8_t>(u >> 8));
	}
	return Utf16LeToUtf8(bytes.data(), bytes.size());
}

std::filesystem::path PathFromUtf8(const std::string& utf8) { return std::filesystem::path(Utf8ToWide(utf8)); }
std::string           PathToUtf8(const std::filesystem::path& p) { return WideToUtf8(p.wstring()); }

Expected<std::vector<std::uint8_t>> ReadFileBytes(const std::string& utf8Path)
{
	std::ifstream f(PathFromUtf8(utf8Path), std::ios::binary);
	if (!f)
		return Error{ "MMD-IO-OPEN", "cannot open file for reading: " + utf8Path };
	f.seekg(0, std::ios::end);
	const std::streamoff size = f.tellg();
	if (size < 0)
		return Error{ "MMD-IO-READ", "cannot determine file size: " + utf8Path };
	f.seekg(0, std::ios::beg);
	std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
	if (size > 0 && !f.read(reinterpret_cast<char*>(data.data()), size))
		return Error{ "MMD-IO-READ", "read failed: " + utf8Path };
	return data;
}

Expected<bool> WriteFileBytes(const std::string& utf8Path, const void* data, std::size_t size)
{
	const std::filesystem::path target = PathFromUtf8(utf8Path);
	std::filesystem::path       temp = target;
	temp += L".mmdtmp";
	{
		std::ofstream f(temp, std::ios::binary | std::ios::trunc);
		if (!f)
			return Error{ "MMD-IO-OPEN", "cannot open file for writing: " + utf8Path };
		if (size > 0 && !f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size)))
			return Error{ "MMD-IO-WRITE", "write failed: " + utf8Path };
		f.close();
		if (!f)
			return Error{ "MMD-IO-WRITE", "close failed: " + utf8Path };
	}
	std::error_code ec;
	std::filesystem::rename(temp, target, ec);
	if (ec)
	{
		std::filesystem::remove(temp, ec);
		return Error{ "MMD-IO-RENAME", "cannot move temporary file into place: " + utf8Path };
	}
	return true;
}

Expected<bool> WriteFileText(const std::string& utf8Path, const std::string& text)
{
	return WriteFileBytes(utf8Path, text.data(), text.size());
}

Expected<bool> CreateDirectories(const std::string& utf8Path)
{
	std::error_code ec;
	std::filesystem::create_directories(PathFromUtf8(utf8Path), ec);
	if (ec)
		return Error{ "MMD-IO-MKDIR", "cannot create directory: " + utf8Path };
	return true;
}

std::string ResolvePathCaseInsensitive(const std::string& baseDirUtf8, const std::string& relativeUtf8)
{
	std::string rel = relativeUtf8;
	for (char& c : rel)
		if (c == '\\')
			c = '/';

	std::filesystem::path current = PathFromUtf8(baseDirUtf8);
	std::error_code       ec;
	std::size_t           start = 0;
	while (start <= rel.size())
	{
		std::size_t end = rel.find('/', start);
		if (end == std::string::npos)
			end = rel.size();
		const std::string part = rel.substr(start, end - start);
		start = end + 1;
		if (part.empty() || part == ".")
		{
			if (end == rel.size())
				break;
			continue;
		}
		if (part == "..")
		{
			current = current.parent_path();
		}
		else
		{
			// Match against the directory listing so the result carries the on-disk spelling on every
			// file system: an exact match wins, else the lexicographically smallest case-insensitive one.
			const std::wstring wpart = Utf8ToWide(part);
			bool               found = false, exact = false;
			std::wstring       best;
			if (std::filesystem::is_directory(current, ec))
			{
				for (const auto& entry : std::filesystem::directory_iterator(current, ec))
				{
					const std::wstring name = entry.path().filename().wstring();
					if (name == wpart)
					{
						best = name;
						found = exact = true;
					}
					else if (!exact && EqualsIgnoreAsciiCase(name, wpart) && (!found || name < best))
					{
						best = name;
						found = true;
					}
				}
			}
			if (!found)
				return std::string();
			current = current / best;
		}
		if (end == rel.size())
			break;
	}
	if (!std::filesystem::is_regular_file(current, ec))
		return std::string();
	return PathToUtf8(current.lexically_normal());
}

} // namespace mmd
