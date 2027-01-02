#pragma once

#include "CryMMDPlugin.h"

namespace CryMMD
{

struct SSelfTestParams
{
	std::string              cdf;          //!< game path of the .cdf (or .chr)
	std::string              anim;         //!< animation name in the set, or a game path ending in .caf
	std::string              outJson;      //!< absolute path (or %USER%/...) of the JSON written
	std::vector<std::string> frames;       //!< frame numbers (30 fps) at which the animation is sampled
	std::vector<std::string> probeMorphs;  //!< morph names whose driver joint is set to 1 through a pose modifier
};

std::unique_ptr<CJob> CreateSelfTestJob(const SSelfTestParams& params);

//! Pushes "relative t.x = weight" for the named morph driver joints ("<name>_blendWeightVertex"),
//! the same value a .caf position track writes. Call once per frame.
void PushMorphDriverWeights(ICharacterInstance* pChar, const std::vector<std::pair<std::string, float>>& weights,
                            std::shared_ptr<IAnimationOperatorQueue>& queue);

} // namespace CryMMD
