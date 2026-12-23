#include "StdAfx.h"
#include "MeldDecalRenderNode.h"

#include <Cry3DEngine/IStatObj.h>
#include <CryMath/Cry_GeoOverlap.h>
#include <CryRenderer/IRenderer.h>
#include <CryRenderer/IRenderView.h>
#include <CryRenderer/IShader.h>
#include <CryRenderer/RenderObject.h>
#include <CryRenderer/VertexFormats.h>
#include <CrySystem/IConsole.h>

#include <algorithm>
#include <functional>

namespace Cry
{
namespace DefaultComponents
{
namespace
{
const char*  kMeldShaderName   = "MeldDecal";
const int    kMeldTessellation = 16;     // cells per axis of the box the triangles are cut into, so that big triangles can fade out too
const size_t kMeldMaxSources   = 4;
const size_t kMeldMaxVertices  = 200000; // limit for the geometry copied by one decal
const uint32 kMeldQuerySlack   = 16;     // spare room in the buffer of a box query, see GetSources

struct SMeldVertex
{
	Vec3  pos;        // relative to the center of the decal
	Vec3  local;      // in the unit box of the decal
	Vec3  normal;     // world space
	Vec3  tangent;    // world space
	Vec3  bitangent;  // world space
	Vec2  uv;         // of the source mesh
	Vec3  color;      // vertex color of the source mesh if its material uses it, white otherwise
	int16 reflection; // sign of the tangent frame
};

typedef std::vector<SMeldVertex> TMeldPolygon;

struct SMeldScratch
{
	TMeldPolygon polyA, polyB;
	TMeldPolygon slab[3], cell[3];
};

// Triangles of one material of a model
struct SMeldPiece
{
	IMaterial*               pMaterial;      // of the model
	IMaterial*               pLayerMaterial; // its overlay variant
	std::vector<SMeldVertex> triangles;      // cut to the box and its grid, 3 vertices each
};

// One model inside the box
struct SMeldSource
{
	std::vector<SMeldPiece> pieces;
	float                   facingArea = 0.0f; // area of its surfaces as seen from the decal
	float                   weight = 0.0f;
};

// Keeps the part of the convex polygon where sign * vertex.local[axis] <= limit
void ClipMeldPolygon(const TMeldPolygon& in, TMeldPolygon& out, int axis, float sign, float limit)
{
	out.clear();

	const size_t count = in.size();
	for (size_t i = 0; i < count; ++i)
	{
		const SMeldVertex& a = in[i];
		const SMeldVertex& b = in[(i + 1) % count];
		const float da = sign * a.local[axis] - limit;
		const float db = sign * b.local[axis] - limit;

		if (da <= 0.0f)
			out.push_back(a);

		if ((da < 0.0f && db > 0.0f) || (da > 0.0f && db < 0.0f))
		{
			const float t = da / (da - db);
			SMeldVertex v;
			v.pos = a.pos + (b.pos - a.pos) * t;
			v.local = a.local + (b.local - a.local) * t;
			v.normal = a.normal + (b.normal - a.normal) * t;
			v.tangent = a.tangent + (b.tangent - a.tangent) * t;
			v.bitangent = a.bitangent + (b.bitangent - a.bitangent) * t;
			v.uv = a.uv + (b.uv - a.uv) * t;
			v.color = a.color + (b.color - a.color) * t;
			v.reflection = a.reflection;
			out.push_back(v);
		}
	}
}

// Cuts a convex polygon along the cells of the grid of the box, one axis after the other, and appends the triangles
void SplitMeldPolygon(const TMeldPolygon& poly, int axis, std::vector<SMeldVertex>& out, SMeldScratch& scratch)
{
	if (axis == 3)
	{
		for (size_t i = 1; i + 1 < poly.size(); ++i)
		{
			out.push_back(poly[0]);
			out.push_back(poly[i]);
			out.push_back(poly[i + 1]);
		}
		return;
	}

	float vMin = poly[0].local[axis];
	float vMax = vMin;
	for (size_t i = 1; i < poly.size(); ++i)
	{
		vMin = min(vMin, poly[i].local[axis]);
		vMax = max(vMax, poly[i].local[axis]);
	}

	// the small margin keeps a polygon which ends on the side of a cell out of the next cell
	const float cellSize = 2.0f / kMeldTessellation;
	const int c0 = clamp_tpl(int(floorf((vMin + 1.0f) / cellSize + 0.001f)), 0, kMeldTessellation - 1);
	const int c1 = clamp_tpl(int(floorf((vMax + 1.0f) / cellSize - 0.001f)), c0, kMeldTessellation - 1);

	if (c0 == c1)
	{
		SplitMeldPolygon(poly, axis + 1, out, scratch);
		return;
	}

	for (int c = c0; c <= c1; ++c)
	{
		const float low = -1.0f + c * cellSize;
		ClipMeldPolygon(poly, scratch.slab[axis], axis, 1.0f, low + cellSize);
		ClipMeldPolygon(scratch.slab[axis], scratch.cell[axis], axis, -1.0f, -low);

		if (scratch.cell[axis].size() >= 3)
			SplitMeldPolygon(scratch.cell[axis], axis + 1, out, scratch);
	}
}

// Cuts a triangle to the box and to its grid, appends the resulting triangles
void TessellateMeldTriangle(const SMeldVertex* pTriangle, std::vector<SMeldVertex>& out, SMeldScratch& scratch)
{
	TMeldPolygon& polyA = scratch.polyA;
	TMeldPolygon& polyB = scratch.polyB;

	polyA.assign(pTriangle, pTriangle + 3);

	for (int axis = 0; axis < 3; ++axis)
	{
		ClipMeldPolygon(polyA, polyB, axis, 1.0f, 1.0f);
		ClipMeldPolygon(polyB, polyA, axis, -1.0f, 1.0f);
		if (polyA.size() < 3)
			return;
	}

	SplitMeldPolygon(polyA, 0, out, scratch);
}

// 1 in the inner part of the box, going down to 0 at its sides
float GetMeldFade(const Vec3& local, float border)
{
	const float inner = 1.0f - border;
	const Vec3 q(max(fabsf(local.x) - inner, 0.0f), max(fabsf(local.y) - inner, 0.0f), max(fabsf(local.z) - inner, 0.0f));
	const float t = clamp_tpl(q.GetLength() / border, 0.0f, 1.0f);
	return 1.0f - t * t * (3.0f - 2.0f * t);
}

// Tells if a flag of the shader's .ext file is set for this material
bool HasMeldShaderFlag(const SShaderItem& shaderItem, const char* szFlag)
{
	SShaderGen* pShaderGen = shaderItem.m_pShader ? shaderItem.m_pShader->GetGenerationParams() : nullptr;
	if (!pShaderGen)
		return false;

	const uint64 maskGen = shaderItem.m_pShader->GetGenerationMask();
	for (uint32 i = 0; i < pShaderGen->m_BitMask.size(); ++i)
	{
		const SShaderGenBit* pBit = pShaderGen->m_BitMask[i];
		if ((maskGen & pBit->m_Mask) && !stricmp(pBit->m_ParamName.c_str(), szFlag))
			return true;
	}

	return false;
}

// Copies the triangles of a render mesh which are inside the box
void AddMeldRenderMesh(IRenderMesh* pRenderMesh, const Matrix34& meshToRel, const Matrix33& relToLocal, IMaterial* pMaterial, SMeldSource& source, size_t& vertexCount, SMeldScratch& scratch)
{
	if (!pRenderMesh || !pMaterial)
		return;

	pRenderMesh->LockForThreadAccess();

	int posStride = 0, tangentStride = 0, uvStride = 0, colorStride = 0;
	const byte* pPositions = pRenderMesh->GetPosPtr(posStride, FSL_READ);
	const byte* pUVs = pRenderMesh->GetUVPtr(uvStride, FSL_READ);
	const byte* pColors = pRenderMesh->GetColorPtr(colorStride, FSL_READ);
	vtx_idx* pIndices = pRenderMesh->GetIndexPtr(FSL_READ);
	byte* pTangents = pRenderMesh->GetTangentPtr(tangentStride, FSL_READ);

	if (pPositions && pUVs && pIndices && pTangents)
	{
		TRenderChunkArray& chunks = pRenderMesh->GetChunks();
		for (int chunkId = 0, chunkCount = chunks.size(); chunkId < chunkCount && vertexCount < kMeldMaxVertices; ++chunkId)
		{
			const CRenderChunk& chunk = chunks[chunkId];
			if (chunk.m_nMatFlags & MTL_FLAG_NODRAW)
				continue;

			IMaterial* pSubMaterial = pMaterial->GetSafeSubMtl(chunk.m_nMatID);
			if (!pSubMaterial)
				continue;

			const SShaderItem& shaderItem = pSubMaterial->GetShaderItem();
			if (!shaderItem.m_pShader || !shaderItem.m_pShaderResources)
				continue;

			if (shaderItem.m_pShader->GetFlags() & (EF_NODRAW | EF_DECAL))
				continue;

			// the overlay always multiplies by the vertex color, so it gets the one of the mesh only if the model uses it
			const bool bVertexColors = pColors && HasMeldShaderFlag(shaderItem, "%VERTCOLORS");

			// index, not pointer: the pieces can move when one is added
			int pieceId = -1;

			const int lastIndex = chunk.nFirstIndexId + chunk.nNumIndices;
			for (int i = chunk.nFirstIndexId; i + 2 < lastIndex && vertexCount < kMeldMaxVertices; i += 3)
			{
				SMeldVertex triangle[3];

				for (int v = 0; v < 3; ++v)
				{
					triangle[v].pos = meshToRel.TransformPoint(*(const Vec3*)&pPositions[posStride * pIndices[i + v]]);
					triangle[v].local = relToLocal * triangle[v].pos;
				}

				// all of it beyond one side of the box
				bool bOutside = false;
				for (int axis = 0; axis < 3; ++axis)
				{
					const float a = triangle[0].local[axis], b = triangle[1].local[axis], c = triangle[2].local[axis];
					bOutside |= (a > 1.0f && b > 1.0f && c > 1.0f) || (a < -1.0f && b < -1.0f && c < -1.0f);
				}

				if (bOutside)
					continue;

				for (int v = 0; v < 3; ++v)
				{
					const vtx_idx index = pIndices[i + v];
					const SPipTangents& basis = *(const SPipTangents*)&pTangents[tangentStride * index];

					Vec3 tangent, bitangent, normal;
					basis.GetTBN(tangent, bitangent, normal);

					triangle[v].normal = meshToRel.TransformVector(normal).GetNormalizedSafe(Vec3(0, 0, 1));
					triangle[v].tangent = meshToRel.TransformVector(tangent).GetNormalizedSafe(Vec3(1, 0, 0));
					triangle[v].bitangent = meshToRel.TransformVector(bitangent).GetNormalizedSafe(Vec3(0, 1, 0));
					triangle[v].reflection = basis.GetR();
					triangle[v].uv = *(const Vec2*)&pUVs[uvStride * index];
					triangle[v].color = Vec3(1.0f, 1.0f, 1.0f);

					if (bVertexColors)
					{
						const UCol& color = *(const UCol*)&pColors[colorStride * index];
						triangle[v].color = Vec3(color.bcolor[0], color.bcolor[1], color.bcolor[2]) * (1.0f / 255.0f);
					}
				}

				if (pieceId < 0)
				{
					for (size_t n = 0; n < source.pieces.size(); ++n)
					{
						if (source.pieces[n].pMaterial == pSubMaterial)
							pieceId = int(n);
					}

					if (pieceId < 0)
					{
						SMeldPiece piece;
						piece.pMaterial = pSubMaterial;
						piece.pLayerMaterial = nullptr;
						source.pieces.push_back(piece);
						pieceId = int(source.pieces.size()) - 1;
					}
				}

				std::vector<SMeldVertex>& triangles = source.pieces[pieceId].triangles;
				const size_t countBefore = triangles.size();
				TessellateMeldTriangle(triangle, triangles, scratch);
				vertexCount += triangles.size() - countBefore;
			}
		}
	}

	pRenderMesh->UnLockForThreadAccess();
}

void SetMeldShaderParam(SShaderItem& shaderItem, const char* szName, float value)
{
	UParamVal paramValue;
	paramValue.m_Float = value;
	SShaderParam::SetParam(szName, &shaderItem.m_pShaderResources->GetParameters(), paramValue);
}

// The parameters of a meld decal which are parameters of the overlay materials
struct SMeldShaderParamValue
{
	const char* szName;
	float       value;
};

const int kMeldShaderParamCount = 6;

void GetMeldShaderParamValues(const SMeldDecalProperties& properties, SMeldShaderParamValue* pValues)
{
	pValues[0] = { "DecalDiffuseOpacity", clamp_tpl(properties.m_diffuse, 0.0f, 1.0f) };
	pValues[1] = { "DecalNormalOpacity", clamp_tpl(properties.m_normal, 0.0f, 1.0f) };
	pValues[2] = { "DecalSpecularOpacity", clamp_tpl(properties.m_specular, 0.0f, 1.0f) };
	pValues[3] = { "DecalAlphaMult", 1.0f };
	pValues[4] = { "DecalFalloff", 1.0f };
	pValues[5] = { "MeldRange", max(properties.m_range, 0.001f) };
}

// Puts them into the resources an overlay material is created from. The material of the model does not have them,
// and a parameter which is not in this list can not be set later: the shader would keep its default.
void AddMeldShaderParams(SInputShaderResources& resources, const SMeldDecalProperties& properties)
{
	SMeldShaderParamValue values[kMeldShaderParamCount];
	GetMeldShaderParamValues(properties, values);

	for (const SMeldShaderParamValue& value : values)
	{
		SShaderParam* pParam = nullptr;
		for (int i = 0; i < resources.m_ShaderParams.size(); ++i)
		{
			if (!stricmp(resources.m_ShaderParams[i].m_Name, value.szName))
				pParam = &resources.m_ShaderParams[i];
		}

		if (!pParam)
		{
			SShaderParam param;
			cry_strcpy(param.m_Name, value.szName);
			resources.m_ShaderParams.push_back(param);
			pParam = &resources.m_ShaderParams[resources.m_ShaderParams.size() - 1];
		}

		pParam->m_Type = eType_FLOAT;
		pParam->m_Value.m_Color[0] = pParam->m_Value.m_Color[1] = pParam->m_Value.m_Color[2] = pParam->m_Value.m_Color[3] = 0.0f;
		pParam->m_Value.m_Float = value.value;
	}
}

// Changes them on an existing overlay material
void SetMeldShaderParams(SShaderItem& shaderItem, const SMeldDecalProperties& properties)
{
	if (!shaderItem.m_pShader || !shaderItem.m_pShaderResources)
		return;

	SMeldShaderParamValue values[kMeldShaderParamCount];
	GetMeldShaderParamValues(properties, values);

	for (const SMeldShaderParamValue& value : values)
		SetMeldShaderParam(shaderItem, value.szName, value.value);

	shaderItem.m_pShaderResources->UpdateConstants(shaderItem.m_pShader);
}
}

CMeldDecalRenderNode::CMeldDecalRenderNode()
	: m_matrix(IDENTITY)
	, m_WSBBox(AABB::RESET)
	, m_origin(ZERO)
	, m_dirty(false)
	, m_incomplete(false)
	, m_retryFrameId(0)
{
}

CMeldDecalRenderNode::~CMeldDecalRenderNode()
{
	if (gEnv->p3DEngine)
	{
		gEnv->p3DEngine->UnRegisterEntityDirect(this);
		gEnv->p3DEngine->FreeRenderNodeState(this);
	}
}

void CMeldDecalRenderNode::SetParams(const Matrix34& matrix, const SMeldDecalProperties& properties)
{
	const bool bMaterialParams = properties.m_diffuse != m_properties.m_diffuse || properties.m_normal != m_properties.m_normal ||
	                             properties.m_specular != m_properties.m_specular || properties.m_range != m_properties.m_range;

	m_matrix = matrix;
	m_properties = properties;

	if (bMaterialParams)
		UpdateMaterials();

	// The overlay is drawn up to the blend distance in front of the box
	m_WSBBox = GetRegionBox();
	m_WSBBox.Expand(Vec3(max(m_properties.m_range, 0.0f)));

	m_dirty = true;

	gEnv->p3DEngine->RegisterEntity(this);
}

// only there to keep material dependent code paths valid, the overlay uses the materials of the models
IMaterial* CMeldDecalRenderNode::GetMaterial(Vec3* pHitPos) const
{
	return gEnv->p3DEngine->GetMaterialManager()->GetDefaultMaterial();
}

float CMeldDecalRenderNode::GetMaxViewDist() const
{
	static ICVar* const pViewDistMin = gEnv->pConsole->GetCVar("e_ViewDistMin");
	static ICVar* const pViewDistRatio = gEnv->pConsole->GetCVar("e_ViewDistRatio");

	const float viewDistMin = pViewDistMin ? pViewDistMin->GetFVal() : 0.0f;
	const float viewDistRatio = pViewDistRatio ? pViewDistRatio->GetFVal() : 100.0f;

	const float scale = max(max(m_matrix.GetColumn0().GetLength(), m_matrix.GetColumn1().GetLength()), m_matrix.GetColumn2().GetLength());

	return max(viewDistMin, scale * 0.75f * viewDistRatio * GetViewDistRatioNormilized());
}

void CMeldDecalRenderNode::OffsetPosition(const Vec3& delta)
{
	if (m_pTempData)
		m_pTempData->OffsetPosition(delta);

	m_matrix.SetTranslation(m_matrix.GetTranslation() + delta);
	m_WSBBox.Move(delta);
	m_dirty = true;
}

// The box of the decal
AABB CMeldDecalRenderNode::GetRegionBox() const
{
	AABB box;
	box.SetTransformedAABB(m_matrix, AABB(-Vec3(1, 1, 1), Vec3(1, 1, 1)));
	return box;
}

// The models which take part: the brushes and the meshes of entities whose bounds touch the box.
// states tells what the overlay depends on, in an order which stays the same as long as nothing changes.
void CMeldDecalRenderNode::GetSources(std::vector<IRenderNode*>& nodes, std::vector<SSourceState>& states) const
{
	nodes.clear();
	states.clear();

	I3DEngine* p3DEngine = gEnv->p3DEngine;
	const AABB regionBox = GetRegionBox();

	const EERType meshNodeTypes[] = { eERType_Brush, eERType_MovableBrush };
	for (EERType nodeType : meshNodeTypes)
	{
		// The query copies all it finds and can not be told how much fits, so the buffer is made for the count
		// it reports first, and a bit more.
		const uint32 count = p3DEngine->GetObjectsByTypeInBox(nodeType, regionBox);
		if (count == 0)
			continue;

		const size_t first = nodes.size();
		nodes.resize(first + count + kMeldQuerySlack);
		const uint32 found = p3DEngine->GetObjectsByTypeInBox(nodeType, regionBox, &nodes[first]);
		nodes.resize(first + min(found, count + kMeldQuerySlack));
	}

	nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&regionBox](IRenderNode* pNode)
	{
		if (pNode->GetRndFlags() & (ERF_HIDDEN | ERF_COLLISION_PROXY | ERF_RAYCAST_PROXY))
			return true;

		return !Overlap::AABB_AABB(pNode->GetBBox(), regionBox);
	}), nodes.end());

	std::sort(nodes.begin(), nodes.end(), std::less<IRenderNode*>());

	states.reserve(nodes.size());
	for (IRenderNode* pNode : nodes)
	{
		Matrix34A nodeMatrix;
		nodeMatrix.SetIdentity();
		IStatObj* pStatObj = pNode->GetEntityStatObj(0, &nodeMatrix);

		IMaterial* pMaterial = pNode->GetMaterial();
		if (!pMaterial && pStatObj)
			pMaterial = pStatObj->GetMaterial();

		SSourceState state;
		state.pNode = pNode;
		state.pStatObj = pStatObj;
		state.pMaterial = pMaterial;
		state.matrix = Matrix34(nodeMatrix);
		states.push_back(state);
	}
}

