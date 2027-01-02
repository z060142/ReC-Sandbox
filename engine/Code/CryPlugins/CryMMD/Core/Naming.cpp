#include "MmdCore/Naming.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

namespace mmd
{

namespace
{

std::array<std::uint32_t, 256> MakeCrcTable()
{
	std::array<std::uint32_t, 256> t{};
	for (std::uint32_t i = 0; i < 256; ++i)
	{
		std::uint32_t c = i;
		for (int k = 0; k < 8; ++k)
			c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
		t[i] = c;
	}
	return t;
}

const std::array<std::uint32_t, 256>& CrcTable()
{
	static const std::array<std::uint32_t, 256> table = MakeCrcTable();
	return table;
}

std::uint32_t CrcBytes(const std::string& s, bool lower)
{
	const auto&   t = CrcTable();
	std::uint32_t c = 0xFFFFFFFFu;
	for (char ch : s)
	{
		auto b = static_cast<std::uint8_t>(ch);
		if (lower && b >= 'A' && b <= 'Z')
			b = static_cast<std::uint8_t>(b - 'A' + 'a');
		c = t[(c ^ b) & 0xFF] ^ (c >> 8);
	}
	return c ^ 0xFFFFFFFFu;
}

std::u32string DecodeUtf8(const std::string& s)
{
	std::u32string out;
	for (std::size_t i = 0; i < s.size();)
	{
		const auto    c = static_cast<std::uint8_t>(s[i]);
		std::uint32_t cp = 0xFFFD;
		std::size_t   n = 1;
		if (c < 0x80) { cp = c; }
		else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = ((c & 0x1Fu) << 6) | (static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu); n = 2; }
		else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) { cp = ((c & 0x0Fu) << 12) | ((static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu) << 6) | (static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu); n = 3; }
		else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = ((c & 0x07u) << 18) | ((static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu) << 12) | ((static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu) << 6) | (static_cast<std::uint8_t>(s[i + 3]) & 0x3Fu); n = 4; }
		out.push_back(cp);
		i += n;
	}
	return out;
}

std::u32string U32(const char* utf8) { return DecodeUtf8(utf8); }

// Halfwidth katakana U+FF66..U+FF9D -> fullwidth.
const char32_t kHalfKana[] = {
	U'ヲ', U'ァ', U'ィ', U'ゥ', U'ェ', U'ォ', U'ャ', U'ュ', U'ョ', U'ッ', U'ー',
	U'ア', U'イ', U'ウ', U'エ', U'オ', U'カ', U'キ', U'ク', U'ケ', U'コ', U'サ', U'シ', U'ス', U'セ', U'ソ',
	U'タ', U'チ', U'ツ', U'テ', U'ト', U'ナ', U'ニ', U'ヌ', U'ネ', U'ノ', U'ハ', U'ヒ', U'フ', U'ヘ', U'ホ',
	U'マ', U'ミ', U'ム', U'メ', U'モ', U'ヤ', U'ユ', U'ヨ', U'ラ', U'リ', U'ル', U'レ', U'ロ', U'ワ', U'ン',
};

char32_t AddDakuten(char32_t c, bool handakuten)
{
	static const char32_t kVoiceable[] = { U'カ', U'キ', U'ク', U'ケ', U'コ', U'サ', U'シ', U'ス', U'セ', U'ソ',
		                                   U'タ', U'チ', U'ツ', U'テ', U'ト' };
	static const char32_t kHaRow[] = { U'ハ', U'ヒ', U'フ', U'ヘ', U'ホ' };
	for (char32_t h : kHaRow)
		if (c == h)
			return handakuten ? c + 2 : c + 1; // バ = ハ+1, パ = ハ+2
	if (handakuten)
		return 0;
	if (c == U'ウ')
		return U'ヴ';
	for (char32_t v : kVoiceable)
		if (c == v)
			return c + 1; // ガ = カ+1, ... ド = ト+1
	return 0;
}

