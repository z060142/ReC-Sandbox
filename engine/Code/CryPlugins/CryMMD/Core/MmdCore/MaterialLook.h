// MmdCore - the material look of an MMD character.
//
// A look is the set of shader public-parameter values the MMD Material tool (EditorMMD) sets on a converted model, on three
// levels: the character (every MmdShade / MmdFlat sub-material), a part group (Face/Skin, Eyes, Hair, Clothes, Other) and one
// sub-material. A value set on a lower level wins; a value set nowhere leaves the sub-material at its baseline (the shader's
// default, or for the outline parameters the PMX edge values the converter writes).
//
// Stored next to the model as <model>.mmdlook.json (schema "mmd-material-look", version 1) - a user file like physics.json: the
// converter reads it whenever it writes the .mtl (import, re-import, Rebuild, the MMD Tool's material switch), so re-converting
// never loses the tuning. Presets (schema "mmd-material-look-preset") hold only the character and group levels.
//
// Header only and without dependencies: the converter (MmdCore), the editor plugin and the tests include it.
#pragma once

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace mmd
{
namespace look
{

//! One parameter value: a float (n = 1) or a colour / vector (n = 2..4).
struct Value
{
	int   n = 1;
	float v[4] = { 0, 0, 0, 0 };

	Value() = default;
	explicit Value(float f) : n(1) { v[0] = f; }
	Value(float r, float g, float b, float a) : n(4) { v[0] = r; v[1] = g; v[2] = b; v[3] = a; }

	bool operator==(const Value& o) const
	{
		if (n != o.n)
			return false;
		for (int i = 0; i < n; ++i)
			if (std::fabs(v[i] - o.v[i]) > 1e-6f)
				return false;
		return true;
	}
	bool operator!=(const Value& o) const { return !(*this == o); }
};

using ValueMap = std::map<std::string, Value>;

//! Part groups, in display order.
static const char* const kGroups[] = { "skin", "eyes", "hair", "clothes", "other" };
static const int         kGroupCount = 5;

inline const char* GroupLabel(const std::string& g)
{
	if (g == "skin")    return "Face/Skin";
	if (g == "eyes")    return "Eyes";
	if (g == "hair")    return "Hair";
	if (g == "clothes") return "Clothes";
	return "Other";
}

inline bool IsGroup(const std::string& g)
{
	for (int i = 0; i < kGroupCount; ++i)
		if (g == kGroups[i])
			return true;
	return false;
}

enum class Level { None, Character, Group, Material };

struct Look
{
	ValueMap                                  character;
	std::map<std::string, ValueMap>           groups;     //!< group id -> values
	std::map<std::string, ValueMap>           materials;  //!< sub-material name (the .mtl Name) -> values
	std::map<std::string, std::string>        assign;     //!< sub-material name -> group id (every material, recorded on save)
	std::set<std::string>                     moved;      //!< sub-materials the user put in another group than the automatic one

	bool Empty() const { return character.empty() && groups.empty() && materials.empty() && moved.empty(); }

	bool operator==(const Look& o) const
	{
		return character == o.character && groups == o.groups && materials == o.materials && assign == o.assign && moved == o.moved;
	}
	bool operator!=(const Look& o) const { return !(*this == o); }
};

// ------------------------------------------------------------------------------------------------ resolve

//! The group of a sub-material: the recorded assignment, else `autoGroup` (Classify).
inline std::string GroupOf(const Look& l, const std::string& material, const std::string& autoGroup)
{
	auto it = l.assign.find(material);
	return it != l.assign.end() && IsGroup(it->second) ? it->second : autoGroup;
}

//! The value a sub-material gets for `param`: material level, else its group, else the character. False (and `at` = None) when
//! nothing sets it (the sub-material keeps its baseline).
inline bool Resolve(const Look& l, const std::string& material, const std::string& group, const std::string& param, Value* out, Level* at = nullptr)
{
	auto take = [&](const ValueMap& m, Level lv) {
		auto it = m.find(param);
		if (it == m.end())
			return false;
		if (out)
			*out = it->second;
		if (at)
			*at = lv;
		return true;
	};
	auto mi = l.materials.find(material);
	if (mi != l.materials.end() && take(mi->second, Level::Material))
		return true;
	auto gi = l.groups.find(group);
	if (gi != l.groups.end() && take(gi->second, Level::Group))
		return true;
	if (take(l.character, Level::Character))
		return true;
	if (at)
		*at = Level::None;
	return false;
}

//! The value one level above `level` would give (what a reset on that level falls back to); false = the baseline.
inline bool Inherited(const Look& l, Level level, const std::string& material, const std::string& group, const std::string& param, Value* out, Level* at = nullptr)
{
	Look upper;
	upper.character = l.character;
	if (level == Level::Material)
		upper.groups = l.groups;
	if (level == Level::Character)
		upper.character.clear();
	return Resolve(upper, material, group, param, out, at);
}

//! The value map of one level (group / material name in `key`); created when `create`.
inline ValueMap* LevelMap(Look& l, Level level, const std::string& key, bool create)
{
	if (level == Level::Character)
		return &l.character;
	std::map<std::string, ValueMap>& m = level == Level::Group ? l.groups : l.materials;
	auto it = m.find(key);
	if (it != m.end())
		return &it->second;
	return create ? &m[key] : nullptr;
}

//! Drops empty group / material maps (after a reset).
inline void Prune(Look& l)
{
	for (auto it = l.groups.begin(); it != l.groups.end();)
		it = it->second.empty() ? l.groups.erase(it) : std::next(it);
	for (auto it = l.materials.begin(); it != l.materials.end();)
		it = it->second.empty() ? l.materials.erase(it) : std::next(it);
}

// ------------------------------------------------------------------------------------------------ presets

//! A preset: the character and group levels of a look (sub-material overrides and the group assignment are model-specific).
inline Look PresetOf(const Look& l)
{
	Look p;
	p.character = l.character;
	p.groups = l.groups;
	return p;
}

//! Puts a preset on a look: its character and group levels replace the look's; the look's sub-material overrides and group
//! assignment stay (the groups map the preset onto any model).
inline void ApplyPreset(Look& l, const Look& preset)
{
	l.character = preset.character;
	l.groups = preset.groups;
	Prune(l);
}

// ------------------------------------------------------------------------------------------------ classification

inline std::string Lower(std::string s)
{
	for (char& c : s)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

inline bool ContainsAny(const std::string& hay, std::initializer_list<const char*> needles)
{
	for (const char* n : needles)
		if (hay.find(n) != std::string::npos)
			return true;
	return false;
}

//! The automatic part group of a sub-material from its names (ASCII name, PMX name and English name, any case), its texture file
//! name and whether it is in the face skin (the materials a vertex morph moves). Order: hair-shadow overlays (face), accessories,
//! hair, eyes, face / skin, clothes - first by the names, then by the texture name, then the face skin; else Other.
inline std::string Classify(const std::string& names, const std::string& texture, bool faceSkin)
{
	auto byText = [](const std::string& k) -> std::string {
		if (ContainsAny(k, { "hairshadow", "hair_shadow", "hair shadow", "\xE9\xAB\xAA\xE5\xBD\xB1" }))   // 髪影
			return "skin";
		if (ContainsAny(k, { "\xE9\xAB\xAA\xE9\xA3\xBE", "ornament", "accessor", "\xE3\x82\xA2\xE3\x82\xAF\xE3\x82\xBB", "metal",   // 髪飾 アクセ
		                     "\xE3\x83\xA1\xE3\x82\xBF\xE3\x83\xAB", "\xE9\x87\x91\xE5\xB1\x9E", "glass", "\xE7\x9C\xBC\xE9\x8F\xA1",   // メタル 金属 眼鏡
		                     "earring", "\xE3\x83\x94\xE3\x82\xA2\xE3\x82\xB9", "jewel", "weapon", "syringe", "prop" }))          // ピアス
			return "other";
		if (ContainsAny(k, { "\xE9\xAB\xAA", "hair", "kami", "bang", "fringe", "\xE3\x82\xA2\xE3\x83\x9B\xE6\xAF\x9B", "ponytail", "twintail" }))   // 髪 アホ毛
			return "hair";
		if (!ContainsAny(k, { "lash", "brow", "\xE3\x81\xBE\xE3\x81\xA4", "\xE7\x9C\x89" }) &&   // まつ 眉
		    ContainsAny(k, { "\xE7\x9B\xAE", "eye", "\xE7\x9E\xB3", "shirome", "hitomi", "iris", "pupil", "\xE3\x83\x8F\xE3\x82\xA4\xE3\x83\xA9\xE3\x82\xA4\xE3\x83\x88", "highlight" }))   // 目 瞳 ハイライト
			return "eyes";
		if (ContainsAny(k, { "\xE9\xA1\x94", "face", "kao", "\xE8\x82\x8C", "skin", "hada", "\xE4\xBD\x93", "body", "\xE9\xA0\xAC", "cheek",   // 顔 肌 体 頬
		                     "\xE5\x8F\xA3", "mouth", "\xE6\xAD\xAF", "teeth", "tooth", "\xE8\x88\x8C", "tongue", "\xE7\x9C\x89", "brow",   // 口 歯 舌 眉
		                     "\xE3\x81\xBE\xE3\x81\xA4", "lash", "\xE8\xA1\xA8\xE6\x83\x85", "hyojo", "hyoujou", "facial", "\xE6\xB6\x99", "tear",   // まつ 表情 涙
		                     "blush", "\xE7\x85\xA7" }))   // 照
			return "skin";
		if (ContainsAny(k, { "\xE6\x9C\x8D", "cloth", "\xE3\x82\xB9\xE3\x82\xAB\xE3\x83\xBC\xE3\x83\x88", "skirt", "shirt", "\xE3\x82\xB7\xE3\x83\xA3\xE3\x83\x84",   // 服 スカート シャツ
		                     "coat", "\xE3\x82\xB3\xE3\x83\xBC\xE3\x83\x88", "outer", "\xE3\x82\xA2\xE3\x82\xA6\xE3\x82\xBF\xE3\x83\xBC", "jacket", "pants",   // コート アウター
		                     "\xE3\x83\x91\xE3\x83\xB3\xE3\x83\x84", "tights", "\xE3\x82\xBF\xE3\x82\xA4\xE3\x83\x84", "sock", "\xE3\x82\xBD\xE3\x83\x83\xE3\x82\xAF\xE3\x82\xB9",   // パンツ タイツ ソックス
		                     "\xE9\x9D\xB4", "shoe", "boot", "\xE3\x83\x96\xE3\x83\xBC\xE3\x83\x84", "glove", "\xE6\x89\x8B\xE8\xA2\x8B", "dress",   // 靴 ブーツ 手袋
		                     "\xE3\x83\x89\xE3\x83\xAC\xE3\x82\xB9", "fur", "scarf", "\xE3\x82\xB9\xE3\x82\xAB\xE3\x83\xBC\xE3\x83\x95", "tie",   // ドレス スカーフ
		                     "\xE3\x83\x8D\xE3\x82\xAF\xE3\x82\xBF\xE3\x82\xA4", "ribbon", "\xE3\x83\xAA\xE3\x83\x9C\xE3\x83\xB3", "hood", "\xE5\xB8\xBD", "hat",   // ネクタイ リボン 帽
		                     "cape", "\xE3\x83\x9E\xE3\x83\xB3\xE3\x83\x88", "\xE8\xA5\x9F", "collar", "sleeve", "\xE8\xA2\x96", "belt",   // マント 襟 袖
		                     "\xE3\x83\x99\xE3\x83\xAB\xE3\x83\x88", "uniform", "\xE8\xA1\xA3" }))   // ベルト 衣
			return "clothes";
		return std::string();
	};
	std::string g = byText(Lower(names));
	if (g.empty())
	{
		// the texture's file name only (a folder such as "texture/TGA" says nothing)
		std::string t = Lower(texture);
		const std::size_t slash = t.find_last_of("/\\");
		if (slash != std::string::npos)
			t = t.substr(slash + 1);
		g = byText(t);
	}
	if (g.empty())
		g = faceSkin ? "skin" : "other";
	return g;
}

// ------------------------------------------------------------------------------------------------ baseline of the outline parameters

inline float SrgbToLinearLook(float c)
{
	c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

//! The outline values the converter writes for a PMX material (Converter.cpp WriteMaterialFile): edge flag 0x10 -> Outline Edge,
//! edge colour (sRGB) -> Outline Color (linear, alpha 1), edge alpha -> Outline Opacity, 3 x edge size -> Outline Width (1..8).
inline void OutlineBaseline(unsigned pmxFlags, const float edgeColor[4], float edgeSize, ValueMap& out)
{
	out["OutlineEdge"] = Value((pmxFlags & 0x10u) ? 1.0f : 0.0f);
	out["OutlineColor"] = Value(SrgbToLinearLook(edgeColor[0]), SrgbToLinearLook(edgeColor[1]), SrgbToLinearLook(edgeColor[2]), 1.0f);
	const float a = edgeColor[3] < 0.0f ? 0.0f : edgeColor[3] > 1.0f ? 1.0f : edgeColor[3];
	out["OutlineOpacity"] = Value(a);
	float w = 3.0f * edgeSize;
	w = w < 1.0f ? 1.0f : w > 8.0f ? 8.0f : w;
	out["OutlineWidth"] = Value(w);
}

// ------------------------------------------------------------------------------------------------ text

//! Shortest of %.6g / %.9g that reads back as the same float.
inline std::string NumberText(float f)
{
	char buf[32];
	snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(f));
	if (std::strtof(buf, nullptr) != f)
		snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(f));
	return buf;
}

//! The text of a value in a .mtl PublicParams attribute ("1.5", "0.1,0.2,0.3,1").
inline std::string MtlText(const Value& v)
{
	std::string s;
	for (int i = 0; i < v.n; ++i)
		s += (i ? "," : "") + NumberText(v.v[i]);
	return s;
}

//! Parses a .mtl attribute ("1.5" or "a,b,c[,d]") into a value with `n` components (missing ones 0, alpha 1 for n = 4).
inline Value ParseMtlText(const std::string& s, int n)
{
	Value v;
	v.n = n < 1 ? 1 : n > 4 ? 4 : n;
	if (v.n == 4)
		v.v[3] = 1.0f;
	const char* p = s.c_str();
	for (int i = 0; i < v.n && *p; ++i)
	{
		char* end = nullptr;
		v.v[i] = std::strtof(p, &end);
		if (end == p)
			break;
		p = end;
		while (*p == ',' || *p == ' ')
			++p;
	}
	return v;
}

namespace detail
{

inline std::string Quote(const std::string& s)
{
	std::string o = "\"";
	for (char c : s)
	{
		const unsigned char u = static_cast<unsigned char>(c);
		if (c == '"' || c == '\\')
		{
			o += '\\';
			o += c;
		}
		else if (u < 0x20)
		{
			char b[8];
			snprintf(b, sizeof(b), "\\u%04x", u);
			o += b;
		}
		else
			o += c;
	}
	return o + "\"";
}

inline std::string ValueText(const Value& v)
{
	if (v.n == 1)
		return NumberText(v.v[0]);
	std::string s = "[";
	for (int i = 0; i < v.n; ++i)
		s += (i ? ", " : "") + NumberText(v.v[i]);
	return s + "]";
}

inline void WriteMap(std::string& o, const ValueMap& m, const char* indent)
{
	o += "{";
	bool first = true;
	for (const auto& kv : m)
	{
		o += first ? "\n" : ",\n";
		first = false;
		o += std::string(indent) + "  " + Quote(kv.first) + ": " + ValueText(kv.second);
	}
	o += first ? "}" : "\n" + std::string(indent) + "}";
}

inline void WriteMapOfMaps(std::string& o, const std::map<std::string, ValueMap>& m)
{
	o += "{";
	bool first = true;
	for (const auto& kv : m)
	{
		o += first ? "\n" : ",\n";
		first = false;
		o += "    " + Quote(kv.first) + ": ";
		WriteMap(o, kv.second, "    ");
	}
	o += first ? "}" : "\n  }";
}

//! Minimal JSON reader for the look files: objects, arrays, strings, numbers, true / false / null.
struct Node
{
	enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
	double                                  num = 0;
	bool                                    b = false;
	std::string                             str;
	std::vector<Node>                       items;
	std::vector<std::pair<std::string, Node>> members;

	const Node* Get(const char* k) const
	{
		for (const auto& m : members)
			if (m.first == k)
				return &m.second;
		return nullptr;
	}
};

struct Parser
{
	const char* p;
	const char* end;
	std::string error;

	void Ws()
	{
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
			++p;
	}
	bool Fail(const char* what)
	{
		if (error.empty())
			error = what;
		return false;
	}
	bool String(std::string& out)
	{
		if (p >= end || *p != '"')
			return Fail("string expected");
		++p;
		while (p < end && *p != '"')
		{
			if (*p == '\\')
			{
				++p;
				if (p >= end)
					return Fail("bad escape");
				const char c = *p++;
				switch (c)
				{
				case 'n': out += '\n'; break;
				case 't': out += '\t'; break;
				case 'r': out += '\r'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'u':
				{
					if (end - p < 4)
						return Fail("bad \\u escape");
					const unsigned cp = static_cast<unsigned>(std::strtoul(std::string(p, p + 4).c_str(), nullptr, 16));
					p += 4;
					if (cp < 0x80)
						out += static_cast<char>(cp);
					else if (cp < 0x800)
					{
						out += static_cast<char>(0xC0 | (cp >> 6));
						out += static_cast<char>(0x80 | (cp & 0x3F));
					}
					else
					{
						out += static_cast<char>(0xE0 | (cp >> 12));
						out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
						out += static_cast<char>(0x80 | (cp & 0x3F));
					}
					break;
				}
				default: out += c; break;
				}
			}
			else
				out += *p++;
		}
		if (p >= end)
			return Fail("unterminated string");
		++p;
		return true;
	}
	bool Parse(Node& n, int depth)
	{
		if (depth > 16)
			return Fail("nested too deep");
		Ws();
		if (p >= end)
			return Fail("unexpected end");
		if (*p == '{')
		{
			n.kind = Node::Object;
			++p;
			Ws();
			if (p < end && *p == '}')
			{
				++p;
				return true;
			}
			for (;;)
			{
				Ws();
				std::string key;
				if (!String(key))
					return false;
				Ws();
				if (p >= end || *p != ':')
					return Fail("':' expected");
				++p;
				Node v;
				if (!Parse(v, depth + 1))
					return false;
				n.members.emplace_back(key, std::move(v));
				Ws();
				if (p < end && *p == ',')
				{
					++p;
					continue;
				}
				if (p < end && *p == '}')
				{
					++p;
					return true;
				}
				return Fail("',' or '}' expected");
			}
		}
		if (*p == '[')
		{
			n.kind = Node::Array;
			++p;
			Ws();
			if (p < end && *p == ']')
			{
				++p;
				return true;
			}
			for (;;)
			{
				Node v;
				if (!Parse(v, depth + 1))
					return false;
				n.items.push_back(std::move(v));
				Ws();
				if (p < end && *p == ',')
				{
					++p;
					continue;
				}
				if (p < end && *p == ']')
				{
					++p;
					return true;
				}
				return Fail("',' or ']' expected");
			}
		}
		if (*p == '"')
		{
			n.kind = Node::String;
			return String(n.str);
		}
		if (end - p >= 4 && !std::strncmp(p, "true", 4))
		{
			n.kind = Node::Bool;
			n.b = true;
			p += 4;
			return true;
		}
		if (end - p >= 5 && !std::strncmp(p, "false", 5))
		{
			n.kind = Node::Bool;
			p += 5;
			return true;
		}
		if (end - p >= 4 && !std::strncmp(p, "null", 4))
		{
			p += 4;
			return true;
		}
		const char* start = p;
		while (p < end && (std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'))
			++p;
		if (p == start)
			return Fail("value expected");
		n.kind = Node::Number;
		n.num = std::strtod(std::string(start, p).c_str(), nullptr);
		return true;
	}
};

inline bool ReadValue(const Node& n, Value& v)
{
	if (n.kind == Node::Number)
	{
		v = Value(static_cast<float>(n.num));
		return true;
	}
	if (n.kind == Node::Bool)
	{
		v = Value(n.b ? 1.0f : 0.0f);
		return true;
	}
	if (n.kind == Node::Array && !n.items.empty() && n.items.size() <= 4)
	{
		v = Value();
		v.n = static_cast<int>(n.items.size());
		for (std::size_t i = 0; i < n.items.size(); ++i)
			v.v[i] = n.items[i].kind == Node::Number ? static_cast<float>(n.items[i].num) : 0.0f;
		return true;
	}
	return false;
}

inline void ReadMap(const Node* n, ValueMap& out)
{
	if (!n || n->kind != Node::Object)
		return;
	for (const auto& m : n->members)
	{
		Value v;
		if (ReadValue(m.second, v))
			out[m.first] = v;
	}
}

inline void ReadMapOfMaps(const Node* n, std::map<std::string, ValueMap>& out)
{
	if (!n || n->kind != Node::Object)
		return;
	for (const auto& m : n->members)
	{
		ValueMap vm;
		ReadMap(&m.second, vm);
		if (!vm.empty())
			out[m.first] = vm;
	}
}

} // namespace detail

static const char* const kSchema = "mmd-material-look";
static const char* const kPresetSchema = "mmd-material-look-preset";

//! The sidecar text (or a preset's when `presetName` is given: character and groups only).
inline std::string Write(const Look& l, const char* presetName = nullptr)
{
	using namespace detail;
	std::string o = "{\n  \"schema\": " + Quote(presetName ? kPresetSchema : kSchema) + ",\n  \"version\": 1,\n";
	if (presetName)
		o += "  \"name\": " + Quote(presetName) + ",\n";
	o += "  \"character\": ";
	WriteMap(o, l.character, "  ");
	o += ",\n  \"groups\": ";
	WriteMapOfMaps(o, l.groups);
	if (!presetName)
	{
		o += ",\n  \"materials\": ";
		WriteMapOfMaps(o, l.materials);
		o += ",\n  \"assign\": {";
		bool first = true;
		for (const auto& kv : l.assign)
		{
			o += first ? "\n" : ",\n";
			first = false;
			o += "    " + Quote(kv.first) + ": " + Quote(kv.second);
		}
		o += first ? "}" : "\n  }";
		o += ",\n  \"moved\": [";
		first = true;
		for (const std::string& m : l.moved)
		{
			o += (first ? "" : ", ") + Quote(m);
			first = false;
		}
		o += "]";
	}
	o += "\n}\n";
	return o;
}

//! Reads a sidecar or a preset (a preset gives character and groups; `name` gets its name). False with `error` on bad text or
//! another schema.
inline bool Read(const std::string& text, Look& out, std::string& error, std::string* name = nullptr)
{
	using namespace detail;
	out = Look();
	Parser ps{ text.data(), text.data() + text.size(), std::string() };
	Node   root;
	if (!ps.Parse(root, 0))
	{
		error = "not JSON: " + ps.error;
		return false;
	}
	if (root.kind != Node::Object)
	{
		error = "not a JSON object";
		return false;
	}
	const Node* schema = root.Get("schema");
	const bool  preset = schema && schema->str == kPresetSchema;
	if (!schema || (schema->str != kSchema && !preset))
	{
		error = "schema is not mmd-material-look";
		return false;
	}
	if (name)
	{
		const Node* n = root.Get("name");
		*name = n ? n->str : std::string();
	}
	ReadMap(root.Get("character"), out.character);
	ReadMapOfMaps(root.Get("groups"), out.groups);
	for (auto it = out.groups.begin(); it != out.groups.end();)
		it = IsGroup(it->first) ? std::next(it) : out.groups.erase(it);
	if (!preset)
	{
		ReadMapOfMaps(root.Get("materials"), out.materials);
		if (const Node* a = root.Get("assign"))
			for (const auto& m : a->members)
				if (m.second.kind == Node::String && IsGroup(m.second.str))
					out.assign[m.first] = m.second.str;
		if (const Node* mv = root.Get("moved"))
			for (const Node& n : mv->items)
				if (n.kind == Node::String)
					out.moved.insert(n.str);
	}
	return true;
}

// ------------------------------------------------------------------------------------------------ .mtl PublicParams

//! Puts the look's resolved values into the PublicParams attribute list of one sub-material (name -> text, in order): an attribute
//! already there gets the new text, a missing one is appended. Values the look does not set are left as they are. Returns the
//! number of attributes set.
inline int ApplyToParams(const Look& l, const std::string& material, const std::string& group, std::vector<std::pair<std::string, std::string>>& attrs)
{
	std::set<std::string> params;
	for (const auto& kv : l.character)
		params.insert(kv.first);
	if (auto gi = l.groups.find(group); gi != l.groups.end())
		for (const auto& kv : gi->second)
			params.insert(kv.first);
	if (auto mi = l.materials.find(material); mi != l.materials.end())
		for (const auto& kv : mi->second)
			params.insert(kv.first);
	int set = 0;
	for (const std::string& p : params)
	{
		Value v;
		if (!Resolve(l, material, group, p, &v))
			continue;
		const std::string text = MtlText(v);
		bool found = false;
		for (auto& a : attrs)
			if (a.first == p)
			{
				a.second = text;
				found = true;
			}
		if (!found)
			attrs.emplace_back(p, text);
		++set;
	}
	return set;
}

} // namespace look
} // namespace mmd
