// Copyright 2016-2021 Crytek GmbH / Crytek Group. All rights reserved.

#pragma once

#include "Common/GraphicsPipelineStage.h"
#include "Common/GraphicsPipelineStateSet.h"
#include "Common/SceneRenderPass.h"
#include "Common/FullscreenPass.h"
#include "Common/UtilityPasses.h"
#include "SceneGBuffer.h"

class CSceneForwardStage : public CGraphicsPipelineStage
{
public:
	static const EGraphicsPipelineStage StageID = eStage_SceneForward;

	struct SCloudShadingParams
	{
		Vec4 CloudShadingColorSun;
		Vec4 CloudShadingColorSky;
	};

	// The tone mapper's constants for forward passes (ForwardShading.cfi cbToneMap): film curve, bloom blend (already / 8),
	// colour balance + saturation, eye adaptation window, mode (.x 2 = Krawczyk / 1 = EV, .y 1 = scene-referred display
	// chain, .z 1 = adapted luminance bound at ePerPassTexture_AdaptedLuminance).
	struct SToneMapParams
	{
		Vec4 FilmCurve;
		Vec4 BloomColor;
		Vec4 ColorBalance;
		Vec4 EyeAdaptation;
		Vec4 Mode;
	};

	// CryMMD: MMD Toon Lights for MmdShade (ForwardShading.cfi cbMmdToonLight, the last member of CBPerPassForward; nothing
	// else reads it). Key xyz direction toward the light, w 0 sun / 1 world / 2 camera-yaw frame; Info.x modifier count;
	// PosRadius / Params as SMmdToonLights (IRenderer.h).
	struct SMmdToonLightParams
	{
		Vec4 Key;
		Vec4 Info;
		Vec4 Tune;   // own-map tunables (cvars): x face self gap (m), y remap lit, z remap dark, w kernel radius override (m, negative = material)
		Vec4 PosRadius[SMmdToonLights::MaxModifiers];
		Vec4 Params[SMmdToonLights::MaxModifiers];
		// (appended; still the last member of CBPerPassForward): area modifiers, soften, back lights (rim)
		Vec4 Ext;    // x back light count, y rim method (mmd_RimMethod), z rim debug view (mmd_RimDebug), w Eye Shade override (mmd_EyeShade)
		Vec4 AxisU[SMmdToonLights::MaxModifiers];
		Vec4 AxisV[SMmdToonLights::MaxModifiers];
		Vec4 ModExt[SMmdToonLights::MaxModifiers];
		Vec4 BackDir[SMmdToonLights::MaxBackLights];
		Vec4 BackParams[SMmdToonLights::MaxBackLights];
		Vec4 BackColor[SMmdToonLights::MaxBackLights];
	};

	enum EPerPassTexture
	{
		ePerPassTexture_PerlinNoiseMap   = CSceneGBufferStage::ePerPassTexture_PerlinNoiseMap,
		ePerPassTexture_TerrainElevMap   = CSceneGBufferStage::ePerPassTexture_TerrainElevMap,
		ePerPassTexture_WindGrid         = CSceneGBufferStage::ePerPassTexture_WindGrid,
		ePerPassTexture_TerrainNormMap   = CSceneGBufferStage::ePerPassTexture_TerrainNormMap,
		ePerPassTexture_TerrainBaseMap   = CSceneGBufferStage::ePerPassTexture_TerrainBaseMap,
		ePerPassTexture_NormalsFitting   = CSceneGBufferStage::ePerPassTexture_NormalsFitting,

		ePerPassTexture_SceneLinearDepth = CSceneGBufferStage::ePerPassTexture_SceneLinearDepth,

		ePerPassTexture_AdaptedLuminance = 50,   // ForwardShading.cfi Fwd_AdaptedLum (first slot after the stock 17-49)
	};

public:
	enum EPass : uint8
	{
		// limit: MAX_PIPELINE_SCENE_STAGE_PASSES
		ePass_Forward          = 0,
		ePass_ForwardPrepassed = 1,
		ePass_ForwardRecursive = 2,
		ePass_ForwardMobile    = 3,

		ePass_Count
	};

	static_assert(ePass_Count <= MAX_PIPELINE_SCENE_STAGE_PASSES,
		"The pipeline-state array is unable to carry as much pass-permutation as defined here!");

public:
	CSceneForwardStage(CGraphicsPipeline& graphicsPipeline);

	void Init() final;
	void Update() final;
	bool UpdatePerPassResourceSet() final;
	bool UpdateRenderPasses() final;

	bool         CreatePipelineStates(DevicePipelineStatesArray* pStateArray, const SGraphicsPipelineStateDescription& stateDesc, CGraphicsPipelineStateLocalCache* pStateCache);
	bool         CreatePipelineState(const SGraphicsPipelineStateDescription& desc,
	                                 CDeviceGraphicsPSOPtr& outPSO,
	                                 EPass passId = ePass_Forward,
	                                 const std::function<void(CDeviceGraphicsPSODesc& psoDesc, const SGraphicsPipelineStateDescription& desc)>&customState = nullptr);

