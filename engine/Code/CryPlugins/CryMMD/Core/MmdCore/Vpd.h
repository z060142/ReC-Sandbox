// MmdCore - VPD (Vocaloid Pose Data, MMD's pose file), header only and without dependencies: the converter (VpdReader.cpp,
// pose -> single-pose motion) and EditorMMD (the check before the import dialog) share it.
//
// The format as documented by the community (no file written by MMD itself was available while this was written):
//
//   Vocaloid Pose Data file
//
//   miku.osm;                // parent file name
//   14;                      // number of pose bones
//
//   Bone0{右親指１
//     0.000000,0.000000,0.000000;              // trans x,y,z
//     -0.008560,0.188311,-0.042794,0.981140;   // Quaternion x,y,z,w
//   }
//   ...
//   Morph0{まばたき           (newer MMD versions only)
//     0.500000;              // weight
//   }
//
// Text in Shift-JIS (code page 932), CRLF line ends, "//" comments to the end of the line. Translation and quaternion use the
// same space and convention as a VMD bone key (MMD space, translation relative to the bind offset). Names are kept here as
// raw Shift-JIS bytes; the decoding to UTF-8 is done by the caller (MmdCore/Sjis.h).
//
// Encoding rules (a VPD saved by a text editor in another encoding fails with a message, never half-imported): UTF-16 (BOM or
// NUL bytes), UTF-8 with a BOM, and UTF-8 without a BOM (non-ASCII text that is valid UTF-8; real Shift-JIS Japanese is
// practically never valid UTF-8) are refused; so is a byte sequence that is not structurally Shift-JIS.
#pragma once

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <system_error>
#include <vector>

