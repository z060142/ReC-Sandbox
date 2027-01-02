// MmdCore - what a PMX is before it is imported: a dancing character, a prop (an accessory held by or attached to a
// character, MMD's "outside parent" items) or a stage (scenery without a dance). Header only, no dependencies: `mmdconv info`
// prints the suggestion, the editor's import dialog preselects it, the unit tests pin the rule.
//
// Rule (the import dialog can always override it):
//   character  the skeleton has the MMD standard humanoid bones (at least 4 of センター, グルーブ, 上半身, 下半身, 首, 頭, 左右の腕,
//              ひじ, 足, ひざ) - a dance (VMD) addresses these names;
//   stage      otherwise, when the model is large: its widest side at the import scale is at least kStageMinMetres (MMD stages are
//              tens of metres; props are hand-sized up to furniture);
//   prop       everything else.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace mmd
{

enum class ModelKind
{
	Character,
	Prop,
	Stage,
};

inline const char* ModelKindName(ModelKind k)
{
	switch (k)
	{
	case ModelKind::Prop:  return "prop";
	case ModelKind::Stage: return "stage";
	default:               return "character";
	}
}

//! "character" / "prop" / "stage" (case-sensitive, as written by ModelKindName); false for anything else.
inline bool ParseModelKind(const std::string& s, ModelKind& out)
{
	if (s == "character") { out = ModelKind::Character; return true; }
	if (s == "prop")      { out = ModelKind::Prop; return true; }
	if (s == "stage")     { out = ModelKind::Stage; return true; }
	return false;
}

//! Widest side (metres at the import scale) from which a model without a humanoid skeleton is suggested as a stage.
constexpr float kStageMinMetres = 4.0f;
//! Standard humanoid bones needed for a character.
constexpr int   kCharacterMinBones = 4;

struct ModelKindGuess
{
	ModelKind   kind = ModelKind::Character;
	int         humanoidBones = 0;  //!< standard humanoid bone names found
	float       widestMetres = 0.0f;
	std::string reason;             //!< one line for the dialog
};

//! boneNames: the PMX (Japanese) bone names, UTF-8. boxMin / boxMax: rest-pose bounds in PMX units; scale: metres per unit.
inline ModelKindGuess GuessModelKind(const std::vector<std::string>& boneNames, const float boxMin[3], const float boxMax[3], float scale)
{
	static const char* const kHumanoid[] = {
		u8"センター", u8"グルーブ", u8"上半身", u8"下半身", u8"首", u8"頭", u8"左腕", u8"右腕", u8"左ひじ", u8"右ひじ",
		u8"左足", u8"右足", u8"左ひざ", u8"右ひざ",
	};
	ModelKindGuess g;
	for (const char* h : kHumanoid)
		if (std::find(boneNames.begin(), boneNames.end(), std::string(h)) != boneNames.end())
			++g.humanoidBones;
	for (int a = 0; a < 3; ++a)
		g.widestMetres = std::max(g.widestMetres, (boxMax[a] - boxMin[a]) * scale);
	char size[64];
	std::snprintf(size, sizeof(size), "%.2f m", g.widestMetres);
	if (g.humanoidBones >= kCharacterMinBones)
	{
		g.kind = ModelKind::Character;
		g.reason = "humanoid skeleton (" + std::to_string(g.humanoidBones) + " standard MMD bones): a character that dances";
	}
	else if (g.widestMetres >= kStageMinMetres)
	{
		g.kind = ModelKind::Stage;
		g.reason = std::string("no humanoid skeleton, ") + size + " wide: a stage (static scenery)";
	}
	else
	{
		g.kind = ModelKind::Prop;
		g.reason = std::string("no humanoid skeleton, ") + size + " wide: a prop (attach it to a character's bone)";
	}
	return g;
}

} // namespace mmd