// Tells if a model was added, moved or removed, or got another mesh or material, since the overlay was made
bool CMeldDecalRenderNode::HaveSourcesChanged() const
{
	std::vector<IRenderNode*> nodes;
	std::vector<SSourceState> states;
	GetSources(nodes, states);

	if (states.size() != m_sourceStates.size())
		return true;

	for (size_t i = 0; i < states.size(); ++i)
	{
		const SSourceState& a = states[i];
		const SSourceState& b = m_sourceStates[i];

		if (a.pNode != b.pNode || a.pStatObj != b.pStatObj || a.pMaterial != b.pMaterial || memcmp(&a.matrix, &b.matrix, sizeof(Matrix34)) != 0)
			return true;
	}

	return false;
}

// The blend distance and the channel amounts are parameters of the overlay materials
void CMeldDecalRenderNode::UpdateMaterials()
{
	for (auto& entry : m_materialCache)
	{
		if (entry.second)
			SetMeldShaderParams(entry.second->GetShaderItem(), m_properties);
	}
}

// Returns a variant of the material of a model which can be drawn as the overlay: same textures and parameters, but
// with the MeldDecal shader, blended by vertex alpha like a decal. The variants are kept, creating them is not cheap.
IMaterial* CMeldDecalRenderNode::GetLayerMaterial(IMaterial* pSourceMaterial)
{
	for (const auto& entry : m_materialCache)
	{
		if (entry.first == pSourceMaterial)
			return entry.second;
	}

	_smart_ptr<IMaterial> pLayerMaterial;
	const char* szReason = "its shader is not Illum";

	IRenderer* pRenderer = gEnv->pRenderer;
	const SShaderItem& sourceItem = pSourceMaterial->GetShaderItem();

	const bool bIllum = pRenderer && sourceItem.m_pShader && sourceItem.m_pShaderResources && !stricmp(sourceItem.m_pShader->GetName(), "Illum");

	// The overlay is also drawn over its own model, so it has to look exactly like it
	const bool bLayered = bIllum && (HasMeldShaderFlag(sourceItem, "%BLENDLAYER") || HasMeldShaderFlag(sourceItem, "%DIRTLAYER"));
	if (bLayered)
		szReason = "the overlay can not show its blend layer or dirt layer";

	if (bIllum && !bLayered)
	{
		// MeldDecal is Illum with another Z pass. Its flags are found by name: those of the model's material which it
		// has too, and the two which make it an overlay blended by vertex alpha. Flags it does not have are features
		// which rely on the geometry or the vertex colors of the original mesh.
		uint64 maskGen = 0;
		int overlayFlags = 0;

		if (IShader* pMeldShader = pRenderer->EF_LoadShader(kMeldShaderName, 0, 0))
		{
			SShaderGen* pMeldGen = pMeldShader->GetGenerationParams();
			SShaderGen* pSourceGen = sourceItem.m_pShader->GetGenerationParams();

			if (pMeldGen && !(pMeldShader->GetFlags() & EF_NOTFOUND))
			{
				const uint64 sourceMask = sourceItem.m_pShader->GetGenerationMask();

				for (uint32 i = 0; i < pMeldGen->m_BitMask.size(); ++i)
				{
					const SShaderGenBit* pBit = pMeldGen->m_BitMask[i];
					const char* szParamName = pBit->m_ParamName.c_str();

					if (!stricmp(szParamName, "%VERTCOLORS") || !stricmp(szParamName, "%DECAL"))
					{
						maskGen |= pBit->m_Mask;
						++overlayFlags;
					}
					else if (pSourceGen)
					{
						for (uint32 n = 0; n < pSourceGen->m_BitMask.size(); ++n)
						{
							const SShaderGenBit* pSourceBit = pSourceGen->m_BitMask[n];
							if ((sourceMask & pSourceBit->m_Mask) && !stricmp(szParamName, pSourceBit->m_ParamName.c_str()))
								maskGen |= pBit->m_Mask;
						}
					}
				}
			}

			pMeldShader->Release();
		}

		szReason = "the MeldDecal shader could not be loaded (engine/Shaders/MeldDecal.ext, engine/Shaders/HWScripts/CryFX/MeldDecal.cfx)";

		if (overlayFlags == 2)
		{
			SInputShaderResourcesPtr pInputResources = pRenderer->EF_CreateInputShaderResource(sourceItem.m_pShaderResources);

			// this slot is the opacity map of the decal in the overlay shader, what the model has there is something else
			pInputResources->m_Textures[EFTT_OPACITY].Reset();

			AddMeldShaderParams(*pInputResources, m_properties);

			SShaderItem layerItem = pRenderer->EF_LoadShaderItem(kMeldShaderName, false, 0, pInputResources, maskGen);

			if (layerItem.m_pShader && layerItem.m_pShaderResources && !(layerItem.m_pShader->GetFlags() & EF_NOTFOUND))
			{
				SetMeldShaderParams(layerItem, m_properties);

				pLayerMaterial = gEnv->p3DEngine->GetMaterialManager()->CloneMaterial(pSourceMaterial);
				if (pLayerMaterial)
					pLayerMaterial->AssignShaderItem(layerItem);
			}
			else
			{
				SAFE_RELEASE(layerItem.m_pShader);
				SAFE_RELEASE(layerItem.m_pShaderResources);
			}
		}
	}

	if (!pLayerMaterial)
		CryWarning(VALIDATOR_MODULE_3DENGINE, VALIDATOR_WARNING, "Meld decal: material '%s' is left out, %s", pSourceMaterial->GetName(), szReason);

	m_materialCache.push_back(std::make_pair(_smart_ptr<IMaterial>(pSourceMaterial), pLayerMaterial));
	return pLayerMaterial;
}

