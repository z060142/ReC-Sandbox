// Copyright 2015-2021 Crytek GmbH / Crytek Group. All rights reserved.

#pragma once

#include "Common/GraphicsPipelineStage.h"
#include "Common/FullscreenPass.h"
#include "Common/UtilityPasses.h"

#include <array>

class CScreenSpaceObscuranceStage : public CGraphicsPipelineStage
{
public:
	static const EGraphicsPipelineStage StageID = eStage_ScreenSpaceObscurance;

	// r_ssdoMethod
	enum EMethod
	{
		eMethod_SSDO      = 0, // Original SSDO sampling and filter
		eMethod_CORTAO    = 1, // Circular occluder ray-traced AO, a port of its reference implementation
		eMethod_CORTDO    = 2, // Circular occluder ray-traced DO: analytic occluder caps of SSDO, the ray mask of CORTAO resolves their overlap
		eMethod_Reference = 3, // Brute force screen space ray marching, accumulated over frames (for measurements only)
		eMethod_SSDOMasks = 4, // The picture of the original SSDO; CORTDO only samples the ray masks for the voxel GI (r_ssdoCTVoxelHandoff)
	};

	CScreenSpaceObscuranceStage(CGraphicsPipeline& graphicsPipeline)
		: CGraphicsPipelineStage(graphicsPipeline)
		, m_passObscurance(&graphicsPipeline)
		, m_passFilter(&graphicsPipeline)
		, m_passAlbedoDownsample0(&graphicsPipeline)
		, m_passAlbedoDownsample1(&graphicsPipeline)
		, m_passAlbedoDownsample2(&graphicsPipeline)
		, m_passAlbedoBlur(&graphicsPipeline)
		, m_passPack(&graphicsPipeline)
		, m_passCortaoSampling(&graphicsPipeline)
		, m_passGTSampling(&graphicsPipeline)
		, m_passMasksSampling(&graphicsPipeline)
		, m_passDebugView(&graphicsPipeline)
	{
		for (auto& pass : m_passPackMips)
			pass.SetGraphicsPipeline(&graphicsPipeline);
		for (auto& pass : m_passOccluderFilter)
			pass.SetGraphicsPipeline(&graphicsPipeline);
		for (auto& pass : m_passRefSampling)
			pass.SetGraphicsPipeline(&graphicsPipeline);
		for (auto& pass : m_passRefResolve)
			pass.SetGraphicsPipeline(&graphicsPipeline);
		for (auto& pass : m_passTemporal)
			pass.SetGraphicsPipeline(&graphicsPipeline);
		for (auto& pass : m_passWidePack)
			pass.SetGraphicsPipeline(&graphicsPipeline);
	}

	bool    IsColorBleeding() const { return CRendererCVars::CV_r_ssdoColorBleeding != 0; }
	bool    IsObscuring() const     { return CRendererCVars::CV_r_ssdo != 0; }
	EMethod GetMethod() const       { return EMethod(clamp_tpl<int>(CRendererCVars::CV_r_ssdoMethod, eMethod_SSDO, eMethod_SSDOMasks)); }

	// The obscurance buffer comes from the original SSDO
	bool    IsNativeOutput() const  { const EMethod method = GetMethod(); return method == eMethod_SSDO || method == eMethod_SSDOMasks; }

	// Strength of the occlusion on direct light, probe irradiance and probe specular. The occluder methods have
	// their own for direct light and reflections, so that tuning them leaves the look of the native SSDO alone.
	Vec3 GetAmounts() const
	{
		if (IsNativeOutput())
			return Vec3(CRendererCVars::CV_r_ssdoAmountDirect, CRendererCVars::CV_r_ssdoAmountAmbient, CRendererCVars::CV_r_ssdoAmountReflection);
		return Vec3(CRendererCVars::CV_r_ssdoCTAmountDirect, CRendererCVars::CV_r_ssdoAmountAmbient, CRendererCVars::CV_r_ssdoCTAmountReflection);
	}

	bool IsStageActive(EShaderRenderingFlags flags) const final
	{
		return CRendererCVars::CV_r_ssdo && !CRendererCVars::CV_r_DeferredShadingDebugGBuffer;
	}

	// r_ssdoCTVoxelHandoff: per pixel ray masks of CORTDO for the diffuse rays of the voxel GI, see CORTDO_Sampling_PS.
	// The shader of the voxel GI has to rebuild the tangent space the rays of a pixel live in, which takes the same
	// pattern parameters the sampling pass was drawn with.
	struct SRayMasks
	{
		CTexture* pTexture = nullptr;  // rg: blocked rays, ba: rays the depth buffer can't tell about
		Vec4      patternParams;       // x: 1 for the 16x16 pattern, y: second level stratum of the 4x4 pattern, z: seed, w: ray count
		Vec4      radiusParams;        // x: world radius, y: max apparent radius coefficient
	};

