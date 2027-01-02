// MmdCore - ASCII names for joints, morphs, materials and files.
//
// Every name the engine or the asset system sees is [A-Za-z0-9_], has no dot, is unique and is
// stable across runs. Order of preference:
//   1. built-in dictionary for standard MMD Japanese names (own table: whole-name first, then
//      word-level; a leading 左/右 becomes a _L/_R suffix);
//   2. the PMX English name, if it is clean ASCII;
//   3. the PMX local name, if it is clean ASCII (many models use ASCII names there);
//   4. <prefix>_<pmxIndex>.
// The original names are kept in the sidecar.
#pragma once

#include <cstdint>
#include <set>
#include <string>

namespace mmd
{

std::uint32_t Crc32(const std::string& s);          //!< zlib CRC-32 (= CCrc32::Compute)
std::uint32_t Crc32Lowercase(const std::string& s); //!< CCrc32::ComputeLowercase (ASCII A-Z folded)

enum class NameSource
{
	Dictionary,
	English,
	Local,
	Fallback,
	Fixed, //!< synthetic names (mmd_root, morph joints)
};

const char* NameSourceName(NameSource s);

//! Maps any printable-ASCII string to [A-Za-z0-9_] (other characters become '_', runs collapse,
//! leading/trailing '_' trimmed). Returns empty when the input holds a non-ASCII or control byte or
//! nothing alphanumeric survives.
std::string SanitizeAscii(const std::string& utf8);

//! MMD name normaliser: half-width katakana -> full-width (voiced marks merged), full-width ASCII
//! letters/digits/symbols -> ASCII, ideographic space -> ' '. UTF-8 in and out. Used before every
//! dictionary lookup; VMD bone/morph name matching must use the same function.
std::string NormalizeMmdName(const std::string& utf8);

//! Dictionary translation of a Japanese MMD name: a leading 左/右 becomes a trailing
//! _L/_R, then the whole-name dictionary, then word-level fallback. Returns empty when the name is
//! plain ASCII or any character stays untranslated. pWholeName reports a whole-name hit.
std::string TranslateName(const std::string& utf8, bool* pWholeName = nullptr);

struct NameChoice
{
	std::string ascii;
	NameSource  source = NameSource::Fallback;
};

//! Picks the preferred (not yet unique) ASCII name.
NameChoice ChooseName(const std::string& local, const std::string& english, const char* fallbackPrefix, int pmxIndex);

//! Hands out unique names: unique by case-insensitive spelling and by both CRC32 variants the
//! engine uses (lower-case CRC for name lookup, case-sensitive CRC for controller ids).
class NameAllocator
{
public:
	//! Returns true if the exact name was free and is now taken.
	bool        TryTake(const std::string& name);
	bool        IsFree(const std::string& name) const;
	//! Takes base, or base_<pmxIndex>, or base_<pmxIndex>_<n>.
	std::string TakeUnique(const std::string& base, int pmxIndex);

private:
	std::set<std::string>   m_lower;
	std::set<std::uint32_t> m_crcLower;
	std::set<std::uint32_t> m_crc;
};

constexpr std::size_t kMaxAsciiNameLength = 64;

} // namespace mmd
