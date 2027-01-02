// MmdCore - Shift-JIS (Windows code page 932) <-> UTF-8 for VMD names.
//
// VMD stores bone and morph names in fixed 15-byte (IK names: 20-byte) Shift-JIS fields. A name that
// was longer than the field arrives cut, sometimes in the middle of a double-byte character; bytes
// after the first NUL are garbage. Code page 932 is the same table Python calls "cp932".
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace mmd
{

//! Decodes a fixed-size Shift-JIS field: stops at the first NUL, drops a trailing half double-byte
//! character. pValid (optional) is false when some byte sequence could not be decoded (it is then
//! decoded with replacement characters).
std::string SjisFieldToUtf8(const std::uint8_t* data, std::size_t fieldSize, bool* pValid = nullptr);

//! Encodes UTF-8 as Shift-JIS. pExact (optional) is false when a character has no Shift-JIS form.
std::string Utf8ToSjis(const std::string& utf8, bool* pExact = nullptr);

//! How a name looks after being stored in a VMD field of fieldSize bytes and read back: encoded,
//! cut to fieldSize bytes, decoded with a trailing half character dropped. Empty if the name cannot
//! be encoded exactly.
std::string TruncateLikeVmdField(const std::string& utf8, std::size_t fieldSize);

} // namespace mmd
