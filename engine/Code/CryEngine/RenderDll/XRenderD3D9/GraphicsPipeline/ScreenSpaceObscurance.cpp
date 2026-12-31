// Copyright 2015-2021 Crytek GmbH / Crytek Group. All rights reserved.

#include "StdAfx.h"
#include "ScreenSpaceObscurance.h"

#include "D3DPostProcess.h"
#include "D3D_SVO.h"
#include "GraphicsPipeline/HeightMapAO.h"
#include "GraphicsPipeline/ShadowMap.h"
#include "GraphicsPipeline/TiledShading.h"

struct ObscuranceConstants
{
	Vec4 screenSize;
	Vec4 nearFarClipDist;
	Vec4 viewSpaceParams;
	Vec4 ssdoParams;
	Vec4 hmaoParams;
};

void CScreenSpaceObscuranceStage::Init()
{
	m_passObscurance.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_VS);
	m_passObscurance.AllocateTypedConstantBuffer<ObscuranceConstants>(eConstantBufferShaderSlot_PerPrimitive, EShaderStage_Pixel);
}

void CScreenSpaceObscuranceStage::Update()
{
	if (CRendererCVars::CV_r_ssdo)
	{
		// Only the original SSDO supports half resolution output
		const bool bLowResOutput = IsNativeOutput() && (CRendererCVars::CV_r_ssdoHalfRes == 3);

		CClearSurfacePass::Execute(m_graphicsPipelineResources.m_pTexSceneNormalsBent, Clr_Median);
		CClearSurfacePass::Execute(m_graphicsPipelineResources.m_pTexSceneSpecularTmp[bLowResOutput], Clr_Median);
	}
}

void CScreenSpaceObscuranceStage::Execute()
{
	PROFILE_LABEL_SCOPE("DIRECTIONAL_OCC");

	const EMethod method = GetMethod();
	const bool bNativeOutput = IsNativeOutput();
	const bool bLowResOutput = bNativeOutput && (CRendererCVars::CV_r_ssdoHalfRes == 3);
	CTexture* CRendererResources__s_ptexSceneSpecular = m_graphicsPipelineResources.m_pTexSceneSpecularTmp[bLowResOutput];

	CShader* pShader = CShaderMan::s_shDeferredShading;

	auto* heightMapAO = m_graphicsPipeline.GetStage<CHeightMapAOStage>();
	const bool bHMAOEnabled = (heightMapAO != nullptr) && (CRendererCVars::CV_r_HeightMapAO > 0);

	// Obscurance generation
	if (!bNativeOutput)
	{
		ExecuteOccluderMethods(method, CRendererResources__s_ptexSceneSpecular);
	}
	else
	{
		// The ray masks of CORTDO for the voxel GI, next to the picture of the original SSDO
		if (method == eMethod_SSDOMasks && CRendererCVars::CV_r_ssdoCTVoxelHandoff != 0)
			ExecuteOccluderMethods(eMethod_CORTDO, m_graphicsPipelineResources.m_pTexSceneSpecularTmp[0], true);

		uint64 rtMask = 0;
		rtMask |= CRendererCVars::CV_r_ssdoHalfRes ? g_HWSR_MaskBit[HWSR_SAMPLE0] : 0;
		rtMask |= bHMAOEnabled ? g_HWSR_MaskBit[HWSR_SAMPLE1] : 0;
		rtMask |= CRendererCVars::CV_r_DeferredShadingTiled == CTiledShadingStage::eDeferredMode_Disabled ? g_HWSR_MaskBit[HWSR_SAMPLE2] : 0;

		// Extreme magnification as happening with small FOVs will cause banding issues with half-res depth
		if (CRendererCVars::CV_r_ssdoHalfRes == 2 && RAD2DEG(RenderView()->GetCamera(CCamera::eEye_Left).GetFov()) < 30)
			rtMask &= ~g_HWSR_MaskBit[HWSR_SAMPLE0];

		static CCryNameTSCRC techSampling("SSDO_Sampling");

		m_passObscurance.SetPrimitiveFlags(CRenderPrimitive::eFlags_None);
		m_passObscurance.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
		m_passObscurance.SetTechnique(pShader, techSampling, rtMask);
		m_passObscurance.SetRenderTarget(0, CRendererResources__s_ptexSceneSpecular);
		m_passObscurance.SetState(GS_NODEPTHTEST);
		m_passObscurance.SetRequirePerViewConstantBuffer(true);
		m_passObscurance.SetFlags(CPrimitiveRenderPass::ePassFlags_VrProjectionPass);

		// These 'pairs' all used the same samplerstate!!
		m_passObscurance.SetTexture(0, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
		m_passObscurance.SetTexture(1, m_graphicsPipelineResources.m_pTexLinearDepth);
		m_passObscurance.SetTexture(5, m_graphicsPipelineResources.m_pTexLinearDepthScaled[bLowResOutput]);
		if (bHMAOEnabled)
		{
			m_passObscurance.SetTexture(11, heightMapAO->GetHeightMapAOScreenDepthTex());
			m_passObscurance.SetTexture(12, heightMapAO->GetHeightMapAOTex());
		}
		m_passObscurance.SetSampler(0, EDefaultSamplerStates::PointClamp);

		m_passObscurance.SetTexture(3, CRendererResources::s_ptexAOVOJitter);
		m_passObscurance.SetSampler(1, EDefaultSamplerStates::PointWrap);

		{
			SRenderViewInfo viewInfo[CCamera::eEye_eCount];
			size_t viewInfoCount = m_graphicsPipeline.GenerateViewInfo(viewInfo);

			Vec4 viewSpaceParams[CCamera::eEye_eCount];
			for (uint32 i = 0; i < viewInfoCount; i++)
			{
				Matrix44 projMat = viewInfo[i].projMatrix;
				float stereoShift = projMat.m20 * 2.0f;
				viewSpaceParams[i] = Vec4(2.0f / projMat.m00, 2.0f / projMat.m11, (-1.0f + stereoShift) / projMat.m00, -1.0f / projMat.m11);
			}

			auto constants = m_passObscurance.BeginTypedConstantUpdate<ObscuranceConstants>(eConstantBufferShaderSlot_PerPrimitive, EShaderStage_Pixel);

			constants->screenSize = Vec4((float)m_graphicsPipelineResources.m_pTexLinearDepth->GetWidth(), (float)m_graphicsPipelineResources.m_pTexLinearDepth->GetHeight(), 1.0f / (float)CRendererResources__s_ptexSceneSpecular->GetWidth(), 1.0f / (float)CRendererResources__s_ptexSceneSpecular->GetHeight());
			constants->nearFarClipDist = Vec4(viewInfo[0].nearClipPlane, viewInfo[0].farClipPlane, 0, 0);

			float radius = CRenderer::CV_r_ssdoRadius / viewInfo[0].farClipPlane;
#if defined(FEATURE_SVO_GI)
			if (CSvoRenderer::GetInstance()->IsActive())
				radius *= CSvoRenderer::GetInstance()->GetSsaoAmount();
#endif
			constants->ssdoParams = Vec4(radius * 0.5f * viewInfo[0].projMatrix.m00, radius * 0.5f * viewInfo[0].projMatrix.m11,
			                             CRenderer::CV_r_ssdoRadiusMin, CRenderer::CV_r_ssdoRadiusMax);

			constants->viewSpaceParams = viewSpaceParams[0];

			if (bHMAOEnabled)
			{
				assert(heightMapAO->GetHeightMapAOTex() && heightMapAO->GetHeightMapAOScreenDepthTex());
				assert(heightMapAO->GetHeightMapAOTex()->GetWidth() == heightMapAO->GetHeightMapAOScreenDepthTex()->GetWidth() && heightMapAO->GetHeightMapAOTex()->GetHeight() == heightMapAO->GetHeightMapAOScreenDepthTex()->GetHeight());
				const float resolutionFactor = (float)heightMapAO->GetHeightMapAOTex()->GetWidth() / (float)CRendererResources__s_ptexSceneSpecular->GetWidth();
				constants->hmaoParams = Vec4(1.0f / (float)heightMapAO->GetHeightMapAOTex()->GetWidth(), 1.0f / (float)heightMapAO->GetHeightMapAOTex()->GetHeight(), resolutionFactor, 0);
			}
			else
			{
				constants->hmaoParams = Vec4(0, 0, 0, 0);
			}

			if (viewInfoCount > 1)
			{
				constants.BeginStereoOverride(true);
				constants->viewSpaceParams = viewSpaceParams[1];
			}

			m_passObscurance.EndTypedConstantUpdate(constants);
		}

		m_passObscurance.Execute();
	}

	// Filtering pass
	if (!bNativeOutput)
	{
		// The occluder based methods filter their own output
	}
	else if (CRenderer::CV_r_ssdo != 99)
	{
		const int32 sizeX = m_graphicsPipelineResources.m_pTexLinearDepth->GetWidth();
		const int32 sizeY = m_graphicsPipelineResources.m_pTexLinearDepth->GetHeight();
		const int32 srcSizeX = CRendererResources__s_ptexSceneSpecular->GetWidth();
		const int32 srcSizeY = CRendererResources__s_ptexSceneSpecular->GetHeight();

		if (m_passFilter.IsDirty(bLowResOutput))
		{
			static CCryNameTSCRC techFilter("SSDO_Filter");
			m_passFilter.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passFilter.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passFilter.SetTechnique(pShader, techFilter, 0);
			m_passFilter.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexSceneNormalsBent);
			m_passFilter.SetState(GS_NODEPTHTEST);
			m_passFilter.SetTexture(0, CRendererResources__s_ptexSceneSpecular);
			m_passFilter.SetTexture(1, m_graphicsPipelineResources.m_pTexLinearDepth);
			m_passFilter.SetSampler(0, EDefaultSamplerStates::LinearClamp);
			m_passFilter.SetSampler(1, EDefaultSamplerStates::PointClamp);
		}

		static CCryNameR sourceTexSizeName("SSDO_SourceTexSize");
		static CCryNameR blurOffsetName("SSDO_BlurOffset");
		static CCryNameR blurKernelName("SSDO_BlurKernel");

		m_passFilter.BeginConstantUpdate();

		Vec4 v = Vec4((float)srcSizeX, (float)srcSizeY, 0, 0);
		m_passFilter.SetConstant(sourceTexSizeName, v, eHWSC_Pixel);
		v = Vec4(0.5f / (float)sizeX, 0.5f / (float)sizeY, 1.0f / (float)srcSizeX, 1.0f / (float)srcSizeY);
		m_passFilter.SetConstant(blurOffsetName, v, eHWSC_Pixel);
		v = Vec4(2.0f / srcSizeX, 0, 2.0f / srcSizeY, 10.0f);  // w: weight coef
		m_passFilter.SetConstant(blurKernelName, v, eHWSC_Pixel);

		m_passFilter.Execute();
	}
	else  // For debugging
	{
		PostProcessUtils().StretchRect(CRendererResources__s_ptexSceneSpecular, m_graphicsPipelineResources.m_pTexSceneNormalsBent);
	}

	if (IsColorBleeding())
	{
		// Generate low frequency scene albedo for color bleeding (convolution not gamma correct but acceptable)
		m_passAlbedoDownsample0.Execute(m_graphicsPipelineResources.m_pTexSceneDiffuse, m_graphicsPipelineResources.m_pTexDisplayTargetScaled[0]);
		m_passAlbedoDownsample1.Execute(m_graphicsPipelineResources.m_pTexDisplayTargetScaled[0], m_graphicsPipelineResources.m_pTexDisplayTargetScaled[1]);
		m_passAlbedoDownsample2.Execute(m_graphicsPipelineResources.m_pTexDisplayTargetScaled[1], m_graphicsPipelineResources.m_pTexAOColorBleed);
		m_passAlbedoBlur.Execute(m_graphicsPipelineResources.m_pTexAOColorBleed, m_graphicsPipelineResources.m_pTexDisplayTargetScaled[2], 1.0f, 4.0f);
	}
}

