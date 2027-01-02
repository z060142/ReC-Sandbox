#include "MmdCore/Json.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace mmd
{

std::string JsonWriter::Escape(const std::string& s)
{
	std::string out;
	out.reserve(s.size() + 2);
	for (char ch : s)
	{
		const auto c = static_cast<unsigned char>(ch);
		switch (c)
		{
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		default:
			if (c < 0x20)
			{
				char buf[8];
				std::snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			}
			else
			{
				out.push_back(ch);
			}
		}
	}
	return out;
}

std::string JsonWriter::FormatFloat(double v)
{
	if (!std::isfinite(v))
		return "null";
	const float f = static_cast<float>(v);
	if (f == 0.0f)
		return "0";
	char buf[64];
	const auto res = std::to_chars(buf, buf + sizeof(buf), f);
	return std::string(buf, res.ptr);
}

void JsonWriter::NewLine()
{
	if (!m_pretty)
		return;
	m_out.push_back('\n');
	m_out.append(m_stack.size(), ' ');
}

void JsonWriter::BeforeValue()
{
	if (m_afterKey)
	{
		m_afterKey = false;
		return;
	}
	if (!m_stack.empty())
	{
		Level& l = m_stack.back();
		if (!l.first)
			m_out.push_back(',');
		l.first = false;
		NewLine();
	}
}

JsonWriter& JsonWriter::BeginObject()
{
	BeforeValue();
	m_out.push_back('{');
	m_stack.push_back(Level{ false, true });
	return *this;
}

JsonWriter& JsonWriter::EndObject()
{
	const bool empty = m_stack.back().first;
	m_stack.pop_back();
	if (!empty)
		NewLine();
	m_out.push_back('}');
	return *this;
}

JsonWriter& JsonWriter::BeginArray()
{
	BeforeValue();
	m_out.push_back('[');
	m_stack.push_back(Level{ true, true });
	return *this;
}

JsonWriter& JsonWriter::EndArray()
{
	const bool empty = m_stack.back().first;
	m_stack.pop_back();
	if (!empty)
		NewLine();
	m_out.push_back(']');
	return *this;
}

JsonWriter& JsonWriter::Key(const char* key)
{
	BeforeValue();
	m_out.push_back('"');
	m_out += Escape(key);
	m_out += m_pretty ? "\": " : "\":";
	m_afterKey = true;
	return *this;
}

JsonWriter& JsonWriter::String(const std::string& v)
{
	BeforeValue();
	m_out.push_back('"');
	m_out += Escape(v);
	m_out.push_back('"');
	return *this;
}

JsonWriter& JsonWriter::Int(std::int64_t v)
{
	BeforeValue();
	m_out += std::to_string(v);
	return *this;
}

JsonWriter& JsonWriter::UInt(std::uint64_t v)
{
	BeforeValue();
	m_out += std::to_string(v);
	return *this;
}

JsonWriter& JsonWriter::Float(double v)
{
	BeforeValue();
	m_out += FormatFloat(v);
	return *this;
}

JsonWriter& JsonWriter::Bool(bool v)
{
	BeforeValue();
	m_out += v ? "true" : "false";
	return *this;
}

JsonWriter& JsonWriter::Null()
{
	BeforeValue();
	m_out += "null";
	return *this;
}

JsonWriter& JsonWriter::Vec(const float* v, int n)
{
	BeforeValue();
	m_out.push_back('[');
	for (int i = 0; i < n; ++i)
	{
		if (i)
			m_out.push_back(',');
		m_out += FormatFloat(v[i]);
	}
	m_out.push_back(']');
	return *this;
}

} // namespace mmd
