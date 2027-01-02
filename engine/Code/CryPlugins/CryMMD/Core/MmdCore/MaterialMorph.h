// PMX material morphs: the per-material result of the active morphs, shared by the converter tests and the CryMMD
// runtime (header only, no dependencies beyond the standard library).
//
// Formula (PMX 2.0 spec, as MMD / saba evaluate it): per material two accumulators over the 28 PMX values - a product
// starting at 1 (multiply offsets: each one lerps it towards product * offset by the morph weight) and a sum starting at 0
// (add offsets: offset * weight). Result = base * product + sum ("multiply terms first, then add"). An offset with
// material -1 applies to every material. Group morphs are expanded into their children's weights before this (the baked
// motion carries the expanded weight of every material morph).
#pragma once

#include <cmath>
#include <cstddef>
#include <vector>

namespace mmd
{
namespace matmorph
{

//! The 28 values of a PMX material offset, in file order.
enum : int
{
	kDiffuse = 0,        //!< RGBA (4)
	kSpecular = 4,       //!< RGB (3)
	kSpecularPower = 7,  //!< (1)
	kAmbient = 8,        //!< RGB (3)
	kEdge = 11,          //!< RGBA (4)
	kEdgeSize = 15,      //!< (1)
	kTexture = 16,       //!< RGBA tint of the texture (4)
	kSphere = 20,        //!< RGBA tint of the sphere map (4)
	kToon = 24,          //!< RGBA tint of the toon map (4)
	kValueCount = 28
};

struct Offset
{
	int   material = -1;   //!< -1: every material
	bool  add = false;     //!< false: multiply
	float v[kValueCount] = {};
};

struct Accum
{
	float mul[kValueCount];
	float add[kValueCount];
	bool  touched = false; //!< some offset with a non-zero weight reached the material

	Accum() { Reset(); }
	void Reset()
	{
		for (int k = 0; k < kValueCount; ++k)
		{
			mul[k] = 1.0f;
			add[k] = 0.0f;
		}
		touched = false;
	}
	void Apply(const Offset& o, float w)
	{
		if (w == 0.0f)
			return;
		touched = true;
		if (o.add)
			for (int k = 0; k < kValueCount; ++k)
				add[k] += o.v[k] * w;
		else
			for (int k = 0; k < kValueCount; ++k)
				mul[k] *= 1.0f + (o.v[k] - 1.0f) * w; // lerp(mul, mul * v, w)
	}
	//! base * product + sum. The tints have no base value: their result is the product (the sum stays separate, add tints
	//! are not used by the CryMMD shaders).
	void Result(const float* base, float* out) const
	{
		for (int k = 0; k < kValueCount; ++k)
			out[k] = (k >= kTexture ? 1.0f : base[k]) * mul[k] + (k >= kTexture ? 0.0f : add[k]);
	}
};

//! Accumulates every offset of the given morphs (weights[i] for morphs[i]) into accum (one per material, reset first).
inline void Evaluate(const std::vector<std::vector<Offset>>& morphs, const std::vector<float>& weights, std::vector<Accum>& accum)
{
	for (Accum& a : accum)
		a.Reset();
	for (std::size_t m = 0; m < morphs.size() && m < weights.size(); ++m)
	{
		const float w = weights[m];
		if (w == 0.0f)
			continue;
		for (const Offset& o : morphs[m])
		{
			if (o.material < 0)
			{
				for (Accum& a : accum)
					a.Apply(o, w);
			}
			else if (static_cast<std::size_t>(o.material) < accum.size())
				accum[static_cast<std::size_t>(o.material)].Apply(o, w);
		}
	}
}

//! part switches: the morph only switches materials off or on - every offset changes nothing but the diffuse alpha (by +-1
//! added, or x0 multiplied) and the edge alpha, and at least one hides a material (a typical "コート消し" (coat off): add -1 on six materials,
//! +1 on the two it shows instead). A tint, a fade (alpha +-0.5), an edge size change is a look change, not a part.
inline bool IsVisibilityMorph(const std::vector<Offset>& offsets)
{
	if (offsets.empty())
		return false;
	bool hides = false;
	for (const Offset& o : offsets)
	{
		const float neutral = o.add ? 0.0f : 1.0f;
		for (int k = 0; k < kValueCount; ++k)
		{
			const float v = o.v[k];
			if (k == kDiffuse + 3)
			{
				if (o.add ? std::fabs(std::fabs(v) - 1.0f) > 0.01f : std::fabs(v) > 1e-4f)
					return false;
				hides = hides || !o.add || v < 0.0f;
			}
			else if (k != kEdge + 3 && std::fabs(v - neutral) > 1e-4f)
				return false;
		}
	}
	return hides;
}

} // namespace matmorph
} // namespace mmd
