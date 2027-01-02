#include "MmdCore/Pmx.h"
#include "MmdCore/FileIo.h"

#include <cstring>

namespace mmd
{

const char* MorphTypeName(PmxMorphType t)
{
	switch (t)
	{
	case PmxMorphType::Group:    return "group";
	case PmxMorphType::Vertex:   return "vertex";
	case PmxMorphType::Bone:     return "bone";
	case PmxMorphType::Uv:       return "uv";
	case PmxMorphType::Uv1:      return "uv1";
	case PmxMorphType::Uv2:      return "uv2";
	case PmxMorphType::Uv3:      return "uv3";
	case PmxMorphType::Uv4:      return "uv4";
	case PmxMorphType::Material: return "material";
	case PmxMorphType::Flip:     return "flip";
	case PmxMorphType::Impulse:  return "impulse";
	}
	return "unknown";
}

namespace
{

// Upper bounds that no real model reaches; they protect against garbage counts allocating gigabytes.
constexpr std::int32_t kMaxCount = 50000000;

class Reader
{
public:
	Reader(const std::uint8_t* data, std::size_t size) : m_data(data), m_size(size) {}

	bool        Failed() const { return m_failed; }
	std::size_t Offset() const { return m_pos; }
	std::size_t Remaining() const { return m_size - m_pos; }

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
	std::int32_t  I32() { return Pod<std::int32_t>(); }
	float         F32() { return Pod<float>(); }
	Vec2          V2()  { Vec2 v; v.x = F32(); v.y = F32(); return v; }
	Vec3          V3()  { Vec3 v; v.x = F32(); v.y = F32(); v.z = F32(); return v; }
	Vec4          V4()  { Vec4 v; v.x = F32(); v.y = F32(); v.z = F32(); v.w = F32(); return v; }

	//! Signed index (texture, material, bone, morph, rigid body): -1 means none.
	std::int32_t Index(std::uint8_t size)
	{
		switch (size)
		{
		case 1: return Pod<std::int8_t>();
		case 2: return Pod<std::int16_t>();
		default: return Pod<std::int32_t>();
		}
	}
	//! Vertex index: unsigned for 1 and 2 bytes, signed for 4.
	std::int32_t VertexIndex(std::uint8_t size)
	{
		switch (size)
		{
		case 1: return Pod<std::uint8_t>();
		case 2: return Pod<std::uint16_t>();
		default: return Pod<std::int32_t>();
		}
	}

	std::string Text(std::uint8_t encoding, bool* pValid)
	{
		const std::int32_t n = I32();
		if (m_failed || n < 0 || static_cast<std::size_t>(n) > Remaining())
		{
			m_failed = true;
			return std::string();
		}
		const std::uint8_t* p = m_data + m_pos;
		m_pos += static_cast<std::size_t>(n);
		if (encoding == 0)
			return Utf16LeToUtf8(p, static_cast<std::size_t>(n), pValid);
		std::string s(reinterpret_cast<const char*>(p), static_cast<std::size_t>(n));
		if (pValid)
			*pValid = IsValidUtf8(s);
		return s;
	}

	std::int32_t Count()
	{
		const std::int32_t n = I32();
		if (n < 0 || n > kMaxCount)
			m_failed = true;
		return m_failed ? 0 : n;
	}

private:
	const std::uint8_t* m_data;
	std::size_t         m_size;
	std::size_t         m_pos = 0;
	bool                m_failed = false;
};

struct Ctx
{
	Reader&           r;
	const PmxHeader&  h;
	IConvertListener* listener;
	int               badTextCount = 0;

