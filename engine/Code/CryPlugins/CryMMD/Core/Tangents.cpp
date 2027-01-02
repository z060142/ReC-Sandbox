// Derived from CRYENGINE 5.7.1 source (Cry3DEngine/MeshCompiler/MeshCompiler.cpp, Crytek). This file is covered by
// the CRYENGINE licence, not by the MIT License of the rest of CryMMD.
// Adapter between MmdCore and the engine's own tangent-space code
// (Code/CryEngine/Cry3DEngine/MeshCompiler/TangentSpaceCalculation.cpp, compiled in place).
// The packing and the fix-up of degenerate frames reproduce CMeshCompiler::Compile
// (MeshCompiler.cpp: SMeshTangents(T, B, N) + VerifyTangentSpace), which cannot be compiled here
// because it depends on CMesh.
#include "StdAfx.h" // EngineShim
#include "TangentSpaceCalculation.h"

#include "MmdCore/Character.h"

namespace mmd
{

namespace
{

class InputProxy : public ITriangleInputProxy
{
public:
	InputProxy(const std::vector<mmd::Vec3>& p, const std::vector<mmd::Vec3>& n, const std::vector<mmd::Vec2>& uv,
	           const std::vector<std::array<std::uint32_t, 3>>& tris)
		: m_p(p), m_n(n), m_uv(uv), m_tris(tris) {}

