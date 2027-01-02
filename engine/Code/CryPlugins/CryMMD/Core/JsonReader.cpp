#include "MmdCore/JsonReader.h"

#include <charconv>
#include <cstdlib>
#include <cstring>

namespace mmd
{

namespace
{
const JsonValue& NullValue()
{
	static const JsonValue v; // immutable, shared; no mutable global state
	return v;
}

void AppendUtf8(std::string& out, std::uint32_t cp)
{
	if (cp < 0x80)
		out.push_back(static_cast<char>(cp));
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
} // namespace

class JsonParser
{
public:
	explicit JsonParser(const std::string& s) : m_s(s) {}

	bool ParseDocument(JsonValue& out)
	{
		SkipWs();
		if (!ParseValue(out, 0))
			return false;
		SkipWs();
		if (m_o != m_s.size())
			return Fail("unexpected data after the JSON value");
		return true;
	}

	std::string error;
	std::size_t errorOffset = 0;

private:
	bool Fail(const char* msg)
	{
		if (error.empty())
		{
			error = msg;
			errorOffset = m_o;
		}
		return false;
	}
	void SkipWs()
	{
		while (m_o < m_s.size() && (m_s[m_o] == ' ' || m_s[m_o] == '\n' || m_s[m_o] == '\r' || m_s[m_o] == '\t'))
			++m_o;
	}
	bool Literal(const char* lit)
	{
		const std::size_t n = std::strlen(lit);
		if (m_s.compare(m_o, n, lit) != 0)
			return Fail("invalid literal");
		m_o += n;
		return true;
	}
	bool Hex4(std::uint32_t& v)
	{
		if (m_o + 4 > m_s.size())
			return Fail("truncated \\u escape");
		v = 0;
		for (int i = 0; i < 4; ++i)
		{
			const char c = m_s[m_o++];
			v <<= 4;
			if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
			else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
			else return Fail("invalid \\u escape");
		}
		return true;
	}
	bool ParseString(std::string& out)
	{
		++m_o; // opening quote
		out.clear();
		while (m_o < m_s.size())
		{
			const char c = m_s[m_o++];
			if (c == '"')
				return true;
			if (static_cast<unsigned char>(c) < 0x20)
				return Fail("control character in string");
			if (c != '\\')
			{
				out.push_back(c);
				continue;
			}
			if (m_o >= m_s.size())
				break;
			const char e = m_s[m_o++];
			switch (e)
			{
			case '"': out.push_back('"'); break;
			case '\\': out.push_back('\\'); break;
			case '/': out.push_back('/'); break;
			case 'b': out.push_back('\b'); break;
			case 'f': out.push_back('\f'); break;
			case 'n': out.push_back('\n'); break;
			case 'r': out.push_back('\r'); break;
			case 't': out.push_back('\t'); break;
			case 'u':
			{
				std::uint32_t cp = 0;
				if (!Hex4(cp))
					return false;
				if (cp >= 0xD800 && cp <= 0xDBFF)
				{
					std::uint32_t lo = 0;
					if (m_o + 2 > m_s.size() || m_s[m_o] != '\\' || m_s[m_o + 1] != 'u')
						return Fail("lone surrogate");
					m_o += 2;
					if (!Hex4(lo) || lo < 0xDC00 || lo > 0xDFFF)
						return Fail("invalid surrogate pair");
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				AppendUtf8(out, cp);
				break;
			}
			default:
				return Fail("invalid escape");
			}
		}
		return Fail("unterminated string");
	}
	bool ParseValue(JsonValue& v, int depth)
	{
		if (depth > 256)
			return Fail("nesting too deep");
		if (m_o >= m_s.size())
			return Fail("unexpected end of input");
		const char c = m_s[m_o];
		if (c == '{')
		{
			v.m_type = JsonValue::Type::Object;
			++m_o;
			SkipWs();
			if (m_o < m_s.size() && m_s[m_o] == '}')
			{
				++m_o;
				return true;
			}
			for (;;)
			{
				SkipWs();
				if (m_o >= m_s.size() || m_s[m_o] != '"')
					return Fail("expected a member name");
				std::string key;
				if (!ParseString(key))
					return false;
				SkipWs();
				if (m_o >= m_s.size() || m_s[m_o] != ':')
					return Fail("expected ':'");
				++m_o;
				SkipWs();
				v.m_members.emplace_back(std::move(key), JsonValue());
				if (!ParseValue(v.m_members.back().second, depth + 1))
					return false;
				SkipWs();
				if (m_o < m_s.size() && m_s[m_o] == ',')
				{
					++m_o;
					continue;
				}
				if (m_o < m_s.size() && m_s[m_o] == '}')
				{
					++m_o;
					return true;
				}
				return Fail("expected ',' or '}'");
			}
		}
		if (c == '[')
		{
			v.m_type = JsonValue::Type::Array;
			++m_o;
			SkipWs();
			if (m_o < m_s.size() && m_s[m_o] == ']')
			{
				++m_o;
				return true;
			}
			for (;;)
			{
				SkipWs();
				v.m_items.emplace_back();
				if (!ParseValue(v.m_items.back(), depth + 1))
					return false;
				SkipWs();
				if (m_o < m_s.size() && m_s[m_o] == ',')
				{
					++m_o;
					continue;
				}
				if (m_o < m_s.size() && m_s[m_o] == ']')
				{
					++m_o;
					return true;
				}
				return Fail("expected ',' or ']'");
			}
		}
		if (c == '"')
		{
			v.m_type = JsonValue::Type::String;
			return ParseString(v.m_text);
		}
		if (c == 't')
		{
			v.m_type = JsonValue::Type::Bool;
			v.m_bool = true;
			return Literal("true");
		}
		if (c == 'f')
		{
			v.m_type = JsonValue::Type::Bool;
			v.m_bool = false;
			return Literal("false");
		}
		if (c == 'n')
		{
			v.m_type = JsonValue::Type::Null;
			return Literal("null");
		}
		if (c == '-' || (c >= '0' && c <= '9'))
		{
			const std::size_t start = m_o;
			if (m_s[m_o] == '-')
				++m_o;
			while (m_o < m_s.size() && ((m_s[m_o] >= '0' && m_s[m_o] <= '9') || m_s[m_o] == '.' || m_s[m_o] == 'e' || m_s[m_o] == 'E' ||
			                            m_s[m_o] == '+' || m_s[m_o] == '-'))
				++m_o;
			v.m_type = JsonValue::Type::Number;
			v.m_text = m_s.substr(start, m_o - start);
			double d = 0.0;
			const auto r = std::from_chars(v.m_text.data(), v.m_text.data() + v.m_text.size(), d);
			if (r.ec != std::errc() || r.ptr != v.m_text.data() + v.m_text.size())
				return Fail("invalid number");
			return true;
		}
		return Fail("unexpected character");
	}

	const std::string& m_s;
	std::size_t        m_o = 0;
};

bool JsonValue::AsBool(bool def) const { return m_type == Type::Bool ? m_bool : def; }

double JsonValue::AsDouble(double def) const
{
	if (m_type != Type::Number)
		return def;
	double d = def;
	std::from_chars(m_text.data(), m_text.data() + m_text.size(), d);
	return d;
}

float JsonValue::AsFloat(float def) const
{
	if (m_type != Type::Number)
		return def;
	float f = def;
	std::from_chars(m_text.data(), m_text.data() + m_text.size(), f);
	return f;
}

std::int64_t JsonValue::AsInt(std::int64_t def) const
{
	if (m_type != Type::Number)
		return def;
	std::int64_t i = def;
	const auto   r = std::from_chars(m_text.data(), m_text.data() + m_text.size(), i);
	if (r.ec != std::errc() || r.ptr != m_text.data() + m_text.size())
		return static_cast<std::int64_t>(AsDouble(static_cast<double>(def)));
	return i;
}

const std::string& JsonValue::AsString() const
{
	static const std::string empty;
	return m_type == Type::String ? m_text : empty;
}

std::size_t JsonValue::Size() const
{
	return m_type == Type::Array ? m_items.size() : (m_type == Type::Object ? m_members.size() : 0);
}

const JsonValue& JsonValue::operator[](std::size_t i) const
{
	return (m_type == Type::Array && i < m_items.size()) ? m_items[i] : NullValue();
}

const JsonValue& JsonValue::Get(const char* key) const
{
	if (m_type == Type::Object)
		for (const auto& m : m_members)
			if (m.first == key)
				return m.second;
	return NullValue();
}

bool JsonValue::Has(const char* key) const
{
	if (m_type == Type::Object)
		for (const auto& m : m_members)
			if (m.first == key)
				return true;
	return false;
}

Expected<JsonValue> JsonValue::Parse(const std::string& text)
{
	JsonParser p(text);
	JsonValue  v;
	if (!p.ParseDocument(v))
		return Error{ "MMD-JSON", "JSON parse error at offset " + std::to_string(p.errorOffset) + ": " + p.error };
	return v;
}

} // namespace mmd
