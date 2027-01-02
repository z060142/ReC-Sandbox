#include "MmdCore/Sjis.h"

#include "MmdCore/FileIo.h"

#if defined(_WIN32)
	#define WIN32_LEAN_AND_MEAN
	#include <windows.h>
#else
	#error "Sjis.cpp: only the Windows code page 932 converter is implemented"
#endif

#include <vector>

namespace mmd
{

namespace
{
constexpr UINT kCodePage932 = 932;

//! Strict decode; returns false if any sequence is invalid (including a trailing lead byte).
bool DecodeStrict(const std::uint8_t* data, std::size_t n, std::wstring& out)
{
	out.clear();
	if (n == 0)
		return true;
	const int len = MultiByteToWideChar(kCodePage932, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(data), static_cast<int>(n), nullptr, 0);
	if (len <= 0)
		return false;
	out.resize(static_cast<std::size_t>(len));
	return MultiByteToWideChar(kCodePage932, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(data), static_cast<int>(n), out.data(), len) == len;
}
} // namespace

std::string SjisFieldToUtf8(const std::uint8_t* data, std::size_t fieldSize, bool* pValid)
{
	std::size_t n = 0;
	while (n < fieldSize && data[n] != 0)
		++n;
	std::wstring w;
	// A name cut at the field limit can end in half a double-byte character: drop it (one byte).
	for (std::size_t drop = 0; drop <= 1 && drop <= n; ++drop)
	{
		if (DecodeStrict(data, n - drop, w))
		{
			if (pValid)
				*pValid = true;
			return WideToUtf8(w);
		}
	}
	if (pValid)
		*pValid = false;
	const int len = MultiByteToWideChar(kCodePage932, 0, reinterpret_cast<const char*>(data), static_cast<int>(n), nullptr, 0);
	w.assign(static_cast<std::size_t>(len > 0 ? len : 0), L'\0');
	if (len > 0)
		MultiByteToWideChar(kCodePage932, 0, reinterpret_cast<const char*>(data), static_cast<int>(n), w.data(), len);
	return WideToUtf8(w);
}

std::string Utf8ToSjis(const std::string& utf8, bool* pExact)
{
	const std::wstring w = Utf8ToWide(utf8);
	if (pExact)
		*pExact = true;
	if (w.empty())
		return std::string();
	BOOL      usedDefault = FALSE;
	const int len = WideCharToMultiByte(kCodePage932, WC_NO_BEST_FIT_CHARS, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, &usedDefault);
	if (len <= 0)
	{
		if (pExact)
			*pExact = false;
		return std::string();
	}
	std::string out(static_cast<std::size_t>(len), '\0');
	usedDefault = FALSE;
	WideCharToMultiByte(kCodePage932, WC_NO_BEST_FIT_CHARS, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, &usedDefault);
	if (pExact && usedDefault)
		*pExact = false;
	return out;
}

std::string TruncateLikeVmdField(const std::string& utf8, std::size_t fieldSize)
{
	bool              exact = false;
	const std::string sjis = Utf8ToSjis(utf8, &exact);
	if (!exact)
		return std::string();
	std::vector<std::uint8_t> field(fieldSize, 0);
	for (std::size_t i = 0; i < fieldSize && i < sjis.size(); ++i)
		field[i] = static_cast<std::uint8_t>(sjis[i]);
	return SjisFieldToUtf8(field.data(), fieldSize);
}

} // namespace mmd