	// Only valid in the frame the masks were written in, the stage has to run before the voxel GI for that
	bool GetRayMasks(SRayMasks& masks) const;

	// r_ssdoDebug: replaces the final image with the contents of the obscurance buffer
	bool IsDebugViewActive() const { return CRendererCVars::CV_r_ssdo && CRendererCVars::CV_r_ssdoDebug != 0; }

	void Init() final;
	void Update() final;
	void Execute();
	void ExecuteDebugView(CTexture* pOutputTex);

private:
	static const int kMaxPackedMips = 8;
	static const int kNumRayCounts = 3;  // 16, 32 and 64 rays
	static const int kMaxWideLayers = 2;

	bool PrepareOccluderResources(int width, int height, int rayCountIndex);

	// r_ssdoCTWideDepth: packs the depth layers around the screen the shadow map stage has drawn for this frame.
	// Returns the number of layers, with the constants the sampling takes for each and their packed textures.
	int ExecuteWideDepthPack(const SRenderViewInfo& viewInfo, const Vec4& prepassParams, Vec4 layerParams[kMaxWideLayers], CTexture* pLayerTex[kMaxWideLayers]);
	bool PrepareReferenceResources(int width, int height);
	bool PrepareTemporalResources(int width, int height);

	// bMasksOnly: only the ray masks for the voxel GI are drawn, with a sampling pattern that changes every frame.
	// The obscurance buffer is left alone.
	void ExecuteOccluderMethods(EMethod method, CTexture* pTempTex, bool bMasksOnly = false);
	void ExecuteReference(const Vec4& screenSize, const Vec4& unprojectParams, const Vec4& projectParams, const Vec4& radiusParams, float farClipPlane, const Matrix44& viewProjMatrix);

private:
	CFullscreenPass   m_passObscurance;
	CFullscreenPass   m_passFilter;
	CStretchRectPass  m_passAlbedoDownsample0;
	CStretchRectPass  m_passAlbedoDownsample1;
	CStretchRectPass  m_passAlbedoDownsample2;
	CGaussianBlurPass m_passAlbedoBlur;

	// Shared by CORTAO, CORTDO and the reference
	CFullscreenPass                                  m_passPack;
	std::array<CFullscreenPass, kMaxPackedMips - 1>  m_passPackMips;
	std::array<CFullscreenPass, 2>                   m_passOccluderFilter;

	CFullscreenPass m_passCortaoSampling;
	CFullscreenPass m_passGTSampling;
	CFullscreenPass m_passMasksSampling;               // CORTDO_Masks: the ray masks alone
	std::array<CFullscreenPass, 2> m_passRefSampling;  // One per accumulation target
	std::array<CFullscreenPass, 2> m_passRefResolve;
	std::array<CFullscreenPass, 2> m_passTemporal;     // One per history target
	CFullscreenPass m_passDebugView;
	std::array<CFullscreenPass, kMaxWideLayers> m_passWidePack;

	_smart_ptr<CTexture> m_pTexPackedData;                // Linear depth + low precision view space normal, with mips
	_smart_ptr<CTexture> m_pTexWidePacked[kMaxWideLayers]; // The same for the depth layers around the screen, without mips
	Vec4                 m_wideDebugUnprojectParams = Vec4(ZERO);                     // What the sampling looked the layers up with,
	Vec4                 m_wideDebugLayerParams[kMaxWideLayers] = { Vec4(ZERO), Vec4(ZERO) }; // for r_ssdoDebug 15 and 16
	_smart_ptr<CTexture> m_pTexOccluderLUT[kNumRayCounts]; // Blocked rays for an occluder direction and radius
	_smart_ptr<CTexture> m_pTexRefAccum[2];               // Running average of the reference (ping-pong)

	// Temporal accumulation of CORTAO and CORTDO
	_smart_ptr<CTexture> m_pTexTemporalCurrent;     // Spatially filtered result of the current frame
	_smart_ptr<CTexture> m_pTexTemporalHistory[2];  // Accumulated result (ping-pong), more precise than the 8 bit output
	uint32               m_temporalFrame = 0;       // Drives the sampling pattern
	int                  m_temporalIndex = 0;
	int                  m_temporalLastFrameID = -100;

	// Ray masks for the voxel GI
	_smart_ptr<CTexture> m_pTexRayMasks;
	SRayMasks            m_rayMasks;
	int                  m_rayMasksFrameID = -100;

	// Reference accumulation state
	int      m_refFrameCount = 0;
	int      m_refAccumIndex = 0;
	Matrix44 m_refViewProjMatrix = Matrix44(ZERO);
	Vec4     m_refSettings = Vec4(ZERO);
};
