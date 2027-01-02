// Minimal streaming JSON writer for the CryMMD self-test dumps. Output only; no parsing.
#pragma once

#include <string>
#include <vector>
#include <cstdio>

namespace CryMMD
{

class CJsonWriter
{
public:
	void BeginObject(const char* key = nullptr) { Key(key); m_out += '{'; m_first.push_back(true); }
	void EndObject()                            { m_out += '}'; m_first.pop_back(); }
	void BeginArray(const char* key = nullptr)  { Key(key); m_out += '['; m_first.push_back(true); }
	void EndArray()                             { m_out += ']'; m_first.pop_back(); }

	void String(const char* key, const char* value)
	{
		Key(key);
		Quote(value ? value : "");
	}
	void Int(const char* key, long long value)
	{
		Key(key);
		char buf[32];
		cry_sprintf(buf, "%lld", value);
		m_out += buf;
	}
	void Bool(const char* key, bool value)  { Key(key); m_out += value ? "true" : "false"; }
	void Null(const char* key)              { Key(key); m_out += "null"; }
	void Float(const char* key, double value)
	{
		Key(key);
		AppendFloat(value);
	}
	void Floats(const char* key, const float* p, int n)
	{
		BeginArray(key);
		for (int i = 0; i < n; ++i)
			Float(nullptr, p[i]);
		EndArray();
	}
	void Vec3(const char* key, const ::Vec3& v)    { const float f[3] = { v.x, v.y, v.z }; Floats(key, f, 3); }
	//! Quaternion as [x, y, z, w].
	void Quat(const char* key, const ::Quat& q)    { const float f[4] = { q.v.x, q.v.y, q.v.z, q.w }; Floats(key, f, 4); }
	void QuatT(const char* key, const ::QuatT& qt)
	{
		BeginObject(key);
		Vec3("t", qt.t);
		Quat("q", qt.q);
		EndObject();
	}

	const std::string& Str() const { return m_out; }

	bool Save(const char* path) const
	{
		FILE* f = nullptr;
		if (fopen_s(&f, path, "wb") != 0 || !f)
			return false;
		const size_t written = fwrite(m_out.data(), 1, m_out.size(), f);
		fclose(f);
		return written == m_out.size();
	}

private:
	void Key(const char* key)
	{
		if (!m_first.empty())
		{
			if (!m_first.back())
				m_out += ',';
			m_first.back() = false;
		}
		if (key)
		{
			Quote(key);
			m_out += ':';
		}
	}
	void Quote(const char* s)
	{
		m_out += '"';
		for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
		{
			const unsigned char c = *p;
			if (c == '"' || c == '\\')
			{
				m_out += '\\';
				m_out += static_cast<char>(c);
			}
			else if (c < 0x20)
			{
				char buf[8];
				cry_sprintf(buf, "\\u%04x", static_cast<unsigned>(c));
				m_out += buf;
			}
			else
				m_out += static_cast<char>(c);   // UTF-8 bytes pass through
		}
		m_out += '"';
	}
	void AppendFloat(double v)
	{
		if (!(v == v) || v > 1e30 || v < -1e30)
		{
			m_out += "null";
			return;
		}
		char buf[48];
		cry_sprintf(buf, "%.9g", v);
		m_out += buf;
	}

	std::string       m_out;
	std::vector<bool> m_first;
};

} // namespace CryMMD