//////////////////////////////////////////////////////////////////////////
// Occluder based methods: CORTAO, CORTDO and the ray marched reference
// CORTAO is based on the CORTAO reference implementation by Daniel Isheden (MIT License, https://github.com/theagentd/CORTAO)
//////////////////////////////////////////////////////////////////////////

namespace
{
struct SOccluderLUTDesc
{
	int         rayCount;      // Has to match the ray count the sampling shader was compiled for
	int         directionRes;
	int         radiusRes;
	ETEX_Format format;        // 16 ray bits per channel
	const char* szName;
};

const SOccluderLUTDesc s_occluderLUTs[] =
{
	{ 16, 24, 16, eTF_R16,          "$SsdoOccluderLUT16" },
	{ 32, 24, 16, eTF_R16G16,       "$SsdoOccluderLUT32" },
	{ 64, 32, 24, eTF_R16G16B16A16, "$SsdoOccluderLUT64" },
};

// For every occluder direction (sphere mapped, tangent space) and occluder radius, precompute the mask of rays blocked by it.
// Ray i is stored in bit (i % 16) of channel (i / 16).
void GenerateOccluderLUT(const SOccluderLUTDesc& desc, std::vector<uint16>& lut)
{
	const int rayCount = desc.rayCount;
	const int channels = rayCount / 16;
	const float goldenAngle = gf_PI * (3.0f - sqrtf(5.0f));
	const float maxOccluderRadius = sqrtf(2.0f);

	std::vector<Vec3> rayDirections(rayCount);
	for (int i = 0; i < rayCount; ++i)
	{
		const float angle = i * goldenAngle;
		const float radius = sqrtf((i + 0.5f) / rayCount);
		const float x = cosf(angle) * radius;
		const float y = sinf(angle) * radius;
		rayDirections[i] = Vec3(x, y, sqrtf(max(1.0f - x * x - y * y, 0.0f)));
	}

	const int sliceSize = desc.directionRes * desc.directionRes;
	lut.assign(sliceSize * desc.radiusRes * channels, 0);

	std::vector<int> closestTexel(rayCount);
	std::vector<float> closestCosAngle(rayCount);

	for (int z = 0; z < desc.radiusRes; ++z)
	{
		const float occluderRadius = maxOccluderRadius * (z + 0.5f) / desc.radiusRes;
		const float occluderCosAngle = 1.0f - occluderRadius * occluderRadius * 0.5f;

		uint16* pSlice = &lut[z * sliceSize * channels];

		std::fill(closestTexel.begin(), closestTexel.end(), -1);
		std::fill(closestCosAngle.begin(), closestCosAngle.end(), -1.0f);

		for (int y = 0; y < desc.directionRes; ++y)
		{
			for (int x = 0; x < desc.directionRes; ++x)
			{
				// Decode sphere map
				const float ex = (x + 0.5f) / desc.directionRes * 2.0f - 1.0f;
				const float ey = (y + 0.5f) / desc.directionRes * 2.0f - 1.0f;
				const float ez = max(1.0f - ex * ex - ey * ey, 0.0f);
				const float scale = 2.0f * sqrtf(ez);
				const Vec3 occluderDirection(ex * scale, ey * scale, ez * 2.0f - 1.0f);

				if (occluderDirection.z == -1.0f)
					continue;

				const int texel = y * desc.directionRes + x;
				uint16* pTexel = pSlice + texel * channels;

				for (int i = 0; i < rayCount; ++i)
				{
					const float cosAngle = occluderDirection.Dot(rayDirections[i]);
					if (cosAngle > closestCosAngle[i])
					{
						closestCosAngle[i] = cosAngle;
						closestTexel[i] = texel;
					}
					if (cosAngle > occluderCosAngle)
						pTexel[i >> 4] |= uint16(1 << (i & 15));
				}
			}
		}

		// Small occluders can fall between all rays, make sure every ray is blocked by the texel closest to it
		for (int i = 0; i < rayCount; ++i)
		{
			if (closestTexel[i] >= 0)
				pSlice[closestTexel[i] * channels + (i >> 4)] |= uint16(1 << (i & 15));
		}
	}
}
}

