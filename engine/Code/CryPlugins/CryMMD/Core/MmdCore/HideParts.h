// MmdCore - the parts of a model, read from its PMX hide morphs.
//
// PMX has no accessories: authors switch outfit pieces with material morphs that only set the diffuse / edge alpha ("コート消し":
// add -1 on the coat's materials, +1 on the alternates it shows instead) - the morphs the runtime offers as part toggles
// (matmorph::IsVisibilityMorph). The converter cuts the materials such a morph switches out of the body / face skin into skins
// of their own ("mmdpart_<id>" attachments), so the runtime can hide the whole attachment (no skinning, no shadow, no outline) and
// stop the secondary motion that only moves it.
//
// One part = the materials with the same signature: the set of visibility morphs that hide them, and the set that shows them
// (a material with PMX alpha 0 that a visibility morph raises to 1). Two hide morphs that share a material give three parts at most
// (only A, only B, both) - never one part per material unless the file's morphs switch materials one by one. A material only a
// fade / tint / edge morph reaches is not a part: it stays in the body skin and keeps today's per-material behaviour.
// Header only (shared by the converter and the unit tests).
#pragma once

#include "MaterialMorph.h"
#include "Pmx.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace mmd
{

struct HidePart
{
	std::string      id;        //!< ASCII [A-Za-z0-9_]: attachment "mmdpart_<id>", skins "<model>_part_<id>" / "<model>_face_part_<id>"
	std::vector<int> hiders;    //!< PMX morph indices: weight 1 hides every material of the part
	std::vector<int> showers;   //!< PMX morph indices: weight 1 shows them (they have PMX alpha 0)
	std::vector<int> materials; //!< PMX material indices, PMX order (only materials with faces)
};

//! The offsets of a PMX material morph in the runtime's form (mmdmorph.xml); offsets naming no existing material are left out
//! exactly as the writer of <model>.mmdmorph.xml leaves them out.
inline std::vector<matmorph::Offset> MaterialMorphOffsets(const PmxModel& model, const PmxMorph& mo)
{
	std::vector<matmorph::Offset> out;
	for (const PmxMaterialOffset& o : mo.materialOffsets)
	{
		if (o.material != -1 && (o.material < 0 || static_cast<std::size_t>(o.material) >= model.materials.size()))
			continue;
		matmorph::Offset r;
		r.material = o.material;
		r.add = o.operation == 1;
		const float v[matmorph::kValueCount] = { o.diffuse.x, o.diffuse.y, o.diffuse.z, o.diffuse.w, o.specular.x, o.specular.y, o.specular.z,
			                                       o.specularPower, o.ambient.x, o.ambient.y, o.ambient.z, o.edgeColor.x, o.edgeColor.y, o.edgeColor.z,
			                                       o.edgeColor.w, o.edgeSize, o.textureTint.x, o.textureTint.y, o.textureTint.z, o.textureTint.w,
			                                       o.sphereTint.x, o.sphereTint.y, o.sphereTint.z, o.sphereTint.w, o.toonTint.x, o.toonTint.y,
			                                       o.toonTint.z, o.toonTint.w };
		for (int k = 0; k < matmorph::kValueCount; ++k)
			r.v[k] = v[k];
		out.push_back(r);
	}
	return out;
}

//! morphIds: ASCII id per PMX morph (CeSkeleton::morphAsciiNames); morphJoint: weight joint per PMX morph (-1 = none: the runtime
//! cannot switch it, so it makes no part). A visibility morph with an offset on every material (-1) makes no part (it is not an outfit
//! piece). Deterministic: parts in the PMX order of their first material.
inline std::vector<HidePart> PlanHideParts(const PmxModel& model, const std::vector<std::string>& morphIds, const std::vector<int>& morphJoint)
{
	const std::size_t nm = model.materials.size();
	std::vector<std::vector<int>> hiders(nm), showers(nm);
	for (std::size_t mi = 0; mi < model.morphs.size(); ++mi)
	{
		const PmxMorph& mo = model.morphs[mi];
		if (mo.type != PmxMorphType::Material || mi >= morphJoint.size() || morphJoint[mi] < 0 || mi >= morphIds.size() || morphIds[mi].empty())
			continue;
		const std::vector<matmorph::Offset> offsets = MaterialMorphOffsets(model, mo);
		if (!matmorph::IsVisibilityMorph(offsets) ||
		    std::any_of(offsets.begin(), offsets.end(), [](const matmorph::Offset& o) { return o.material < 0; }))
			continue;
		for (const matmorph::Offset& o : offsets)
		{
			const std::size_t m = static_cast<std::size_t>(o.material);
			if (model.materials[m].indexCount <= 0)
				continue;
			const float a = o.v[matmorph::kDiffuse + 3];
			if (!o.add || a < 0.0f)
				hiders[m].push_back(static_cast<int>(mi));
			else if (model.materials[m].diffuse.w <= 0.0f)
				showers[m].push_back(static_cast<int>(mi));   // an alternate shown instead (raising a visible material changes nothing)
		}
	}
	auto ascii = [](const std::string& s) {
		std::string r;
		for (char c : s)
			r += ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') ? c : '_';
		return r;
	};
	std::vector<HidePart> parts;
	for (std::size_t m = 0; m < nm; ++m)
	{
		std::vector<int>& h = hiders[m];
		std::vector<int>& s = showers[m];
		std::sort(h.begin(), h.end());
		h.erase(std::unique(h.begin(), h.end()), h.end());
		std::sort(s.begin(), s.end());
		s.erase(std::unique(s.begin(), s.end()), s.end());
		if (h.empty() && s.empty())
			continue;
		auto it = std::find_if(parts.begin(), parts.end(), [&](const HidePart& p) { return p.hiders == h && p.showers == s; });
		if (it == parts.end())
		{
			HidePart p;
			p.hiders = h;
			p.showers = s;
			for (int x : h)
				p.id += (p.id.empty() ? "" : "_") + ascii(morphIds[static_cast<std::size_t>(x)]);
			if (!s.empty())
			{
				p.id += p.id.empty() ? "show" : "_show";
				for (int x : s)
					p.id += "_" + ascii(morphIds[static_cast<std::size_t>(x)]);
			}
			if (p.id.size() > 48)
				p.id = "part" + std::to_string(parts.size() + 1);
			for (const HidePart& q : parts)
				if (q.id == p.id)
					p.id += "_" + std::to_string(parts.size() + 1);
			parts.push_back(p);
			it = parts.end() - 1;
		}
		it->materials.push_back(static_cast<int>(m));
	}
	return parts;
}

struct CeSkin;
struct VertexWeights;
struct CeSkeleton;
struct PhysicsPlan;

//! The <MMDPartSim AName=... [Rope=...] Parts=...> lines the converter writes into the CDF (Converter.cpp): every simulator line of
//! physicsFragment (CA_BONE / CA_PROW) whose driven joints weigh only "mmdpart_" skins. Defined in Converter.cpp (unit tests).
std::string PartSimCdfLines(const std::string& physicsFragment, const std::vector<CeSkin>& skins, const std::vector<VertexWeights>& weights,
                            const CeSkeleton& skel, const PhysicsPlan& plan);

} // namespace mmd