void CMeldDecalRenderNode::BuildLayers()
{
	m_layers.clear();
	m_sourceStates.clear();
	m_dirty = false;
	m_incomplete = false;

	const SMeldDecalProperties& properties = m_properties;

	std::vector<IRenderNode*> nodes;
	std::vector<SMeldSource> sources;

	IRenderer* pRenderer = gEnv->pRenderer;
	const Matrix34 localToWorld = m_matrix;
	const Vec3 center = localToWorld.GetTranslation();
	const Vec3 decalNormal = localToWorld.GetColumn2().GetNormalizedSafe(Vec3(0, 0, 1));

	if (pRenderer && fabs_tpl(localToWorld.Determinant()) > 1e-9f)
	{
		// Everything is done relative to the center of the decal: the copies have to lie exactly on their models
		const Matrix33 relToLocal = Matrix33(localToWorld).GetInverted();

		GetSources(nodes, m_sourceStates);

		SMeldScratch scratch;
		size_t vertexCount = 0;

		for (IRenderNode* pNode : nodes)
		{
			Matrix34A nodeMatrix;
			nodeMatrix.SetIdentity();
			IStatObj* pStatObj = pNode->GetEntityStatObj(0, &nodeMatrix);
			if (!pStatObj)
				continue;

			IMaterial* pNodeMaterial = pNode->GetMaterial();
			if (!pNodeMaterial)
				pNodeMaterial = pStatObj->GetMaterial();

			SMeldSource source;
			bool bHasMesh = false;

			if (IRenderMesh* pRenderMesh = pStatObj->GetRenderMesh())
			{
				Matrix34 meshToRel(nodeMatrix);
				meshToRel.SetTranslation(meshToRel.GetTranslation() - center);
				AddMeldRenderMesh(pRenderMesh, meshToRel, relToLocal, pNodeMaterial, source, vertexCount, scratch);
				bHasMesh = true;
			}

			for (int subObjectId = 0, subObjectCount = pStatObj->GetSubObjectCount(); subObjectId < subObjectCount; ++subObjectId)
			{
				IStatObj::SSubObject* pSubObject = pStatObj->GetSubObject(subObjectId);
				if (!pSubObject || pSubObject->nType != STATIC_SUB_OBJECT_MESH || pSubObject->bHidden || !pSubObject->pStatObj)
					continue;

				if (IRenderMesh* pRenderMesh = pSubObject->pStatObj->GetRenderMesh())
				{
					Matrix34 meshToRel(nodeMatrix * pSubObject->tm);
					meshToRel.SetTranslation(meshToRel.GetTranslation() - center);
					AddMeldRenderMesh(pRenderMesh, meshToRel, relToLocal, pNodeMaterial, source, vertexCount, scratch);
					bHasMesh = true;
				}
			}

			// not streamed in yet: try again later
			if (!bHasMesh)
				m_incomplete = true;

			bool bHasTriangles = false;
			for (const SMeldPiece& piece : source.pieces)
				bHasTriangles |= !piece.triangles.empty();

			if (bHasTriangles)
			{
				sources.push_back(std::move(source));
			}
		}

		if (vertexCount >= kMeldMaxVertices)
			CryWarning(VALIDATOR_MODULE_3DENGINE, VALIDATOR_WARNING, "Meld decal at (%.1f, %.1f, %.1f) covers too much geometry, it is incomplete. Make it smaller or split it.", center.x, center.y, center.z);
	}

	if (sources.empty())
		return;

	const float border = clamp_tpl(properties.m_border, 0.01f, 1.0f);
	const float angleInfluence = clamp_tpl(properties.m_angleInfluence, 0.0f, 1.0f);
	const float angleSharpness = max(properties.m_angleSharpness, 0.01f);

	// The weight of a model: how parallel to the decal its surfaces are, as far as they can be seen from the decal
	for (SMeldSource& source : sources)
	{
		float weightSum = 0.0f;

		for (SMeldPiece& piece : source.pieces)
		{
			piece.pLayerMaterial = piece.triangles.empty() ? nullptr : GetLayerMaterial(piece.pMaterial);
			if (!piece.pLayerMaterial)
				continue;

			for (size_t i = 0; i + 2 < piece.triangles.size(); i += 3)
			{
				const SMeldVertex& a = piece.triangles[i];
				const SMeldVertex& b = piece.triangles[i + 1];
				const SMeldVertex& c = piece.triangles[i + 2];

				const float cosAngle = (a.normal + b.normal + c.normal).GetNormalizedSafe(decalNormal).Dot(decalNormal);
				if (cosAngle <= 0.0f)
					continue;

				const float area = (b.pos - a.pos).Cross(c.pos - a.pos).GetLength() * 0.5f;
				const float fade = (GetMeldFade(a.local, border) + GetMeldFade(b.local, border) + GetMeldFade(c.local, border)) * (1.0f / 3.0f);
				const float facingArea = area * fade * cosAngle;

				source.facingArea += facingArea;
				weightSum += facingArea * powf(cosAngle, angleSharpness);
			}
		}

		const float angleWeight = source.facingArea > 1e-8f ? weightSum / source.facingArea : 0.0f;
		source.weight = max(LERP(1.0f, angleWeight, angleInfluence), 0.001f);
	}

	// models without a usable material don't take part
	sources.erase(std::remove_if(sources.begin(), sources.end(), [](const SMeldSource& source)
	{
		for (const SMeldPiece& piece : source.pieces)
		{
			if (piece.pLayerMaterial)
				return false;
		}
		return true;
	}), sources.end());

	if (sources.empty())
		return;

	std::sort(sources.begin(), sources.end(), [](const SMeldSource& a, const SMeldSource& b) { return a.facingArea > b.facingArea; });
	if (sources.size() > kMeldMaxSources)
		sources.resize(kMeldMaxSources);

	// The layers are drawn one over the other, the model with the biggest weight first
	std::stable_sort(sources.begin(), sources.end(), [](const SMeldSource& a, const SMeldSource& b) { return a.weight > b.weight; });

	m_origin = center;

	const float opacity = clamp_tpl(properties.m_opacity, 0.0f, 1.0f);

	std::vector<SVF_P3F_C4B_T2F> vertices;
	std::vector<SPipTangents> tangents;
	std::vector<vtx_idx> indices;

	float weightSoFar = 0.0f;

	for (size_t sourceId = 0; sourceId < sources.size(); ++sourceId)
	{
		const SMeldSource& source = sources[sourceId];

		// The alpha of a layer is its weight among the layers up to it, so the first one is opaque. At an intersection
		// line all layers of the models meeting there are drawn at full strength, on either side of the line, each over
		// the ones before it: what is left of every model is its share of all weights, the same on both sides.
		// Away from the line only the layer of the visible model itself is left, which changes nothing.
		weightSoFar += source.weight;
		const float layerAlpha = source.weight / weightSoFar;

		for (const SMeldPiece& piece : source.pieces)
		{
			if (!piece.pLayerMaterial)
				continue;

			vertices.clear();
			tangents.clear();
			AABB meshBox(AABB::RESET);

			for (size_t i = 0; i + 2 < piece.triangles.size(); i += 3)
			{
				SVF_P3F_C4B_T2F triangleVertices[3];
				SPipTangents triangleTangents[3];
				float alphaSum = 0.0f;

				for (int v = 0; v < 3; ++v)
				{
					const SMeldVertex& vertex = piece.triangles[i + v];

					// How far from an intersection line the layer reaches is up to the shader
					const float alpha = clamp_tpl(GetMeldFade(vertex.local, border) * layerAlpha * opacity, 0.0f, 1.0f);
					alphaSum += alpha;

					SVF_P3F_C4B_T2F& out = triangleVertices[v];
					out.xyz = vertex.pos;
					out.st = vertex.uv;
					out.color.bcolor[0] = uint8(clamp_tpl(vertex.color.x, 0.0f, 1.0f) * 255.0f + 0.5f);
					out.color.bcolor[1] = uint8(clamp_tpl(vertex.color.y, 0.0f, 1.0f) * 255.0f + 0.5f);
					out.color.bcolor[2] = uint8(clamp_tpl(vertex.color.z, 0.0f, 1.0f) * 255.0f + 0.5f);
					out.color.bcolor[3] = uint8(alpha * 255.0f + 0.5f);
					SwapEndian(out.color.dcolor, eLittleEndian);

					// the tangent frame as the mesh has it: the overlay has to be shaded like its model
					triangleTangents[v] = SPipTangents(vertex.tangent, vertex.bitangent, int16(vertex.reflection < 0 ? -1 : 1));
				}

				if (alphaSum <= 0.004f)
					continue;

				for (int v = 0; v < 3; ++v)
				{
					vertices.push_back(triangleVertices[v]);
					tangents.push_back(triangleTangents[v]);
					meshBox.Add(triangleVertices[v].xyz);
				}
			}

			if (vertices.empty())
				continue;

			indices.resize(vertices.size());
			for (size_t i = 0; i < indices.size(); ++i)
				indices[i] = vtx_idx(i);

			_smart_ptr<IRenderMesh> pRenderMesh = pRenderer->CreateRenderMeshInitialized(
				&vertices[0], int(vertices.size()), EDefaultInputLayouts::P3F_C4B_T2F,
				&indices[0], int(indices.size()), prtTriangleList,
				"MeldDecal", GetName(), eRMT_Static, 1, 0, NULL, NULL, false, true, &tangents[0]);

			if (!pRenderMesh)
				continue;

			pRenderMesh->SetChunk(piece.pLayerMaterial, 0, int(vertices.size()), 0, int(indices.size()), 1.0f);
			pRenderMesh->SetBBox(meshBox.min, meshBox.max);

			SLayer layer;
			layer.pMaterial = piece.pLayerMaterial;
			layer.pRenderMesh = pRenderMesh;
			layer.sortOffset = int(sourceId);
			m_layers.push_back(layer);
		}
	}
}

