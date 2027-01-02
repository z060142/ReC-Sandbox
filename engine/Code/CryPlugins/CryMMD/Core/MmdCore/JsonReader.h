// MmdCore - minimal JSON reader (RFC 8259 subset: no comments, UTF-8 input), used to read the
// stage-1 sidecar back. Numbers keep their source text so float32 values written in shortest
// round-trip form are read back bit-exactly with AsFloat().
#pragma once

#include "Diagnostics.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mmd
{

class JsonValue
{
public:
	enum class Type { Null, Bool, Number, String, Array, Object };

	Type Kind() const { return m_type; }
	bool IsNull() const   { return m_type == Type::Null; }
	bool IsBool() const   { return m_type == Type::Bool; }
	bool IsNumber() const { return m_type == Type::Number; }
	bool IsString() const { return m_type == Type::String; }
	bool IsArray() const  { return m_type == Type::Array; }
	bool IsObject() const { return m_type == Type::Object; }

	bool               AsBool(bool def = false) const;
	double             AsDouble(double def = 0.0) const;
	float              AsFloat(float def = 0.0f) const; //!< parsed directly as float (exact for float32 text)
	std::int64_t       AsInt(std::int64_t def = 0) const;
	const std::string& AsString() const; //!< empty for non-strings

	std::size_t      Size() const; //!< array or object element count
	const JsonValue& operator[](std::size_t i) const; //!< array element; a Null value when out of range
	const JsonValue& Get(const char* key) const;      //!< object member; a Null value when missing
	bool             Has(const char* key) const;
	const std::vector<std::pair<std::string, JsonValue>>& Members() const { return m_members; }
	const std::vector<JsonValue>&                         Items() const   { return m_items; }

	static Expected<JsonValue> Parse(const std::string& text);

private:
	friend class JsonParser;
	Type                                           m_type = Type::Null;
	bool                                           m_bool = false;
	std::string                                    m_text; //!< string value, or number text
	std::vector<JsonValue>                         m_items;
	std::vector<std::pair<std::string, JsonValue>> m_members;
};

} // namespace mmd