	std::string Text()
	{
		bool        valid = true;
		std::string s = r.Text(h.encoding, &valid);
		if (!valid)
			++badTextCount;
		return s;
	}
};

Error Truncated(const char* section, std::size_t offset)
{
	return Error{ "MMD-PMX-TRUNCATED", std::string("PMX file ends early or holds an invalid count in section '") + section + "' (byte offset " + std::to_string(offset) + ")" };
}

void Warn(IConvertListener* listener, const char* code, const std::string& msg, const std::string& where = std::string())
{
	if (listener)
		listener->OnDiagnostic(Diagnostic{ Severity::Warning, code, msg, where });
}

} // namespace

Expected<PmxModel> ParsePmx(const std::uint8_t* data, std::size_t size, IConvertListener* listener)
{
	Reader   r(data, size);
	PmxModel m;

	char magic[4] = {};
	r.Bytes(magic, 4);
	if (r.Failed() || std::memcmp(magic, "PMX ", 4) != 0)
		return Error{ "MMD-PMX-MAGIC", "not a PMX file (missing 'PMX ' signature)" };
	m.header.version = r.F32();
	if (!(m.header.version >= 2.0f && m.header.version < 2.2f))
		return Error{ "MMD-PMX-VERSION", "unsupported PMX version " + std::to_string(m.header.version) + " (2.0 and 2.1 are supported)" };
	const std::uint8_t globalCount = r.U8();
	if (r.Failed() || globalCount < 8)
		return Error{ "MMD-PMX-HEADER", "PMX header has fewer than 8 globals" };
	std::uint8_t globals[255] = {};
	r.Bytes(globals, globalCount);
	if (r.Failed())
		return Truncated("header", r.Offset());
	PmxHeader& h = m.header;
	h.encoding = globals[0];
	h.additionalUvCount = globals[1];
	h.vertexIndexSize = globals[2];
	h.textureIndexSize = globals[3];
	h.materialIndexSize = globals[4];
	h.boneIndexSize = globals[5];
	h.morphIndexSize = globals[6];
	h.rigidBodyIndexSize = globals[7];
	if (h.encoding > 1)
		return Error{ "MMD-PMX-HEADER", "unknown text encoding " + std::to_string(h.encoding) };
	if (h.additionalUvCount > 4)
		return Error{ "MMD-PMX-HEADER", "additional UV count " + std::to_string(h.additionalUvCount) + " is out of range 0..4" };
	for (int i = 2; i < 8; ++i)
		if (globals[i] != 1 && globals[i] != 2 && globals[i] != 4)
			return Error{ "MMD-PMX-HEADER", "index size " + std::to_string(globals[i]) + " is not 1, 2 or 4" };

	Ctx c{ r, h, listener };
	m.name = c.Text();
	m.nameEn = c.Text();
	m.comment = c.Text();
	m.commentEn = c.Text();
	if (r.Failed())
		return Truncated("model info", r.Offset());

	// Vertices
	{
		const std::int32_t n = r.Count();
		if (r.Failed())
			return Truncated("vertices", r.Offset());
		m.vertices.resize(static_cast<std::size_t>(n));
		for (PmxVertex& v : m.vertices)
		{
			v.position = r.V3();
			v.normal = r.V3();
			v.uv = r.V2();
			for (std::uint8_t k = 0; k < h.additionalUvCount; ++k)
				v.additionalUv[k] = r.V4();
			const std::uint8_t wt = r.U8();
			if (wt > 4)
				return Error{ "MMD-PMX-WEIGHT", "unknown vertex weight type " + std::to_string(wt) };
			v.weightType = static_cast<PmxWeightType>(wt);
			switch (v.weightType)
			{
			case PmxWeightType::BDEF1:
				v.bones[0] = r.Index(h.boneIndexSize);
				v.weights[0] = 1.0f;
				break;
			case PmxWeightType::BDEF2:
				v.bones[0] = r.Index(h.boneIndexSize);
				v.bones[1] = r.Index(h.boneIndexSize);
				v.weights[0] = r.F32();
				v.weights[1] = 1.0f - v.weights[0];
				break;
			case PmxWeightType::BDEF4:
			case PmxWeightType::QDEF:
				for (int k = 0; k < 4; ++k)
					v.bones[k] = r.Index(h.boneIndexSize);
				for (int k = 0; k < 4; ++k)
					v.weights[k] = r.F32();
				break;
			case PmxWeightType::SDEF:
				v.bones[0] = r.Index(h.boneIndexSize);
				v.bones[1] = r.Index(h.boneIndexSize);
				v.weights[0] = r.F32();
				v.weights[1] = 1.0f - v.weights[0];
				v.sdefC = r.V3();
				v.sdefR0 = r.V3();
				v.sdefR1 = r.V3();
				break;
			}
			v.edgeScale = r.F32();
			if (r.Failed())
				return Truncated("vertices", r.Offset());
		}
	}

	// Faces
	{
		const std::int32_t n = r.Count();
		if (r.Failed())
			return Truncated("faces", r.Offset());
		if (n % 3 != 0)
			return Error{ "MMD-PMX-FACES", "face index count " + std::to_string(n) + " is not a multiple of 3" };
		m.indices.resize(static_cast<std::size_t>(n));
		for (std::uint32_t& idx : m.indices)
		{
			const std::int32_t v = r.VertexIndex(h.vertexIndexSize);
			if (v < 0 || static_cast<std::size_t>(v) >= m.vertices.size())
				return Error{ "MMD-PMX-FACES", "face references vertex " + std::to_string(v) + " but the model has " + std::to_string(m.vertices.size()) + " vertices" };
			idx = static_cast<std::uint32_t>(v);
		}
		if (r.Failed())
			return Truncated("faces", r.Offset());
	}

	// Textures
	{
		const std::int32_t n = r.Count();
		m.textures.resize(static_cast<std::size_t>(n));
		for (std::string& t : m.textures)
			t = c.Text();
		if (r.Failed())
			return Truncated("textures", r.Offset());
	}

	// Materials
	{
		const std::int32_t n = r.Count();
		m.materials.resize(static_cast<std::size_t>(n));
		std::int64_t indexSum = 0;
		for (PmxMaterial& mt : m.materials)
		{
			mt.name = c.Text();
			mt.nameEn = c.Text();
			mt.diffuse = r.V4();
			mt.specular = r.V3();
			mt.specularPower = r.F32();
			mt.ambient = r.V3();
			mt.flags = r.U8();
			mt.edgeColor = r.V4();
			mt.edgeSize = r.F32();
			mt.textureIndex = r.Index(h.textureIndexSize);
			mt.sphereTextureIndex = r.Index(h.textureIndexSize);
			mt.sphereMode = r.U8();
			mt.sharedToon = r.U8();
			if (mt.sharedToon == 0)
				mt.toonIndex = r.Index(h.textureIndexSize);
			else
				mt.toonIndex = r.U8();
			mt.memo = c.Text();
			mt.indexCount = r.I32();
			if (r.Failed())
				return Truncated("materials", r.Offset());
			if (mt.indexCount < 0 || mt.indexCount % 3 != 0)
				return Error{ "MMD-PMX-MATERIAL", "material '" + mt.name + "' has invalid index count " + std::to_string(mt.indexCount) };
			indexSum += mt.indexCount;
		}
		if (indexSum != static_cast<std::int64_t>(m.indices.size()))
			return Error{ "MMD-PMX-MATERIAL", "material index counts sum to " + std::to_string(indexSum) + " but the model has " + std::to_string(m.indices.size()) + " face indices" };
	}

	// Bones
	{
		const std::int32_t n = r.Count();
		m.bones.resize(static_cast<std::size_t>(n));
		for (PmxBone& b : m.bones)
		{
			b.name = c.Text();
			b.nameEn = c.Text();
			b.position = r.V3();
			b.parent = r.Index(h.boneIndexSize);
			b.layer = r.I32();
			b.flags = r.U16();
			if (b.flags & PMX_BONE_TAIL_IS_BONE)
				b.tailBone = r.Index(h.boneIndexSize);
			else
				b.tailOffset = r.V3();
			if (b.flags & (PMX_BONE_APPEND_ROTATE | PMX_BONE_APPEND_TRANSLATE))
			{
				b.appendParent = r.Index(h.boneIndexSize);
				b.appendRatio = r.F32();
			}
			if (b.flags & PMX_BONE_FIXED_AXIS)
				b.fixedAxis = r.V3();
			if (b.flags & PMX_BONE_LOCAL_AXIS)
			{
				b.localAxisX = r.V3();
				b.localAxisZ = r.V3();
			}
			if (b.flags & PMX_BONE_EXTERNAL_PARENT)
				b.externalKey = r.I32();
			if (b.flags & PMX_BONE_IK)
			{
				b.ikTarget = r.Index(h.boneIndexSize);
				b.ikLoopCount = r.I32();
				b.ikLimitAngle = r.F32();
				const std::int32_t links = r.Count();
				b.ikLinks.resize(static_cast<std::size_t>(links));
				for (PmxIkLink& l : b.ikLinks)
				{
					l.bone = r.Index(h.boneIndexSize);
					l.hasLimits = r.U8() != 0;
					if (l.hasLimits)
					{
						l.lowerLimit = r.V3();
						l.upperLimit = r.V3();
					}
				}
			}
			if (r.Failed())
				return Truncated("bones", r.Offset());
		}
	}

	// Morphs
	{
		const std::int32_t n = r.Count();
		m.morphs.resize(static_cast<std::size_t>(n));
		for (PmxMorph& mo : m.morphs)
		{
			mo.name = c.Text();
			mo.nameEn = c.Text();
			mo.panel = r.U8();
			const std::uint8_t type = r.U8();
			const std::int32_t count = r.Count();
			if (r.Failed())
				return Truncated("morphs", r.Offset());
			if (type > 10 || (type >= 9 && h.version < 2.1f))
				return Error{ "MMD-PMX-MORPH", "morph '" + mo.name + "' has unknown type " + std::to_string(type) };
			mo.type = static_cast<PmxMorphType>(type);
			const std::size_t cnt = static_cast<std::size_t>(count);
			switch (mo.type)
			{
			case PmxMorphType::Group:
			case PmxMorphType::Flip:
				mo.groupOffsets.resize(cnt);
				for (auto& o : mo.groupOffsets) { o.morph = r.Index(h.morphIndexSize); o.weight = r.F32(); }
				break;
			case PmxMorphType::Vertex:
				mo.vertexOffsets.resize(cnt);
				for (auto& o : mo.vertexOffsets) { o.vertex = r.VertexIndex(h.vertexIndexSize); o.offset = r.V3(); }
				break;
			case PmxMorphType::Bone:
				mo.boneOffsets.resize(cnt);
				for (auto& o : mo.boneOffsets)
				{
					o.bone = r.Index(h.boneIndexSize);
					o.translation = r.V3();
					const Vec4 q = r.V4();
					o.rotation = Quat{ q.x, q.y, q.z, q.w };
				}
				break;
			case PmxMorphType::Uv:
			case PmxMorphType::Uv1:
			case PmxMorphType::Uv2:
			case PmxMorphType::Uv3:
			case PmxMorphType::Uv4:
				mo.uvOffsets.resize(cnt);
				for (auto& o : mo.uvOffsets) { o.vertex = r.VertexIndex(h.vertexIndexSize); o.offset = r.V4(); }
				break;
			case PmxMorphType::Material:
				mo.materialOffsets.resize(cnt);
				for (auto& o : mo.materialOffsets)
				{
					o.material = r.Index(h.materialIndexSize);
					o.operation = r.U8();
					o.diffuse = r.V4();
					o.specular = r.V3();
					o.specularPower = r.F32();
					o.ambient = r.V3();
					o.edgeColor = r.V4();
					o.edgeSize = r.F32();
					o.textureTint = r.V4();
					o.sphereTint = r.V4();
					o.toonTint = r.V4();
				}
				break;
			case PmxMorphType::Impulse:
				mo.impulseOffsets.resize(cnt);
				for (auto& o : mo.impulseOffsets)
				{
					o.rigidBody = r.Index(h.rigidBodyIndexSize);
					o.local = r.U8();
					o.velocity = r.V3();
					o.torque = r.V3();
				}
				break;
			}
			if (r.Failed())
				return Truncated("morphs", r.Offset());
		}
	}

	// Display frames
	{
		const std::int32_t n = r.Count();
		m.displayFrames.resize(static_cast<std::size_t>(n));
		for (PmxDisplayFrame& f : m.displayFrames)
		{
			f.name = c.Text();
			f.nameEn = c.Text();
			f.special = r.U8();
			const std::int32_t count = r.Count();
			f.elements.resize(static_cast<std::size_t>(count));
			for (auto& e : f.elements)
			{
				e.isMorph = r.U8();
				e.index = e.isMorph ? r.Index(h.morphIndexSize) : r.Index(h.boneIndexSize);
			}
			if (r.Failed())
				return Truncated("display frames", r.Offset());
		}
	}

	// Rigid bodies
	{
		const std::int32_t n = r.Count();
		m.rigidBodies.resize(static_cast<std::size_t>(n));
		for (PmxRigidBody& b : m.rigidBodies)
		{
			b.name = c.Text();
			b.nameEn = c.Text();
			b.bone = r.Index(h.boneIndexSize);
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
			if (r.Failed())
				return Truncated("rigid bodies", r.Offset());
		}
	}

	// Joints
	{
		const std::int32_t n = r.Count();
		m.joints.resize(static_cast<std::size_t>(n));
		for (PmxJoint& j : m.joints)
		{
			j.name = c.Text();
			j.nameEn = c.Text();
			j.type = r.U8();
			j.rigidBodyA = r.Index(h.rigidBodyIndexSize);
			j.rigidBodyB = r.Index(h.rigidBodyIndexSize);
			j.position = r.V3();
			j.rotation = r.V3();
			j.positionMin = r.V3();
			j.positionMax = r.V3();
			j.rotationMin = r.V3();
			j.rotationMax = r.V3();
			j.springPosition = r.V3();
			j.springRotation = r.V3();
			if (r.Failed())
				return Truncated("joints", r.Offset());
		}
	}

	// Soft bodies (2.1)
	if (h.version >= 2.1f && r.Remaining() > 0)
	{
		const std::int32_t n = r.Count();
		m.softBodies.resize(static_cast<std::size_t>(n));
		for (PmxSoftBody& s : m.softBodies)
		{
			s.name = c.Text();
			s.nameEn = c.Text();
			s.shape = r.U8();
			s.material = r.Index(h.materialIndexSize);
			s.group = r.U8();
			s.noCollisionMask = r.U16();
			s.flags = r.U8();
			s.bendingLinkDistance = r.I32();
			s.clusterCount = r.I32();
			s.totalMass = r.F32();
			s.collisionMargin = r.F32();
			s.aeroModel = r.I32();
			for (float& f : s.config) f = r.F32();
			for (float& f : s.cluster) f = r.F32();
			for (std::int32_t& i : s.iteration) i = r.I32();
			for (float& f : s.materialParams) f = r.F32();
			const std::int32_t anchors = r.Count();
			s.anchors.resize(static_cast<std::size_t>(anchors));
			for (auto& a : s.anchors)
			{
				a.rigidBody = r.Index(h.rigidBodyIndexSize);
				a.vertex = r.VertexIndex(h.vertexIndexSize);
				a.nearMode = r.U8();
			}
			const std::int32_t pins = r.Count();
			s.pinnedVertices.resize(static_cast<std::size_t>(pins));
			for (auto& p : s.pinnedVertices)
				p = r.VertexIndex(h.vertexIndexSize);
			if (r.Failed())
				return Truncated("soft bodies", r.Offset());
		}
	}

	// A failed read anywhere (including a section count) leaves the reader in the failed state.
	if (r.Failed())
		return Truncated("end of file", r.Offset());
	if (r.Remaining() > 0)
		Warn(listener, "MMD-PMX-TRAILING", std::to_string(r.Remaining()) + " unread bytes after the last PMX section");
	if (c.badTextCount > 0)
		Warn(listener, "MMD-PMX-TEXT", std::to_string(c.badTextCount) + " strings were not valid " + (h.encoding == 0 ? "UTF-16" : "UTF-8") + "; invalid characters were replaced");

	return m;
}

Expected<PmxModel> LoadPmxFile(const std::string& utf8Path, IConvertListener* listener)
{
	auto bytes = ReadFileBytes(utf8Path);
	if (!bytes)
		return bytes.GetError();
	if (IsPmdData(bytes.Value().data(), bytes.Value().size()))
		return ParsePmd(bytes.Value().data(), bytes.Value().size(), listener);
	return ParsePmx(bytes.Value().data(), bytes.Value().size(), listener);
}

} // namespace mmd
