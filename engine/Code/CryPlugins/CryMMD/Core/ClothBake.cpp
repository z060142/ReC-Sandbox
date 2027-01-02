// MmdCore - drape bake of a VCloth part (see MmdCore/ClothBake.h).
#include "MmdCore/ClothBake.h"

#include "MmdCore/Json.h"
#include "MmdCore/JsonReader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace mmd
{

namespace
{

constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;

void Fnv(std::uint64_t& h, const void* p, std::size_t n)
{
	const unsigned char* b = static_cast<const unsigned char*>(p);
	for (std::size_t i = 0; i < n; ++i)
		h = (h ^ b[i]) * kFnvPrime;
}

std::string Hex64(std::uint64_t v)
{
	char b[24];
	std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v));
	return b;
}

bool ParseHex64(const std::string& s, std::uint64_t& out)
{
	if (s.empty() || s.size() > 16)
		return false;
	std::uint64_t v = 0;
	for (char c : s)
	{
		int d = -1;
		if (c >= '0' && c <= '9')
			d = c - '0';
		else if (c >= 'a' && c <= 'f')
			d = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			d = c - 'A' + 10;
		if (d < 0)
			return false;
		v = (v << 4) | static_cast<std::uint64_t>(d);
	}
	out = v;
	return true;
}

//! CE (metres, Z up) offset -> MMD units (inverse of CoordSpace::Position: ce = s * (-x, -z, y)).
Vec3 CeToMmdOffset(const Vec3& ce, float scale)
{
	return Vec3(-ce.x, ce.z, -ce.y) * (1.0f / scale);
}

//! Area-weighted face normal sum per vertex over every triangle of the model.
std::vector<Vec3> FaceNormalSums(const PmxModel& model, const std::vector<char>& wanted)
{
	std::vector<Vec3> sums(model.vertices.size());
	for (std::size_t i = 0; i + 2 < model.indices.size(); i += 3)
	{
		const std::uint32_t a = static_cast<std::uint32_t>(model.indices[i]), b = static_cast<std::uint32_t>(model.indices[i + 1]),
		                    c = static_cast<std::uint32_t>(model.indices[i + 2]);
		if (a >= sums.size() || b >= sums.size() || c >= sums.size())
			continue;
		if (!wanted[a] && !wanted[b] && !wanted[c])
			continue;
		const Vec3 n = (model.vertices[b].position - model.vertices[a].position).Cross(model.vertices[c].position - model.vertices[a].position);
		sums[a] = sums[a] + n;
		sums[b] = sums[b] + n;
		sums[c] = sums[c] + n;
	}
	return sums;
}

//! Rotation that takes unit a to unit b, applied to v (Rodrigues, minimal arc). Unchanged when a and b are opposite.
Vec3 RotateByArc(const Vec3& a, const Vec3& b, const Vec3& v)
{
	const float c = a.Dot(b);
	if (c < -0.9999f)
		return v;
	const Vec3 k = a.Cross(b);
	return v * c + k.Cross(v) + k * (k.Dot(v) / (1.0f + c));
}

void WriteNumberPairs(JsonWriter& j, const char* key, const std::vector<std::pair<std::string, double>>& pairs)
{
	j.Key(key).BeginObject();
	for (const auto& p : pairs)
		j.Key(p.first.c_str()).Float(p.second);
	j.EndObject();
}

void ReadNumberPairs(const JsonValue& v, std::vector<std::pair<std::string, double>>& out)
{
	for (const auto& m : v.Members())
		if (m.second.IsNumber())
			out.emplace_back(m.first, m.second.AsDouble());
}

} // namespace

std::uint64_t DrapeFingerprint(const PmxModel& authored, const std::vector<DrapeVertexOffset>& offsets)
{
	std::uint64_t       h = kFnvOffset;
	const std::uint32_t n = static_cast<std::uint32_t>(authored.vertices.size());
	Fnv(h, &n, sizeof(n));
	for (const DrapeVertexOffset& o : offsets)
	{
		Fnv(h, &o.vertex, sizeof(o.vertex));
		if (o.vertex < authored.vertices.size())
		{
			const PmxVertex& v = authored.vertices[o.vertex];
			const float      f[6] = { v.position.x, v.position.y, v.position.z, v.normal.x, v.normal.y, v.normal.z };
			Fnv(h, f, sizeof(f));
		}
	}
	return h;
}

