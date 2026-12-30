// Copyright 2016-2021 Crytek GmbH / Crytek Group. All rights reserved.

#pragma once

#include "Common/GraphicsPipelineStage.h"
#include "Common/FullscreenPass.h"
#include "Common/UtilityPasses.h"

class CToneMappingStage : public CGraphicsPipelineStage
{
public:
	static const EGraphicsPipelineStage StageID = eStage_ToneMapping;

	CToneMappingStage(CGraphicsPipeline& graphicsPipeline)
		: CGraphicsPipelineStage(graphicsPipeline)
		, m_passToneMapping(&graphicsPipeline)
		, m_passFixedExposureToneMapping(&graphicsPipeline)
		, m_passExportNegativeCopy(&graphicsPipeline)
		, m_passSubFrameFirst(&graphicsPipeline)
		, m_passSubFrameAdd(&graphicsPipeline)
		, m_passSubFrameResolve(&graphicsPipeline) {}

	void Execute();
	void ExecuteDebug();
	void ExecuteFixedExposure(CTexture* pColorTex, CTexture* pDepthTex);

	//! The EXR capture's sub-frame sum (MotionBlurDofSpec.md P4): adds $HDRTarget to the fp32
	//! accumulation target and, on the last render of an output frame, writes the average back.
	//! Runs after motion blur and ahead of the half resolution downsample. Returns at once unless
	//! a capture with r_SceneReferredExportSubFrames > 1 is armed.
	void ExecuteSubFrameAccumulation();

	void DisplayDebugInfo();

	//! r_HDRDebug 1: what the skybox's authored lux turns into in cd/m^2 by the time the renderer
	//! uses it, and the illuminance that implies. The empirical check for the times-ten at
	//! Renderer.cpp:4007 (SceneReferredSpec.md S2, decisions/s2-sky-scale.md).
	void DisplaySkyboxUnitInfo();
	void DisplaySceneReferredMeterInfo(float appliedEV);
	void DisplaySceneReferredCoverage();

	//! r_HDRDebug 1: the atmospheric condition the sun shafts were scaled by this frame - the
	//! scattering coefficient it was read from, the visibility that implies, and the authored
	//! amount against the effective one (decisions/s8-sun-shafts-condition.md, step 3).
	void DisplayShaftConditionInfo();

	bool IsDebugInfoEnabled() const { return CRendererCVars::CV_r_HDRDebug == 1 && !RenderView()->IsRecursive(); }
	bool IsDebugDrawEnabled() const { return CRendererCVars::CV_r_HDRDebug > 1 && !RenderView()->IsRecursive(); }

private:
	_smart_ptr<CTexture> m_pColorChartTex;
	CFullscreenPass      m_passToneMapping;
	CFullscreenPass      m_passFixedExposureToneMapping;

	//! S6's negative tap: a straight blit of $HDRTarget into the export ring. The graded tap needs
	//! no pass at all - it is a second render target on the tone map itself.
	CStretchRectPass     m_passExportNegativeCopy;

	//! The sub-frame sum: the same shader with and without additive blending (step 0 overwrites,
	//! so the target never needs a clear), and the copy that puts the average back.
	CFullscreenPass      m_passSubFrameFirst;
	CFullscreenPass      m_passSubFrameAdd;
	CFullscreenPass      m_passSubFrameResolve;
	//! The passes hold a reference to the fp32 target for as long as it is bound, so they are
	//! unbound when the capture is over; the generation makes them set up again for the next one.
	bool                 m_bSubFramePassesBound = false;
	int                  m_subFrameGeneration = 0;

	//! What the sun-shaft atmospheric condition resolved to on the LAST Execute(), kept so that
	//! r_HDRDebug 1 reports the numbers the frame was actually drawn with rather than recomputing
	//! them from state that may have moved. Reset every Execute(); all zero / unity means the
	//! condition did not run this frame (stock path, shafts off, or the cvar at 0).
	float                m_shaftCondSigmaS = 0.0f;      //!< scattering coefficient at the camera, 1/m
	float                m_shaftCondVisibilityKm = 0.0f;//!< Koschmieder visual range from the extinction, km
	float                m_shaftCondition = 1.0f;       //!< 1 - exp(-sigma_s * L_ref), the multiplier
	float                m_shaftRaysAmount = 0.0f;      //!< the authored SunShafts_RaysAmount
	bool                 m_bShaftCondActive = false;    //!< was the condition applied this frame
};