bool CScreenSpaceObscuranceStage::PrepareOccluderResources(int width, int height, int rayCountIndex)
{
	_smart_ptr<CTexture>& pOccluderLUT = m_pTexOccluderLUT[rayCountIndex];
	if (!pOccluderLUT)
	{
		const SOccluderLUTDesc& desc = s_occluderLUTs[rayCountIndex];

		std::vector<uint16> lut;
		GenerateOccluderLUT(desc, lut);

		pOccluderLUT = CTexture::GetOrCreate3DTexture(desc.szName, desc.directionRes, desc.directionRes, desc.radiusRes, 1,
		                                              FT_DONT_STREAM | FT_NOMIPS, reinterpret_cast<const byte*>(lut.data()), desc.format);
	}

	if (!m_pTexPackedData)
	{
		// TODO: Vulkan lacks individual subresource states, which the mip chain passes rely on (see CMipmapGenPass)
#if CRY_RENDERER_VULKAN
		const uint32 flags = FT_DONT_STREAM | FT_NOMIPS;
#else
		const uint32 flags = FT_DONT_STREAM | FT_FORCE_MIPS;
#endif
		const std::string texName = "$SsdoPackedData" + m_graphicsPipeline.GetUniqueIdentifierName();
		m_pTexPackedData = CTexture::GetOrCreateRenderTarget(texName.c_str(), width, height, Clr_Empty, eTT_2D, flags, eTF_Unknown);
	}

	if (m_pTexPackedData->Invalidate(width, height, eTF_R32F) || !CTexture::IsTextureExist(m_pTexPackedData))
		m_pTexPackedData->CreateRenderTarget(eTF_R32F, Clr_Empty);

	return CTexture::IsTextureExist(m_pTexPackedData) && CTexture::IsTextureExist(pOccluderLUT);
}

bool CScreenSpaceObscuranceStage::GetRayMasks(SRayMasks& masks) const
{
	if (m_rayMasksFrameID != gRenDev->GetRenderFrameID() || !CTexture::IsTextureExist(m_rayMasks.pTexture))
		return false;

	masks = m_rayMasks;
	return true;
}

bool CScreenSpaceObscuranceStage::PrepareReferenceResources(int width, int height)
{
	for (int i = 0; i < 2; ++i)
	{
		if (!m_pTexRefAccum[i])
		{
			const std::string texName = (i == 0 ? "$SsdoRefAccum0" : "$SsdoRefAccum1") + m_graphicsPipeline.GetUniqueIdentifierName();
			m_pTexRefAccum[i] = CTexture::GetOrCreateRenderTarget(texName.c_str(), width, height, Clr_Empty, eTT_2D, FT_DONT_STREAM | FT_NOMIPS, eTF_Unknown);
		}

		if (m_pTexRefAccum[i]->Invalidate(width, height, eTF_R32G32B32A32F) || !CTexture::IsTextureExist(m_pTexRefAccum[i]))
		{
			m_pTexRefAccum[i]->CreateRenderTarget(eTF_R32G32B32A32F, Clr_Empty);
			m_refFrameCount = 0;
		}
	}

	return CTexture::IsTextureExist(m_pTexRefAccum[0]) && CTexture::IsTextureExist(m_pTexRefAccum[1]);
}

bool CScreenSpaceObscuranceStage::PrepareTemporalResources(int width, int height)
{
	struct STarget
	{
		_smart_ptr<CTexture>* ppTex;
		const char*           szName;
		ETEX_Format           format;
	};
	const STarget targets[] =
	{
		{ &m_pTexTemporalCurrent,    "$SsdoTemporalCurrent",  eTF_R8G8B8A8     },
		{ &m_pTexTemporalHistory[0], "$SsdoTemporalHistory0", eTF_R16G16B16A16 },
		{ &m_pTexTemporalHistory[1], "$SsdoTemporalHistory1", eTF_R16G16B16A16 },
	};

	bool bReady = true;
	for (const STarget& target : targets)
	{
		_smart_ptr<CTexture>& pTex = *target.ppTex;
		if (!pTex)
		{
			const std::string texName = target.szName + m_graphicsPipeline.GetUniqueIdentifierName();
			pTex = CTexture::GetOrCreateRenderTarget(texName.c_str(), width, height, Clr_Empty, eTT_2D, FT_DONT_STREAM | FT_NOMIPS, eTF_Unknown);
		}

		if (pTex->Invalidate(width, height, target.format) || !CTexture::IsTextureExist(pTex))
		{
			pTex->CreateRenderTarget(target.format, Clr_Empty);
			m_temporalLastFrameID = -100;  // The history is gone
		}

		bReady &= CTexture::IsTextureExist(pTex);
	}

	return bReady;
}