//! Fullwidth ASCII -> ASCII, halfwidth katakana -> fullwidth (with voiced marks), ideographic space -> ' '.
std::u32string Normalize(const std::u32string& in)
{
	std::u32string out;
	for (std::size_t i = 0; i < in.size(); ++i)
	{
		char32_t c = in[i];
		if (c >= 0xFF01 && c <= 0xFF5E)
			c = c - 0xFF01 + 0x21;
		else if (c == 0x3000)
			c = U' ';
		else if (c >= 0xFF66 && c <= 0xFF9D)
		{
			c = kHalfKana[c - 0xFF66];
			if (i + 1 < in.size() && (in[i + 1] == 0xFF9E || in[i + 1] == 0xFF9F))
			{
				const char32_t voiced = AddDakuten(c, in[i + 1] == 0xFF9F);
				if (voiced)
				{
					c = voiced;
					++i;
				}
			}
		}
		out.push_back(c);
	}
	return out;
}

// Name tables. The vocabulary follows common MMD usage (the English name fields of MMD models), with Blender
// mmd_tools consulted as a reference for the bone words; the tables were compiled and arranged for this project.
// Keys are normalised with NormalizeMmdName before lookup. A leading 左/右 is stripped first and becomes a trailing _L/_R.
//
// 1) Whole-name dictionary (side prefix already removed).
const std::pair<const char*, const char*> kWholeNames[] = {
	// standard bones
	{ "操作中心", "ControlNode" }, { "全ての親", "ParentNode" }, { "センター", "Center" }, { "グルーブ", "Groove" },
	{ "腰", "Waist" }, { "腰キャンセル", "WaistCancel" }, { "下半身", "LowerBody" }, { "上半身", "UpperBody" },
	{ "上半身2", "UpperBody2" }, { "上半身3", "UpperBody3" }, { "首", "Neck" }, { "頭", "Head" }, { "両目", "Eyes" },
	{ "目", "Eye" }, { "目戻", "EyeReturn" }, { "胸", "Breast" }, { "胸上", "BreastUpper" }, { "胸上先", "BreastUpperTip" },
	{ "胸上2", "BreastUpper2" }, { "胸下", "BreastLower" }, { "胸下先", "BreastLowerTip" }, { "ムカッ", "AngerMark" },
	{ "汗", "Sweat" }, { "肩", "Shoulder" }, { "肩P", "ShoulderP" }, { "肩C", "ShoulderC" }, { "腕", "Arm" },
	{ "腕捩", "ArmTwist" }, { "ひじ", "Elbow" }, { "手捩", "WristTwist" }, { "手首", "Wrist" }, { "ダミー", "Dummy" },
	{ "親指0", "Thumb0" }, { "親指1", "Thumb1" }, { "親指2", "Thumb2" },
	{ "人指1", "IndexFinger1" }, { "人指2", "IndexFinger2" }, { "人指3", "IndexFinger3" },
	{ "中指1", "MiddleFinger1" }, { "中指2", "MiddleFinger2" }, { "中指3", "MiddleFinger3" },
	{ "薬指1", "RingFinger1" }, { "薬指2", "RingFinger2" }, { "薬指3", "RingFinger3" },
	{ "小指1", "LittleFinger1" }, { "小指2", "LittleFinger2" }, { "小指3", "LittleFinger3" },
	{ "足", "Leg" }, { "ひざ", "Knee" }, { "足首", "Ankle" }, { "つま先", "Toe" }, { "足先EX", "ToeEX" },
	{ "足IK", "LegIK" }, { "つま先IK", "ToeIK" }, { "足D", "LegD" }, { "ひざD", "KneeD" }, { "足首D", "AnkleD" },
	{ "袖", "Sleeve" },
	// common facial morphs
	{ "まばたき", "Blink" }, { "笑い", "Smile" }, { "ウィンク", "Wink" }, { "ウィンク右", "WinkRight" },
	{ "ウィンク2", "Wink2" }, { "ウィンク2右", "Wink2Right" }, { "あ", "A" }, { "い", "I" }, { "う", "U" },
	{ "え", "E" }, { "お", "O" }, { "にこり", "Cheerful" }, { "困る", "Troubled" }, { "怒り", "Angry" },
	{ "真面目", "Serious" }, { "じと目", "Jitome" }, { "びっくり", "Surprised" }, { "照れ", "Blush" },
	{ "涙", "Tears" }, { "青ざめ", "Pale" }, { "なごみ", "Calm" }, { "はぅ", "Hau" }, { "キリッ", "Kiri" },
	{ "上", "BrowUp" }, { "下", "BrowDown" }, { "前", "BrowFront" }, { "寄せ", "BrowGather" }, { "ハ", "BrowHa" },
	{ "ω", "Omega" }, { "▲", "MouthTriangle" }, { "∧", "MouthCaret" }, { "ん", "N" },
};