	uint32 GetTriangleCount() const override { return static_cast<uint32>(m_tris.size()); }
	void   GetTriangleIndices(const uint32 tri, uint32 outPos[3], uint32 outNorm[3], uint32 outUV[3]) const override
	{
		for (int k = 0; k < 3; ++k)
			outPos[k] = outNorm[k] = outUV[k] = m_tris[tri][static_cast<std::size_t>(k)];
	}
	void GetPos(const uint32 i, ::Vec3& out) const override { out = ::Vec3(m_p[i].x, m_p[i].y, m_p[i].z); }
	void GetUV(const uint32 i, ::Vec2& out) const override  { out = ::Vec2(m_uv[i].x, m_uv[i].y); }
	void GetNorm(const uint32 tri, const uint32 corner, ::Vec3& out) const override
	{
		const mmd::Vec3& n = m_n[m_tris[tri][corner]];
		out = ::Vec3(n.x, n.y, n.z);
	}

private:
	const std::vector<mmd::Vec3>&                     m_p;
	const std::vector<mmd::Vec3>&                     m_n;
	const std::vector<mmd::Vec2>&                     m_uv;
	const std::vector<std::array<std::uint32_t, 3>>& m_tris;
};

// PackingSNorm::tPackF2B / tPackS2B / tPackB2F (CryRenderer/VertexFormats.h).
std::int16_t PackF2B(float f) { return static_cast<std::int16_t>(f * 32767.0f); }
std::int16_t PackS2B(std::int16_t s) { return static_cast<std::int16_t>(s * 32767); }
float        UnpackB2F(std::int16_t i) { return static_cast<float>(i) / 32767.0f; }

// SMeshTangents(const Vec3& t, const Vec3& b, const Vec3& n)
cgf::MeshTangents Pack(const ::Vec3& t, const ::Vec3& b, const ::Vec3& n)
{
	std::int16_t sign = 1;
	if (t.cross(b).Dot(n) < 0)
		sign = -1;
	cgf::MeshTangents r;
	r.tangent[0] = PackF2B(t.x); r.tangent[1] = PackF2B(t.y); r.tangent[2] = PackF2B(t.z); r.tangent[3] = PackS2B(sign);
	r.bitangent[0] = PackF2B(b.x); r.bitangent[1] = PackF2B(b.y); r.bitangent[2] = PackF2B(b.z); r.bitangent[3] = PackS2B(sign);
	return r;
}

::Vec3 CrossProd(const ::Vec3& a, const ::Vec3& b)
{
	::Vec3 r;
	r.x = a.y * b.z - a.z * b.y;
	r.y = a.z * b.x - a.x * b.z;
	r.z = a.x * b.y - a.y * b.x;
	return r;
}

void GetOtherBaseVec(const ::Vec3& s, ::Vec3& a, ::Vec3& b)
{
	if (std::fabs(s.z) > 0.5f)
	{
		a.x = s.z;
		a.y = s.y;
		a.z = -s.x;
	}
	else
	{
		a.x = s.y;
		a.y = -s.x;
		a.z = s.z;
	}
	b = CrossProd(s, a).normalize();
	a = CrossProd(b, s).normalize();
}

// MeshCompiler.cpp VerifyTangentSpace()
void VerifyTangentSpace(cgf::MeshTangents& t, const ::Vec3& rNormal)
{
	::Vec3 normal = rNormal;
	if (normal.len2() < 0.1f)
		normal = ::Vec3(0, 0, 1);
	else if (normal.len2() < 0.9f)
		normal.normalize();

	::Vec3 tangent(UnpackB2F(t.tangent[0]), UnpackB2F(t.tangent[1]), UnpackB2F(t.tangent[2]));
	::Vec3 bitangent(UnpackB2F(t.bitangent[0]), UnpackB2F(t.bitangent[1]), UnpackB2F(t.bitangent[2]));

	const bool isEqual = (tangent == bitangent);
	const bool tangentIsZero = (tangent.len2() < 0.01f);
	const bool bitangentIsZero = (bitangent.len2() < 0.01f);
	const bool changed = (isEqual || tangentIsZero || bitangentIsZero);

	if (isEqual)
	{
		GetOtherBaseVec(normal, tangent, bitangent);
	}
	else if (tangentIsZero)
	{
		bitangent.normalize();
		if (std::fabs(bitangent * normal) > 0.9f)
			GetOtherBaseVec(normal, tangent, bitangent);
		else
			tangent = CrossProd(normal, bitangent);
	}
	else if (bitangentIsZero)
	{
		tangent.normalize();
		if (std::fabs(tangent * normal) > 0.9f)
			GetOtherBaseVec(normal, tangent, bitangent);
		else
			bitangent = CrossProd(tangent, normal);
	}
	if (changed)
		t = Pack(tangent, bitangent, normal);
}

// Makes the frame orthonormal around the normal, the MikkTSpace way: T is the tangent with its
// normal component removed, B = sign * (N x T), sign = handedness of the input frame.
//
// Why: the runtime keeps one QTangent (rotation + reflection) per vertex, which can only describe an
// orthonormal frame. MeshTangentFrameToQTangent (CryCommon/CryMath/QTangent.h:62-78) puts T, B and
// T x B into the ROWS of a matrix, then FromFrameReflection16Safe calls Matrix33::OrthonormalizeFast
// (Cry_Matrix33.h:714), which orthonormalises the COLUMNS. That is harmless for an orthonormal frame,
// but the Mikkelsen path with custom normals projects T and B onto the normal's plane independently,
// so where the UV layout is sheared against the authored normals T and B are not perpendicular and
// the decoded normal tilts away from the authored one (a measured face: up to 33 deg around the
// nose and mouth, body up to 85 deg). With T, B, N orthonormal and T x B = sign * N the engine's
// conversion is exact and the shaded normal is the authored normal.
void OrthonormaliseFrame(::Vec3& t, ::Vec3& b, const ::Vec3& rNormal)
{
	::Vec3 n = rNormal;
	if (n.len2() < 0.1f)
		n = ::Vec3(0, 0, 1);
	n.normalize();
	const float sign = (t.cross(b).Dot(n) < 0) ? -1.0f : 1.0f;
	::Vec3      tt = t - n * (n * t);
	if (tt.len2() < 1e-8f)
	{
		// Tangent along the normal (degenerate UVs): fall back to B, then to any perpendicular axis.
		tt = CrossProd(b, n) * sign;
		if (tt.len2() < 1e-8f)
		{
			::Vec3 other;
			GetOtherBaseVec(n, tt, other);
		}
	}
	tt.normalize();
	t = tt;
	b = CrossProd(n, tt) * sign;
}

} // namespace

bool ComputeEngineTangents(const std::vector<mmd::Vec3>& positions, const std::vector<mmd::Vec3>& normals, const std::vector<mmd::Vec2>& uvs,
                           const std::vector<std::array<std::uint32_t, 3>>& triangles, std::vector<cgf::MeshTangents>& cornerTangents,
                           std::string& error)
{
	cornerTangents.clear();
	if (triangles.empty())
		return true;
	InputProxy               input(positions, normals, uvs, triangles);
	CTangentSpaceCalculation calc;
	string                   message;
	// MESH_COMPILE_TANGENTS | MESH_COMPILE_USE_CUSTOM_NORMALS: the Mikkelsen path with our normals.
	const eCalculateTangentSpaceErrorCode rc = calc.CalculateTangentSpace(input, true, false, message);
	if (rc != CALCULATE_TANGENT_SPACE_NO_ERRORS)
	{
		error = "CalculateTangentSpace failed (code " + std::to_string(static_cast<int>(rc)) + "): " + message;
		return false;
	}
	const std::size_t                 baseCount = calc.GetBaseCount();
	std::vector<cgf::MeshTangents>    bases(baseCount);
	for (std::size_t i = 0; i < baseCount; ++i)
	{
		::Vec3 t, b, n;
		calc.GetBase(static_cast<uint32>(i), &t.x, &b.x, &n.x);
		OrthonormaliseFrame(t, b, n);
		bases[i] = Pack(t, b, n);
		VerifyTangentSpace(bases[i], n);
	}
	cornerTangents.resize(triangles.size() * 3);
	for (std::size_t tri = 0; tri < triangles.size(); ++tri)
	{
		uint32 idx[3];
		calc.GetTriangleBaseIndices(static_cast<uint32>(tri), idx);
		for (int k = 0; k < 3; ++k)
			cornerTangents[tri * 3 + static_cast<std::size_t>(k)] = bases[idx[k]];
	}
	return true;
}

} // namespace mmd
