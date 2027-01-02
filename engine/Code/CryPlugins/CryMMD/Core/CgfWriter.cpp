#include "MmdCore/CgfWriter.h"

#include <algorithm>
#include <cstring>

namespace mmd
{

namespace
{

template<class T>
void Append(std::vector<std::uint8_t>& out, const T& v)
{
	const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
	out.insert(out.end(), p, p + sizeof(T));
}

void AppendBytes(std::vector<std::uint8_t>& out, const void* data, std::size_t n)
{
	const auto* p = static_cast<const std::uint8_t*>(data);
	out.insert(out.end(), p, p + n);
}

void CopyName(char* dst, std::size_t cap, const std::string& s)
{
	std::memset(dst, 0, cap);
	std::memcpy(dst, s.data(), std::min(cap - 1, s.size()));
}

cgf::CryBonePhysicsComp NoPhysics(bool lod0)
{
	cgf::CryBonePhysicsComp p;
	std::memset(&p, 0, sizeof(p));
	// RC output for joints without a proxy: LOD0 = (-1, -1), LOD1 = (0, 0).
	p.nPhysGeom = lod0 ? -1 : 0;
	p.flags = lod0 ? -1 : 0;
	return p;
}

//! A joint with a physical proxy: chunk id in nPhysGeom, all rotation limits zero (the articulated body
//! follows the animation and never goes ragdoll), framemtx identity.
cgf::CryBonePhysicsComp ProxyPhysics(int proxyId)
{
	cgf::CryBonePhysicsComp p;
	std::memset(&p, 0, sizeof(p));
	p.nPhysGeom = proxyId;
	p.flags = 0;
	for (int i = 0; i < 3; ++i)
		p.framemtx[i][i] = 1.0f;
	return p;
}

const ChrProxy* FindProxy(const std::vector<ChrProxy>* proxies, int joint)
{
	if (!proxies)
		return nullptr;
	for (const ChrProxy& p : *proxies)
		if (p.joint == joint)
			return &p;
	return nullptr;
}

std::vector<std::uint8_t> MtlNameChunk(const CgfMaterialInfo& mtl)
{
	std::vector<std::uint8_t> d;
	char                      name[128];
	CopyName(name, sizeof(name), mtl.libraryName);
	AppendBytes(d, name, sizeof(name));
	const std::int32_t nSub = static_cast<std::int32_t>(mtl.subMaterialNames.size());
	Append(d, nSub);
	for (std::int32_t i = 0; i < std::max(1, nSub); ++i)
		Append(d, cgf::PHYS_GEOM_TYPE_DEFAULT);
	for (const std::string& s : mtl.subMaterialNames)
		AppendBytes(d, s.c_str(), s.size() + 1);
	return d;
}

std::vector<std::uint8_t> ExportFlagsChunk()
{
	cgf::ExportFlags0001 f;
	std::memset(&f, 0, sizeof(f));
	f.flags = cgf::ExportFlags0001::WANT_F32_VERTICES;
	CopyName(f.rcVersionString, sizeof(f.rcVersionString), " mmdconv 1 ");
	std::vector<std::uint8_t> d;
	Append(d, f);
	return d;
}

std::vector<std::uint8_t> CompiledBonesChunk(const CeSkeleton& skel, const std::vector<ChrProxy>* proxies = nullptr)
{
	std::vector<std::uint8_t> d(32, 0);
	const int                 n = static_cast<int>(skel.joints.size());
	std::vector<int>          childCount(static_cast<std::size_t>(n), 0), firstChild(static_cast<std::size_t>(n), -1);
	for (int i = 1; i < n; ++i)
	{
		const int p = skel.joints[static_cast<std::size_t>(i)].parent;
		++childCount[static_cast<std::size_t>(p)];
		if (firstChild[static_cast<std::size_t>(p)] < 0)
			firstChild[static_cast<std::size_t>(p)] = i;
	}
	for (int i = 0; i < n; ++i)
	{
		const CeJoint&           j = skel.joints[static_cast<std::size_t>(i)];
		cgf::CryBoneDescDataComp b;
		std::memset(&b, 0, sizeof(b));
		b.controllerId = j.controllerId;
		const ChrProxy* px = FindProxy(proxies, i);
		b.phys[0] = px ? ProxyPhysics(px->proxyId) : NoPhysics(true);
		b.phys[1] = NoPhysics(false);
		b.mass = 0.0f;
		// B2W = [R | t] (R from the bind rotation, identity for all but oriented sheet joints), W2B = [R^T | -R^T t].
		const float t[3] = { j.bindPosition.x, j.bindPosition.y, j.bindPosition.z };
		const Quat& q = j.bindRotation;
		const float R[3][3] = {
			{ 1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y - q.w * q.z), 2 * (q.x * q.z + q.w * q.y) },
			{ 2 * (q.x * q.y + q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z - q.w * q.x) },
			{ 2 * (q.x * q.z - q.w * q.y), 2 * (q.y * q.z + q.w * q.x), 1 - 2 * (q.x * q.x + q.y * q.y) } };
		const bool identity = q.x == 0.0f && q.y == 0.0f && q.z == 0.0f;
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 3; ++c)
			{
				b.defaultB2W[r][c] = identity ? ((r == c) ? 1.0f : 0.0f) : R[r][c];
				b.defaultW2B[r][c] = identity ? ((r == c) ? 1.0f : 0.0f) : R[c][r];
			}
			b.defaultB2W[r][3] = t[r];
			b.defaultW2B[r][3] = identity ? -t[r] : -(R[0][r] * t[0] + R[1][r] * t[1] + R[2][r] * t[2]);
		}
		CopyName(b.name, sizeof(b.name), j.name);
		b.limbId = -1;
		b.offsetParent = (i == 0) ? 0 : (j.parent - i);
		b.numChildren = static_cast<std::uint32_t>(childCount[static_cast<std::size_t>(i)]);
		b.offsetChildren = firstChild[static_cast<std::size_t>(i)] < 0 ? 0 : (firstChild[static_cast<std::size_t>(i)] - i);
		Append(d, b);
	}
	return d;
}

