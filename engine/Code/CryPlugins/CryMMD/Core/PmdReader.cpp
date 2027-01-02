// MmdCore - PMD 1.0 reader. Fills the same PmxModel the PMX reader does, so everything downstream (skin split,
// materials, morphs, physics, Kind detection, props, drape, parts) runs unchanged.
//
// PMD -> PMX mapping follows what PmxEditor's PMD import produces (checked against a model published in
// both formats):
//   vertices    2 bones + weight 0..100 -> BDEF2 (BDEF1 when one bone carries everything); edge flag 1 -> edge scale 0
//   materials   alpha < 1 -> double sided; alpha 0.98 -> no self shadow (MMD's PMD rule); ground shadow always; edge flag ->
//               PMX edge, black, size 1; "tex*sphere" texture field split, .sph -> multiply, .spa -> add sphere;
//               toon index -> the toon list entry; toon01..10.bmp -> shared toon, any other name -> a texture
//   bones       type 0 rotate, 1 rotate+move, 2 IK, 4 IK-affected (plain), 5 rotation-influenced -> append rotate 1.0 from
//               the bone in the IK field, 6 IK target / 7 invisible -> not visible, 8 twist -> fixed axis towards the
//               tail, 9 co-rotate -> append rotate from the tail field's bone, ratio = (int16) IK field / 100
//   IK list     limit angle = control weight x 4 (radians per iteration); links named "ひざ" get MMD's knee limit
//               (X only, -180..-0.5 degrees) as MMD applies it to PMD models
//   morphs      base morph dropped; every other morph's indices go through the base list; offsets kept (relative)
//   frames      "Root" (bone 0), "表情" (the morph display list), then the named bone frames
//   rigid body  position is relative to its bone in PMD -> absolute (bone 0 when it has none, as MMD does)
// PMD has no material / UV / group / bone / flip / impulse morphs, no SDEF / BDEF4 / QDEF and no soft bodies.
#include "MmdCore/Pmx.h"
#include "MmdCore/Sjis.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace mmd
{

namespace
{

constexpr std::uint32_t kMaxCount = 50000000;
constexpr float         kPi = 3.14159265358979f;

class PmdReader
{
public:
	PmdReader(const std::uint8_t* data, std::size_t size) : m_data(data), m_size(size) {}

	bool        Failed() const { return m_failed; }
	std::size_t Offset() const { return m_pos; }
	std::size_t Remaining() const { return m_size - m_pos; }
	void        Seek(std::size_t pos) { m_pos = pos; m_failed = false; }

	bool Bytes(void* dst, std::size_t n)
	{
		if (m_failed || n > m_size - m_pos)
		{
			m_failed = true;
			std::memset(dst, 0, n);
			return false;
		}
		std::memcpy(dst, m_data + m_pos, n);
		m_pos += n;
		return true;
	}
	template<class T> T Pod()
	{
		T v{};
		Bytes(&v, sizeof(T));
		return v;
	}
	std::uint8_t  U8()  { return Pod<std::uint8_t>(); }
	std::uint16_t U16() { return Pod<std::uint16_t>(); }
	std::uint32_t U32() { return Pod<std::uint32_t>(); }
	float         F32() { return Pod<float>(); }
	Vec2          V2()  { Vec2 v; v.x = F32(); v.y = F32(); return v; }
	Vec3          V3()  { Vec3 v; v.x = F32(); v.y = F32(); v.z = F32(); return v; }

	//! Fixed-size Shift-JIS field (stops at the first NUL).
	std::string Name(std::size_t field, int* pBad)
	{
		if (m_failed || field > Remaining())
		{
			m_failed = true;
			return std::string();
		}
		bool        valid = true;
		std::string s = SjisFieldToUtf8(m_data + m_pos, field, &valid);
		m_pos += field;
		if (!valid && pBad)
			++*pBad;
		return s;
	}
	//! A count; a value larger than what the rest of the file can hold (each item >= minItemSize bytes) fails.
	std::uint32_t Count(std::uint32_t n, std::size_t minItemSize)
	{
		if (m_failed || n > kMaxCount || static_cast<std::uint64_t>(n) * minItemSize > Remaining())
		{
			m_failed = true;
			return 0;
		}
		return n;
	}

private:
	const std::uint8_t* m_data;
	std::size_t         m_size;
	std::size_t         m_pos = 0;
	bool                m_failed = false;
};

Error Truncated(const char* section, std::size_t offset)
{
	return Error{ "MMD-PMD-TRUNCATED", std::string("PMD file ends early or holds an invalid count in section '") + section + "' (byte offset " + std::to_string(offset) + ")" };
}

void Diag(IConvertListener* listener, Severity s, const char* code, const std::string& msg, const std::string& where = std::string())
{
	if (listener)
		listener->OnDiagnostic(Diagnostic{ s, code, msg, where });
}

std::string Lower(std::string s)
{
	for (char& ch : s)
		ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
	return s;
}

std::string Trim(const std::string& s)
{
	std::size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
		++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
		--b;
	return s.substr(a, b - a);
}

bool EndsWith(const std::string& s, const char* suffix)
{
	const std::size_t n = std::strlen(suffix);
	return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

//! "toon01.bmp".."toon10.bmp" -> 0..9 (MMD's shared toons), otherwise -1.
int SharedToonNumber(const std::string& name)
{
	const std::string l = Lower(name);
	for (int i = 0; i < 10; ++i)
	{
		char b[16];
		std::snprintf(b, sizeof(b), "toon%02d.bmp", i + 1);
		if (l == b)
			return i;
	}
	return -1;
}

struct PmdIk
{
	std::uint16_t              bone = 0, target = 0, iterations = 0;
	float                      weight = 0.0f;
	std::vector<std::uint16_t> links;
};

struct PmdSkinVertex
{
	std::uint32_t index = 0;
	Vec3          offset;
};

struct PmdSkin
{
	std::string                name;
	std::uint8_t               type = 0; //!< 0 base, 1 eyebrow, 2 eye, 3 lip, 4 other
	std::vector<PmdSkinVertex> vertices;
};

} // namespace

bool IsPmdData(const std::uint8_t* data, std::size_t size)
{
	return size >= 3 && std::memcmp(data, "Pmd", 3) == 0;
}

Expected<PmxModel> ParsePmd(const std::uint8_t* data, std::size_t size, IConvertListener* listener)
{
	PmdReader r(data, size);
	PmxModel  m;
	int       badText = 0;

	if (!IsPmdData(data, size))
		return Error{ "MMD-PMD-MAGIC", "not a PMD file (missing 'Pmd' signature)" };
	r.Seek(3);
	const float version = r.F32();
	if (r.Failed())
		return Truncated("header", r.Offset());
	if (std::fabs(version - 1.0f) > 1e-4f)
		Diag(listener, Severity::Warning, "MMD-PMD-VERSION", "PMD version " + std::to_string(version) + " (1.0 expected); reading it as 1.0");
	// What the rest of the converter sees: a PMX-shaped model, strings already UTF-8. version 1.0 marks a PMD source.
	m.header.version = 1.0f;
	m.header.encoding = 1;
	m.header.additionalUvCount = 0;
	m.header.vertexIndexSize = 2;
	m.header.textureIndexSize = 4;
	m.header.materialIndexSize = 4;
	m.header.boneIndexSize = 2;
	m.header.morphIndexSize = 2;
	m.header.rigidBodyIndexSize = 4;
	m.header.pmd = 1;
	m.name = r.Name(20, &badText);
	m.comment = r.Name(256, &badText);
	if (r.Failed())
		return Truncated("header", r.Offset());

	// Vertices (38 bytes each)
	{
		const std::uint32_t n = r.Count(r.U32(), 38);
		if (r.Failed())
			return Truncated("vertices", r.Offset());
		m.vertices.resize(n);
		for (PmxVertex& v : m.vertices)
		{
			v.position = r.V3();
			v.normal = r.V3();
			v.uv = r.V2();
			const std::uint16_t b0 = r.U16(), b1 = r.U16();
			const std::uint8_t  w = r.U8();
			const std::uint8_t  noEdge = r.U8();
			const float         w0 = (w > 100 ? 100 : w) / 100.0f;
			if (b0 == b1 || w >= 100)
			{
				v.weightType = PmxWeightType::BDEF1;
				v.bones[0] = b0;
				v.weights[0] = 1.0f;
			}
			else if (w == 0)
			{
				v.weightType = PmxWeightType::BDEF1;
				v.bones[0] = b1;
				v.weights[0] = 1.0f;
			}
			else
			{
				v.weightType = PmxWeightType::BDEF2;
				v.bones[0] = b0;
				v.bones[1] = b1;
				v.weights[0] = w0;
				v.weights[1] = 1.0f - w0;
			}
			v.edgeScale = noEdge ? 0.0f : 1.0f;
		}
		if (r.Failed())
			return Truncated("vertices", r.Offset());
	}

	// Faces (u16 indices)
	{
		const std::uint32_t n = r.Count(r.U32(), 2);
		if (r.Failed())
			return Truncated("faces", r.Offset());
		if (n % 3 != 0)
			return Error{ "MMD-PMD-FACES", "face index count " + std::to_string(n) + " is not a multiple of 3" };
		m.indices.resize(n);
		for (std::uint32_t& idx : m.indices)
		{
			idx = r.U16();
			if (idx >= m.vertices.size() && !r.Failed())
				return Error{ "MMD-PMD-FACES", "face references vertex " + std::to_string(idx) + " but the model has " + std::to_string(m.vertices.size()) + " vertices" };
		}
		if (r.Failed())
			return Truncated("faces", r.Offset());
	}

	// Materials (70 bytes each). Texture names are collected into the PMX texture list; toon names are resolved once the
	// toon list (an optional section further down) is known.
	std::vector<std::uint8_t> materialToon;
	auto textureIndexOf = [&](const std::string& path) -> std::int32_t {
		for (std::size_t i = 0; i < m.textures.size(); ++i)
			if (m.textures[i] == path)
				return static_cast<std::int32_t>(i);
		m.textures.push_back(path);
		return static_cast<std::int32_t>(m.textures.size() - 1);
	};
	{
		const std::uint32_t n = r.Count(r.U32(), 70);
		if (r.Failed())
			return Truncated("materials", r.Offset());
		m.materials.resize(n);
		materialToon.resize(n);
		std::uint64_t indexSum = 0;
		for (std::uint32_t i = 0; i < n; ++i)
		{
			PmxMaterial& mt = m.materials[i];
			const Vec3   diffuse = r.V3();
			const float  alpha = r.F32();
			mt.diffuse = Vec4{ diffuse.x, diffuse.y, diffuse.z, alpha };
			mt.specularPower = r.F32();
			mt.specular = r.V3();
			mt.ambient = r.V3();
			materialToon[i] = r.U8();
			const std::uint8_t edge = r.U8();
			const std::uint32_t count = r.U32();
			const std::string   texField = r.Name(20, &badText);
			if (r.Failed())
				return Truncated("materials", r.Offset());
			// PMD materials have no names; PmxEditor names them "材質<n>" (1-based)
			mt.name = "材質" + std::to_string(i + 1);
			mt.nameEn = "Material" + std::to_string(i + 1);
			mt.flags = PMX_MTL_GROUND_SHADOW;
			if (alpha < 1.0f)
				mt.flags |= PMX_MTL_DOUBLE_SIDED;
			if (std::fabs(alpha - 0.98f) > 1e-5f)
				mt.flags |= PMX_MTL_CAST_SHADOW | PMX_MTL_RECEIVE_SHADOW;
			if (edge)
				mt.flags |= PMX_MTL_EDGE;
			mt.edgeColor = Vec4{ 0.0f, 0.0f, 0.0f, 1.0f };
			mt.edgeSize = 1.0f;
			mt.indexCount = static_cast<std::int32_t>(count);
			if (count % 3 != 0)
				return Error{ "MMD-PMD-MATERIAL", "material " + std::to_string(i) + " has invalid index count " + std::to_string(count) };
			indexSum += count;
			// "diffuse.bmp*sphere.sph", "diffuse.bmp", "sphere.spa" ...
			std::size_t start = 0;
			while (start <= texField.size())
			{
				std::size_t star = texField.find('*', start);
				if (star == std::string::npos)
					star = texField.size();
				const std::string part = Trim(texField.substr(start, star - start));
				start = star + 1;
				if (part.empty())
					continue;
				const std::string l = Lower(part);
				if (EndsWith(l, ".sph") || EndsWith(l, ".spa"))
				{
					mt.sphereTextureIndex = textureIndexOf(part);
					mt.sphereMode = EndsWith(l, ".spa") ? 2 : 1;
				}
				else if (mt.textureIndex < 0)
					mt.textureIndex = textureIndexOf(part);
				else
					Diag(listener, Severity::Warning, "MMD-PMD-TEXTURE", "material " + std::to_string(i) + ": second texture '" + part + "' in '" + texField + "' ignored", "material:" + std::to_string(i));
			}
		}
		if (indexSum != m.indices.size())
			return Error{ "MMD-PMD-MATERIAL", "material index counts sum to " + std::to_string(indexSum) + " but the model has " + std::to_string(m.indices.size()) + " face indices" };
	}

	// Bones (39 bytes each)
	std::vector<std::uint8_t>  boneType;
	std::vector<std::uint16_t> boneTail, boneIk;
	{
		const std::uint32_t n = r.Count(r.U16(), 39);
		if (r.Failed())
			return Truncated("bones", r.Offset());
		m.bones.resize(n);
		boneType.resize(n);
		boneTail.resize(n);
		boneIk.resize(n);
		for (std::uint32_t i = 0; i < n; ++i)
		{
			PmxBone& b = m.bones[i];
			b.name = r.Name(20, &badText);
			const std::uint16_t parent = r.U16();
			boneTail[i] = r.U16();
			boneType[i] = r.U8();
			boneIk[i] = r.U16();
			b.position = r.V3();
			b.parent = parent == 0xFFFF || parent >= n ? -1 : parent;
		}
		if (r.Failed())
			return Truncated("bones", r.Offset());
		int typeCount[10] = {};
		for (std::uint32_t i = 0; i < n; ++i)
		{
			PmxBone&           b = m.bones[i];
			const std::uint8_t t = boneType[i];
			const std::uint16_t tail = boneTail[i];
			const bool         tailIsBone = tail != 0 && tail != 0xFFFF && tail < n && tail != i;
			if (t < 10)
				++typeCount[t];
			b.flags = PMX_BONE_ROTATABLE | PMX_BONE_VISIBLE | PMX_BONE_OPERABLE;
			if (t == 1 || t == 2)
				b.flags |= PMX_BONE_MOVABLE;
			if (t == 6 || t == 7 || t == 9)
				b.flags &= ~PMX_BONE_VISIBLE;
			if (t == 6)
				b.flags &= ~PMX_BONE_OPERABLE;
			if (t == 9)
			{
				// co-rotate: the tail field names the bone it follows, the IK field the ratio in percent (signed)
				if (tailIsBone)
				{
					b.flags |= PMX_BONE_APPEND_ROTATE;
					b.appendParent = tail;
					b.appendRatio = static_cast<std::int16_t>(boneIk[i]) / 100.0f;
				}
				else
					Diag(listener, Severity::Warning, "MMD-PMD-BONE", "co-rotate bone '" + b.name + "' names no bone to follow; left as a plain bone", "bone:" + std::to_string(i));
				continue; // no display tail
			}
			if (tailIsBone)
			{
				b.flags |= PMX_BONE_TAIL_IS_BONE;
				b.tailBone = tail;
			}
			if (t == 5)
			{
				const std::uint16_t src = boneIk[i];
				if (src < n && src != i)
				{
					b.flags |= PMX_BONE_APPEND_ROTATE;
					b.appendParent = src;
					b.appendRatio = 1.0f;
				}
				else
					Diag(listener, Severity::Warning, "MMD-PMD-BONE", "rotation-influenced bone '" + b.name + "' names no influencing bone; left as a plain bone", "bone:" + std::to_string(i));
			}
			if (t == 8 && tailIsBone)
			{
				const Vec3 axis = m.bones[tail].position - b.position;
				if (axis.Length() > 1e-6f)
				{
					b.flags |= PMX_BONE_FIXED_AXIS;
					b.fixedAxis = axis.Normalized();
				}
			}
			if (t == 3 || t >= 10)
				Diag(listener, Severity::Info, "MMD-PMD-BONE", "bone '" + b.name + "' has PMD type " + std::to_string(t) + "; read as a rotating bone", "bone:" + std::to_string(i));
		}
		std::string types;
		static const char* kTypeNames[10] = { "rotate", "rotate+move", "IK", "unknown", "IK-affected", "rotation-influenced", "IK target", "invisible", "twist", "co-rotate" };
		for (int t = 0; t < 10; ++t)
			if (typeCount[t])
				types += std::string(types.empty() ? "" : ", ") + std::to_string(typeCount[t]) + " " + kTypeNames[t];
		Diag(listener, Severity::Info, "MMD-PMD-BONES", std::to_string(n) + " PMD bones: " + types);
	}

	// IK list
	{
		const std::uint32_t n = r.Count(r.U16(), 11);
		if (r.Failed())
			return Truncated("IK list", r.Offset());
		std::vector<PmdIk> iks(n);
		for (PmdIk& ik : iks)
		{
			ik.bone = r.U16();
			ik.target = r.U16();
			const std::uint8_t links = r.U8();
			ik.iterations = r.U16();
			ik.weight = r.F32();
			ik.links.resize(links);
			for (std::uint16_t& l : ik.links)
				l = r.U16();
		}
		if (r.Failed())
			return Truncated("IK list", r.Offset());
		const std::size_t nb = m.bones.size();
		int               knees = 0;
		for (const PmdIk& ik : iks)
		{
			if (ik.bone >= nb || ik.target >= nb)
			{
				Diag(listener, Severity::Warning, "MMD-PMD-IK", "IK entry with bone " + std::to_string(ik.bone) + " / target " + std::to_string(ik.target) + " out of range; dropped");
				continue;
			}
			PmxBone& b = m.bones[ik.bone];
			if (b.flags & PMX_BONE_IK)
			{
				Diag(listener, Severity::Warning, "MMD-PMD-IK", "bone '" + b.name + "' has two IK entries; the second is dropped", "bone:" + std::to_string(ik.bone));
				continue;
			}
			b.flags |= PMX_BONE_IK;
			b.ikTarget = ik.target;
			b.ikLoopCount = ik.iterations;
			b.ikLimitAngle = ik.weight * 4.0f; // PMD control weight is in units of 4 radians
			for (std::uint16_t l : ik.links)
			{
				if (l >= nb)
					continue;
				PmxIkLink link;
				link.bone = l;
				if (m.bones[l].name.find("ひざ") != std::string::npos)
				{
					// MMD bends PMD knees about X only and never forwards
					link.hasLimits = true;
					link.lowerLimit = Vec3(-kPi, 0.0f, 0.0f);
					link.upperLimit = Vec3(-0.5f * kPi / 180.0f, 0.0f, 0.0f);
					++knees;
				}
				b.ikLinks.push_back(link);
			}
		}
		if (knees)
			Diag(listener, Severity::Info, "MMD-PMD-IK", std::to_string(knees) + " IK link(s) named ひざ got MMD's knee limit (X only, -180..-0.5 degrees)");
	}

	// Morphs ("skins"). Index 0 is the base: absolute positions of every vertex a morph moves.
	std::vector<PmdSkin> skins;
	{
		const std::uint32_t n = r.Count(r.U16(), 25);
		if (r.Failed())
			return Truncated("morphs", r.Offset());
		skins.resize(n);
		for (PmdSkin& s : skins)
		{
			s.name = r.Name(20, &badText);
			const std::uint32_t cnt = r.Count(r.U32(), 16);
			s.type = r.U8();
			s.vertices.resize(cnt);
			for (PmdSkinVertex& v : s.vertices)
			{
				v.index = r.U32();
				v.offset = r.V3();
			}
			if (r.Failed())
				return Truncated("morphs", r.Offset());
		}
		const PmdSkin* base = nullptr;
		if (!skins.empty() && skins[0].type == 0)
			base = &skins[0];
		else if (!skins.empty())
			Diag(listener, Severity::Warning, "MMD-PMD-MORPH", "the first PMD morph is not the base morph; vertex morphs cannot be resolved and are dropped");
		int dropped = 0;
		for (std::size_t si = base ? 1 : skins.size(); si < skins.size(); ++si)
		{
			const PmdSkin& s = skins[si];
			PmxMorph       mo;
			mo.name = s.name;
			mo.type = PmxMorphType::Vertex;
			mo.panel = s.type >= 1 && s.type <= 4 ? s.type : 4;
			for (const PmdSkinVertex& v : s.vertices)
			{
				if (v.index >= base->vertices.size() || base->vertices[v.index].index >= m.vertices.size())
				{
					++dropped;
					continue;
				}
				mo.vertexOffsets.push_back(PmxVertexOffset{ static_cast<std::int32_t>(base->vertices[v.index].index), v.offset });
			}
			m.morphs.push_back(std::move(mo));
		}
		if (dropped)
			Diag(listener, Severity::Warning, "MMD-PMD-MORPH", std::to_string(dropped) + " morph offset(s) point outside the base morph; dropped");
	}

	// Display lists: morphs (u8 count, u16 skin index), bone frame names (u8 count, 50 bytes), bones (u32 count, u16 bone + u8 frame)
	std::vector<std::uint16_t> morphDisplay;
	std::vector<std::string>   frameNames;
	std::vector<std::pair<std::uint16_t, std::uint8_t>> boneDisplay;
	{
		morphDisplay.resize(r.Count(r.U8(), 2));
		for (std::uint16_t& d : morphDisplay)
			d = r.U16();
		frameNames.resize(r.Count(r.U8(), 50));
		for (std::string& f : frameNames)
			f = Trim(r.Name(50, &badText));
		boneDisplay.resize(r.Count(r.U32(), 3));
		for (auto& d : boneDisplay)
		{
			d.first = r.U16();
			d.second = r.U8();
		}
		if (r.Failed())
			return Truncated("display lists", r.Offset());
	}

	// Optional sections (later PMD files). A file may end before any of them; one that is cut short or unreadable is
	// dropped with a warning, never fails the import.
	auto optionalCut = [&](const char* section, std::size_t at) {
		Diag(listener, Severity::Warning, "MMD-PMD-OPTIONAL", std::string("PMD section '") + section + "' is cut short or unreadable (byte offset " + std::to_string(at) + "); it and everything after it are ignored");
	};
	bool stop = r.Remaining() == 0;
	bool                     englishRead = false;
	std::string              nameEn, commentEn;
	std::vector<std::string> boneEn, morphEn, frameEn;
	if (!stop)
	{
		const std::size_t at = r.Offset();
		const std::uint8_t hasEnglish = r.U8();
		if (hasEnglish == 1)
		{
			nameEn = r.Name(20, nullptr);
			commentEn = r.Name(256, nullptr);
			boneEn.resize(m.bones.size());
			for (std::string& s : boneEn)
				s = r.Name(20, nullptr);
			morphEn.resize(skins.empty() ? 0 : skins.size() - 1);
			for (std::string& s : morphEn)
				s = r.Name(20, nullptr);
			frameEn.resize(frameNames.size());
			for (std::string& s : frameEn)
				s = Trim(r.Name(50, nullptr));
		}
		else if (hasEnglish != 0)
		{
			optionalCut("English names", at);
			stop = true;
		}
		if (r.Failed())
		{
			optionalCut("English names", at);
			nameEn.clear(), commentEn.clear(), boneEn.clear(), morphEn.clear(), frameEn.clear();
			stop = true;
		}
		englishRead = hasEnglish == 1 && !r.Failed();
		stop = stop || r.Remaining() == 0;
	}
	std::vector<std::string> toonNames;
	for (int i = 0; i < 10; ++i)
	{
		char b[16];
		std::snprintf(b, sizeof(b), "toon%02d.bmp", i + 1);
		toonNames.push_back(b);
	}
	bool hasToonList = false;
	if (!stop)
	{
		const std::size_t        at = r.Offset();
		std::vector<std::string> names(10);
		for (std::string& s : names)
			s = Trim(r.Name(100, &badText));
		if (r.Failed())
		{
			optionalCut("toon textures", at);
			stop = true;
		}
		else
		{
			toonNames = names;
			hasToonList = true;
		}
		stop = stop || r.Remaining() == 0;
	}
	if (!stop)
	{
		const std::size_t         at = r.Offset();
		std::vector<PmxRigidBody> bodies(r.Count(r.U32(), 83));
		std::vector<std::uint16_t> bodyBone(bodies.size());
		for (std::size_t i = 0; i < bodies.size(); ++i)
		{
			PmxRigidBody& b = bodies[i];
			b.name = r.Name(20, &badText);
			bodyBone[i] = r.U16();
			b.group = r.U8();
			b.noCollisionMask = r.U16();
			b.shape = r.U8();
			b.size = r.V3();
			b.position = r.V3();
			b.rotation = r.V3();
			b.mass = r.F32();
			b.linearDamping = r.F32();
			b.angularDamping = r.F32();
			b.restitution = r.F32();
			b.friction = r.F32();
			b.mode = r.U8();
		}
		std::vector<PmxJoint> joints;
		if (!r.Failed())
		{
			joints.resize(r.Count(r.U32(), 124));
			for (PmxJoint& j : joints)
			{
				j.name = r.Name(20, &badText);
				j.type = 0;
				const std::uint32_t a = r.U32(), b = r.U32();
				j.rigidBodyA = a >= bodies.size() ? -1 : static_cast<std::int32_t>(a);
				j.rigidBodyB = b >= bodies.size() ? -1 : static_cast<std::int32_t>(b);
				j.position = r.V3();
				j.rotation = r.V3();
				j.positionMin = r.V3();
				j.positionMax = r.V3();
				j.rotationMin = r.V3();
				j.rotationMax = r.V3();
				j.springPosition = r.V3();
				j.springRotation = r.V3();
			}
		}
		if (r.Failed())
		{
			optionalCut("rigid bodies / joints", at);
			stop = true;
		}
		else
		{
			// PMD stores a body's position relative to its bone (bone 0 when it names none, as MMD reads it); PMX: absolute
			int noBone = 0;
			for (std::size_t i = 0; i < bodies.size(); ++i)
			{
				const std::uint16_t bi = bodyBone[i];
				if (bi < m.bones.size())
				{
					bodies[i].bone = bi;
					bodies[i].position = bodies[i].position + m.bones[bi].position;
				}
				else
				{
					bodies[i].bone = -1;
					if (!m.bones.empty())
						bodies[i].position = bodies[i].position + m.bones[0].position;
					++noBone;
				}
			}
			if (noBone)
				Diag(listener, Severity::Info, "MMD-PMD-PHYSICS", std::to_string(noBone) + " rigid bod(ies) name no bone; placed relative to bone 0 as MMD does");
			m.rigidBodies = std::move(bodies);
			m.joints = std::move(joints);
		}
		if (!stop && r.Remaining() > 0)
			Diag(listener, Severity::Info, "MMD-PMD-TRAILING", std::to_string(r.Remaining()) + " bytes after the PMD physics section (an extension this reader does not know) ignored");
	}

	// English names
	m.nameEn = nameEn;
	m.commentEn = commentEn;
	for (std::size_t i = 0; i < boneEn.size() && i < m.bones.size(); ++i)
		m.bones[i].nameEn = boneEn[i];
	if (!skins.empty() && skins[0].type == 0)
		for (std::size_t i = 0; i < morphEn.size() && i < m.morphs.size(); ++i)
			m.morphs[i].nameEn = morphEn[i];

	// Toons (the list is known now)
	for (std::size_t i = 0; i < m.materials.size(); ++i)
	{
		PmxMaterial&       mt = m.materials[i];
		const std::uint8_t t = materialToon[i];
		if (t >= 10)
			continue; // 0xFF: no toon
		const std::string& name = toonNames[t];
		const int          shared = SharedToonNumber(name);
		if (name.empty() || shared >= 0)
		{
			mt.sharedToon = 1;
			mt.toonIndex = name.empty() ? t : shared;
		}
		else
		{
			mt.sharedToon = 0;
			mt.toonIndex = textureIndexOf(name);
		}
	}

	// Display frames: Root, the morph frame, then the bone frames
	{
		PmxDisplayFrame root;
		root.name = "Root";
		root.nameEn = "Root";
		root.special = 1;
		if (!m.bones.empty())
			root.elements.push_back(PmxDisplayFrameElement{ 0, 0 });
		m.displayFrames.push_back(root);
		PmxDisplayFrame exp;
		exp.name = "表情";
		exp.nameEn = "Exp";
		exp.special = 1;
		for (std::uint16_t d : morphDisplay)
			if (d >= 1 && d - 1u < m.morphs.size())
				exp.elements.push_back(PmxDisplayFrameElement{ 1, static_cast<std::int32_t>(d - 1) });
		m.displayFrames.push_back(exp);
		for (std::size_t f = 0; f < frameNames.size(); ++f)
		{
			PmxDisplayFrame df;
			df.name = frameNames[f];
			df.nameEn = f < frameEn.size() ? frameEn[f] : std::string();
			for (const auto& d : boneDisplay)
				if (d.second == f + 1 && d.first < m.bones.size())
					df.elements.push_back(PmxDisplayFrameElement{ 0, d.first });
			m.displayFrames.push_back(std::move(df));
		}
	}

	if (badText > 0)
		Diag(listener, Severity::Warning, "MMD-PMD-TEXT", std::to_string(badText) + " names were not valid Shift-JIS; invalid characters were replaced");
	Diag(listener, Severity::Info, "MMD-PMD",
	     "PMD model read as PMX: " + std::to_string(m.vertices.size()) + " vertices, " + std::to_string(m.materials.size()) + " materials, " +
	     std::to_string(m.bones.size()) + " bones, " + std::to_string(m.morphs.size()) + " vertex morphs, " + std::to_string(m.rigidBodies.size()) +
	     " rigid bodies, " + std::to_string(m.joints.size()) + " joints" + (englishRead ?", English names" : "") +
	     (hasToonList ? "" : ", no toon list (shared toon01..10.bmp)") +
	     ". The PMD format has no material / UV / group / bone morphs, no SDEF / BDEF4 skinning, no per-material edge size or colour "
	     "(black, size 1) and no material names (named 材質<n>).");
	return m;
}

} // namespace mmd