std::string DrapeFileJson(const DrapeFile& file)
{
	JsonWriter j;
	j.BeginObject();
	j.Key("schema").String("mmd-drape");
	j.Key("version").Int(DrapeFile::kVersion);
	j.Key("note").String("Settled shape of VCloth parts (MMD Tool > Drape > Bake): per-PMX-vertex offsets from the authored positions, PMX "
	                     "units. Applied by the converter on every conversion; delete this file (or Remove Drape) to restore the authored shape.");
	j.Key("pmxVertices").UInt(file.pmxVertices);
	j.Key("fingerprint").String(Hex64(file.fingerprint));
	j.Key("parts").BeginArray();
	for (const std::string& p : file.parts)
		j.String(p);
	j.EndArray();
	WriteNumberPairs(j, "settings", file.settings);
	WriteNumberPairs(j, "stats", file.stats);
	std::vector<std::uint32_t> idx;
	std::vector<float>         off;
	idx.reserve(file.offsets.size());
	off.reserve(file.offsets.size() * 3);
	for (const DrapeVertexOffset& o : file.offsets)
	{
		idx.push_back(o.vertex);
		off.push_back(o.offset.x);
		off.push_back(o.offset.y);
		off.push_back(o.offset.z);
	}
	j.Key("vertices").IntArray(idx.begin(), idx.end());
	j.Key("offsets").Vec(off.data(), static_cast<int>(off.size()));
	j.EndObject();
	return j.Str() + "\n";
}

Expected<DrapeFile> ParseDrapeFile(const std::string& text)
{
	auto parsed = JsonValue::Parse(text);
	if (!parsed)
		return parsed.GetError();
	const JsonValue& r = parsed.Value();
	if (r.Get("schema").AsString() != "mmd-drape")
		return Error{ "MMD-DRAPE-FILE", "not a drape file (schema is not mmd-drape)" };
	if (r.Get("version").AsInt() != DrapeFile::kVersion)
		return Error{ "MMD-DRAPE-FILE", "drape file version " + std::to_string(r.Get("version").AsInt()) + " is not supported" };
	DrapeFile f;
	f.pmxVertices = static_cast<std::uint32_t>(r.Get("pmxVertices").AsInt());
	if (!ParseHex64(r.Get("fingerprint").AsString(), f.fingerprint))
		return Error{ "MMD-DRAPE-FILE", "drape file has no valid fingerprint" };
	for (const JsonValue& p : r.Get("parts").Items())
		f.parts.push_back(p.AsString());
	ReadNumberPairs(r.Get("settings"), f.settings);
	ReadNumberPairs(r.Get("stats"), f.stats);
	const JsonValue& idx = r.Get("vertices");
	const JsonValue& off = r.Get("offsets");
	if (!idx.IsArray() || !off.IsArray() || off.Size() != idx.Size() * 3)
		return Error{ "MMD-DRAPE-FILE", "drape file: 'vertices' and 'offsets' do not match (3 numbers per vertex)" };
	f.offsets.resize(idx.Size());
	for (std::size_t i = 0; i < idx.Size(); ++i)
	{
		const std::int64_t v = idx[i].AsInt(-1);
		if (v < 0 || (i > 0 && static_cast<std::uint32_t>(v) <= f.offsets[i - 1].vertex))
			return Error{ "MMD-DRAPE-FILE", "drape file: vertex indices must be ascending and unique" };
		f.offsets[i].vertex = static_cast<std::uint32_t>(v);
		f.offsets[i].offset = Vec3(off[3 * i].AsFloat(), off[3 * i + 1].AsFloat(), off[3 * i + 2].AsFloat());
		if (!std::isfinite(f.offsets[i].offset.x) || !std::isfinite(f.offsets[i].offset.y) || !std::isfinite(f.offsets[i].offset.z))
			return Error{ "MMD-DRAPE-FILE", "drape file: offset of vertex " + std::to_string(v) + " is not finite" };
	}
	return f;
}