std::vector<std::uint8_t> CompiledPhysicalBonesChunk(const CeSkeleton& skel, const std::vector<ChrProxy>* proxies = nullptr)
{
	std::vector<std::uint8_t> d(32, 0);
	const int                 n = static_cast<int>(skel.joints.size());
	std::vector<int>          childCount(static_cast<std::size_t>(n), 0);
	for (int i = 1; i < n; ++i)
		++childCount[static_cast<std::size_t>(skel.joints[static_cast<std::size_t>(i)].parent)];
	for (int i = 0; i < n; ++i)
	{
		cgf::BoneEntity e;
		std::memset(&e, 0, sizeof(e));
		e.boneId = i;
		e.parentId = skel.joints[static_cast<std::size_t>(i)].parent;
		e.nChildren = childCount[static_cast<std::size_t>(i)];
		e.controllerId = skel.joints[static_cast<std::size_t>(i)].controllerId;
		const ChrProxy* px = FindProxy(proxies, i);
		e.phys = px ? ProxyPhysics(px->proxyId) : NoPhysics(true);
		if (px)
			CopyName(e.prop, sizeof(e.prop), px->prop);
		Append(d, e);
	}
	return d;
}

std::vector<std::uint8_t> StreamChunk(cgf::StreamType type, std::int32_t count, std::int32_t elementSize, const void* data)
{
	cgf::DataStreamHeader h;
	std::memset(&h, 0, sizeof(h));
	h.nStreamType = type;
	h.nCount = count;
	h.nElementSize = elementSize;
	std::vector<std::uint8_t> d;
	Append(d, h);
	AppendBytes(d, data, static_cast<std::size_t>(count) * static_cast<std::size_t>(elementSize));
	return d;
}

} // namespace

std::uint32_t ChunkFileBuilder::Add(std::uint16_t type, std::uint16_t version, std::vector<std::uint8_t> data)
{
	const std::uint32_t id = static_cast<std::uint32_t>(m_chunks.size()) + 1;
	m_chunks.push_back(Chunk{ type, version, id, std::move(data) });
	return id;
}

