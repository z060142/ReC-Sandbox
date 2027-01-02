// MmdCore - UTF-8 paths and file I/O. All paths in the API are UTF-8 std::string; they are
// converted to wide strings only at the OS boundary (model paths contain Japanese).
#pragma once

#include "Diagnostics.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mmd
{

std::string           Utf16LeToUtf8(const std::uint8_t* data, std::size_t byteCount, bool* pValid = nullptr);
std::wstring          Utf8ToWide(const std::string& s);
std::string           WideToUtf8(const std::wstring& s);
bool                  IsValidUtf8(const std::string& s);

std::filesystem::path PathFromUtf8(const std::string& utf8);
std::string           PathToUtf8(const std::filesystem::path& p);

Expected<std::vector<std::uint8_t>> ReadFileBytes(const std::string& utf8Path);
//! Writes via a temporary file in the same folder and renames it into place.
Expected<bool>        WriteFileBytes(const std::string& utf8Path, const void* data, std::size_t size);
Expected<bool>        WriteFileText(const std::string& utf8Path, const std::string& text);
Expected<bool>        CreateDirectories(const std::string& utf8Path);

//! Resolves a PMX-style relative path ("..\\texture\\TGA\\a.tga") against baseDir. Separators may be
//! '\\' or '/'; every component is matched case-insensitively against the directory listing when an
//! exact match does not exist. Returns an empty string when the file cannot be found.
std::string           ResolvePathCaseInsensitive(const std::string& baseDirUtf8, const std::string& relativeUtf8);

} // namespace mmd