bool ApplyDrape(PmxModel& model, const DrapeFile& file, std::string& why, float* pMaxMove)
{
	if (file.pmxVertices != model.vertices.size())
	{
		why = "it was made for a PMX with " + std::to_string(file.pmxVertices) + " vertices, this one has " + std::to_string(model.vertices.size());
		return false;
	}
	for (const DrapeVertexOffset& o : file.offsets)
		if (o.vertex >= model.vertices.size())
		{
			why = "vertex " + std::to_string(o.vertex) + " does not exist";
			return false;
		}
	if (DrapeFingerprint(model, file.offsets) != file.fingerprint)
	{
		why = "the PMX's vertices changed since the bake (fingerprint differs)";
		return false;
	}
	std::vector<char> wanted(model.vertices.size(), 0);
	for (const DrapeVertexOffset& o : file.offsets)
		wanted[o.vertex] = 1;
	const std::vector<Vec3> before = FaceNormalSums(model, wanted);
	float maxMove = 0.0f;
	for (const DrapeVertexOffset& o : file.offsets)
	{
		model.vertices[o.vertex].position = model.vertices[o.vertex].position + o.offset;
		maxMove = std::max(maxMove, o.offset.Length());
	}
	const std::vector<Vec3> after = FaceNormalSums(model, wanted);
	for (const DrapeVertexOffset& o : file.offsets)
	{
		const Vec3& a = before[o.vertex];
		const Vec3& b = after[o.vertex];
		if (a.LengthSq() < 1e-24f || b.LengthSq() < 1e-24f)
			continue;
		PmxVertex& v = model.vertices[o.vertex];
		v.normal = RotateByArc(a.Normalized(), b.Normalized(), v.normal).Normalized();
	}
	if (pMaxMove)
		*pMaxMove = maxMove;
	return true;
}

std::vector<ClothWrapEntry> WrapToSimMesh(const std::vector<Vec3>& render, const std::vector<Vec3>& sim, const std::vector<std::uint32_t>& simIndices)
{
	std::vector<ClothWrapEntry> out(render.size());
	if (sim.empty())
		return out;
	std::vector<std::vector<int>> adj(sim.size());
	for (std::size_t t = 0; t + 2 < simIndices.size(); t += 3)
		for (int k = 0; k < 3; ++k)
			if (simIndices[t + static_cast<std::size_t>(k)] < sim.size())
				adj[simIndices[t + static_cast<std::size_t>(k)]].push_back(static_cast<int>(t / 3));
	for (std::size_t r = 0; r < render.size(); ++r)
	{
		const Vec3& p = render[r];
		int         closest = 0;
		float       best = 3.4e38f;
		for (std::size_t i = 0; i < sim.size(); ++i)
		{
			const float d2 = (p - sim[i]).LengthSq();
			if (d2 < best)
				best = d2, closest = static_cast<int>(i);
		}
		ClothWrapEntry& e = out[r];
		e.iMap = closest;
		if (best < 0.001f * 0.001f)
			continue;   // a copy of the particle (iTri -1)
		for (int tri : adj[static_cast<std::size_t>(closest)])
		{
			int i2 = 0;
			for (int k = 0; k < 3; ++k)
				if (simIndices[3 * static_cast<std::size_t>(tri) + static_cast<std::size_t>(k)] == static_cast<std::uint32_t>(closest))
					i2 = k;
			const Vec3 p0 = sim[static_cast<std::size_t>(closest)];
			const Vec3 u = sim[simIndices[3 * static_cast<std::size_t>(tri) + static_cast<std::size_t>((i2 + 1) % 3)]] - p0;
			const Vec3 v = sim[simIndices[3 * static_cast<std::size_t>(tri) + static_cast<std::size_t>((i2 + 2) % 3)]] - p0;
			Vec3        w = p - p0;
			const Vec3  n = u.Cross(v).Normalized();
			const float h = w.Dot(n);
			w = w - n * h;
			const float d00 = u.Dot(u), d01 = u.Dot(v), d11 = v.Dot(v), d20 = w.Dot(u), d21 = w.Dot(v);
			const float den = d00 * d11 - d01 * d01;
			const float s = (d11 * d20 - d01 * d21) / den, t = (d00 * d21 - d01 * d20) / den;
			if ((s >= 0.0f && t >= 0.0f) || e.iTri < 0)
			{
				e.iMap = i2;
				e.iTri = tri;
				e.s = s;
				e.t = t;
				e.h = h;
			}
		}
		if (e.iTri < 0)
			e.iMap = closest;   // particle without a triangle: a copy
	}
	return out;
}