std::vector<std::uint8_t> ChunkFileBuilder::Build() const
{
	std::vector<std::uint8_t> out;
	cgf::FileHeader0746       h;
	std::memcpy(h.signature, "CrCh", 4);
	h.version = 0x746;
	h.chunkCount = static_cast<std::uint32_t>(m_chunks.size());
	h.chunkTableOffset = sizeof(cgf::FileHeader0746);
	Append(out, h);
	std::size_t offset = sizeof(h) + m_chunks.size() * sizeof(cgf::ChunkTableEntry0746);
	std::vector<std::uint32_t> offsets;
	for (const Chunk& c : m_chunks)
	{
		offset = (offset + 3) & ~static_cast<std::size_t>(3);
		offsets.push_back(static_cast<std::uint32_t>(offset));
		offset += c.data.size();
	}
	for (std::size_t i = 0; i < m_chunks.size(); ++i)
	{
		cgf::ChunkTableEntry0746 e;
		e.type = m_chunks[i].type;
		e.version = m_chunks[i].version;
		e.id = m_chunks[i].id;
		e.size = static_cast<std::uint32_t>(m_chunks[i].data.size());
		e.offsetInFile = offsets[i];
		Append(out, e);
	}
	for (std::size_t i = 0; i < m_chunks.size(); ++i)
	{
		out.resize(offsets[i], 0);
		out.insert(out.end(), m_chunks[i].data.begin(), m_chunks[i].data.end());
	}
	return out;
}

std::vector<std::uint8_t> WriteChrFile(const CeSkeleton& skel, const CgfMaterialInfo& mtl, const std::vector<ChrProxy>& proxies)
{
	// Same set as RC's FBX path for a skeleton-only .chr: no mesh node.
	ChunkFileBuilder f;
	f.Add(cgf::ChunkType_MtlName, 0x802, MtlNameChunk(mtl));
	f.Add(cgf::ChunkType_CompiledBones, 0x800, CompiledBonesChunk(skel, &proxies));
	f.Add(cgf::ChunkType_CompiledPhysicalBones, 0x800, CompiledPhysicalBonesChunk(skel, &proxies));
	if (!proxies.empty())
	{
		// COMPILED_PHYSICALPROXY_CHUNK_DESC_0800 + per proxy SMeshPhysicalProxyHeader, points, u16 indices,
		// one u8 material per face (CGFLoader.cpp ReadCompiledPhysicalProxies).
		std::vector<std::uint8_t> d;
		Append(d, static_cast<std::uint32_t>(proxies.size()));
		for (const ChrProxy& p : proxies)
		{
			const std::uint32_t faces = static_cast<std::uint32_t>(p.indices.size() / 3);
			Append(d, static_cast<std::uint32_t>(p.proxyId));
			Append(d, static_cast<std::uint32_t>(p.points.size()));
			Append(d, static_cast<std::uint32_t>(p.indices.size()));
			Append(d, faces);
			for (const Vec3& v : p.points)
			{
				Append(d, v.x); Append(d, v.y); Append(d, v.z);
			}
			AppendBytes(d, p.indices.data(), p.indices.size() * sizeof(std::uint16_t));
			d.insert(d.end(), faces, std::uint8_t(0));
		}
		f.Add(cgf::ChunkType_CompiledPhysicalProxies, 0x800, std::move(d));
	}
	f.Add(cgf::ChunkType_ExportFlags, 0x001, ExportFlagsChunk());
	return f.Build();
}

