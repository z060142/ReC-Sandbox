#include "MmdCore/Character.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <functional>
#include <set>

namespace mmd
{

namespace
{
bool SameTangent(const cgf::MeshTangents& a, const cgf::MeshTangents& b)
{
	return std::memcmp(&a, &b, sizeof(a)) == 0;
}
} // namespace

Expected<CeSkin> BuildSkin(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights,
                           const CoordSpace& space, const std::vector<int>& materials, const std::vector<int>& morphs,
                           bool flipV, const std::string& name, const std::string& role, const std::vector<char>* keepTriangle)
{
	(void)skel;
	CeSkin skin;
	skin.name = name;
	skin.role = role;
	skin.materials = materials;

	// Face ranges of every PMX material.
	std::vector<std::size_t> firstIndex(model.materials.size() + 1, 0);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		firstIndex[m + 1] = firstIndex[m] + static_cast<std::size_t>(model.materials[m].indexCount);

	// Internal vertices: every PMX vertex referenced by this skin, in PMX order.
	std::vector<int> pmxToInt(model.vertices.size(), -1);
	for (int m : materials)
		for (std::size_t i = firstIndex[static_cast<std::size_t>(m)]; i < firstIndex[static_cast<std::size_t>(m) + 1]; ++i)
			pmxToInt[model.indices[i]] = 0;
	for (std::size_t v = 0; v < model.vertices.size(); ++v)
		if (pmxToInt[v] == 0)
		{
			pmxToInt[v] = static_cast<int>(skin.intToPmx.size());
			skin.intToPmx.push_back(static_cast<std::uint32_t>(v));
		}
	const std::size_t intCount = skin.intToPmx.size();
	// the internal-vertex limit is checked after the region split below: the tangent frames are computed over every
	// triangle of the materials (uint32 indices), only the kept part is written with 16-bit internal indices

	std::vector<Vec3> intPos(intCount), intNrm(intCount);
	std::vector<Vec2> intUv(intCount);
	skin.intVertices.resize(intCount);
	for (std::size_t i = 0; i < intCount; ++i)
	{
		const std::uint32_t pv = skin.intToPmx[i];
		const PmxVertex&    v = model.vertices[pv];
		intPos[i] = space.Position(v.position);
		intNrm[i] = CoordSpace::Direction(v.normal).Normalized();
		intUv[i] = v.uv;
		if (flipV)
			intUv[i].y = 1.0f - intUv[i].y;

		cgf::IntSkinVertex& iv = skin.intVertices[i];
		std::memset(&iv, 0, sizeof(iv));
		iv.pos[0] = intPos[i].x;
		iv.pos[1] = intPos[i].y;
		iv.pos[2] = intPos[i].z;
		const VertexWeights& w = weights[pv];
		for (int k = 0; k < w.count; ++k)
		{
			iv.boneIds[k] = w.joints[k];
			iv.weights[k] = w.weights[k];
		}
		iv.color[0] = 0xFF; iv.color[1] = 0xFF; iv.color[2] = 0xFF; iv.color[3] = 0x07; // RC default
		if (w.count > 1)
			++skin.multiBoneVertices;
	}

	// Triangles in internal indices, CE winding (the axis map is a reflection: (a,b,c) -> (a,c,b)).
	std::vector<std::array<std::uint32_t, 3>> tris;
	std::vector<int>                          triSubset;
	std::vector<std::size_t>                  triGlobal; // PMX triangle index (index / 3)
	for (std::size_t s = 0; s < materials.size(); ++s)
	{
		const std::size_t m = static_cast<std::size_t>(materials[s]);
		for (std::size_t i = firstIndex[m]; i < firstIndex[m + 1]; i += 3)
		{
			tris.push_back({ static_cast<std::uint32_t>(pmxToInt[model.indices[i]]),
			                 static_cast<std::uint32_t>(pmxToInt[model.indices[i + 2]]),
			                 static_cast<std::uint32_t>(pmxToInt[model.indices[i + 1]]) });
			triSubset.push_back(static_cast<int>(s));
			triGlobal.push_back(i / 3);
		}
	}

	std::vector<cgf::MeshTangents> corner;
	if (!ComputeEngineTangents(intPos, intNrm, intUv, tris, corner, skin.tangentError))
		return Error{ "MMD-TANGENTS", "skin '" + name + "': " + skin.tangentError };

	// Region split: the tangent frames are computed over every triangle of the materials above, so a
	// seam vertex gets the same frame in both skins; then only the kept triangles and their vertices stay.
	if (keepTriangle)
	{
		std::vector<std::array<std::uint32_t, 3>> keptTris;
		std::vector<int>                          keptSubset;
		std::vector<cgf::MeshTangents>            keptCorner;
		std::vector<char>                         used(intCount, 0);
		for (std::size_t t2 = 0; t2 < tris.size(); ++t2)
		{
			if (triGlobal[t2] >= keepTriangle->size() || !(*keepTriangle)[triGlobal[t2]])
				continue;
			keptTris.push_back(tris[t2]);
			keptSubset.push_back(triSubset[t2]);
			for (int k = 0; k < 3; ++k)
			{
				keptCorner.push_back(corner[t2 * 3 + static_cast<std::size_t>(k)]);
				used[tris[t2][static_cast<std::size_t>(k)]] = 1;
			}
		}
		std::vector<std::uint32_t> remap(intCount, 0);
		std::vector<std::uint32_t> newToPmx;
		std::vector<cgf::IntSkinVertex> newInt;
		std::vector<Vec3> newPos, newNrm;
		std::vector<Vec2> newUv;
		for (std::size_t i = 0; i < intCount; ++i)
			if (used[i])
			{
				remap[i] = static_cast<std::uint32_t>(newToPmx.size());
				newToPmx.push_back(skin.intToPmx[i]);
				newInt.push_back(skin.intVertices[i]);
				newPos.push_back(intPos[i]);
				newNrm.push_back(intNrm[i]);
				newUv.push_back(intUv[i]);
			}
		for (auto& tr : keptTris)
			for (auto& v : tr)
				v = remap[v];
		for (std::size_t v = 0; v < pmxToInt.size(); ++v)
			if (pmxToInt[v] >= 0)
				pmxToInt[v] = used[static_cast<std::size_t>(pmxToInt[v])] ? static_cast<int>(remap[static_cast<std::size_t>(pmxToInt[v])]) : -1;
		tris.swap(keptTris);
		triSubset.swap(keptSubset);
		corner.swap(keptCorner);
		skin.intToPmx.swap(newToPmx);
		skin.intVertices.swap(newInt);
		intPos.swap(newPos);
		intNrm.swap(newNrm);
		intUv.swap(newUv);
	}
	const std::size_t keptIntCount = skin.intToPmx.size();
	if (keptIntCount > kMaxSkinInternalVertices)
		return Error{ "MMD-SKIN-INTLIMIT", "skin '" + name + "' needs " + std::to_string(keptIntCount) + " internal vertices; the compiled format allows " +
		                                       std::to_string(kMaxSkinInternalVertices) + " per skin" };

	// External vertices, per subset: one per (internal vertex, tangent frame). Ordered by PMX index
	// so the PMX vertex identity stays readable; a vertex is split only for a second subset or a
	// second tangent frame (both are required by the format).
	skin.bboxMin = Vec3(1e30f, 1e30f, 1e30f);
	skin.bboxMax = Vec3(-1e30f, -1e30f, -1e30f);
	std::vector<char> intUsedAnywhere(keptIntCount, 0);
	std::size_t       intSubsetPairs = 0;
	std::size_t       triCursor = 0;
	for (std::size_t s = 0; s < materials.size(); ++s)
	{
		CeSubset sub;
		sub.pmxMaterial = materials[s];
		sub.firstIndex = static_cast<int>(skin.indices.size());
		sub.firstVertex = static_cast<int>(skin.positions.size());

		std::size_t triEnd = triCursor;
		while (triEnd < tris.size() && triSubset[triEnd] == static_cast<int>(s))
			++triEnd;

		std::map<std::uint32_t, std::vector<cgf::MeshTangents>> variants; // int vertex -> distinct frames, first-seen order
		for (std::size_t t = triCursor; t < triEnd; ++t)
			for (int k = 0; k < 3; ++k)
			{
				auto&                    list = variants[tris[t][static_cast<std::size_t>(k)]];
				const cgf::MeshTangents& tg = corner[t * 3 + static_cast<std::size_t>(k)];
				bool                     found = false;
				for (const auto& e : list)
					if (SameTangent(e, tg))
						found = true;
				if (!found)
					list.push_back(tg);
			}

		std::map<std::uint32_t, std::uint32_t> firstExt; // int vertex -> first ext index in this subset
		for (const auto& kv : variants)
		{
			const std::uint32_t iv = kv.first;
			firstExt[iv] = static_cast<std::uint32_t>(skin.positions.size());
			++intSubsetPairs;
			intUsedAnywhere[iv] = 1;
			skin.tangentSplitVertices += kv.second.size() - 1;
			const std::uint32_t  pv = skin.intToPmx[iv];
			const VertexWeights& w = weights[pv];
			for (const cgf::MeshTangents& tg : kv.second)
			{
				skin.extToInt.push_back(iv);
				skin.extToPmx.push_back(pv);
				skin.positions.push_back(intPos[iv]);
				skin.normals.push_back(intNrm[iv]);
				skin.texcoords.push_back(intUv[iv]);
				skin.tangents.push_back(tg);
				cgf::BoneMapping bm;
				std::memset(&bm, 0, sizeof(bm));
				for (int k = 0; k < w.count; ++k)
				{
					bm.boneIds[k] = w.joints[k];
					bm.weights[k] = w.quantised[k];
				}
				skin.boneMapping.push_back(bm);
			}
		}
		for (std::size_t t = triCursor; t < triEnd; ++t)
		{
			std::array<std::uint16_t, 3> intFace{};
			for (int k = 0; k < 3; ++k)
			{
				const std::uint32_t iv = tris[t][static_cast<std::size_t>(k)];
				const auto&         list = variants[iv];
				const cgf::MeshTangents& tg = corner[t * 3 + static_cast<std::size_t>(k)];
				std::uint32_t       ext = firstExt[iv];
				for (std::size_t q = 0; q < list.size(); ++q)
					if (SameTangent(list[q], tg))
					{
						ext += static_cast<std::uint32_t>(q);
						break;
					}
				skin.indices.push_back(ext);
				intFace[static_cast<std::size_t>(k)] = static_cast<std::uint16_t>(iv);
			}
			skin.intFaces.push_back(intFace);
		}
		triCursor = triEnd;

		sub.numIndices = static_cast<int>(skin.indices.size()) - sub.firstIndex;
		sub.numVertices = static_cast<int>(skin.positions.size()) - sub.firstVertex;
		Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
		for (int v = sub.firstVertex; v < sub.firstVertex + sub.numVertices; ++v)
		{
			const Vec3& p = skin.positions[static_cast<std::size_t>(v)];
			mn = Vec3(std::min(mn.x, p.x), std::min(mn.y, p.y), std::min(mn.z, p.z));
			mx = Vec3(std::max(mx.x, p.x), std::max(mx.y, p.y), std::max(mx.z, p.z));
		}
		if (sub.numVertices > 0)
		{
			sub.center = (mn + mx) * 0.5f;
			for (int v = sub.firstVertex; v < sub.firstVertex + sub.numVertices; ++v)
				sub.radius = std::max(sub.radius, (skin.positions[static_cast<std::size_t>(v)] - sub.center).Length());
			skin.bboxMin = Vec3(std::min(skin.bboxMin.x, mn.x), std::min(skin.bboxMin.y, mn.y), std::min(skin.bboxMin.z, mn.z));
			skin.bboxMax = Vec3(std::max(skin.bboxMax.x, mx.x), std::max(skin.bboxMax.y, mx.y), std::max(skin.bboxMax.z, mx.z));
			skin.subsets.push_back(sub);
		}
	}
	std::size_t distinctInt = 0;
	for (char u : intUsedAnywhere)
		distinctInt += u ? 1u : 0u;
	skin.materialSplitVertices = intSubsetPairs - distinctInt;
	if (skin.positions.empty())
	{
		skin.bboxMin = Vec3();
		skin.bboxMax = Vec3();
	}

	// Morph frames: deltas in metres (CE space) relative to the bind position.
	std::vector<std::vector<std::uint32_t>> extOfInt(keptIntCount);
	for (std::size_t e = 0; e < skin.extToInt.size(); ++e)
		extOfInt[skin.extToInt[e]].push_back(static_cast<std::uint32_t>(e));
	std::vector<char> morphed(keptIntCount, 0);
	for (int mi : morphs)
	{
		const PmxMorph& mo = model.morphs[static_cast<std::size_t>(mi)];
		CeMorphFrame    frame;
		frame.pmxMorph = mi;
		frame.ascii = skel.morphAsciiNames[static_cast<std::size_t>(mi)];
		std::map<std::uint32_t, Vec3> acc; // int vertex -> summed PMX offset
		if (mo.type == PmxMorphType::Uv)
		{
			// texture-coordinate frame, (du, dv, 0) in the written UV space (V negated with the V flip)
			frame.texCoords = true;
			for (const PmxUvOffset& o : mo.uvOffsets)
			{
				if (o.vertex < 0 || static_cast<std::size_t>(o.vertex) >= model.vertices.size())
					continue;
				const int iv = pmxToInt[static_cast<std::size_t>(o.vertex)];
				if (iv < 0 || (o.offset.x == 0.0f && o.offset.y == 0.0f))
					continue;
				const Vec3 d(o.offset.x, flipV ? -o.offset.y : o.offset.y, 0.0f);
				auto it = acc.find(static_cast<std::uint32_t>(iv));
				if (it == acc.end())
					acc.emplace(static_cast<std::uint32_t>(iv), d);
				else
					it->second = it->second + d;
			}
			for (const auto& kv : acc)
			{
				frame.intVertices.push_back(cgf::MorphTargetVertex{ kv.first, { kv.second.x, kv.second.y, 0.0f } });
				for (std::uint32_t e : extOfInt[kv.first])
					frame.extVertices.push_back(cgf::MorphTargetVertex{ e, { kv.second.x, kv.second.y, 0.0f } });
			}
			std::sort(frame.extVertices.begin(), frame.extVertices.end(), [](const cgf::MorphTargetVertex& a, const cgf::MorphTargetVertex& b) {
				return a.vertexId < b.vertexId;
			});
			skin.morphs.push_back(std::move(frame));
			continue;
		}
		for (const PmxVertexOffset& o : mo.vertexOffsets)
		{
			if (o.vertex < 0 || static_cast<std::size_t>(o.vertex) >= model.vertices.size())
				continue;
			const int iv = pmxToInt[static_cast<std::size_t>(o.vertex)];
			if (iv < 0)
				continue; // vertex not used by any face of this skin; counted by the converter
			if (o.offset.x == 0.0f && o.offset.y == 0.0f && o.offset.z == 0.0f)
			{
				++skin.zeroDeltaMorphEntries;
				continue;
			}
			auto it = acc.find(static_cast<std::uint32_t>(iv));
			if (it == acc.end())
				acc.emplace(static_cast<std::uint32_t>(iv), o.offset);
			else
			{
				it->second = it->second + o.offset;
				++skin.mergedDuplicateMorphEntries;
			}
		}
		std::vector<std::pair<std::uint32_t, Vec3>> extList;
		for (const auto& kv : acc)
		{
			const Vec3 d = space.Position(kv.second);
			frame.intVertices.push_back(cgf::MorphTargetVertex{ kv.first, { d.x, d.y, d.z } });
			morphed[kv.first] = 1;
			for (std::uint32_t e : extOfInt[kv.first])
				extList.emplace_back(e, d);
		}
		std::sort(extList.begin(), extList.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		for (const auto& e : extList)
			frame.extVertices.push_back(cgf::MorphTargetVertex{ e.first, { e.second.x, e.second.y, e.second.z } });
		skin.morphs.push_back(std::move(frame));
	}
	for (std::size_t i = 0; i < keptIntCount; ++i)
		if (morphed[i] && weights[skin.intToPmx[i]].count > 1)
			++skin.morphedMultiBoneVertices;

	return skin;
}

SkinSplitPlan PlanSkinSplit(const PmxModel& model, const std::vector<int>& materials, const std::vector<char>* keepTriangle, std::size_t limit)
{
	SkinSplitPlan plan;
	plan.limit = std::max<std::size_t>(3, limit);
	const std::size_t nv = model.vertices.size();
	std::vector<std::size_t> firstIndex(model.materials.size() + 1, 0);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		firstIndex[m + 1] = firstIndex[m] + static_cast<std::size_t>(model.materials[m].indexCount);
	auto kept = [&](std::size_t tri) { return !keepTriangle || (tri < keepTriangle->size() && (*keepTriangle)[tri]); };

	// kept triangles per material (in `materials` order) and the distinct vertex count of the whole skin
	const std::size_t        nm = materials.size();
	std::vector<std::vector<std::size_t>> trisOf(nm);
	std::vector<int>         ownerSlot(nv, -1); // first material slot (index into `materials`) that uses the vertex
	std::vector<std::size_t> parent(nm);
	for (std::size_t s = 0; s < nm; ++s)
		parent[s] = s;
	std::function<std::size_t(std::size_t)> root = [&](std::size_t x) { return parent[x] == x ? x : (parent[x] = root(parent[x])); };
	for (std::size_t s = 0; s < nm; ++s)
	{
		const std::size_t m = static_cast<std::size_t>(materials[s]);
		for (std::size_t i = firstIndex[m]; i < firstIndex[m + 1]; i += 3)
		{
			if (!kept(i / 3))
				continue;
			trisOf[s].push_back(i / 3);
			for (int k = 0; k < 3; ++k)
			{
				const std::uint32_t v = model.indices[i + static_cast<std::size_t>(k)];
				if (ownerSlot[v] < 0)
				{
					ownerSlot[v] = static_cast<int>(s);
					++plan.internalVertices;
				}
				else if (root(static_cast<std::size_t>(ownerSlot[v])) != root(s))
				{
					// materials sharing a vertex form one atom; the lower slot stays the root (atom order = first material)
					const std::size_t a = root(static_cast<std::size_t>(ownerSlot[v])), b = root(s);
					parent[std::max(a, b)] = std::min(a, b);
				}
			}
		}
	}
	if (plan.internalVertices <= plan.limit)
	{
		SkinPartPlan p;
		for (std::size_t s = 0; s < nm; ++s)
			if (!trisOf[s].empty())
				p.materials.push_back(materials[s]), p.triangles += trisOf[s].size();
		p.internalVertices = plan.internalVertices;
		plan.parts.push_back(std::move(p));
		return plan;
	}

	// atoms in order of their first material slot
	std::vector<std::vector<std::size_t>> atomSlots(nm);
	for (std::size_t s = 0; s < nm; ++s)
		if (!trisOf[s].empty())
			atomSlots[root(s)].push_back(s);

	const std::size_t        triCount = model.indices.size() / 3;
	std::vector<int>         stamp(nv, -1);    // part that last counted the vertex
	std::vector<int>         partsOfVertex(nv, 0);
	std::vector<std::size_t> atomCount(nm, 0); // distinct vertices per atom
	for (std::size_t r = 0; r < nm; ++r)
	{
		std::size_t c = 0;
		for (std::size_t s : atomSlots[r])
			for (std::size_t t : trisOf[s])
				for (int k = 0; k < 3; ++k)
				{
					const std::uint32_t v = model.indices[3 * t + static_cast<std::size_t>(k)];
					if (stamp[v] != static_cast<int>(r))
						stamp[v] = static_cast<int>(r), ++c;
				}
		atomCount[r] = c;
	}
	std::fill(stamp.begin(), stamp.end(), -1);

	auto newPart = [&]() {
		SkinPartPlan p;
		p.keep.assign(triCount, 0);
		plan.parts.push_back(std::move(p));
	};
	auto addTri = [&](std::size_t t) {
		SkinPartPlan& p = plan.parts.back();
		const int     pi = static_cast<int>(plan.parts.size() - 1);
		p.keep[t] = 1;
		++p.triangles;
		for (int k = 0; k < 3; ++k)
		{
			const std::uint32_t v = model.indices[3 * t + static_cast<std::size_t>(k)];
			if (stamp[v] != pi)
			{
				stamp[v] = pi;
				++p.internalVertices;
				++partsOfVertex[v];
			}
		}
	};
	auto newVerts = [&](std::size_t t) {
		const int   pi = static_cast<int>(plan.parts.size() - 1);
		std::size_t c = 0;
		std::uint32_t seen[3] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
		for (int k = 0; k < 3; ++k)
		{
			const std::uint32_t v = model.indices[3 * t + static_cast<std::size_t>(k)];
			if (stamp[v] != pi && v != seen[0] && v != seen[1])
				++c;
			seen[k] = v;
		}
		return c;
	};
	newPart();
	for (std::size_t r = 0; r < nm; ++r)
	{
		if (atomSlots[r].empty())
			continue;
		SkinPartPlan* cur = &plan.parts.back();
		if (cur->internalVertices + atomCount[r] <= plan.limit)
		{
			for (std::size_t s : atomSlots[r])
				for (std::size_t t : trisOf[s])
					addTri(t);
			continue;
		}
		if (cur->triangles > 0)
			newPart();
		if (atomCount[r] <= plan.limit)
		{
			for (std::size_t s : atomSlots[r])
				for (std::size_t t : trisOf[s])
					addTri(t);
			continue;
		}
		// one atom above the limit: sweep its triangles along the longest axis of its bounding box
		std::vector<std::size_t> tris;
		Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
		for (std::size_t s : atomSlots[r])
			for (std::size_t t : trisOf[s])
			{
				tris.push_back(t);
				for (int k = 0; k < 3; ++k)
				{
					const Vec3& p = model.vertices[model.indices[3 * t + static_cast<std::size_t>(k)]].position;
					mn = Vec3(std::min(mn.x, p.x), std::min(mn.y, p.y), std::min(mn.z, p.z));
					mx = Vec3(std::max(mx.x, p.x), std::max(mx.y, p.y), std::max(mx.z, p.z));
				}
			}
		const float ext[3] = { mx.x - mn.x, mx.y - mn.y, mx.z - mn.z };
		const int   axis = ext[1] > ext[0] && ext[1] >= ext[2] ? 1 : (ext[2] > ext[0] && ext[2] > ext[1] ? 2 : 0);
		auto        key = [&](std::size_t t) {
			float c = 0.0f;
			for (int k = 0; k < 3; ++k)
			{
				const Vec3& p = model.vertices[model.indices[3 * t + static_cast<std::size_t>(k)]].position;
				c += axis == 0 ? p.x : (axis == 1 ? p.y : p.z);
			}
			return c;
		};
		std::vector<std::pair<float, std::size_t>> order;
		order.reserve(tris.size());
		for (std::size_t t : tris)
			order.emplace_back(key(t), t);
		std::sort(order.begin(), order.end());
		for (const auto& o : order)
		{
			if (plan.parts.back().internalVertices + newVerts(o.second) > plan.limit)
				newPart();
			addTri(o.second);
		}
	}

	// per part: its materials; materials and vertices on several parts
	std::vector<int> partsOfMaterial(model.materials.size(), 0);
	for (SkinPartPlan& p : plan.parts)
	{
		for (std::size_t s = 0; s < nm; ++s)
		{
			bool any = false;
			for (std::size_t t : trisOf[s])
				if (p.keep[t])
				{
					any = true;
					break;
				}
			if (any)
			{
				p.materials.push_back(materials[s]);
				++partsOfMaterial[static_cast<std::size_t>(materials[s])];
			}
		}
		std::sort(p.materials.begin(), p.materials.end());
	}
	for (int m : materials)
		if (partsOfMaterial[static_cast<std::size_t>(m)] > 1)
			plan.cutMaterials.push_back(m);
	for (int c : partsOfVertex)
		plan.cutVertices += c > 1 ? 1u : 0u;
	return plan;
}

Expected<std::vector<CeSkin>> BuildSkinParts(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights,
                                             const CoordSpace& space, const std::vector<int>& materials, const std::vector<int>& morphs,
                                             bool flipV, const std::string& name, const std::string& role,
                                             const std::vector<char>* keepTriangle, SkinSplitPlan& plan, std::size_t limit)
{
	plan = PlanSkinSplit(model, materials, keepTriangle, limit);
	std::vector<CeSkin> out;
	if (plan.parts.size() == 1)
	{
		auto s = BuildSkin(model, skel, weights, space, materials, morphs, flipV, name, role, keepTriangle);
		if (!s)
			return s.GetError();
		s.Value().baseName = name;
		out.push_back(std::move(s.Value()));
		return out;
	}
	for (std::size_t p = 0; p < plan.parts.size(); ++p)
	{
		const std::string partName = name + std::to_string(p + 1);
		auto s = BuildSkin(model, skel, weights, space, materials, morphs, flipV, partName, role, &plan.parts[p].keep);
		if (!s)
			return s.GetError();
		CeSkin& skin = s.Value();
		skin.part = static_cast<int>(p + 1);
		skin.partCount = static_cast<int>(plan.parts.size());
		skin.baseName = name;
		skin.materials.clear();
		for (const CeSubset& sub : skin.subsets)
			skin.materials.push_back(sub.pmxMaterial);
		// the engine refuses every frame of a skin if one of them is empty (VertexData.cpp CSoftwareVertexFrames::Create)
		std::vector<CeMorphFrame> frames;
		for (CeMorphFrame& f : skin.morphs)
			if (!f.extVertices.empty())
				frames.push_back(std::move(f));
			else
				++skin.droppedEmptyMorphFrames;
		skin.morphs.swap(frames);
		if (skin.intToPmx.size() != plan.parts[p].internalVertices)
			return Error{ "MMD-SKIN-SPLIT", "skin '" + partName + "': " + std::to_string(skin.intToPmx.size()) + " internal vertices, planned " +
			                                    std::to_string(plan.parts[p].internalVertices) };
		out.push_back(std::move(skin));
	}
	return out;
}

VClothWrapStats MeasureVClothWrap(const std::vector<Vec3>& renderPositions, const std::vector<Vec3>& simPositions,
                                  const std::vector<std::uint32_t>& simIndices)
{
	VClothWrapStats st;
	st.render = renderPositions.size();
	st.sim = simPositions.size();
	if (simPositions.empty() || simIndices.size() < 3)
		return st;
	std::vector<std::vector<std::size_t>> adj(simPositions.size());
	for (std::size_t t = 0; t + 2 < simIndices.size(); t += 3)
		for (int k = 0; k < 3; ++k)
			if (simIndices[t + static_cast<std::size_t>(k)] < simPositions.size())
				adj[simIndices[t + static_cast<std::size_t>(k)]].push_back(t / 3);
	for (const Vec3& p : renderPositions)
	{
		std::size_t closest = 0;
		float       best = 1e30f;
		for (std::size_t i = 0; i < simPositions.size(); ++i)
		{
			const float d2 = (p - simPositions[i]).Dot(p - simPositions[i]);
			if (d2 < best)
				best = d2, closest = i;
		}
		if (best < 0.001f * 0.001f)
			continue;
		bool  found = false;
		float s = 0.0f, t = 0.0f, h = std::sqrt(best);
		for (std::size_t tri : adj[closest])
		{
			int i2 = 0;
			for (int k = 0; k < 3; ++k)
				if (simIndices[3 * tri + static_cast<std::size_t>(k)] == closest)
					i2 = k;
			const Vec3 p0 = simPositions[closest];
			const Vec3 u = simPositions[simIndices[3 * tri + static_cast<std::size_t>((i2 + 1) % 3)]] - p0;
			const Vec3 v = simPositions[simIndices[3 * tri + static_cast<std::size_t>((i2 + 2) % 3)]] - p0;
			Vec3       w = p - p0;
			const Vec3 n = u.Cross(v).Normalized();
			const float hh = w.Dot(n);
			w = w - n * hh;
			const float d00 = u.Dot(u), d01 = u.Dot(v), d11 = v.Dot(v), d20 = w.Dot(u), d21 = w.Dot(v);
			const float den = d00 * d11 - d01 * d01;
			if (std::fabs(den) < 1e-20f)
				continue;
			const float ss = (d11 * d20 - d01 * d21) / den, tt = (d00 * d21 - d01 * d20) / den;
			if ((ss >= 0.0f && tt >= 0.0f) || !found)
				s = ss, t = tt, h = hh, found = true;
		}
		const float e = found ? std::max(std::fabs(s + t), std::max(std::fabs(s), std::fabs(t))) : 1e6f;
		st.maxExtrap = std::max(st.maxExtrap, e);
		st.maxHeight = std::max(st.maxHeight, std::fabs(h));
		if (e > VClothWrapStats::kFarExtrap || std::fabs(h) > VClothWrapStats::kFarHeight)
			++st.far;
	}
	return st;
}

Expected<CeSkin> BuildSimSkin(const PmxModel& model, const std::vector<VertexWeights>& weights, const CoordSpace& space,
                              const std::vector<std::size_t>& triangles, int material, const std::vector<float>& pinWeight,
                              bool flipV, const std::string& name, float weldDistance, bool wrapOuterLayers,
                              const SimCageParams& cage)
{
	CeSkin skin;
	skin.name = name;
	skin.role = "sim";
	weldDistance = std::max(0.001f, weldDistance);
	skin.materials = { material };
	// Weld at 1 mm exactly as the engine does on load (CharacterManager.cpp PruneWeldedVertices: first occurrence
	// wins): every written vertex is >= 1 mm from every other, so the engine's weld map is the identity and the
	// particle order is ours.
	std::vector<Vec3>          pos;
	std::vector<std::uint32_t> rep;      // representative PMX vertex
	std::vector<Vec3>          nrmSum;
	std::map<std::uint32_t, std::uint32_t> pmxToSim;
	auto weld = [&](std::uint32_t pv) -> std::uint32_t {
		auto it = pmxToSim.find(pv);
		if (it != pmxToSim.end())
			return it->second;
		const Vec3 p = space.Position(model.vertices[pv].position);
		std::uint32_t idx = static_cast<std::uint32_t>(pos.size());
		for (std::size_t j = 0; j < pos.size(); ++j)
			if ((pos[j] - p).Length() < weldDistance)
			{
				idx = static_cast<std::uint32_t>(j);
				break;
			}
		if (idx == pos.size())
		{
			pos.push_back(p);
			rep.push_back(pv);
			nrmSum.push_back(Vec3());
		}
		nrmSum[idx] = nrmSum[idx] + CoordSpace::Direction(model.vertices[pv].normal).Normalized();
		pmxToSim[pv] = idx;
		return idx;
	};
	std::vector<std::array<std::uint32_t, 3>> tris;
	std::set<std::array<std::uint32_t, 3>>    seen;
	std::map<std::pair<std::uint32_t, std::uint32_t>, int> edgeUse;
	for (std::size_t t : triangles)
	{
		// CE winding (the axis map is a reflection: (a,b,c) -> (a,c,b))
		const std::uint32_t a = weld(model.indices[3 * t]), b = weld(model.indices[3 * t + 2]), c = weld(model.indices[3 * t + 1]);
		if (a == b || b == c || a == c)
			continue;
		std::array<std::uint32_t, 3> key = { a, b, c };
		std::sort(key.begin(), key.end());
		if (!seen.insert(key).second)
			continue;
		// keep the sim mesh 2-manifold: VCloth's preprocessor walks triangle fans per vertex and did not return on a
		// skirt with 4 edges shared by 3-4 triangles; a triangle that would give an edge a third
		// triangle is left out of the sim mesh (the render mesh still wraps onto the neighbours)
		const std::pair<std::uint32_t, std::uint32_t> e[3] = { std::minmax(a, b), std::minmax(b, c), std::minmax(c, a) };
		if (edgeUse[e[0]] >= 2 || edgeUse[e[1]] >= 2 || edgeUse[e[2]] >= 2)
		{
			++skin.simNonManifoldDropped;
			continue;
		}
		for (const auto& ed : e)
			++edgeUse[ed];
		tris.push_back({ a, b, c });
	}
	std::vector<Vec3> outerZ;   // positions of the wrapped outer layers (the cage reaches down to their lowest vertex)
	// Only connected pieces that hold a pinned vertex: a piece of the material without one (a bow or button on the skirt)
	// would fall freely through everything; it stays in the render skin and wraps onto the sheet.
	{
		std::vector<std::uint32_t> parent(pos.size());
		for (std::uint32_t i = 0; i < parent.size(); ++i)
			parent[i] = i;
		std::function<std::uint32_t(std::uint32_t)> root = [&](std::uint32_t v) { return parent[v] == v ? v : (parent[v] = root(parent[v])); };
		for (const auto& tr : tris)
		{
			parent[root(tr[1])] = root(tr[0]);
			parent[root(tr[2])] = root(tr[0]);
		}
		std::set<std::uint32_t> pinnedPieces;
		for (std::uint32_t v = 0; v < pos.size(); ++v)
			if (rep[v] < pinWeight.size() && pinWeight[rep[v]] > 0.99f)
				pinnedPieces.insert(root(v));
		std::vector<std::array<std::uint32_t, 3>> kept;
		for (const auto& tr : tris)
			if (pinnedPieces.count(root(tr[0])))
				kept.push_back(tr);
			else
				++skin.simLoosePiecesDropped;
		tris.swap(kept);
		// Layers: a piece that lies over another piece is not simulated (see the declaration). "Over": at least 95 % of its
		// vertices lie on the normal side of their nearest vertex of the other piece and the median distance is below
		// 5 cm (a measured coat over a skirt: 297/297 on the skirt's outer side, median 1.5 cm, max 9.5 cm; the reverse 0/432).
		if (wrapOuterLayers)
		{
			std::map<std::uint32_t, std::vector<std::uint32_t>> pieces;
			std::vector<Vec3> nrmFace(pos.size());
			for (const auto& tr : tris)
			{
				const Vec3 f = (pos[tr[1]] - pos[tr[0]]).Cross(pos[tr[2]] - pos[tr[0]]);
				for (std::uint32_t v : tr)
					nrmFace[v] = nrmFace[v] + f;
			}
			for (const auto& tr : tris)
				for (std::uint32_t v : tr)
					pieces[root(v)];
			for (std::uint32_t v = 0; v < pos.size(); ++v)
				if (pieces.count(root(v)))
					pieces[root(v)].push_back(v);
			std::set<std::uint32_t> outer;
			for (const auto& a : pieces)
				for (const auto& b : pieces)
				{
					if (a.first == b.first)
						continue;
					std::vector<float> dist;
					std::size_t        normalSide = 0;
					for (std::uint32_t v : a.second)
					{
						std::uint32_t best = b.second.front();
						float         bd = 1e30f;
						for (std::uint32_t w : b.second)
						{
							const float d = (pos[v] - pos[w]).Length();
							if (d < bd)
								bd = d, best = w;
						}
						dist.push_back(bd);
						if ((pos[v] - pos[best]).Dot(nrmFace[best]) > 0.0f)
							++normalSide;
					}
					std::nth_element(dist.begin(), dist.begin() + dist.size() / 2, dist.end());
					if (normalSide * 100 >= a.second.size() * 95 && dist[dist.size() / 2] < 0.05f)
						outer.insert(a.first);
				}
			if (outer.size() < pieces.size())  // never wrap everything
			{
				std::vector<std::array<std::uint32_t, 3>> inner;
				for (const auto& tr : tris)
					if (outer.count(root(tr[0])))
					{
						++skin.simLayerTrianglesWrapped;
						for (std::uint32_t v : tr)
							outerZ.push_back(pos[v]);
					}
					else
						inner.push_back(tr);
				skin.simLayersWrapped = outer.size();
				tris.swap(inner);
			}
		}
	}
	std::vector<Vec2> cageUv;
	if (cage.enabled && !tris.empty())
	{
		// Smooth closed grid around the vertical axis (see SimCageParams). Angle 0 = +y (the character's front).
		std::vector<std::uint32_t> used;
		{
			std::set<std::uint32_t> u;
			for (const auto& tr : tris)
				u.insert(tr.begin(), tr.end());
			used.assign(u.begin(), u.end());
		}
		float cx = 0.0f, cy = 0.0f;
		for (std::uint32_t v : used)
			cx += pos[v].x, cy += pos[v].y;
		cx /= static_cast<float>(used.size());
		cy /= static_cast<float>(used.size());
		const int   nc = std::max(8, cage.columns);
		const float pi = 3.14159265f;
		auto angDiff = [&](float a, float b) { float d = std::fmod(a - b + 3.0f * pi, 2.0f * pi) - pi; return std::fabs(d); };
		auto angOf = [&](const Vec3& p) { return std::atan2(p.x - cx, p.y - cy); };
		const float half = 1.5f * pi / static_cast<float>(nc);
		std::vector<float> top(nc, -1e30f), bot(nc, 1e30f);
		for (int i = 0; i < nc; ++i)
		{
			const float th = 2.0f * pi * static_cast<float>(i) / static_cast<float>(nc);
			for (std::uint32_t v : used)
				if (angDiff(angOf(pos[v]), th) < half)
					top[i] = std::max(top[i], pos[v].z), bot[i] = std::min(bot[i], pos[v].z);
			// every layer must lie between the top and bottom rows: a render vertex beyond the cage's edge is extrapolated
			// from the edge triangle, i.e. it swings with the first free row (a coat waistband above the skirt's top edge
			// went into the hips)
			for (const Vec3& p : outerZ)
				if (angDiff(angOf(p), th) < half)
					bot[i] = std::min(bot[i], p.z), top[i] = std::max(top[i], p.z);
		}
		float longest = 0.0f;
		bool  ok = true;
		for (int i = 0; i < nc; ++i)
		{
			ok = ok && top[i] > bot[i];
			longest = std::max(longest, top[i] - bot[i]);
		}
		const int nr = std::max(3, static_cast<int>(std::ceil(longest / std::max(0.005f, cage.rowSpacing))) + 1);
		if (ok)
		{
			std::vector<Vec3>          cpos;
			std::vector<std::uint32_t> crep;
			for (int i = 0; i < nc; ++i)
			{
				const float th = 2.0f * pi * static_cast<float>(i) / static_cast<float>(nc);
				const float band = 0.75f * (top[i] - bot[i]) / static_cast<float>(nr - 1);
				std::vector<float> radius(nr, -1.0f);
				for (int j = 0; j < nr; ++j)
				{
					const float     z = top[i] + (bot[i] - top[i]) * static_cast<float>(j) / static_cast<float>(nr - 1);
					std::vector<float> rs;
					for (std::uint32_t v : used)
						if (angDiff(angOf(pos[v]), th) < half && std::fabs(pos[v].z - z) < band)
							rs.push_back(std::hypot(pos[v].x - cx, pos[v].y - cy));
					if (rs.empty())   // below the inner layer: an outer layer's longer hem (its own surface, so its offset stays small)
						for (const Vec3& q : outerZ)
							if (angDiff(angOf(q), th) < half && std::fabs(q.z - z) < band)
								rs.push_back(std::hypot(q.x - cx, q.y - cy));
					if (!rs.empty())
					{
						std::sort(rs.begin(), rs.end());
						radius[j] = rs[static_cast<std::size_t>(std::min(1.0f, std::max(0.0f, cage.surface)) * static_cast<float>(rs.size() - 1))];
					}
					else if (j >= 2)  // nothing in the cell: continue the flare
						radius[j] = radius[j - 1] + std::max(0.0f, radius[j - 1] - radius[j - 2]);
					else if (j == 1)
						radius[j] = radius[0];
					if (radius[j] < 0.0f)
						radius[j] = 0.01f;
					const Vec3 p(cx + radius[j] * std::sin(th), cy + radius[j] * std::cos(th), z);
					// representative: nearest inner-layer vertex (row 0: nearest pinned one, so the top edge is attached)
					std::uint32_t best = used.front();
					float         bd = 1e30f;
					for (int pass = 0; pass < 2 && bd >= 1e30f; ++pass)
						for (std::uint32_t v : used)
						{
							if (j == 0 && pass == 0 && !(rep[v] < pinWeight.size() && pinWeight[rep[v]] > 0.99f))
								continue;
							const float d = (pos[v] - p).Length();
							if (d < bd)
								bd = d, best = v;
						}
					cpos.push_back(p);
					crep.push_back(rep[best]);
					cageUv.push_back(Vec2{ static_cast<float>(i) / static_cast<float>(nc), static_cast<float>(j) / static_cast<float>(nr - 1) });
				}
			}
			std::vector<std::array<std::uint32_t, 3>> ctris;
			auto id = [&](int i, int j) { return static_cast<std::uint32_t>((i % nc) * nr + j); };
			for (int i = 0; i < nc; ++i)
				for (int j = 0; j + 1 < nr; ++j)
				{
					// CE winding with the face normal pointing away from the axis (as the render triangles)
					ctris.push_back({ id(i, j), id(i + 1, j), id(i, j + 1) });
					ctris.push_back({ id(i + 1, j), id(i + 1, j + 1), id(i, j + 1) });
				}
			{
				const auto& t = ctris.front();
				const Vec3  n = (cpos[t[1]] - cpos[t[0]]).Cross(cpos[t[2]] - cpos[t[0]]);
				const Vec3  out(cpos[t[0]].x - cx, cpos[t[0]].y - cy, 0.0f);
				if (n.Dot(out) < 0.0f)
					for (auto& tr : ctris)
						std::swap(tr[1], tr[2]);
			}
			pos = cpos;
			rep = crep;
			nrmSum.assign(pos.size(), Vec3());
			for (const auto& tr : ctris)
			{
				const Vec3 f = (pos[tr[1]] - pos[tr[0]]).Cross(pos[tr[2]] - pos[tr[0]]);
				for (std::uint32_t v : tr)
					nrmSum[v] = nrmSum[v] + f;
			}
			tris = ctris;
			skin.simCageColumns = nc;
			skin.simCageRows = nr;
		}
	}
	// only vertices the kept triangles use (a vertex left without triangles would be a free particle without links)
	{
		std::vector<std::uint32_t> remap(pos.size(), 0xFFFFFFFFu);
		std::vector<Vec3>          pos2, nrm2;
		std::vector<std::uint32_t> rep2;
		std::vector<Vec2>          uv2;
		for (auto& tr : tris)
			for (auto& v : tr)
			{
				if (remap[v] == 0xFFFFFFFFu)
				{
					remap[v] = static_cast<std::uint32_t>(pos2.size());
					pos2.push_back(pos[v]);
					rep2.push_back(rep[v]);
					nrm2.push_back(nrmSum[v]);
					if (!cageUv.empty())
						uv2.push_back(cageUv[v]);
				}
				v = remap[v];
			}
		pos.swap(pos2);
		rep.swap(rep2);
		nrmSum.swap(nrm2);
		cageUv.swap(uv2);
	}
	const std::size_t n = pos.size();
	if (n == 0 || n > 65535)
		return Error{ "MMD-SHEET-SIM", "sim skin '" + name + "' has " + std::to_string(n) + " vertices" };
	std::vector<Vec3> nrm(n);
	std::vector<Vec2> uv(n);
	for (std::size_t i = 0; i < n; ++i)
	{
		nrm[i] = nrmSum[i].Normalized();
		uv[i] = cageUv.empty() ? model.vertices[rep[i]].uv : cageUv[i];
		if (flipV && cageUv.empty())
			uv[i].y = 1.0f - uv[i].y;
	}
	std::vector<cgf::MeshTangents> corner;
	if (!ComputeEngineTangents(pos, nrm, uv, tris, corner, skin.tangentError))
		return Error{ "MMD-TANGENTS", "sim skin '" + name + "': " + skin.tangentError };
	std::vector<char> haveTangent(n, 0);
	skin.tangents.resize(n);
	for (std::size_t t = 0; t < tris.size(); ++t)
		for (int k = 0; k < 3; ++k)
			if (!haveTangent[tris[t][static_cast<std::size_t>(k)]])
			{
				haveTangent[tris[t][static_cast<std::size_t>(k)]] = 1;
				skin.tangents[tris[t][static_cast<std::size_t>(k)]] = corner[t * 3 + static_cast<std::size_t>(k)];
			}
	skin.bboxMin = Vec3(1e30f, 1e30f, 1e30f);
	skin.bboxMax = Vec3(-1e30f, -1e30f, -1e30f);
	for (std::size_t i = 0; i < n; ++i)
	{
		const std::uint32_t  pv = rep[i];
		const VertexWeights& w = weights[pv];
		skin.intToPmx.push_back(pv);
		skin.extToInt.push_back(static_cast<std::uint32_t>(i));
		skin.extToPmx.push_back(pv);
		skin.positions.push_back(pos[i]);
		skin.normals.push_back(nrm[i]);
		skin.texcoords.push_back(uv[i]);
		cgf::IntSkinVertex iv;
		std::memset(&iv, 0, sizeof(iv));
		iv.pos[0] = pos[i].x; iv.pos[1] = pos[i].y; iv.pos[2] = pos[i].z;
		cgf::BoneMapping bm;
		std::memset(&bm, 0, sizeof(bm));
		for (int k = 0; k < w.count; ++k)
		{
			iv.boneIds[k] = w.joints[k];
			iv.weights[k] = w.weights[k];
			bm.boneIds[k] = w.joints[k];
			bm.weights[k] = w.quantised[k];
		}
		// pin paint: 255 * (1 - w), w = weight on bones outside the sheet (pinned = 1, CharacterManager.cpp:1340-1346). The
		// engine reads the low byte of the software mesh colour, which it takes from the render mesh's C4B colour
		// (Vertex/VertexData.cpp:212-218), i.e. after the renderer's channel order; the value goes into R, G and B so the
		// pin does not depend on that order (alpha 255).
		const float pin = std::min(1.0f, std::max(0.0f, pv < pinWeight.size() ? pinWeight[pv] : 0.0f));
		const std::uint8_t red = static_cast<std::uint8_t>(std::lround(255.0f * (1.0f - pin)));
		iv.color[0] = red; iv.color[1] = red; iv.color[2] = red; iv.color[3] = 0xFF;
		skin.colors.push_back(static_cast<std::uint32_t>(red) | (static_cast<std::uint32_t>(red) << 8) | (static_cast<std::uint32_t>(red) << 16) | 0xFF000000u);
		skin.intVertices.push_back(iv);
		skin.boneMapping.push_back(bm);
		skin.bboxMin = Vec3(std::min(skin.bboxMin.x, pos[i].x), std::min(skin.bboxMin.y, pos[i].y), std::min(skin.bboxMin.z, pos[i].z));
		skin.bboxMax = Vec3(std::max(skin.bboxMax.x, pos[i].x), std::max(skin.bboxMax.y, pos[i].y), std::max(skin.bboxMax.z, pos[i].z));
		if (w.count > 1)
			++skin.multiBoneVertices;
	}
	for (const auto& tr : tris)
	{
		skin.intFaces.push_back({ static_cast<std::uint16_t>(tr[0]), static_cast<std::uint16_t>(tr[1]), static_cast<std::uint16_t>(tr[2]) });
		for (std::uint32_t v : tr)
			skin.indices.push_back(v);
	}
	CeSubset sub;
	sub.pmxMaterial = material;
	sub.firstIndex = 0;
	sub.numIndices = static_cast<int>(skin.indices.size());
	sub.firstVertex = 0;
	sub.numVertices = static_cast<int>(n);
	sub.center = (skin.bboxMin + skin.bboxMax) * 0.5f;
	for (const Vec3& p : pos)
		sub.radius = std::max(sub.radius, (p - sub.center).Length());
	skin.subsets.push_back(sub);
	return skin;
}

} // namespace mmd