	void         ExecuteOpaque();
	void         ExecuteTransparentBelowWater();
	void         ExecuteTransparentAboveWater();
	void         ExecuteTransparentDepthFixup();
	void         ExecuteTransparentLoRes(int subRes);
	void         ExecuteAfterPostProcessHDR();
	void         ExecuteAfterPostProcessLDR();
	void         ExecuteMobile();
	void         ExecuteMinimum(CTexture* pColorTex, CTexture* pDepthTex);

	bool IsTransparentLoResEnabled()      const { return CRendererCVars::CV_r_ParticlesHalfRes > 0; }
	bool IsTransparentDepthFixupEnabled() const { return CRendererCVars::CV_r_TranspDepthFixup > 0; }

	void FillCloudShadingParams(SCloudShadingParams& cloudParams, bool enable = true) const;
	void FillToneMapParams(SToneMapParams& toneMap) const;

private:
	bool UpdatePerPassResources(bool bOnInit, bool bShadowMask = true, bool bFog = true);
	CTexture* UpdatePerObjectShadowArray(const CShadowUtils::SPerObjectShadowMaps& maps, int32 count);
	void ExecuteTransparent(bool bBelowWater);

private:
	enum EResourcesSubset
	{
		eResSubset_General = BIT(0),
		eResSubset_TiledShadingOpaque = BIT(1),
		eResSubset_TiledShadingTransparent = BIT(2),
		eResSubset_Particles = BIT(3),
		eResSubset_EyeOverlay = BIT(4),
		eResSubset_ForwardShadows = BIT(5),

		eResSubset_All = eResSubset_General | eResSubset_TiledShadingOpaque | eResSubset_TiledShadingTransparent |
		eResSubset_Particles | eResSubset_EyeOverlay | eResSubset_ForwardShadows,
		eResSubset_None = ~eResSubset_All
	};

	struct ResourceSetToBuild
	{
		std::reference_wrapper<CDeviceResourceSetDesc> resourceDesc;
		CDeviceResourceSet*  pResourceSet;
		uint32_t flags;
	};

	std::vector<ResourceSetToBuild> GetResourceSetsToBuild();

	CDeviceResourceLayoutPtr m_pOpaqueResourceLayout;
	CDeviceResourceLayoutPtr m_pOpaqueResourceLayoutMobile;
	CDeviceResourceLayoutPtr m_pTransparentResourceLayout;
	CDeviceResourceLayoutPtr m_pTransparentResourceLayoutMobile;
	CDeviceResourceLayoutPtr m_pEyeOverlayResourceLayout;

	CDeviceResourceSetDesc   m_opaquePassResources;
	CDeviceResourceSetPtr    m_pOpaquePassResourceSet;
	CDeviceResourceSetDesc   m_opaquePassResourcesMobile;
	CDeviceResourceSetPtr    m_pOpaquePassResourceSetMobile;
	CDeviceResourceSetDesc   m_transparentPassResources;
	CDeviceResourceSetPtr    m_pTransparentPassResourceSet;
	CDeviceResourceSetDesc   m_transparentPassResourcesMobile;
	CDeviceResourceSetPtr    m_pTransparentPassResourceSetMobile;
	CDeviceResourceSetDesc   m_eyeOverlayPassResources;
	CDeviceResourceSetPtr    m_pEyeOverlayPassResourceSet;
	CConstantBufferPtr       m_pPerPassCB;

	// this frame's per-object sun shadow maps copied into one Texture2DArray for forward receivers (ForwardShading.cfi
	// Fwd_PerObjShadows, t51); one slot instead of one per map (the scene pass layout allows 54 SRVs, 50 were used).
	_smart_ptr<CTexture>     m_pPerObjectShadowArray;
	_smart_ptr<CTexture>     m_pPerObjectShadowDummy;
	int                      m_perObjectShadowCopyFrame = -1;
	const CRenderView*       m_pPerObjectShadowCopyView = nullptr;

	CSceneRenderPass         m_forwardOpaquePass;
	CSceneRenderPass         m_forwardOpaquePassMobile;
	CSceneRenderPass         m_forwardOverlayPass;
	CSceneRenderPass         m_forwardOverlayPassMobile;
	CSceneRenderPass         m_forwardTransparentBWPass;
	CSceneRenderPass         m_forwardTransparentAWPass;
	CSceneRenderPass         m_forwardTransparentLoResPass;
	CSceneRenderPass         m_forwardTransparentPassMobile;
	CSceneRenderPass         m_forwardHDRPass;
	CSceneRenderPass         m_forwardLDRPass;
	CSceneRenderPass         m_forwardEyeOverlayPass;

	CSceneRenderPass         m_forwardOpaqueRecursivePass;
	CSceneRenderPass         m_forwardOverlayRecursivePass;
	CSceneRenderPass         m_forwardTransparentRecursivePass;

	CStretchRectPass         m_copySceneTargetBWPass;
	CStretchRectPass         m_copySceneTargetAWPass;

	CFullscreenPass           m_depthFixupPass;
	CFullscreenPass           m_depthCopyPass;
	CNearestDepthUpsamplePass m_depthUpscalePass;
};