std::vector<Vec3> EvaluateWrap(const std::vector<ClothWrapEntry>& wrap, const std::vector<Vec3>& sim, const std::vector<std::uint32_t>& simIndices)
{
	std::vector<Vec3> normals(sim.size());
	for (std::size_t t = 0; t + 2 < simIndices.size(); t += 3)
	{
		const std::uint32_t a = simIndices[t], b = simIndices[t + 1], c = simIndices[t + 2];
		if (a >= sim.size() || b >= sim.size() || c >= sim.size())
			continue;
		const Vec3 n = (sim[b] - sim[a]).Cross(sim[c] - sim[a]);
		normals[a] = normals[a] + n;
		normals[b] = normals[b] + n;
		normals[c] = normals[c] + n;
	}
	for (Vec3& n : normals)
		n = n.Normalized();
	std::vector<Vec3> out(wrap.size());
	for (std::size_t i = 0; i < wrap.size(); ++i)
	{
		const ClothWrapEntry& e = wrap[i];
		if (e.iTri < 0)
		{
			out[i] = e.iMap >= 0 && static_cast<std::size_t>(e.iMap) < sim.size() ? sim[static_cast<std::size_t>(e.iMap)] : Vec3();
			continue;
		}
		const std::size_t base = 3 * static_cast<std::size_t>(e.iTri);
		const std::uint32_t idx = simIndices[base + static_cast<std::size_t>(e.iMap)];
		const std::uint32_t idx0 = simIndices[base + static_cast<std::size_t>((e.iMap + 1) % 3)];
		const std::uint32_t idx1 = simIndices[base + static_cast<std::size_t>((e.iMap + 2) % 3)];
		const Vec3 u = sim[idx0] - sim[idx];
		const Vec3 v = sim[idx1] - sim[idx];
		const Vec3 n = normals[idx] * (1.0f - e.s - e.t) + normals[idx0] * e.s + normals[idx1] * e.t;
		out[i] = sim[idx] + u * e.s + v * e.t + n * e.h;
	}
	return out;
}