int CScreenSpaceObscuranceStage::ExecuteWideDepthPack(const SRenderViewInfo& viewInfo, const Vec4& prepassParams, Vec4 layerParams[kMaxWideLayers], CTexture* pLayerTex[kMaxWideLayers])
{
	if (CRendererCVars::CV_r_ssdoCTWideDepth <= 0)
		return 0;

	const ShadowMapFrustum* pFrustums[kMaxWideLayers] = {};
	for (const auto& pFrustumToRender : RenderView()->GetShadowFrustumsByType(CRenderView::eShadowFrustumRenderType_WideDepth))
	{
		const ShadowMapFrustum* pFrustum = pFrustumToRender->pFrustum;

		// Without a pass of its own the frustum is left with the empty far plane texture
		if (pFrustum && pFrustum->nWideDepthLayer < kMaxWideLayers && pFrustum->pDepthTex &&
		    pFrustum->pDepthTex != CRendererResources::s_ptexFarPlane && CTexture::IsTextureExist(pFrustum->pDepthTex))
		{
			pFrustums[pFrustum->nWideDepthLayer] = pFrustum;
		}
	}

	static CCryNameR screenSizeName("CORTAO_ScreenSize");
	static CCryNameR prepassParamsName("CORTAO_PrepassParams");
	static CCryNameR unprojectParamsName("CORTAO_UnprojectParams");
	static CCryNameR wideParamsName("CORTAO_WideParams");

	// The far layer adds to the near one, it is never used alone
	int numLayers = 0;
	for (; numLayers < kMaxWideLayers && pFrustums[numLayers]; ++numLayers)
	{
		const ShadowMapFrustum& frustum = *pFrustums[numLayers];
		CTexture* pDepthTex = frustum.pDepthTex;
		const int size = pDepthTex->GetWidth();

		_smart_ptr<CTexture>& pPackedTex = m_pTexWidePacked[numLayers];
		if (!pPackedTex)
		{
			const std::string texName = "$SsdoWidePacked" + std::to_string(numLayers) + m_graphicsPipeline.GetUniqueIdentifierName();
			pPackedTex = CTexture::GetOrCreateRenderTarget(texName.c_str(), size, size, Clr_Empty, eTT_2D, FT_DONT_STREAM | FT_NOMIPS, eTF_Unknown);
		}
		if (pPackedTex->Invalidate(size, size, eTF_R32F) || !CTexture::IsTextureExist(pPackedTex))
			pPackedTex->CreateRenderTarget(eTF_R32F, Clr_Empty);
		if (!CTexture::IsTextureExist(pPackedTex))
			break;

		CFullscreenPass& pass = m_passWidePack[numLayers];
		if (pass.IsDirty(pDepthTex->GetTextureID(), pPackedTex->GetTextureID(), size))
		{
			static CCryNameTSCRC techWidePrepass("CORTAO_WidePrepass");

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(CShaderMan::s_shDeferredShading, techWidePrepass, 0);
			pass.SetRenderTarget(0, pPackedTex);
			pass.SetState(GS_NODEPTHTEST);
			pass.SetTexture(1, pDepthTex);
		}

		// The layer shares the view space of the camera, only the field of view differs
		const Matrix44A proj = CShadowMapStage::GetWideDepthProjection(viewInfo, frustum);
		const float invProjX = 1.0f / proj.m00;
		const float invProjY = 1.0f / proj.m11;

		pass.BeginConstantUpdate();
		pass.SetConstant(screenSizeName, Vec4(float(size), float(size), 1.0f / float(size), 1.0f / float(size)), eHWSC_Pixel);
		pass.SetConstant(prepassParamsName, prepassParams, eHWSC_Pixel);
		pass.SetConstant(unprojectParamsName, Vec4(2.0f * invProjX, -2.0f * invProjY, -invProjX, invProjY), eHWSC_Pixel);
		// Depth of the projection d to view depth: near * far / (far - d * (far - near))
		pass.SetConstant(wideParamsName, Vec4(frustum.fNearDist * frustum.fFarDist, frustum.fFarDist, frustum.fFarDist - frustum.fNearDist, 0.0f), eHWSC_Pixel);
		pass.Execute();

		layerParams[numLayers] = Vec4(0.5f * proj.m00, -0.5f * proj.m11, frustum.fFarDist, float(size));
		pLayerTex[numLayers] = pPackedTex;
	}

	return numLayers;
}