namespace mmd
{

struct VpdBone
{
	std::string sjisName;        //!< raw Shift-JIS bytes
	double      t[3] = { 0, 0, 0 };
	double      q[4] = { 0, 0, 0, 1 }; //!< x, y, z, w
};

struct VpdMorph
{
	std::string sjisName;
	double      weight = 0.0;
};

struct VpdPose
{
	bool                  ok = false;
	std::string           code;            //!< MMD-VPD-* when !ok
	std::string           error;           //!< one line for the user when !ok
	std::string           sjisParent;      //!< the parent (model) file name line, raw
	int                   declaredBones = -1;
	std::vector<VpdBone>  bones;
	std::vector<VpdMorph> morphs;
};

namespace vpd_detail
{

inline bool IsValidUtf8WithMultibyte(const std::uint8_t* d, std::size_t n, bool& multibyte)
{
	multibyte = false;
	for (std::size_t i = 0; i < n;)
	{
		const std::uint8_t c = d[i];
		if (c < 0x80)
		{
			++i;
			continue;
		}
		std::size_t len = 0;
		if (c >= 0xC2 && c <= 0xDF)
			len = 2;
		else if (c >= 0xE0 && c <= 0xEF)
			len = 3;
		else if (c >= 0xF0 && c <= 0xF4)
			len = 4;
		else
			return false;
		if (n - i < len)
			return false;
		for (std::size_t k = 1; k < len; ++k)
			if ((d[i + k] & 0xC0) != 0x80)
				return false;
		multibyte = true;
		i += len;
	}
	return true;
}

//! Structural Shift-JIS check (cp932 lead / trail byte ranges). Returns the offset of the first bad byte, or n.
inline std::size_t FirstNonSjis(const std::uint8_t* d, std::size_t n)
{
	for (std::size_t i = 0; i < n;)
	{
		const std::uint8_t c = d[i];
		if (c < 0x80 || (c >= 0xA1 && c <= 0xDF))
		{
			++i;
			continue;
		}
		const bool lead = (c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC);
		if (!lead || i + 1 >= n)
			return i;
		const std::uint8_t t = d[i + 1];
		if (!((t >= 0x40 && t <= 0x7E) || (t >= 0x80 && t <= 0xFC)))
			return i;
		i += 2;
	}
	return n;
}

inline std::string Trim(const std::string& s)
{
	std::size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
		++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
		--b;
	return s.substr(a, b - a);
}

//! "a,b,c;" -> numbers (exactly `count`). False on anything else.
inline bool ParseNumbers(const std::string& stmt, double* out, int count)
{
	if (stmt.empty() || stmt.back() != ';')
		return false;
	const std::string body = stmt.substr(0, stmt.size() - 1);
	std::size_t       pos = 0;
	for (int i = 0; i < count; ++i)
	{
		std::size_t end = body.find(',', pos);
		if ((end == std::string::npos) != (i == count - 1))
			return false;
		if (end == std::string::npos)
			end = body.size();
		std::string tok = Trim(body.substr(pos, end - pos));
		if (!tok.empty() && tok[0] == '+')
			tok.erase(0, 1);
		if (tok.empty())
			return false;
		double v = 0.0;
		const auto r = std::from_chars(tok.data(), tok.data() + tok.size(), v);
		if (r.ec != std::errc() || r.ptr != tok.data() + tok.size() || !std::isfinite(v))
			return false;
		out[i] = v;
		pos = end + 1;
	}
	return true;
}

} // namespace vpd_detail

//! Parses a whole VPD file (raw bytes). Never throws; on failure ok = false with code + one-line error.
inline VpdPose ParseVpd(const std::uint8_t* data, std::size_t size)
{
	using namespace vpd_detail;
	VpdPose p;
	auto    fail = [&](const char* code, const std::string& msg) {
		p.ok = false;
		p.code = code;
		p.error = msg;
		return p;
	};
	if (size == 0)
		return fail("MMD-VPD-HEADER", "the VPD file is empty");
	if (size > (std::size_t(16) << 20))
		return fail("MMD-VPD-HEADER", "not a VPD file (" + std::to_string(size >> 20) + " MB; a pose file is a few KB)");
	if (size >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF)))
		return fail("MMD-VPD-ENCODING", "the VPD file is UTF-16 text; MMD pose files are Shift-JIS (code page 932) - save it as Shift-JIS");
	for (std::size_t i = 0; i < size; ++i)
		if (data[i] == 0)
			return fail("MMD-VPD-ENCODING", "the VPD file contains NUL bytes (UTF-16 or binary data); MMD pose files are Shift-JIS text");
	if (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
		return fail("MMD-VPD-ENCODING", "the VPD file is UTF-8 (with BOM); MMD pose files are Shift-JIS (code page 932) - save it as Shift-JIS");

	// header: the first line
	{
		std::size_t e = 0;
		while (e < size && data[e] != '\n')
			++e;
		const std::string first = Trim(std::string(reinterpret_cast<const char*>(data), e));
		if (first != "Vocaloid Pose Data file")
			return fail("MMD-VPD-HEADER", "not a VPD file (the first line is not 'Vocaloid Pose Data file')");
	}
	{
		bool multibyte = false;
		if (IsValidUtf8WithMultibyte(data, size, multibyte) && multibyte)
			return fail("MMD-VPD-ENCODING", "the VPD file is UTF-8 text; MMD pose files are Shift-JIS (code page 932) - save it as Shift-JIS");
		const std::size_t bad = FirstNonSjis(data, size);
		if (bad != size)
		{
			int line = 1;
			for (std::size_t i = 0; i < bad; ++i)
				line += data[i] == '\n';
			return fail("MMD-VPD-ENCODING", "the VPD file is not valid Shift-JIS (byte " + std::to_string(bad) + ", line " + std::to_string(line) + ")");
		}
	}

	// statements: lines without comments and surrounding blanks, empty ones skipped; line numbers kept for messages
	struct SStmt { std::string text; int line; };
	std::vector<SStmt> st;
	{
		std::size_t s = 0;
		int         line = 1;
		while (s < size)
		{
			std::size_t e = s;
			while (e < size && data[e] != '\n')
				++e;
			std::string l(reinterpret_cast<const char*>(data + s), e - s);
			// "//" cannot occur inside a Shift-JIS double-byte character (trail bytes are 0x40 and up)
			const std::size_t c = l.find("//");
			if (c != std::string::npos)
				l.erase(c);
			l = Trim(l);
			if (!l.empty() && line > 1)
				st.push_back({ l, line });
			s = e + 1;
			++line;
		}
	}
	std::size_t i = 0;
	auto at = [&](std::size_t k) { return k < st.size() ? " (line " + std::to_string(st[k].line) + ")" : std::string(" (end of file)"); };
	// parent file name, bone count
	if (i >= st.size() || st[i].text.back() != ';' || st[i].text.find('{') != std::string::npos)
		return fail("MMD-VPD-SYNTAX", "expected the parent file name line ('<name>.osm;')" + at(i));
	p.sjisParent = Trim(st[i].text.substr(0, st[i].text.size() - 1));
	++i;
	{
		double n = 0.0;
		if (i >= st.size() || !ParseNumbers(st[i].text, &n, 1) || n < 0 || n != std::floor(n) || n > 1e6)
			return fail("MMD-VPD-SYNTAX", "expected the number of pose bones ('<n>;')" + at(i));
		p.declaredBones = int(n);
		++i;
	}
	// blocks
	while (i < st.size())
	{
		const std::string& head = st[i].text;
		const std::size_t  brace = head.find('{');
		const bool         isBone = head.compare(0, 4, "Bone") == 0;
		const bool         isMorph = head.compare(0, 5, "Morph") == 0;
		if (brace == std::string::npos || (!isBone && !isMorph))
			return fail("MMD-VPD-SYNTAX", "expected 'Bone<n>{<name>' or 'Morph<n>{<name>', found '" + head.substr(0, 24) + "'" + at(i));
		const std::string label = head.substr(0, brace);
		for (std::size_t k = isBone ? 4 : 5; k < label.size(); ++k)
			if (label[k] < '0' || label[k] > '9')
				return fail("MMD-VPD-SYNTAX", "bad block label '" + label.substr(0, 24) + "'" + at(i));
		const std::string name = Trim(head.substr(brace + 1));
		if (name.empty())
			return fail("MMD-VPD-SYNTAX", label + " has no name" + at(i));
		const std::size_t open = i++;
		if (isBone)
		{
			VpdBone b;
			b.sjisName = name;
			if (i >= st.size() || !ParseNumbers(st[i].text, b.t, 3))
				return fail("MMD-VPD-SYNTAX", label + ": expected the translation 'x,y,z;'" + at(i));
			++i;
			if (i >= st.size() || !ParseNumbers(st[i].text, b.q, 4))
				return fail("MMD-VPD-SYNTAX", label + ": expected the quaternion 'x,y,z,w;'" + at(i));
			const double len2 = b.q[0] * b.q[0] + b.q[1] * b.q[1] + b.q[2] * b.q[2] + b.q[3] * b.q[3];
			if (!(len2 > 1e-12))
				return fail("MMD-VPD-SYNTAX", label + ": the quaternion has zero length" + at(i));
			++i;
			p.bones.push_back(std::move(b));
		}
		else
		{
			VpdMorph m;
			m.sjisName = name;
			if (i >= st.size() || !ParseNumbers(st[i].text, &m.weight, 1))
				return fail("MMD-VPD-SYNTAX", label + ": expected the weight '<w>;'" + at(i));
			++i;
			p.morphs.push_back(std::move(m));
		}
		if (i >= st.size() || st[i].text != "}")
			return fail("MMD-VPD-SYNTAX", label + " (line " + std::to_string(st[open].line) + ") is not closed with '}'" + at(i));
		++i;
	}
	if (p.bones.empty() && p.morphs.empty())
		return fail("MMD-VPD-EMPTY", "the VPD file has no bone and no morph entries: nothing to pose");
	p.ok = true;
	return p;
}

//! True for a path whose extension is .vpd (any case).
inline bool IsVpdPath(const std::string& path)
{
	if (path.size() < 4)
		return false;
	const std::string e = path.substr(path.size() - 4);
	return e[0] == '.' && (e[1] | 0x20) == 'v' && (e[2] | 0x20) == 'p' && (e[3] | 0x20) == 'd';
}

} // namespace mmd