Expected<std::vector<DrapeVertexOffset>> ComputeDrapeOffsets(const PmxModel& authored, const PmxModel& current, const CoordSpace& space,
                                                            const CeSkin& render, const CeSkin& sim, const std::vector<Vec3>& captured,
                                                            DrapeBakeStats& stats)
{
	stats = DrapeBakeStats();
	if (captured.size() != sim.positions.size())
		return Error{ "MMD-DRAPE-CAPTURE", "the capture has " + std::to_string(captured.size()) + " particles, the sim skin '" + sim.name + "' " +
		                                       std::to_string(sim.positions.size()) + " vertices (the model changed since the preview started?)" };
	if (authored.vertices.size() != current.vertices.size())
		return Error{ "MMD-DRAPE-CAPTURE", "authored and current model differ in vertex count" };
	for (const Vec3& p : captured)
		if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
			return Error{ "MMD-DRAPE-CAPTURE", "the capture holds a particle that is not finite (the simulation exploded); nothing baked" };
	// one entry per PMX vertex of the render skin (first external vertex)
	std::vector<std::uint32_t> pmx;
	{
		std::set<std::uint32_t> seen;
		for (std::uint32_t v : render.extToPmx)
			if (v < current.vertices.size() && seen.insert(v).second)
				pmx.push_back(v);
		std::sort(pmx.begin(), pmx.end());
	}
	std::vector<Vec3> r0(pmx.size());
	for (std::size_t i = 0; i < pmx.size(); ++i)
		r0[i] = space.Position(current.vertices[pmx[i]].position);
	const std::vector<ClothWrapEntry> wrap = WrapToSimMesh(r0, sim.positions, sim.indices);
	const std::vector<Vec3>           p0 = EvaluateWrap(wrap, sim.positions, sim.indices);
	const std::vector<Vec3>           p1 = EvaluateWrap(wrap, captured, sim.indices);
	std::vector<DrapeVertexOffset>    out;
	out.reserve(pmx.size());
	double sumMove = 0.0;
	stats.renderVertices = pmx.size();
	for (std::size_t i = 0; i < pmx.size(); ++i)
	{
		const Vec3  dCe = p1[i] - p0[i];   // the change of the wrapped point: exact 0 where the cloth did not move
		const float move = dCe.Length();
		sumMove += move;
		stats.maxMoveCm = std::max(stats.maxMoveCm, move * 100.0f);
		if (move > 0.0001f)
			++stats.moved;
		const Vec3 now = current.vertices[pmx[i]].position + CeToMmdOffset(dCe, space.scale);
		const Vec3 off = now - authored.vertices[pmx[i]].position;
		if (off.LengthSq() > 1e-12f)
			out.push_back(DrapeVertexOffset{ pmx[i], off });
	}
	stats.meanMoveCm = pmx.empty() ? 0.0f : static_cast<float>(100.0 * sumMove / static_cast<double>(pmx.size()));
	// pinned particles (colour red 0 = weight 1, CharacterManager.cpp LoadVClothGeometry) should not have moved
	for (std::size_t i = 0; i < sim.positions.size() && i < sim.colors.size(); ++i)
		if (1.0f - static_cast<float>(sim.colors[i] & 0xffu) / 255.0f > 0.99f)
			stats.pinnedMaxCm = std::max(stats.pinnedMaxCm, (captured[i] - sim.positions[i]).Length() * 100.0f);
	// edge length change of the sim mesh against the shape it was captured from (the new rest lengths)
	std::set<std::pair<std::uint32_t, std::uint32_t>> edges;
	for (std::size_t t = 0; t + 2 < sim.indices.size(); t += 3)
		for (int k = 0; k < 3; ++k)
		{
			std::uint32_t a = sim.indices[t + static_cast<std::size_t>(k)], b = sim.indices[t + static_cast<std::size_t>((k + 1) % 3)];
			if (a > b)
				std::swap(a, b);
			if (a != b && b < sim.positions.size())
				edges.insert({ a, b });
		}
	std::vector<float> strain;
	strain.reserve(edges.size());
	for (const auto& e : edges)
	{
		const float l0 = (sim.positions[e.second] - sim.positions[e.first]).Length();
		if (l0 < 1e-6f)
			continue;
		const float d = 100.0f * ((captured[e.second] - captured[e.first]).Length() / l0 - 1.0f);
		strain.push_back(std::fabs(d));
		stats.edgeMaxStretchPct = std::max(stats.edgeMaxStretchPct, d);
		stats.edgeMaxCompressPct = std::max(stats.edgeMaxCompressPct, -d);
	}
	if (!strain.empty())
	{
		std::sort(strain.begin(), strain.end());
		stats.edgeP95Pct = strain[std::min(strain.size() - 1, static_cast<std::size_t>(0.95 * static_cast<double>(strain.size())))];
	}
	return out;
}

Expected<DrapeCapture> ParseDrapeCapture(const std::string& text)
{
	auto parsed = JsonValue::Parse(text);
	if (!parsed)
		return parsed.GetError();
	const JsonValue& r = parsed.Value();
	if (r.Get("schema").AsString() != "mmd-drape-capture")
		return Error{ "MMD-DRAPE-CAPTURE", "not a drape capture (schema is not mmd-drape-capture)" };
	DrapeCapture c;
	ReadNumberPairs(r.Get("settings"), c.settings);
	for (const JsonValue& j : r.Get("posedJoints").Items())
		if (!j.AsString().empty())
			c.posedJoints.push_back(j.AsString());
	for (const JsonValue& p : r.Get("parts").Items())
	{
		DrapeCapturePart part;
		part.attachment = p.Get("attachment").AsString();
		const JsonValue& pos = p.Get("positions");
		if (part.attachment.empty() || !pos.IsArray() || pos.Size() % 3 != 0 || pos.Size() == 0)
			return Error{ "MMD-DRAPE-CAPTURE", "drape capture: a part without attachment name or positions" };
		part.positions.resize(pos.Size() / 3);
		for (std::size_t i = 0; i < part.positions.size(); ++i)
			part.positions[i] = Vec3(pos[3 * i].AsFloat(), pos[3 * i + 1].AsFloat(), pos[3 * i + 2].AsFloat());
		c.parts.push_back(std::move(part));
	}
	if (c.parts.empty())
		return Error{ "MMD-DRAPE-CAPTURE", "drape capture holds no part" };
	return c;
}

} // namespace mmd