void CScreenSpaceObscuranceStage::ExecuteOccluderMethods(EMethod method, CTexture* pTempTex, bool bMasksOnly)
{
	PROFILE_LABEL_SCOPE("SSDO_OCCLUDERS");

	CShader* pShader = CShaderMan::s_shDeferredShading;
	CTexture* pLinearDepthTex = m_graphicsPipelineResources.m_pTexLinearDepth;
	CTexture* pTargetTex = m_graphicsPipelineResources.m_pTexSceneNormalsBent;

	const int width = pLinearDepthTex->GetWidth();
	const int height = pLinearDepthTex->GetHeight();

	// Only CORTDO supports more than 16 rays
	int rayCountIndex = 0;
	if (method == eMethod_CORTDO)
		rayCountIndex = CRendererCVars::CV_r_ssdoCTRays >= 64 ? 2 : (CRendererCVars::CV_r_ssdoCTRays >= 32 ? 1 : 0);

	if (!PrepareOccluderResources(width, height, rayCountIndex))
		return;

	auto* heightMapAO = m_graphicsPipeline.GetStage<CHeightMapAOStage>();
	const bool bHMAOEnabled = (heightMapAO != nullptr) && (CRendererCVars::CV_r_HeightMapAO > 0);

	SRenderViewInfo viewInfo[CCamera::eEye_eCount];
	m_graphicsPipeline.GenerateViewInfo(viewInfo);

	// The own accumulation also runs next to the temporal anti aliasing of the engine (SMAA 2TX, TSAA), which then
	// works on its result.
	const bool bTemporal = !bMasksOnly && (method != eMethod_Reference) && (CRendererCVars::CV_r_ssdoCTTemporal != 0) && PrepareTemporalResources(width, height);

	// The masks alone go to the voxel GI, which accumulates over frames itself: its rays change every frame
	const bool bAnimated = bTemporal || bMasksOnly;

	// The sampling pattern is only animated for the own accumulation. The temporal anti aliasing of the engine alone
	// doesn't resolve it: with a resting camera an animated pattern left a flicker behind in all of its modes (measured),
	// while the fixed pattern is as steady as the native SSDO.
	const uint32 randomSeed = bAnimated ? m_temporalFrame * 2654435761u : 0x9E3779B9u;

	// Mips smaller than this don't contribute anything useful
	const int lastMip = clamp_tpl(int(logf(float(min(width, height)) / 32.0f) / logf(2.0f)), 0, min(int(m_pTexPackedData->GetNumMips()), kMaxPackedMips) - 1);

	const Vec4 screenSize(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	const Vec4 prepassParams(viewInfo[0].farClipPlane, float(randomSeed & 0xFFFF), float(randomSeed >> 16), 0.0f);

	static CCryNameR screenSizeName("CORTAO_ScreenSize");
	static CCryNameR prepassParamsName("CORTAO_PrepassParams");
	static CCryNameR mipParamsName("CORTAO_MipParams");
	static CCryNameR unprojectParamsName("CORTAO_UnprojectParams");
	static CCryNameR projectParamsName("CORTAO_ProjectParams");
	static CCryNameR radiusParamsName("CORTAO_RadiusParams");
	static CCryNameR occluderParamsName("CORTAO_OccluderParams");
	static CCryNameR patternParamsName("CORTAO_PatternParams");
	static CCryNameR hmaoParamsName("CORTAO_HMAOParams");
	static CCryNameR gtParamsName("CORTDO_Params");
	static CCryNameR wideParamsName("CORTAO_WideParams");
	static CCryNameR wideLayer0Name("CORTAO_WideLayer0");
	static CCryNameR wideLayer1Name("CORTAO_WideLayer1");

	// Pack linear depth and view space normals
	{
		if (m_passPack.IsDirty(m_pTexPackedData->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techPrepass("CORTAO_Prepass");

			auto rtv = SResourceView::RenderTargetView(DeviceFormats::ConvertFromTexFormat(m_pTexPackedData->GetDstFormat()), 0, -1, 0);

			m_passPack.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passPack.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passPack.SetTechnique(pShader, techPrepass, 0);
			m_passPack.SetRenderTarget(0, m_pTexPackedData, m_pTexPackedData->GetDevTexture()->GetOrCreateResourceViewHandle(rtv));
			m_passPack.SetState(GS_NODEPTHTEST);
			m_passPack.SetRequirePerViewConstantBuffer(true);
			m_passPack.SetTexture(0, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
			m_passPack.SetTexture(1, pLinearDepthTex);
		}

		m_passPack.BeginConstantUpdate();
		m_passPack.SetConstant(prepassParamsName, prepassParams, eHWSC_Pixel);
		m_passPack.Execute();
	}

	// Mip chain, improves the cache coherency of far away samples
	for (int mip = 1; mip <= lastMip; ++mip)
	{
		auto& pass = m_passPackMips[mip - 1];

		if (pass.IsDirty(m_pTexPackedData->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techPrepassMip("CORTAO_PrepassMip");

			auto rtv = SResourceView::RenderTargetView(DeviceFormats::ConvertFromTexFormat(m_pTexPackedData->GetDstFormat()), 0, -1, mip);
			auto srv = SResourceView::ShaderResourceView(DeviceFormats::ConvertFromTexFormat(m_pTexPackedData->GetDstFormat()), 0, -1, mip - 1, 1);

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(pShader, techPrepassMip, 0);
			pass.SetRenderTarget(0, m_pTexPackedData, m_pTexPackedData->GetDevTexture()->GetOrCreateResourceViewHandle(rtv));
			pass.SetState(GS_NODEPTHTEST);
			pass.SetTexture(2, m_pTexPackedData, m_pTexPackedData->GetDevTexture()->GetOrCreateResourceViewHandle(srv));
		}

		const int srcWidth = max(width >> (mip - 1), 1);
		const int srcHeight = max(height >> (mip - 1), 1);

		pass.BeginConstantUpdate();
		pass.SetConstant(prepassParamsName, prepassParams, eHWSC_Pixel);
		pass.SetConstant(mipParamsName, Vec4(float(srcWidth - 1), float(srcHeight - 1), float(mip), 0.0f), eHWSC_Pixel);
		pass.Execute();
	}

#if (CRY_RENDERER_DIRECT3D >= 120)
	if (lastMip > 0)
	{
		// Revert state of resource to one coherent resource-state after writing the mips
		CDeviceCommandListRef commandList = GetDeviceObjectFactory().GetCoreCommandList();
		CCryDX12Resource<ID3D11ResourceToImplement>* DX11res = reinterpret_cast<CCryDX12Resource<ID3D11ResourceToImplement>*>(m_pTexPackedData->GetDevTexture()->GetBaseTexture());
		NCryDX12::CResource& DX12res = DX11res->GetDX12Resource();
		NCryDX12::CCommandList* DX12cmd = commandList.GetDX12CommandList();

		DX12cmd->SetResourceState(DX12res, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
	}
#endif

	// View space: x right, y up, -z forward. Texture space: y down.
	const Matrix44& projMat = viewInfo[0].projMatrix;
	const float invProjX = 1.0f / projMat.m00;
	const float invProjY = 1.0f / projMat.m11;

	const Vec4 unprojectParams(2.0f * invProjX, -2.0f * invProjY, (projMat.m20 - 1.0f) * invProjX, (projMat.m21 + 1.0f) * invProjY);
	const Vec4 projectParams(0.5f * projMat.m00, -0.5f * projMat.m11, 0.5f * projMat.m20 - 0.5f, -0.5f * projMat.m21 - 0.5f);

	// More than half of the screen height only makes sense with r_ssdoCTWideDepth: without it most of the samples
	// of such a circle leave the screen. The near layer of the wide depth grows with this limit, see
	// CLightEntity::UpdateGSMLightSourceWideDepthFrustum.
	const float maxScreenRadius = clamp_tpl(CRendererCVars::CV_r_ssdoCTMaxScreenRadius, 0.01f, 2.0f);
	const float maxApparentRadius = invProjY * maxScreenRadius * 2.0f;
	const float mipBias = -4.0f;

	const Vec4 radiusParams(
		max(CRendererCVars::CV_r_ssdoCTRadius, 0.01f),
		maxApparentRadius / sqrtf(maxApparentRadius * maxApparentRadius + 1.0f),
		invProjX / float(width) * sqrtf(2.0f),
		logf(projMat.m11 * float(height) * 0.5f) / logf(2.0f) + mipBias);

	if (method == eMethod_Reference)
	{
		ExecuteReference(screenSize, unprojectParams, projectParams, radiusParams, viewInfo[0].farClipPlane, viewInfo[0].cameraProjMatrix);
		return;
	}

	// Depth around the screen for the samples that leave it. Without any layer the textures still have to be bound.
	Vec4 wideLayerParams[kMaxWideLayers] = { Vec4(ZERO), Vec4(ZERO) };
	CTexture* pWideLayerTex[kMaxWideLayers] = { CRendererResources::s_ptexBlack, CRendererResources::s_ptexBlack };
	const int numWideLayers = ExecuteWideDepthPack(viewInfo[0], prepassParams, wideLayerParams, pWideLayerTex);

	// For the debug view of the layers
	m_wideDebugUnprojectParams = unprojectParams;
	m_wideDebugLayerParams[0] = wideLayerParams[0];
	m_wideDebugLayerParams[1] = wideLayerParams[1];

	// 16x16 interleaved pattern with two filter passes, or 4x4 with a single pass.
	// Measured without temporal AA, the 16 strata of the 4x4 pattern leave about 2.5 times the noise of the 16x16 pattern
	// behind, for the analytic occluders of CORTDO as much as for the ray counting of CORTAO.
	// With the temporal accumulation the 4x4 pattern is enough per frame: its 16 strata are extended to the full 256
	// by stepping through the second level over 16 frames, which needs a much smaller spatial filter.
	const bool bLargePattern = CRendererCVars::CV_r_ssdoCTPattern == 0 ? !bAnimated : (CRendererCVars::CV_r_ssdoCTPattern >= 2);
	const int numFilterPasses = bLargePattern ? 2 : 1;

	// Bit reversed order, so that any run of 2, 4 or 8 frames is spread evenly as well
	static const float s_coarseStrata[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
	const float coarseStratum = bAnimated ? s_coarseStrata[m_temporalFrame & 15] : 8.0f;

	// The last filter pass has to end up in pTargetTex, or in the input of the temporal pass
	CTexture* pFilteredTex = bTemporal ? m_pTexTemporalCurrent.get() : pTargetTex;
	CTexture* pSamplingTex = (numFilterPasses == 2) ? pTargetTex : pTempTex;

	// Occluder sampling
	{
		const bool bGT = method == eMethod_CORTDO;
		CFullscreenPass& pass = bMasksOnly ? m_passMasksSampling : (bGT ? m_passGTSampling : m_passCortaoSampling);

		// Ray masks for the voxel GI (r_ssdoCTVoxelHandoff): the masks of 32 rays fit into two 16 bit channels each
		bool bWriteMasks = bGT && (CRendererCVars::CV_r_ssdoCTVoxelHandoff != 0) && (rayCountIndex == 1);
		if (bWriteMasks)
		{
			if (!m_pTexRayMasks)
			{
				const std::string texName = "$SsdoRayMasks" + m_graphicsPipeline.GetUniqueIdentifierName();
				m_pTexRayMasks = CTexture::GetOrCreateRenderTarget(texName.c_str(), width, height, Clr_Empty, eTT_2D, FT_DONT_STREAM | FT_NOMIPS, eTF_Unknown);
			}
			if (m_pTexRayMasks->Invalidate(width, height, eTF_R16G16B16A16) || !CTexture::IsTextureExist(m_pTexRayMasks))
				m_pTexRayMasks->CreateRenderTarget(eTF_R16G16B16A16, Clr_Empty);

			bWriteMasks = CTexture::IsTextureExist(m_pTexRayMasks);
		}
		CTexture* pMasksTex = bWriteMasks ? m_pTexRayMasks.get() : nullptr;

		// Nothing to draw without the target of the masks
		if (bMasksOnly && !bWriteMasks)
			return;

		// Samples per pixel: 8, 12, 16, 24, 32
		const int quality = clamp_tpl(CRendererCVars::CV_r_ssdoCTQuality, 0, 4);

		uint64 rtMask = 0;
		rtMask |= (quality & 1) ? g_HWSR_MaskBit[HWSR_SAMPLE0] : 0;
		rtMask |= (quality & 2) ? g_HWSR_MaskBit[HWSR_SAMPLE1] : 0;
		rtMask |= (quality & 4) ? g_HWSR_MaskBit[HWSR_SAMPLE3] : 0;
		rtMask |= (bHMAOEnabled && !bMasksOnly) ? g_HWSR_MaskBit[HWSR_SAMPLE2] : 0;
		rtMask |= (rayCountIndex & 1) ? g_HWSR_MaskBit[HWSR_SAMPLE4] : 0;
		rtMask |= (rayCountIndex & 2) ? g_HWSR_MaskBit[HWSR_SAMPLE5] : 0;

		// The height map AO stage only provides its textures once the level has a height map AO frustum, and switches
		// them with r_HeightMapAO. Until then it hands out a white texture, so the pass has to follow those changes.
		CTexture* pHMAODepthTex = bHMAOEnabled ? heightMapAO->GetHeightMapAOScreenDepthTex() : nullptr;
		CTexture* pHMAOTex = bHMAOEnabled ? heightMapAO->GetHeightMapAOTex() : nullptr;
		const int hmaoDepthTexID = pHMAODepthTex ? pHMAODepthTex->GetTextureID() : -1;
		const int hmaoTexID = pHMAOTex ? pHMAOTex->GetTextureID() : -1;

		// One value for both wide depth layers, the pass only takes so many
		const int wideTexIDs = pWideLayerTex[0]->GetTextureID() * 65536 + pWideLayerTex[1]->GetTextureID();

		if (pass.IsDirty(rtMask, m_pTexPackedData->GetTextureID(), pSamplingTex->GetTextureID(), width, height, hmaoDepthTexID, hmaoTexID, pMasksTex ? pMasksTex->GetTextureID() : -1, wideTexIDs))
		{
			static CCryNameTSCRC techCortaoSampling("CORTAO_Sampling");
			static CCryNameTSCRC techGTSampling("CORTDO_Sampling");
			static CCryNameTSCRC techMasks("CORTDO_Masks");

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(pShader, bMasksOnly ? techMasks : (bGT ? techGTSampling : techCortaoSampling), rtMask);
			pass.SetRenderTarget(0, bMasksOnly ? pMasksTex : pSamplingTex);
			pass.SetRenderTarget(1, bMasksOnly ? nullptr : pMasksTex);
			pass.SetState(GS_NODEPTHTEST);
			pass.SetRequirePerViewConstantBuffer(true);

			pass.SetTexture(0, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
			pass.SetTexture(2, m_pTexPackedData);
			pass.SetTexture(3, m_pTexOccluderLUT[rayCountIndex]);
			// Always set, also without height map AO: the pass keeps what was bound before, and the textures of the
			// height map AO stage stop being valid when r_HeightMapAO is switched off, which then keeps the whole pass
			// from being drawn.
			pass.SetTexture(1, pLinearDepthTex);
			pass.SetTexture(5, pWideLayerTex[0]);
			pass.SetTexture(6, pWideLayerTex[1]);
			pass.SetTexture(11, bHMAOEnabled ? pHMAODepthTex : CRendererResources::s_ptexWhite);
			pass.SetTexture(12, bHMAOEnabled ? pHMAOTex : CRendererResources::s_ptexWhite);
			pass.SetSampler(0, EDefaultSamplerStates::PointClamp);
			pass.SetSampler(1, EDefaultSamplerStates::PointBorder_Black);
		}

		const float maxSlopeCompensation = 4.0f;
		const float backfaceThreshold = 0.5f;
		const Vec4 occluderParams(1.0f / maxSlopeCompensation, backfaceThreshold, clamp_tpl(CRendererCVars::CV_r_ssdoCTBackfaceBoost, 0.0f, 1.0f), float(lastMip));

		pass.BeginConstantUpdate();
		pass.SetConstant(screenSizeName, screenSize, eHWSC_Pixel);
		pass.SetConstant(prepassParamsName, prepassParams, eHWSC_Pixel);
		pass.SetConstant(unprojectParamsName, unprojectParams, eHWSC_Pixel);
		pass.SetConstant(projectParamsName, projectParams, eHWSC_Pixel);
		pass.SetConstant(radiusParamsName, radiusParams, eHWSC_Pixel);
		pass.SetConstant(occluderParamsName, occluderParams, eHWSC_Pixel);
		pass.SetConstant(patternParamsName, Vec4(bLargePattern ? 1.0f : 0.0f, coarseStratum, 0.0f, 0.0f), eHWSC_Pixel);
		pass.SetConstant(wideParamsName, Vec4(float(numWideLayers), 0.0f, 0.0f, 0.0f), eHWSC_Pixel);
		pass.SetConstant(wideLayer0Name, wideLayerParams[0], eHWSC_Pixel);
		pass.SetConstant(wideLayer1Name, wideLayerParams[1], eHWSC_Pixel);

		if (bGT && !bMasksOnly)
			pass.SetConstant(gtParamsName, Vec4(float(clamp_tpl(CRendererCVars::CV_r_ssdoCTOverlap, 0, 2)), bWriteMasks ? 1.0f : 0.0f, 0.0f, 0.0f), eHWSC_Pixel);

		if (bHMAOEnabled && !bMasksOnly)
		{
			const float resolutionFactor = (float)pHMAOTex->GetWidth() / (float)pSamplingTex->GetWidth();
			pass.SetConstant(hmaoParamsName, Vec4(1.0f / (float)pHMAOTex->GetWidth(), 1.0f / (float)pHMAOTex->GetHeight(), resolutionFactor, 0), eHWSC_Pixel);
		}

		pass.Execute();

		if (bWriteMasks)
		{
			m_rayMasks.pTexture = pMasksTex;
			m_rayMasks.patternParams = Vec4(bLargePattern ? 1.0f : 0.0f, coarseStratum, prepassParams.y, 32.0f);
			m_rayMasks.radiusParams = radiusParams;
			m_rayMasksFrameID = gRenDev->GetRenderFrameID();
		}
	}

	if (bMasksOnly)
	{
		++m_temporalFrame;
		return;
	}

	// Edge aware 4x4 box blur matching the interleaved sampling pattern.
	// The large pattern needs a pass with a tap spacing of 4 pixels in front of the dense one.
	static CCryNameR detailParamsName("CORTAO_DetailParams");
	// CORTAO stays the plain port of the reference, the normal detail term belongs to CORTDO only
	const float detailStrength = (method == eMethod_CORTDO) ? max(CRendererCVars::CV_r_ssdoCTDetail, 0.0f) : 0.0f;

	for (int i = 0; i < numFilterPasses; ++i)
	{
		auto& pass = m_passOccluderFilter[i];
		const bool bWidePass = (numFilterPasses == 2) && (i == 0);
		CTexture* pSrcTex = (i == 0) ? pSamplingTex : pTempTex;
		CTexture* pDstTex = (i == numFilterPasses - 1) ? pFilteredTex : pTempTex;

		if (pass.IsDirty(m_pTexPackedData->GetTextureID(), pSrcTex->GetTextureID(), pDstTex->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techFilter("CORTAO_Filter");

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(pShader, techFilter, 0);
			pass.SetRenderTarget(0, pDstTex);
			pass.SetState(GS_NODEPTHTEST);
			pass.SetRequirePerViewConstantBuffer(true);
			pass.SetTexture(0, pSrcTex);
			pass.SetTexture(1, pLinearDepthTex);
			pass.SetTexture(2, m_pTexPackedData);
			pass.SetTexture(7, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
		}

		static CCryNameR filterParamsName("CORTAO_FilterParams");

		// The occlusion of the normal map detail goes on top of whatever writes the final result,
		// after all filtering, which would blur it away
		const bool bFinalPass = !bTemporal && (i == numFilterPasses - 1);

		const float passSelector = bWidePass ? 3.0f : 1.0f;  // > 2 selects the wide pass in CORTAO_Filter_PS
		const float depthSensitivity = 512.0f;
		const float normalSensitivity = 16.0f / 32.0f;  // Normal differences are in units of the 5 bit packed components

		pass.BeginConstantUpdate();
		pass.SetConstant(filterParamsName, Vec4(passSelector, depthSensitivity, normalSensitivity, 0.0f), eHWSC_Pixel);
		pass.SetConstant(detailParamsName, Vec4(bFinalPass ? detailStrength : 0.0f, 0.0f, 0.0f, 0.0f), eHWSC_Pixel);
		pass.Execute();
	}

	// Temporal accumulation, following the temporal anti aliasing of the engine (PostAA_PS): the history is fetched
	// where the surface was in the previous frame, by the camera or by the velocity of a moving object, and clipped
	// against what the neighborhood of the current frame allows before it is blended in.
	if (bTemporal)
	{
		const int frameID = gRenDev->GetRenderFrameID();
		const bool bHistoryValid = (frameID - m_temporalLastFrameID) >= 0 && (frameID - m_temporalLastFrameID) <= 1;

		const int dstIndex = 1 - m_temporalIndex;
		CTexture* pHistoryTex = m_pTexTemporalHistory[m_temporalIndex];
		CTexture* pNewHistoryTex = m_pTexTemporalHistory[dstIndex];
		auto& pass = m_passTemporal[dstIndex];

		// The input of the last filter pass still carries the noise of the 4x4 pattern: its spread over a pattern
		// block is what the history may differ by
		CTexture* pVelocityTex = GetUtils().GetVelocityObjectRT(RenderView());

		if (pass.IsDirty(pFilteredTex->GetTextureID(), pHistoryTex->GetTextureID(), pNewHistoryTex->GetTextureID(), pTargetTex->GetTextureID(), pTempTex->GetTextureID(), pVelocityTex->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techTemporal("CORTAO_Temporal");

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(pShader, techTemporal, 0);
			pass.SetRenderTarget(0, pTargetTex);
			pass.SetRenderTarget(1, pNewHistoryTex);
			pass.SetState(GS_NODEPTHTEST);
			pass.SetRequirePerViewConstantBuffer(true);
			pass.SetTexture(0, pFilteredTex);
			pass.SetTexture(1, pLinearDepthTex);
			pass.SetTexture(5, pHistoryTex);
			pass.SetTexture(6, pTempTex);
			pass.SetTexture(8, pVelocityTex);
			pass.SetTexture(7, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
			pass.SetSampler(2, EDefaultSamplerStates::LinearClamp);
		}

		static CCryNameR temporalParamsName("CORTAO_TemporalParams");

		// Exponential average with the weight of a window of that many frames
		const float frames = float(clamp_tpl(CRendererCVars::CV_r_ssdoCTTemporalFrames, 1, 64));
		const float currentWeight = 2.0f / (frames + 1.0f);

		// Size of the box the history is clipped to, in standard deviations of the neighborhood (1 in PostAA_PS)
		const float clipDeviations = 1.0f;

		pass.BeginConstantUpdate();
		pass.SetConstant(screenSizeName, screenSize, eHWSC_Pixel);
		pass.SetConstant(temporalParamsName, Vec4(currentWeight, clipDeviations, bHistoryValid ? 1.0f : 0.0f, 0.0f), eHWSC_Pixel);
		pass.SetConstant(detailParamsName, Vec4(detailStrength, 0.0f, 0.0f, 0.0f), eHWSC_Pixel);
		pass.Execute();

		m_temporalIndex = dstIndex;
		m_temporalLastFrameID = frameID;
		++m_temporalFrame;
	}
}

// Brute force reference: cosine distributed rays marched through the depth buffer, averaged over many frames while the view is static.
// Only meaningful without temporal AA, as the projection jitter restarts the accumulation.
void CScreenSpaceObscuranceStage::ExecuteReference(const Vec4& screenSize, const Vec4& unprojectParams, const Vec4& projectParams, const Vec4& radiusParams, float farClipPlane, const Matrix44& viewProjMatrix)
{
	CShader* pShader = CShaderMan::s_shDeferredShading;
	CTexture* pTargetTex = m_graphicsPipelineResources.m_pTexSceneNormalsBent;

	const int width = int(screenSize.x);
	const int height = int(screenSize.y);

	if (!PrepareReferenceResources(width, height))
		return;

	// Restart the accumulation whenever something affecting the result changed
	const Vec4 settings(radiusParams.x, radiusParams.y, max(CRendererCVars::CV_r_ssdoRefThickness, 0.001f), 0.0f);
	if (memcmp(&viewProjMatrix, &m_refViewProjMatrix, sizeof(Matrix44)) != 0 || memcmp(&settings, &m_refSettings, sizeof(Vec4)) != 0)
	{
		m_refViewProjMatrix = viewProjMatrix;
		m_refSettings = settings;
		m_refFrameCount = 0;
	}

	static CCryNameR screenSizeName("CORTAO_ScreenSize");
	static CCryNameR prepassParamsName("CORTAO_PrepassParams");
	static CCryNameR unprojectParamsName("CORTAO_UnprojectParams");
	static CCryNameR projectParamsName("CORTAO_ProjectParams");
	static CCryNameR radiusParamsName("CORTAO_RadiusParams");
	static CCryNameR refParamsName("SSDORef_Params");

	const int maxFrames = max(CRendererCVars::CV_r_ssdoRefFrames, 1);
	if (m_refFrameCount < maxFrames)
	{
		const int dstIndex = 1 - m_refAccumIndex;
		CTexture* pSrcTex = m_pTexRefAccum[m_refAccumIndex];
		CTexture* pDstTex = m_pTexRefAccum[dstIndex];
		auto& pass = m_passRefSampling[dstIndex];

		if (pass.IsDirty(m_pTexPackedData->GetTextureID(), pSrcTex->GetTextureID(), pDstTex->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techRefSampling("SSDORef_Sampling");

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(pShader, techRefSampling, 0);
			pass.SetRenderTarget(0, pDstTex);
			pass.SetState(GS_NODEPTHTEST);
			pass.SetRequirePerViewConstantBuffer(true);
			pass.SetTexture(0, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
			pass.SetTexture(2, m_pTexPackedData);
			pass.SetTexture(4, pSrcTex);
			pass.SetSampler(1, EDefaultSamplerStates::PointBorder_Black);
		}

		// Every frame traces a different set of rays
		const uint32 frameSeed = uint32(m_refFrameCount + 1) * 2654435761u;
		const Vec4 prepassParams(farClipPlane, float(frameSeed & 0xFFFF), float(frameSeed >> 16), 0.0f);
		const float blendWeight = 1.0f / float(m_refFrameCount + 1);

		pass.BeginConstantUpdate();
		pass.SetConstant(screenSizeName, screenSize, eHWSC_Pixel);
		pass.SetConstant(prepassParamsName, prepassParams, eHWSC_Pixel);
		pass.SetConstant(unprojectParamsName, unprojectParams, eHWSC_Pixel);
		pass.SetConstant(projectParamsName, projectParams, eHWSC_Pixel);
		pass.SetConstant(radiusParamsName, radiusParams, eHWSC_Pixel);
		pass.SetConstant(refParamsName, Vec4(settings.z, blendWeight, 0.0f, 0.0f), eHWSC_Pixel);
		pass.Execute();

		m_refAccumIndex = dstIndex;
		++m_refFrameCount;
	}

	// Convert the running average to the encoding expected by tiled shading
	{
		auto& pass = m_passRefResolve[m_refAccumIndex];
		CTexture* pSrcTex = m_pTexRefAccum[m_refAccumIndex];

		if (pass.IsDirty(pSrcTex->GetTextureID(), pTargetTex->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techRefResolve("SSDORef_Resolve");

			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(pShader, techRefResolve, 0);
			pass.SetRenderTarget(0, pTargetTex);
			pass.SetState(GS_NODEPTHTEST);
			pass.SetTexture(4, pSrcTex);
		}

		pass.BeginConstantUpdate();
		pass.Execute();
	}
}

void CScreenSpaceObscuranceStage::ExecuteDebugView(CTexture* pOutputTex)
{
	CTexture* pSrcTex = m_graphicsPipelineResources.m_pTexSceneNormalsBent;
	if (!CTexture::IsTextureExist(pSrcTex) || !CTexture::IsTextureExist(pOutputTex))
		return;

	if (m_passDebugView.IsDirty(pSrcTex->GetTextureID(), pOutputTex->GetTextureID(), pOutputTex->GetWidth(), pOutputTex->GetHeight()))
	{
		static CCryNameTSCRC techDebugView("SSDO_DebugView");

		m_passDebugView.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
		m_passDebugView.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
		m_passDebugView.SetTechnique(CShaderMan::s_shDeferredShading, techDebugView, 0);
		m_passDebugView.SetRenderTarget(0, pOutputTex);
		m_passDebugView.SetState(GS_NODEPTHTEST);
		m_passDebugView.SetRequirePerViewConstantBuffer(true);
		m_passDebugView.SetTexture(0, m_graphicsPipelineResources.m_pTexSceneNormalsMap);
		m_passDebugView.SetTexture(1, m_graphicsPipelineResources.m_pTexLinearDepth);
		m_passDebugView.SetTexture(5, pSrcTex);
	}

	// r_ssdoDebug 10: what the voxel GI multiplies the ambient lighting with. The target can change at any time.
	{
		CTexture* pVoxelGITex = CRendererResources::s_ptexBlack;
#if defined(FEATURE_SVO_GI)
		if (CSvoRenderer::GetInstance() && CSvoRenderer::GetInstance()->IsActive() && CSvoRenderer::GetInstance()->GetDiffuseFinRT())
			pVoxelGITex = CSvoRenderer::GetInstance()->GetDiffuseFinRT();
#endif
		m_passDebugView.SetTexture(6, pVoxelGITex);
	}

	// r_ssdoDebug 12 and 13: the layers of r_ssdoCTWideDepth
	for (int layer = 0; layer < kMaxWideLayers; ++layer)
	{
		CTexture* pWideTex = CTexture::IsTextureExist(m_pTexWidePacked[layer]) ? m_pTexWidePacked[layer].get() : CRendererResources::s_ptexBlack;
		m_passDebugView.SetTexture(7 + layer, pWideTex);
	}

	static CCryNameR debugParamsName("SSDO_DebugParams");

	// x: mode, y: ambient amount, zw: source pixels per output pixel
	const Vec4 debugParams(
		float(CRendererCVars::CV_r_ssdoDebug),
		GetAmounts().y,
		float(pSrcTex->GetWidth()) / float(pOutputTex->GetWidth()),
		float(pSrcTex->GetHeight()) / float(pOutputTex->GetHeight()));

	static CCryNameR unprojectParamsName("CORTAO_UnprojectParams");
	static CCryNameR wideLayer0Name("CORTAO_WideLayer0");
	static CCryNameR wideLayer1Name("CORTAO_WideLayer1");

	m_passDebugView.BeginConstantUpdate();
	m_passDebugView.SetConstant(debugParamsName, debugParams, eHWSC_Pixel);
	m_passDebugView.SetConstant(unprojectParamsName, m_wideDebugUnprojectParams, eHWSC_Pixel);
	m_passDebugView.SetConstant(wideLayer0Name, m_wideDebugLayerParams[0], eHWSC_Pixel);
	m_passDebugView.SetConstant(wideLayer1Name, m_wideDebugLayerParams[1], eHWSC_Pixel);
	m_passDebugView.Execute();
}
