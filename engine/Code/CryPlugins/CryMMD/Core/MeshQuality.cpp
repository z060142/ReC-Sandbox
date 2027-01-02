#include "MmdCore/MeshQuality.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>

namespace mmd
{

namespace
{
using Tri = std::array<std::uint32_t, 3>;

//! Rotation that starts at the smallest id; keeps the winding.
Tri Canonical(Tri t)
{
	int k = 0;
	if (t[1] < t[k]) k = 1;
	if (t[2] < t[k]) k = 2;
	return { t[static_cast<std::size_t>(k)], t[static_cast<std::size_t>((k + 1) % 3)], t[static_cast<std::size_t>((k + 2) % 3)] };
}

struct PosKey
{
	std::uint32_t bits[3];
	bool operator<(const PosKey& o) const { return std::memcmp(bits, o.bits, sizeof(bits)) < 0; }
};
} // namespace

MeshQualityReport AnalyseMeshQuality(const PmxModel& model)
{
	MeshQualityReport r;
	r.perMaterial.resize(model.materials.size());

	// Position ids: vertices with bit-identical positions share an id.
	std::map<PosKey, std::uint32_t> posIds;
	std::vector<std::uint32_t>      posOf(model.vertices.size());
	for (std::size_t v = 0; v < model.vertices.size(); ++v)
	{
		PosKey k;
		std::memcpy(k.bits, &model.vertices[v].position, sizeof(k.bits));
		auto it = posIds.emplace(k, static_cast<std::uint32_t>(posIds.size())).first;
		posOf[v] = it->second;
	}

	std::vector<char> used(model.vertices.size(), 0);
	struct Entry
	{
		int material;
		Tri indices;
	};
	std::map<Tri, std::vector<Entry>> byPositions; // canonical position triangle -> triangles
	std::size_t                       first = 0;
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		MaterialQuality&  q = r.perMaterial[m];
		const std::size_t count = static_cast<std::size_t>(model.materials[m].indexCount);
		for (std::size_t i = first; i < first + count; i += 3)
		{
			const Tri t = { model.indices[i], model.indices[i + 1], model.indices[i + 2] };
			++q.triangles;
			for (std::uint32_t v : t)
				used[v] = 1;
			if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2])
			{
				++q.indexDegenerate;
				continue;
			}
			const Vec3& a = model.vertices[t[0]].position;
			const Vec3& b = model.vertices[t[1]].position;
			const Vec3& c = model.vertices[t[2]].position;
			const Vec3  n = (b - a).Cross(c - a);
			if (n.LengthSq() <= 1e-14f)
			{
				++q.zeroArea;
				continue;
			}
			const Tri pt = { posOf[t[0]], posOf[t[1]], posOf[t[2]] };
			if (pt[0] == pt[1] || pt[1] == pt[2] || pt[0] == pt[2])
			{
				++q.zeroArea;
				continue;
			}
			byPositions[Canonical(pt)].push_back(Entry{ static_cast<int>(m), Canonical(t) });
		}
		first += count;
	}

	std::map<std::pair<int, int>, std::size_t> pairs;
	for (const auto& kv : byPositions)
	{
		const std::vector<Entry>& same = kv.second;
		// Duplicates with the same winding.
		for (std::size_t i = 1; i < same.size(); ++i)
		{
			bool sameIdx = false;
			for (std::size_t j = 0; j < i; ++j)
				if (same[j].indices == same[i].indices)
					sameIdx = true;
			if (sameIdx)
				++r.perMaterial[static_cast<std::size_t>(same[i].material)].duplicateSameIndices;
			else
				++r.perMaterial[static_cast<std::size_t>(same[i].material)].duplicateSamePositions;
		}
		// Opposite winding partners: (a,c,b). Count each unordered pair once (lexicographically smaller key owns it).
		const Tri rev = Canonical({ kv.first[0], kv.first[2], kv.first[1] });
		if (!(kv.first < rev))
			continue;
		auto it = byPositions.find(rev);
		if (it == byPositions.end())
			continue;
		for (const Entry& e : same)
			++r.perMaterial[static_cast<std::size_t>(e.material)].oppositeCoincident;
		for (const Entry& e : it->second)
			++r.perMaterial[static_cast<std::size_t>(e.material)].oppositeCoincident;
		for (const Entry& a : same)
			for (const Entry& b : it->second)
				++pairs[{ std::min(a.material, b.material), std::max(a.material, b.material) }];
	}
	for (const auto& kv : pairs)
		r.coincidentPairs.push_back(CoincidentPair{ kv.first.first, kv.first.second, kv.second });
	for (char u : used)
		if (!u)
			++r.orphanVertices;
	return r;
}

} // namespace mmd