std::vector<std::uint8_t> WriteSkinFile(const CeSkeleton& skel, const CeSkin& skin, const CgfMaterialInfo& mtl)
{
	ChunkFileBuilder    f;
	const std::uint32_t mtlId = f.Add(cgf::ChunkType_MtlName, 0x802, MtlNameChunk(mtl));
	f.Add(cgf::ChunkType_CompiledBones, 0x800, CompiledBonesChunk(skel));
	f.Add(cgf::ChunkType_CompiledPhysicalBones, 0x800, CompiledPhysicalBonesChunk(skel));

	if (!skin.morphs.empty())
	{
		std::vector<std::uint8_t> d;
		Append(d, static_cast<std::uint32_t>(skin.morphs.size()));
		for (const CeMorphFrame& m : skin.morphs)
		{
			const std::string     name = (m.texCoords ? "$" : "#") + m.ascii; // '$': texture-coordinate frame (CryAnimation)
			cgf::MorphTargetHeader h;
			h.meshId = 0xFFFFFFFFu;
			h.nameLength = static_cast<std::uint32_t>(name.size() + 1);
			h.numIntVertices = static_cast<std::uint32_t>(m.intVertices.size());
			h.numExtVertices = static_cast<std::uint32_t>(m.extVertices.size());
			Append(d, h);
			AppendBytes(d, name.c_str(), name.size() + 1);
			if (!m.intVertices.empty())
				AppendBytes(d, m.intVertices.data(), m.intVertices.size() * sizeof(cgf::MorphTargetVertex));
			if (!m.extVertices.empty())
				AppendBytes(d, m.extVertices.data(), m.extVertices.size() * sizeof(cgf::MorphTargetVertex));
		}
		f.Add(cgf::ChunkType_CompiledMorphTargets, 0x801, std::move(d));
	}
	{
		std::vector<std::uint8_t> d(32, 0);
		AppendBytes(d, skin.intVertices.data(), skin.intVertices.size() * sizeof(cgf::IntSkinVertex));
		f.Add(cgf::ChunkType_CompiledIntSkinVertices, 0x800, std::move(d));
	}
	{
		std::vector<std::uint8_t> d;
		AppendBytes(d, skin.intFaces.data(), skin.intFaces.size() * sizeof(std::uint16_t) * 3);
		f.Add(cgf::ChunkType_CompiledIntFaces, 0x800, std::move(d));
	}
	{
		std::vector<std::uint8_t> d;
		for (std::uint32_t i : skin.extToInt)
			Append(d, static_cast<std::uint16_t>(i));
		f.Add(cgf::ChunkType_CompiledExt2IntMap, 0x800, std::move(d));
	}
	f.Add(cgf::ChunkType_ExportFlags, 0x001, ExportFlagsChunk());

	std::uint32_t subsetsId = 0;
	{
		std::vector<std::uint8_t> d;
		cgf::MeshSubsetsHeader    h;
		std::memset(&h, 0, sizeof(h));
		h.nCount = static_cast<std::int32_t>(skin.subsets.size());
		Append(d, h);
		for (const CeSubset& s : skin.subsets)
		{
			cgf::MeshSubset m;
			m.nFirstIndexId = s.firstIndex;
			m.nNumIndices = s.numIndices;
			m.nFirstVertId = s.firstVertex;
			m.nNumVerts = s.numVertices;
			m.nMatID = s.pmxMaterial;
			m.fRadius = s.radius;
			m.vCenter[0] = s.center.x;
			m.vCenter[1] = s.center.y;
			m.vCenter[2] = s.center.z;
			Append(d, m);
		}
		subsetsId = f.Add(cgf::ChunkType_MeshSubsets, 0x800, std::move(d));
	}
	const std::int32_t nv = static_cast<std::int32_t>(skin.positions.size());
	const std::int32_t ni = static_cast<std::int32_t>(skin.indices.size());
	std::int32_t       streams[cgf::CGF_STREAM_COUNT] = {};
	streams[cgf::CGF_STREAM_POSITIONS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_POSITIONS, nv, 12, skin.positions.data())));
	streams[cgf::CGF_STREAM_NORMALS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_NORMALS, nv, 12, skin.normals.data())));
	streams[cgf::CGF_STREAM_TEXCOORDS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_TEXCOORDS, nv, 8, skin.texcoords.data())));
	streams[cgf::CGF_STREAM_INDICES] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_INDICES, ni, 4, skin.indices.data())));
	streams[cgf::CGF_STREAM_TANGENTS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_TANGENTS, nv, 16, skin.tangents.data())));
	if (!skin.colors.empty())
		streams[cgf::CGF_STREAM_COLORS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_COLORS, nv, 4, skin.colors.data())));
	streams[cgf::CGF_STREAM_BONEMAPPING] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_BONEMAPPING, nv, 12, skin.boneMapping.data())));

	cgf::MeshChunk0801 mesh;
	std::memset(&mesh, 0, sizeof(mesh));
	mesh.nVerts = nv;
	mesh.nIndices = ni;
	mesh.nSubsets = static_cast<std::int32_t>(skin.subsets.size());
	mesh.nSubsetsChunkId = static_cast<std::int32_t>(subsetsId);
	mesh.nVertAnimID = -1;
	std::memcpy(mesh.nStreamChunkID, streams, sizeof(streams));
	mesh.bboxMin[0] = skin.bboxMin.x; mesh.bboxMin[1] = skin.bboxMin.y; mesh.bboxMin[2] = skin.bboxMin.z;
	mesh.bboxMax[0] = skin.bboxMax.x; mesh.bboxMax[1] = skin.bboxMax.y; mesh.bboxMax[2] = skin.bboxMax.z;
	std::vector<std::uint8_t> md;
	Append(md, mesh);
	const std::uint32_t meshId = f.Add(cgf::ChunkType_Mesh, 0x801, std::move(md));

	cgf::NodeChunk0824 node;
	std::memset(&node, 0, sizeof(node));
	CopyName(node.name, sizeof(node.name), skin.name);
	node.objectId = static_cast<std::int32_t>(meshId);
	node.parentId = -1;
	node.nChildren = 0;
	node.matId = static_cast<std::int32_t>(mtlId);
	for (int i = 0; i < 4; ++i)
		node.tm[i][i] = 1.0f; // identity: mesh in model space, translation 0 (morph deltas depend on it)
	node.posControllerId = -1;
	node.rotControllerId = -1;
	node.sclControllerId = -1;
	node.propStrLen = 0;
	std::vector<std::uint8_t> nd;
	Append(nd, node);
	f.Add(cgf::ChunkType_Node, 0x824, std::move(nd));
	return f.Build();
}