// 2) Word-level fallback: longest match wins at every position. Values must be ASCII. Keys are unique, so the order
//    below (grouped by body part, then sorted by value) does not change any result.
const std::pair<const char*, const char*> kTokens[] = {
	// body trunk
	{ "乳", "Breast" }, { "胸", "Breast" }, { "センター", "Center" }, { "グルーブ", "Groove" }, { "頭", "Head" }, { "尻", "Hip" },
	{ "下半身", "LowerBody" }, { "首", "Neck" }, { "上半身", "UpperBody" }, { "腰", "Waist" },
	// arm
	{ "腕", "Arm" }, { "ひじ", "Elbow" }, { "肘", "Elbow" }, { "肩", "Shoulder" }, { "手首", "Wrist" },
	// hand / fingers
	{ "手", "Hand" }, { "人差指", "IndexFinger" }, { "人指", "IndexFinger" }, { "小指", "LittleFinger" },
	{ "中指", "MiddleFinger" }, { "薬指", "RingFinger" }, { "親指", "Thumb" },
	// leg / foot
	{ "足首", "Ankle" }, { "ひざ", "Knee" }, { "膝", "Knee" }, { "足", "Leg" }, { "つま", "Toe" },
	// hair / clothes / accessories
	{ "アホ毛", "Ahoge" }, { "後髪", "BackHair" }, { "前髪", "Bangs" }, { "髪", "Hair" }, { "帽子", "Hat" }, { "裾", "Hem" },
	{ "ネクタイ", "Necktie" }, { "リボン", "Ribbon" }, { "もみあげ", "Sideburn" }, { "横髪", "SideHair" }, { "スカート", "Skirt" },
	{ "袖", "Sleeve" },
	// control / IK helpers and bone parts
	{ "調整", "Adjust" }, { "補助", "Aux" }, { "操作中心", "ControlNode" }, { "ダミー", "Dummy" }, { "親", "Parent" },
	{ "全ての親", "ParentNode" }, { "戻", "Return" }, { "根", "Root" }, { "先", "Tip" }, { "捩", "Twist" },
	// directions / sizes
	{ "後", "Back" }, { "大", "Big" }, { "下", "Down" }, { "前", "Front" }, { "内", "Inner" }, { "左", "Left" }, { "中", "Mid" },
	{ "外", "Outer" }, { "右", "Right" }, { "横", "Side" }, { "小", "Small" }, { "上", "Up" },
	// face: eyes / brows
	{ "ムカッ", "AngerMark" }, { "怒り", "Angry" }, { "まばたき", "Blink" }, { "まゆ", "Brow" }, { "眉", "Brow" },
	{ "なごみ", "Calm" }, { "カメラ", "Camera" }, { "にこり", "Cheerful" }, { "絶望", "Despair" }, { "拡大", "Enlarge" },
	{ "目", "Eye" }, { "目頭", "EyeInnerCorner" }, { "目尻", "EyeOuterCorner" }, { "両目", "Eyes" }, { "寄せ", "Gather" },
	{ "目線", "Gaze" }, { "はぅ", "Hau" }, { "ハート", "Heart" }, { "ハイライト", "Highlight" }, { "ジト目", "JitoEye" },
	{ "じと目", "Jitome" }, { "キリッ", "Kiri" }, { "まつげ", "Lashes" }, { "まつ毛", "Lashes" }, { "下げ", "Lower" }, { "瞳", "Pupil" },
	{ "上げ", "Raise" }, { "丸", "Round" }, { "真面目", "Serious" }, { "笑い", "Smile" }, { "きらきら", "Sparkle" },
	{ "潰し", "Squash" }, { "びっくり", "Surprised" }, { "汗", "Sweat" }, { "ぐるぐる", "Swirl" }, { "困る", "Troubled" },
	{ "白目", "WhiteEye" }, { "ウィンク", "Wink" }, { "ウインク", "Wink" },
	// face: mouth / cheeks / expression
	{ "あ", "A" }, { "照れ", "Blush" }, { "赤面", "Blush" }, { "∧", "Caret" }, { "がたがた", "Chatter" }, { "頬", "Cheek" },
	{ "くいしばる", "Clench" }, { "え", "E" }, { "表情", "Expression" }, { "い", "I" }, { "あご", "Jaw" }, { "顎", "Jaw" },
	{ "大笑い", "Laugh" }, { "口", "Mouth" }, { "口角", "MouthCorner" }, { "むふふ", "Mufufu" }, { "ん", "N" },
	{ "にひひ", "Nihihi" }, { "お", "O" }, { "消", "Off" }, { "消し", "Off" }, { "ω", "Omega" }, { "青ざめ", "Pale" },
	{ "ムッ", "Pout" }, { "結ぶ", "Purse" }, { "叫ぶ", "Shout" }, { "伸ばし", "Stretch" }, { "涙", "Tears" }, { "歯", "Teeth" },
	{ "てへぺろ", "Tehepero" }, { "舌", "Tongue" }, { "ぺろっ", "TongueOut" }, { "▲", "Triangle" }, { "う", "U" },
	// materials
	{ "体", "Body" }, { "布", "Cloth" }, { "服", "Clothes" }, { "顔", "Face" }, { "材質", "Material" }, { "金属", "Metal" },
	{ "新規材質", "NewMaterial" }, { "影", "Shadow" }, { "靴", "Shoes" }, { "肌", "Skin" },
};