void CMeldDecalRenderNode::Render(const SRendParams& rParam, const SRenderingPassInfo& passInfo)
{
	if (passInfo.IsShadowPass())
		return;

	if (passInfo.IsGeneralPass())
	{
		const uint32 frameId = passInfo.GetMainFrameID();

		if (m_incomplete && frameId >= m_retryFrameId)
			m_dirty = true;

		if (!m_dirty && HaveSourcesChanged())
			m_dirty = true;

		if (m_dirty)
		{
			BuildLayers();
			m_retryFrameId = frameId + 30;
		}
	}

	for (const SLayer& layer : m_layers)
	{
		CRenderObject* pObj = passInfo.GetIRenderView()->AllocateTemporaryRenderObject();
		if (!pObj)
			return;

		pObj->SetMatrix(Matrix34::CreateTranslationMat(m_origin));
		pObj->m_ObjFlags |= FOB_TRANS_TRANSLATE | FOB_DECAL | FOB_INSHADOW;
		pObj->m_ObjFlags |= FOB_ALLOW_TERRAIN_LAYER_BLEND | FOB_ALLOW_DECAL_BLEND;
		pObj->m_fDistance = rParam.fDistance;
		pObj->SetAmbientColor(rParam.AmbientColor);
		pObj->m_nSort = layer.sortOffset; // the copies of the models have to be drawn in their order

		layer.pRenderMesh->AddRenderElements(layer.pMaterial, pObj, passInfo, EFSLIST_GENERAL, 1);
	}
}
}
}
