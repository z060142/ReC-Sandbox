// MmdCore - tiny deterministic JSON writer (UTF-8 in, UTF-8 out, keys in call order).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

class JsonWriter
{
public:
	explicit JsonWriter(bool pretty = true) : m_pretty(pretty) {}

	JsonWriter& BeginObject();
	JsonWriter& EndObject();
	JsonWriter& BeginArray();
	JsonWriter& EndArray();
	JsonWriter& Key(const char* key);

	JsonWriter& String(const std::string& v);
	JsonWriter& Int(std::int64_t v);
	JsonWriter& UInt(std::uint64_t v);
	JsonWriter& Float(double v); //!< shortest round-trip form for float32 data, deterministic
	JsonWriter& Bool(bool v);
	JsonWriter& Null();

	JsonWriter& Vec(const float* v, int n); //!< compact numeric array on one line
	template<class It> JsonWriter& IntArray(It begin, It end) //!< compact integer array on one line
	{
		BeforeValue();
		m_out.push_back('[');
		bool first = true;
		for (It it = begin; it != end; ++it)
		{
			if (!first)
				m_out.push_back(',');
			first = false;
			m_out += std::to_string(static_cast<long long>(*it));
		}
		m_out.push_back(']');
		return *this;
	}

	const std::string& Str() const { return m_out; }

	static std::string Escape(const std::string& s);
	static std::string FormatFloat(double v);

private:
	void BeforeValue();
	void NewLine();

	struct Level
	{
		bool isArray = false;
		bool first = true;
	};
	std::string        m_out;
	std::vector<Level> m_stack;
	bool               m_pretty;
	bool               m_afterKey = false;
};

} // namespace mmd