struct TokenTable
{
	std::vector<std::pair<std::u32string, std::string>> whole;  // exact match
	std::vector<std::pair<std::u32string, std::string>> tokens; // sorted by length descending
};

const TokenTable& Tokens()
{
	static const TokenTable table = [] {
		TokenTable t;
		for (const auto& p : kWholeNames)
			t.whole.emplace_back(Normalize(U32(p.first)), p.second);
		for (const auto& p : kTokens)
			t.tokens.emplace_back(Normalize(U32(p.first)), p.second);
		std::stable_sort(t.tokens.begin(), t.tokens.end(), [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
		return t;
	}();
	return table;
}

bool IsAsciiAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

std::string Truncate(std::string s)
{
	if (s.size() > kMaxAsciiNameLength)
		s.resize(kMaxAsciiNameLength);
	while (!s.empty() && s.back() == '_')
		s.pop_back();
	return s;
}

} // namespace

std::uint32_t Crc32(const std::string& s)          { return CrcBytes(s, false); }
std::uint32_t Crc32Lowercase(const std::string& s) { return CrcBytes(s, true); }

const char* NameSourceName(NameSource s)
{
	switch (s)
	{
	case NameSource::Dictionary: return "dictionary";
	case NameSource::English:    return "english";
	case NameSource::Local:      return "local";
	case NameSource::Fallback:   return "fallback";
	case NameSource::Fixed:      return "fixed";
	}
	return "fallback";
}

std::string SanitizeAscii(const std::string& utf8)
{
	std::string out;
	bool        pendingUnderscore = false;
	bool        anyAlnum = false;
	for (char ch : utf8)
	{
		const auto b = static_cast<std::uint8_t>(ch);
		if (b < 0x20 || b > 0x7E)
			return std::string();
		if (IsAsciiAlnum(ch))
		{
			if (pendingUnderscore && !out.empty())
				out.push_back('_');
			pendingUnderscore = false;
			out.push_back(ch);
			anyAlnum = true;
		}
		else
		{
			pendingUnderscore = true;
		}
	}
	if (!anyAlnum)
		return std::string();
	return Truncate(out);
}

std::string NormalizeMmdName(const std::string& utf8)
{
	std::string out;
	for (char32_t cp : Normalize(DecodeUtf8(utf8)))
	{
		const auto c = static_cast<std::uint32_t>(cp);
		if (c < 0x80)
		{
			out.push_back(static_cast<char>(c));
		}
		else if (c < 0x800)
		{
			out.push_back(static_cast<char>(0xC0 | (c >> 6)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
		}
		else if (c < 0x10000)
		{
			out.push_back(static_cast<char>(0xE0 | (c >> 12)));
			out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
		}
		else
		{
			out.push_back(static_cast<char>(0xF0 | (c >> 18)));
			out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
		}
	}
	return out;
}

std::string TranslateName(const std::string& utf8, bool* pWholeName)
{
	if (pWholeName)
		*pWholeName = false;
	std::u32string in = Normalize(DecodeUtf8(utf8));
	bool           hasNonAscii = false;
	for (char32_t c : in)
		if (c >= 0x80)
			hasNonAscii = true;
	if (!hasNonAscii)
		return std::string(); // plain ASCII names are handled by the English/local rules
	const char* sideSuffix = "";
	if (in.size() > 1 && (in[0] == U'左' || in[0] == U'右'))
	{
		sideSuffix = (in[0] == U'左') ? "_L" : "_R";
		in.erase(0, 1);
	}
	const TokenTable& table = Tokens();
	for (const auto& w : table.whole)
	{
		if (w.first == in)
		{
			if (pWholeName)
				*pWholeName = true;
			return SanitizeAscii(w.second + sideSuffix);
		}
	}
	std::string out;
	for (std::size_t i = 0; i < in.size();)
	{
		const char32_t c = in[i];
		if (c < 0x80)
		{
			out.push_back(static_cast<char>(c));
			++i;
			continue;
		}
		bool matched = false;
		for (const auto& tok : table.tokens)
		{
			const std::size_t n = tok.first.size();
			if (n <= in.size() - i && in.compare(i, n, tok.first) == 0)
			{
				out += tok.second;
				i += n;
				matched = true;
				break;
			}
		}
		if (!matched)
			return std::string();
	}
	return SanitizeAscii(out + sideSuffix);
}

NameChoice ChooseName(const std::string& local, const std::string& english, const char* fallbackPrefix, int pmxIndex)
{
	NameChoice c;
	c.ascii = TranslateName(local, nullptr);
	if (!c.ascii.empty())
	{
		c.source = NameSource::Dictionary;
		return c;
	}
	c.ascii = SanitizeAscii(english);
	if (!c.ascii.empty())
	{
		c.source = NameSource::English;
		return c;
	}
	c.ascii = SanitizeAscii(local);
	if (!c.ascii.empty())
	{
		c.source = NameSource::Local;
		return c;
	}
	c.ascii = std::string(fallbackPrefix) + "_" + std::to_string(pmxIndex);
	c.source = NameSource::Fallback;
	return c;
}

bool NameAllocator::IsFree(const std::string& name) const
{
	std::string lower = name;
	for (char& ch : lower)
		if (ch >= 'A' && ch <= 'Z')
			ch = static_cast<char>(ch - 'A' + 'a');
	return m_lower.count(lower) == 0 && m_crcLower.count(Crc32Lowercase(name)) == 0 && m_crc.count(Crc32(name)) == 0;
}

bool NameAllocator::TryTake(const std::string& name)
{
	if (name.empty() || !IsFree(name))
		return false;
	std::string lower = name;
	for (char& ch : lower)
		if (ch >= 'A' && ch <= 'Z')
			ch = static_cast<char>(ch - 'A' + 'a');
	m_lower.insert(lower);
	m_crcLower.insert(Crc32Lowercase(name));
	m_crc.insert(Crc32(name));
	return true;
}

std::string NameAllocator::TakeUnique(const std::string& base, int pmxIndex)
{
	if (TryTake(base))
		return base;
	const std::string withIndex = base + "_" + std::to_string(pmxIndex);
	if (TryTake(withIndex))
		return withIndex;
	for (int n = 2;; ++n)
	{
		const std::string candidate = withIndex + "_" + std::to_string(n);
		if (TryTake(candidate))
			return candidate;
	}
}

} // namespace mmd