std::vector<std::uint8_t> WriteStaticMeshFile(const std::vector<CeSkin>& parts, const CgfMaterialInfo& mtl, const std::string& nodeName)
{
	// The chunk set of an RC-compiled static .cgf with one mesh node: MtlName, ExportFlags, MeshSubsets, data streams, Mesh, Node
	// (CGFLoader.cpp LoadCompiledMeshChunk / LoadNodeChunk). Positions as float (WANT_F32_VERTICES), 32-bit indices.
	std::vector<Vec3>              positions, normals;
	std::vector<Vec2>              texcoords;
	std::vector<cgf::MeshTangents> tangents;
	std::vector<std::uint32_t>     indices, colors;
	std::vector<CeSubset>          subsets;
	Vec3                           bmin(1e30f, 1e30f, 1e30f), bmax(-1e30f, -1e30f, -1e30f);
	bool                           anyColors = false;
	for (const CeSkin& s : parts)
		anyColors = anyColors || !s.colors.empty();
	for (const CeSkin& s : parts)
	{
		const std::uint32_t baseVertex = static_cast<std::uint32_t>(positions.size());
		const int           baseIndex = static_cast<int>(indices.size());
		positions.insert(positions.end(), s.positions.begin(), s.positions.end());
		normals.insert(normals.end(), s.normals.begin(), s.normals.end());
		texcoords.insert(texcoords.end(), s.texcoords.begin(), s.texcoords.end());
		tangents.insert(tangents.end(), s.tangents.begin(), s.tangents.end());
		if (anyColors)
		{
			if (s.colors.size() == s.positions.size())
				colors.insert(colors.end(), s.colors.begin(), s.colors.end());
			else
				colors.insert(colors.end(), s.positions.size(), 0xFFFFFFFFu);
		}
		for (std::uint32_t i : s.indices)
			indices.push_back(i + baseVertex);
		for (CeSubset sub : s.subsets)
		{
			sub.firstIndex += baseIndex;
			sub.firstVertex += static_cast<int>(baseVertex);
			subsets.push_back(sub);
		}
		bmin = Vec3(std::min(bmin.x, s.bboxMin.x), std::min(bmin.y, s.bboxMin.y), std::min(bmin.z, s.bboxMin.z));
		bmax = Vec3(std::max(bmax.x, s.bboxMax.x), std::max(bmax.y, s.bboxMax.y), std::max(bmax.z, s.bboxMax.z));
	}

	ChunkFileBuilder    f;
	const std::uint32_t mtlId = f.Add(cgf::ChunkType_MtlName, 0x802, MtlNameChunk(mtl));
	f.Add(cgf::ChunkType_ExportFlags, 0x001, ExportFlagsChunk());
	std::uint32_t subsetsId = 0;
	{
		std::vector<std::uint8_t> d;
		cgf::MeshSubsetsHeader    h;
		std::memset(&h, 0, sizeof(h));
		h.nCount = static_cast<std::int32_t>(subsets.size());
		Append(d, h);
		for (const CeSubset& s : subsets)
		{
			cgf::MeshSubset m;
			m.nFirstIndexId = s.firstIndex;
			m.nNumIndices = s.numIndices;
			m.nFirstVertId = s.firstVertex;
			m.nNumVerts = s.numVertices;
			m.nMatID = s.pmxMaterial;
			m.fRadius = s.radius;
			m.vCenter[0] = s.center.x;
			m.vCenter[1] = s.center.y;
			m.vCenter[2] = s.center.z;
			Append(d, m);
		}
		subsetsId = f.Add(cgf::ChunkType_MeshSubsets, 0x800, std::move(d));
	}
	const std::int32_t nv = static_cast<std::int32_t>(positions.size());
	const std::int32_t ni = static_cast<std::int32_t>(indices.size());
	std::int32_t       streams[cgf::CGF_STREAM_COUNT] = {};
	streams[cgf::CGF_STREAM_POSITIONS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_POSITIONS, nv, 12, positions.data())));
	streams[cgf::CGF_STREAM_NORMALS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_NORMALS, nv, 12, normals.data())));
	streams[cgf::CGF_STREAM_TEXCOORDS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_TEXCOORDS, nv, 8, texcoords.data())));
	streams[cgf::CGF_STREAM_INDICES] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_INDICES, ni, 4, indices.data())));
	streams[cgf::CGF_STREAM_TANGENTS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_TANGENTS, nv, 16, tangents.data())));
	if (anyColors)
		streams[cgf::CGF_STREAM_COLORS] = static_cast<std::int32_t>(f.Add(cgf::ChunkType_DataStream, 0x800, StreamChunk(cgf::CGF_STREAM_COLORS, nv, 4, colors.data())));

	cgf::MeshChunk0801 mesh;
	std::memset(&mesh, 0, sizeof(mesh));
	mesh.nVerts = nv;
	mesh.nIndices = ni;
	mesh.nSubsets = static_cast<std::int32_t>(subsets.size());
	mesh.nSubsetsChunkId = static_cast<std::int32_t>(subsetsId);
	mesh.nVertAnimID = -1;
	std::memcpy(mesh.nStreamChunkID, streams, sizeof(streams));
	mesh.bboxMin[0] = bmin.x; mesh.bboxMin[1] = bmin.y; mesh.bboxMin[2] = bmin.z;
	mesh.bboxMax[0] = bmax.x; mesh.bboxMax[1] = bmax.y; mesh.bboxMax[2] = bmax.z;
	std::vector<std::uint8_t> md;
	Append(md, mesh);
	const std::uint32_t meshId = f.Add(cgf::ChunkType_Mesh, 0x801, std::move(md));

	cgf::NodeChunk0824 node;
	std::memset(&node, 0, sizeof(node));
	CopyName(node.name, sizeof(node.name), nodeName);
	node.objectId = static_cast<std::int32_t>(meshId);
	node.parentId = -1;
	node.nChildren = 0;
	node.matId = static_cast<std::int32_t>(mtlId);
	for (int i = 0; i < 4; ++i)
		node.tm[i][i] = 1.0f;
	node.posControllerId = -1;
	node.rotControllerId = -1;
	node.sclControllerId = -1;
	node.propStrLen = 0;
	std::vector<std::uint8_t> nd;
	Append(nd, node);
	f.Add(cgf::ChunkType_Node, 0x824, std::move(nd));
	return f.Build();
}

} // namespace mmd
