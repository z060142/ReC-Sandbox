// Copyright 2015-2021 Crytek GmbH / Crytek Group. All rights reserved.

#include "StdAfx.h"
#include "MotionBlur.h"
#include "DepthOfField.h"
#include "D3DPostProcess.h"
#include "SceneReferredExport.h"

float CMotionBlurStage::ComputeMotionScale()
{
	// An EXR capture that averages several renders per frame: each render blurs over the gap to
	// the next one and no further, and the sum of them is the shutter.
	float fSubFrameScale = 1.0f;
	if (CSceneReferredExport::Get().GetSubFrameMotionScale(fSubFrameScale))
		return fSubFrameScale;

	// The length of the generated motion vectors is proportional to the current time step, so we need
	// to rescale the motion vectors to simulate a constant camera exposure time

	float exposureTime = 1.0f / std::max(CRenderer::CV_r_MotionBlurShutterSpeed, 1e-6f);
	float timeStep = std::max(gEnv->pTimer->GetFrameTime(), 1e-6f);

	exposureTime *= gEnv->pTimer->GetTimeScale();

	return exposureTime / timeStep;
}

// Runs every frame, also when the stage does not. A group of textures that was not used for a
// while (the filter was switched back, the shutter time became shorter than a frame, the half
// resolution path was turned off) gives its memory back. The texture objects stay, and the
// Prepare functions create the device textures again - counting a new generation, which makes
// every pass that reads them set itself up again.
void CMotionBlurStage::Update()
{
	auto release = [](_smart_ptr<CTexture>& pTex)
	{
		if (CTexture::IsTextureExist(pTex))
			pTex->ReleaseDeviceTexture(false);
	};

	for (int group = 0; group < eV2Group_Count; ++group)
	{
		if (m_v2IdleFrames[group] > eV2ReleaseAfterFrames)
			continue; // released already, or never created
		if (++m_v2IdleFrames[group] <= eV2ReleaseAfterFrames)
			continue;

		if (group == eV2Group_Core)
		{
			release(m_pTexV2VelDepth);
			release(m_pTexV2Tile8);
			release(m_pTexV2Filtered);
			for (int i = 0; i < 2; ++i)
			{
				release(m_pTexV2Tile[i]);
				release(m_pTexV2TileInfo[i]);
			}
		}
		else if (group == eV2Group_Half)
		{
			release(m_pTexV2TileHalf);
			release(m_pTexV2HalfColor);
			release(m_pTexV2HalfVelDepth);
			for (int i = 0; i < 2; ++i)
			{
				release(m_pTexV2HalfFg[i]);
				release(m_pTexV2HalfBg[i]);
			}
		}
		else
		{
			for (int i = 0; i < eV2AccumSlots; ++i)
				release(m_pTexV2Accum[i]);
			release(m_pTexV2AccumFrame);
		}
	}
}

void CMotionBlurStage::Execute()
{
	FUNCTION_PROFILER_RENDERER();
	PROFILE_LABEL_SCOPE("MB");

	CShader* pShader = CShaderMan::s_shPostMotionBlur;

	SRenderViewport viewport = RenderView()->GetViewport();

	int vpWidth = viewport.width, vpHeight = viewport.height;

	// CDepthOfField::GetParams() is not a pure accessor - it advances the focus/blur temporal
	// smoother by one step per call. The depth of field stage above already took this frame's
	// step; this call is deliberately kept so the settling rate stays what it has always been.
	CDepthOfField* pDofRenderTech = (CDepthOfField*)PostEffectMgr()->GetEffect(EPostEffectID::DepthOfField);
	pDofRenderTech->GetParams();

	// Whichever depth of field mode is active - gather (CDepthOfFieldStage's kernel) or sprite
	// splats - has already written its result into the HDR target by the time this stage runs,
	// so motion blur must source from a copy of that. HDRTargetPrev still holds the pre-DOF
	// frame (CStandardGraphicsPipeline fills it just before the DOF stage); sourcing that when
	// depth of field did run composites the sharp scene straight back over the blur.
	//
	// Ask the stage what it actually did rather than re-deriving it here. The two evaluations
	// used to disagree for a single frame whenever the aperture moved fast, because this one
	// sees the smoother one step further along AND tested a different threshold (2*w > 0.0001
	// against the stage's w >= 0.0001) - which flashed one frame of velocity-tile stripes
	// across the whole window.
	const bool bDofEnabled = CRenderer::CV_r_dof > 0 &&
	                         m_graphicsPipeline.GetStage<CDepthOfFieldStage>()->HasWrittenHDRTarget();

	// Scene-referred pipeline (SceneReferredSpec.md S3): which texture motion blur reads its
	// history from is a COLOUR SPACE question, not just a "was the target already overwritten"
	// one. $SceneTargetR11G11B10F[0] is copied from $HDRTarget below, i.e. from the frame the
	// working-space conversion has already run on - ACEScg. $HDRTargetPrev is deliberately the
	// LAST pre-conversion frame, Rec.709, because screen-space reflections, the water reflection
	// and the SVOGI bounce consume it inside the 709 lighting pass. With depth of field off, the
	// stock path would therefore composite a Rec.709 history over an ACEScg frame - desaturated,
	// hue-shifted smears, with nothing to report it. Forcing the copy under the switch costs one
	// full-resolution copy in the depth-of-field-off case and keeps both operands in one space.
	const bool bCopyHDRTarget = bDofEnabled || CRendererResources::IsSceneReferredStage(4);

	SRenderViewInfo viewInfo[2];
	m_graphicsPipeline.GenerateViewInfo(viewInfo);

	Matrix44A mViewProjPrev = viewInfo[0].prevCameraMatrix;
	mViewProjPrev = mViewProjPrev * GetUtils().m_pProj * GetUtils().m_pScaleBias;
	mViewProjPrev.Transpose();

	if (CRenderer::CV_r_MotionBlurMethod == 1 &&
	    PrepareV2Resources(m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth(), m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight()))
	{
		const bool bHalfRes = CRenderer::CV_r_MotionBlurHalfRes != 0 &&
		                      PrepareV2HalfResources(m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth(), m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight());

		m_v2IdleFrames[eV2Group_Core] = 0;
		if (bHalfRes)
			m_v2IdleFrames[eV2Group_Half] = 0;

		m_v2MotionScale = ComputeMotionScale();

		// Shutter open longer than a frame: each frame is blurred over its own step only, and
		// the frames of the shutter time are averaged afterwards.
		float subFrameScale = 1.0f;
		const bool bAccumulate = m_v2MotionScale > 1.0f &&
		                         !CSceneReferredExport::Get().GetSubFrameMotionScale(subFrameScale) &&
		                         PrepareV2AccumResources(m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth(), m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight());
		const float accumFrames = m_v2MotionScale;
		if (bAccumulate)
		{
			m_v2MotionScale = 1.0f;
			m_v2IdleFrames[eV2Group_Accum] = 0;
		}

		ExecuteV2(mViewProjPrev, bCopyHDRTarget, vpWidth, vpHeight, bHalfRes);

		if (bAccumulate)
		{
			const Matrix44A& c = viewInfo[0].viewMatrix;
			const Matrix44A& p = viewInfo[0].prevCameraMatrix;
			const bool bCut = c.m02 * p.m02 + c.m12 * p.m12 + c.m22 * p.m22 < 0.866f;
			ExecuteV2Accumulate(accumFrames, bCut);
		}
		return;
	}

	float tileCountX = (float)m_graphicsPipelineResources.m_pTexVelocityTiles[1]->GetWidth();
	float tileCountY = (float)m_graphicsPipelineResources.m_pTexVelocityTiles[1]->GetHeight();

	static CCryNameR motionBlurParamName("vMotionBlurParams");

	{
		PROFILE_LABEL_SCOPE("PACK VELOCITY");

		CMotionBlur* pMB = (CMotionBlur*)PostEffectMgr()->GetEffect(EPostEffectID::MotionBlur);
		const float maxRange = 32.0f;
		const float amount = clamp_tpl<float>(pMB->m_pRadBlurAmount->GetParam() / maxRange, 0.0f, 1.0f);
		const float radius = 1.0f / clamp_tpl<float>(pMB->m_pRadBlurRadius->GetParam(), 1e-6f, 2.0f);
		const Vec4 blurDir = pMB->m_pDirectionalBlurVec->GetParamVec4();
		const Vec4 dirBlurParam = Vec4(blurDir.x * (maxRange / (float)vpWidth), blurDir.y * (maxRange / (float)vpHeight), (float)vpWidth / (float)vpHeight, 1.0f);
		const Vec4 radBlurParam = Vec4(pMB->m_pRadBlurScreenPosX->GetParam() * dirBlurParam.z, pMB->m_pRadBlurScreenPosY->GetParam(), radius * amount, amount);

		const bool bRadialBlur = amount + (blurDir.x * blurDir.x) + (blurDir.y * blurDir.y) > 1.0f / (float)vpWidth;

		if (m_passPacking.IsDirty(bRadialBlur, GetUtils().GetVelocityObjectRT(RenderView())->GetTextureID()))
		{
			static CCryNameTSCRC techPackVelocities("PackVelocities");
			m_passPacking.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passPacking.SetTechnique(pShader, techPackVelocities, bRadialBlur ? g_HWSR_MaskBit[HWSR_SAMPLE0] : 0);
			m_passPacking.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexVelocity);
			m_passPacking.SetState(GS_NODEPTHTEST);
			m_passPacking.SetTexture(0, m_graphicsPipelineResources.m_pTexLinearDepth);
			m_passPacking.SetTexture(1, GetUtils().GetVelocityObjectRT(RenderView()));
			m_passPacking.SetSampler(0, EDefaultSamplerStates::PointClamp);
			m_passPacking.SetRequireWorldPos(true);
		}

		static CCryNameR viewProjPrevName("mViewProjPrev");
		static CCryNameR dirBlurName("vDirectionalBlur");
		static CCryNameR radBlurName("vRadBlurParam");

		m_passPacking.BeginConstantUpdate();

		mViewProjPrev.Transpose();
		m_passPacking.SetConstantArray(viewProjPrevName, (Vec4*)mViewProjPrev.GetData(), 4, eHWSC_Pixel);
		m_passPacking.SetConstant(dirBlurName, dirBlurParam, eHWSC_Pixel);
		m_passPacking.SetConstant(radBlurName, radBlurParam, eHWSC_Pixel);
		m_passPacking.SetConstant(motionBlurParamName,
		                          Vec4(ComputeMotionScale(), 1.0f / tileCountX, 1.0f / tileCountX * CRenderer::CV_r_MotionBlurCameraMotionScale, 0), eHWSC_Pixel);

		m_passPacking.Execute();
	}

	{
		PROFILE_LABEL_SCOPE("VELOCITY TILES");

		static CCryNameTSCRC techVelocityTileGen("VelocityTileGen");
		static CCryNameTSCRC techTileNeighborhood("VelocityTileNeighborhood");

		// Tile generation first pass
		{
			if (m_passTileGen1.IsDirty())
			{
				m_passTileGen1.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passTileGen1.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passTileGen1.SetTechnique(pShader, techVelocityTileGen, 0);
				m_passTileGen1.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexVelocityTiles[0]);
				m_passTileGen1.SetState(GS_NODEPTHTEST);
				m_passTileGen1.SetTextureSamplerPair(0, m_graphicsPipelineResources.m_pTexVelocity, EDefaultSamplerStates::PointClamp);
			}

			m_passTileGen1.BeginConstantUpdate();

			Vec4 params = Vec4(
				      (float)m_graphicsPipelineResources.m_pTexVelocity->GetWidth(),
				      (float)m_graphicsPipelineResources.m_pTexVelocity->GetHeight(),
				ceilf((float)m_graphicsPipeline.GetRenderResolution().x / tileCountX), 0);
			m_passTileGen1.SetConstant(motionBlurParamName, params, eHWSC_Pixel);

			m_passTileGen1.Execute();
		}

		// Tile generation second pass
		{
			if (m_passTileGen2.IsDirty())
			{
				m_passTileGen2.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passTileGen2.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passTileGen2.SetTechnique(pShader, techVelocityTileGen, 0);
				m_passTileGen2.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexVelocityTiles[1]);
				m_passTileGen2.SetState(GS_NODEPTHTEST);
				m_passTileGen2.SetTextureSamplerPair(0, m_graphicsPipelineResources.m_pTexVelocityTiles[0], EDefaultSamplerStates::PointClamp);
			}

			m_passTileGen2.BeginConstantUpdate();

			Vec4 params = Vec4(
				      (float)m_graphicsPipelineResources.m_pTexVelocityTiles[0]->GetWidth(),
				      (float)m_graphicsPipelineResources.m_pTexVelocityTiles[0]->GetHeight(),
				ceilf((float)CRendererResources::s_renderHeight / tileCountY), 1);

			m_passTileGen2.SetConstant(motionBlurParamName, params, eHWSC_Pixel);

			m_passTileGen2.Execute();
		}

		// Neighborhood max
		{
			if (m_passNeighborMax.IsDirty())
			{
				m_passNeighborMax.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passNeighborMax.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passNeighborMax.SetTechnique(pShader, techTileNeighborhood, 0);
				m_passNeighborMax.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexVelocityTiles[2]);
				m_passNeighborMax.SetState(GS_NODEPTHTEST);
				m_passNeighborMax.SetTextureSamplerPair(0, m_graphicsPipelineResources.m_pTexVelocityTiles[1], EDefaultSamplerStates::PointClamp);
			}

			m_passNeighborMax.BeginConstantUpdate();

			Vec4 params = Vec4(1.0f / tileCountX, 1.0f / tileCountY, 0, 0);
			m_passNeighborMax.SetConstant(motionBlurParamName, params, eHWSC_Pixel);

			m_passNeighborMax.Execute();
		}
	}

	{
		PROFILE_LABEL_SCOPE("MOTION VECTOR APPLY");

		if (bCopyHDRTarget)
		{
			m_passCopy.Execute(m_graphicsPipelineResources.m_pTexHDRTarget, m_graphicsPipelineResources.m_pTexSceneTargetR11G11B10F[0]);
		}

		if (m_passMotionBlur.IsDirty(CRenderer::CV_r_MotionBlurQuality, bCopyHDRTarget))
		{
			uint64 rtMask = 0;
			rtMask |= (CRenderer::CV_r_MotionBlurQuality >= 2) ? g_HWSR_MaskBit[HWSR_SAMPLE2] : 0;
			rtMask |= (CRenderer::CV_r_MotionBlurQuality == 1) ? g_HWSR_MaskBit[HWSR_SAMPLE1] : 0;

			static CCryNameTSCRC techMotionBlur("MotionBlur");
			m_passMotionBlur.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passMotionBlur.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passMotionBlur.SetTechnique(pShader, techMotionBlur, rtMask);
			m_passMotionBlur.SetFlags(CPrimitiveRenderPass::ePassFlags_VrProjectionPass);
			m_passMotionBlur.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTarget);
			m_passMotionBlur.SetState(GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONEMINUSSRCALPHA);
			m_passMotionBlur.SetTexture(0, bCopyHDRTarget ? m_graphicsPipelineResources.m_pTexSceneTargetR11G11B10F[0] : m_graphicsPipelineResources.m_pTexHDRTargetPrev[RenderView()->GetCurrentEye()]);
			m_passMotionBlur.SetTexture(1, m_graphicsPipelineResources.m_pTexVelocity);
			m_passMotionBlur.SetTexture(2, m_graphicsPipelineResources.m_pTexVelocityTiles[2]);
			m_passMotionBlur.SetSampler(0, EDefaultSamplerStates::LinearClamp);
			m_passMotionBlur.SetSampler(1, EDefaultSamplerStates::PointClamp);
		}

		m_passMotionBlur.BeginConstantUpdate();

		Vec4 params = Vec4(1.0f / tileCountX, 1.0f / tileCountY, 0, 0);
		m_passMotionBlur.SetConstant(motionBlurParamName, params, eHWSC_Pixel);

		m_passMotionBlur.Execute();
	}
}

//////////////////////////////////////////////////////////////////////////
// r_MotionBlurMethod 1
//////////////////////////////////////////////////////////////////////////

namespace
{
bool PrepareMBv2Target(_smart_ptr<CTexture>& pTex, const std::string& name, int width, int height, ETEX_Format format, int& generation)
{
	if (!pTex)
		pTex = CTexture::GetOrCreateRenderTarget(name.c_str(), width, height, Clr_Empty, eTT_2D, FT_DONT_STREAM | FT_NOMIPS, eTF_Unknown);

	if (pTex->Invalidate(width, height, format) || !CTexture::IsTextureExist(pTex))
	{
		pTex->CreateRenderTarget(format, Clr_Empty);
		++generation;
	}

	return CTexture::IsTextureExist(pTex);
}
}

bool CMotionBlurStage::PrepareV2Resources(int width, int height)
{
	const std::string& id = m_graphicsPipeline.GetUniqueIdentifierName();

	const int w8 = (width + 7) / 8;
	const int h8 = (height + 7) / 8;
	const int w32 = (w8 + 3) / 4;
	const int h32 = (h8 + 3) / 4;

	// The generation counts every re-creation and is part of each pass's dirty key: a texture
	// that is created again keeps its ID while its device texture is a new one.
	bool bOk = true;
	bOk &= PrepareMBv2Target(m_pTexV2VelDepth, "$MBVelDepth" + id, width, height, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2Tile8, "$MBTile8" + id, w8, h8, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2Tile[0], "$MBTile" + id, w32, h32, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2TileInfo[0], "$MBTileInfo" + id, w32, h32, eTF_R16G16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2Tile[1], "$MBTileDilated" + id, w32, h32, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2TileInfo[1], "$MBTileInfoDilated" + id, w32, h32, eTF_R16G16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2Filtered, "$MBFiltered" + id, width, height, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	return bOk;
}

bool CMotionBlurStage::PrepareV2HalfResources(int width, int height)
{
	const std::string& id = m_graphicsPipeline.GetUniqueIdentifierName();

	const int w2 = (width + 1) / 2;
	const int h2 = (height + 1) / 2;
	const int w32 = ((width + 7) / 8 + 3) / 4;
	const int h32 = ((height + 7) / 8 + 3) / 4;

	const int generation = m_v2ResourceGeneration;

	bool bOk = true;
	bOk &= PrepareMBv2Target(m_pTexV2TileHalf, "$MBTileHalf" + id, w32, h32, eTF_R16G16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2HalfColor, "$MBHalfColor" + id, w2, h2, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2HalfVelDepth, "$MBHalfVelDepth" + id, w2, h2, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2HalfFg[0], "$MBHalfFg" + id, w2, h2, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2HalfBg[0], "$MBHalfBg" + id, w2, h2, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2HalfFg[1], "$MBHalfFgFiltered" + id, w2, h2, eTF_R16G16B16A16F, m_v2ResourceGeneration);
	bOk &= PrepareMBv2Target(m_pTexV2HalfBg[1], "$MBHalfBgFiltered" + id, w2, h2, eTF_R16G16B16A16F, m_v2ResourceGeneration);

	// These are only ever written near long tiles, and their filters read one texel past what
	// was written: new textures start from zero rather than from whatever the memory held.
	if (bOk && generation != m_v2ResourceGeneration)
	{
		CClearSurfacePass::Execute(m_pTexV2HalfColor, Clr_Transparent);
		CClearSurfacePass::Execute(m_pTexV2HalfVelDepth, Clr_Transparent);
		for (int i = 0; i < 2; ++i)
		{
			CClearSurfacePass::Execute(m_pTexV2HalfFg[i], Clr_Transparent);
			CClearSurfacePass::Execute(m_pTexV2HalfBg[i], Clr_Transparent);
		}
	}

	return bOk;
}

bool CMotionBlurStage::PrepareV2AccumResources(int width, int height)
{
	const std::string& id = m_graphicsPipeline.GetUniqueIdentifierName();

	// The format the stage's own source copy has. What it cannot hold never reaches the
	// picture: the resolve only adds the difference between the frames.
	const int generation = m_v2AccumGeneration;
	bool bOk = true;
	for (int i = 0; i < eV2AccumSlots; ++i)
	{
		char name[32];
		cry_sprintf(name, "$MBAccum%d", i);
		bOk &= PrepareMBv2Target(m_pTexV2Accum[i], name + id, width, height, eTF_R11G11B10F, m_v2AccumGeneration);
	}
	bOk &= PrepareMBv2Target(m_pTexV2AccumFrame, "$MBAccumFrame" + id, width, height, eTF_R11G11B10F, m_v2AccumGeneration);

	if (bOk && generation != m_v2AccumGeneration)
	{
		for (int i = 0; i < eV2AccumSlots; ++i)
		{
			CClearSurfacePass::Execute(m_pTexV2Accum[i], Clr_Transparent);
			m_v2AccumCount[i] = 0.0f;
		}
		CClearSurfacePass::Execute(m_pTexV2AccumFrame, Clr_Transparent);
		m_v2AccumFrame = -1;
	}

	return bOk;
}

// The HDR target holds this frame, blurred over its own time step. It joins the slot that is
// being filled, and the target becomes the average of the last `frames` frames.
//
// The slots are kept in a small format. The resolve does not write the average: it adds
// (average of the slots - this frame as the slots hold it) to the target. Where nothing
// changed over the shutter time that is zero, and the pixel keeps its exact value.
void CMotionBlurStage::ExecuteV2Accumulate(float frames, bool bCut)
{
	PROFILE_LABEL_SCOPE("MB2 ACCUMULATE");

	CShader* pShader = CShaderMan::s_shPostMotionBlur;
	CTexture* pTarget = m_graphicsPipelineResources.m_pTexHDRTarget;

	const int frameId = (int)RenderView()->GetFrameId();
	if (bCut || m_v2AccumFrame < 0 || frameId - m_v2AccumFrame != 1)
	{
		for (int i = 0; i < eV2AccumSlots; ++i)
			m_v2AccumCount[i] = 0.0f;
	}
	m_v2AccumFrame = frameId;

	// Seven full slots and the one being filled reach over the shutter time
	const float perSlot = max(ceilf(frames / (float)(eV2AccumSlots - 1)), 1.0f);
	if (m_v2AccumCount[m_v2AccumSlot] >= perSlot)
	{
		m_v2AccumSlot = (m_v2AccumSlot + 1) % eV2AccumSlots;
		m_v2AccumCount[m_v2AccumSlot] = 0.0f;
	}
	m_v2AccumCount[m_v2AccumSlot] += 1.0f;

	static CCryNameR accumName("vMBv2Accum");
	static CCryNameTSCRC techAdd("MotionBlurV2AccumAdd");

	// The first frame of a slot is copied into it. A later one goes to a texture of its own
	// first, because the resolve needs this frame alone, and is blended into the slot from there.
	const bool bAlone = m_v2AccumCount[m_v2AccumSlot] == 1.0f;
	CTexture* pFrame = bAlone ? m_pTexV2Accum[m_v2AccumSlot].get() : m_pTexV2AccumFrame.get();
	{
		if (m_passV2AccumAdd.IsDirty(m_v2AccumGeneration, pFrame->GetTextureID(), pTarget->GetTextureID()))
		{
			m_passV2AccumAdd.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2AccumAdd.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2AccumAdd.SetTechnique(pShader, techAdd, 0);
			m_passV2AccumAdd.SetRenderTarget(0, pFrame);
			m_passV2AccumAdd.SetState(GS_NODEPTHTEST);
			m_passV2AccumAdd.SetTextureSamplerPair(0, pTarget, EDefaultSamplerStates::PointClamp);
		}

		Vec4 params[3] = { Vec4(1, 0, 0, 0), Vec4(0, 0, 0, 0), Vec4(0, 0, 0, 0) };
		m_passV2AccumAdd.BeginConstantUpdate();
		m_passV2AccumAdd.SetConstantArray(accumName, params, 3, eHWSC_Pixel);
		m_passV2AccumAdd.Execute();
	}
	if (!bAlone)
	{
		if (m_passV2AccumBlend.IsDirty(m_v2AccumGeneration, m_v2AccumSlot))
		{
			m_passV2AccumBlend.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2AccumBlend.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2AccumBlend.SetTechnique(pShader, techAdd, 0);
			m_passV2AccumBlend.SetRenderTarget(0, m_pTexV2Accum[m_v2AccumSlot]);
			m_passV2AccumBlend.SetState(GS_NODEPTHTEST | GS_BLSRC_SRCALPHA | GS_BLDST_ONEMINUSSRCALPHA);
			m_passV2AccumBlend.SetTextureSamplerPair(0, m_pTexV2AccumFrame, EDefaultSamplerStates::PointClamp);
		}

		// The slot stays the mean of its frames
		Vec4 params[3] = { Vec4(1.0f / m_v2AccumCount[m_v2AccumSlot], 0, 0, 0), Vec4(0, 0, 0, 0), Vec4(0, 0, 0, 0) };
		m_passV2AccumBlend.BeginConstantUpdate();
		m_passV2AccumBlend.SetConstantArray(accumName, params, 3, eHWSC_Pixel);
		m_passV2AccumBlend.Execute();
	}

	// From the newest slot back until the shutter time is used up
	float weights[eV2AccumSlots] = {};
	float remaining = frames;
	float sum = 0.0f;
	for (int i = 0; i < eV2AccumSlots && remaining > 0.0f; ++i)
	{
		const int slot = (m_v2AccumSlot + eV2AccumSlots - i) % eV2AccumSlots;
		const float w = min(m_v2AccumCount[slot], remaining);
		weights[slot] = w;
		remaining -= w;
		sum += w;
	}
	for (int i = 0; i < eV2AccumSlots; ++i)
		weights[i] /= sum;

	// Minus this frame: from its slot when it is alone there, else from its own texture
	float frameWeight = -1.0f;
	if (bAlone)
	{
		weights[m_v2AccumSlot] -= 1.0f;
		frameWeight = 0.0f;
	}

	{
		if (m_passV2AccumResolve.IsDirty(m_v2AccumGeneration, pTarget->GetTextureID()))
		{
			static CCryNameTSCRC techResolve("MotionBlurV2AccumResolve");
			m_passV2AccumResolve.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2AccumResolve.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2AccumResolve.SetTechnique(pShader, techResolve, 0);
			m_passV2AccumResolve.SetRenderTarget(0, pTarget);
			m_passV2AccumResolve.SetState(GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONE);
			m_passV2AccumResolve.SetTextureSamplerPair(0, m_pTexV2Accum[0], EDefaultSamplerStates::PointClamp);
			for (int i = 1; i < eV2AccumSlots; ++i)
				m_passV2AccumResolve.SetTexture(i, m_pTexV2Accum[i]);
			m_passV2AccumResolve.SetTexture(eV2AccumSlots, m_pTexV2AccumFrame);
		}

		Vec4 params[3];
		params[0] = Vec4(weights[0], weights[1], weights[2], weights[3]);
		params[1] = Vec4(weights[4], weights[5], weights[6], weights[7]);
		params[2] = Vec4(frameWeight, 0, 0, 0);
		m_passV2AccumResolve.BeginConstantUpdate();
		m_passV2AccumResolve.SetConstantArray(accumName, params, 3, eHWSC_Pixel);
		m_passV2AccumResolve.Execute();
	}
}

// Pack (velocity in pixels + depth) -> 8 px level -> 32 px tiles with a second direction ->
// dilation and classification -> filter. Still tiles are discarded by the filter, uniform ones
// take a plain average; only the rest pays for the depth-aware filter.
//
// With bHalfRes the tiles with a long trail go another way: downsample -> the same filter at
// half resolution -> its post filter -> upsample over the full resolution picture.
void CMotionBlurStage::ExecuteV2(Matrix44A mViewProjPrev, bool bCopyHDRTarget, int vpWidth, int vpHeight, bool bHalfRes)
{
	CShader* pShader = CShaderMan::s_shPostMotionBlur;

	const int width = m_pTexV2VelDepth->GetWidth();
	const int height = m_pTexV2VelDepth->GetHeight();
	const int w8 = m_pTexV2Tile8->GetWidth();
	const int h8 = m_pTexV2Tile8->GetHeight();
	const int tileW = m_pTexV2Tile[0]->GetWidth();
	const int tileH = m_pTexV2Tile[0]->GetHeight();

	// Half extent of the longest smear, in pixels, and how many 32 px tiles it can cross.
	const float maxLength = clamp_tpl(CRenderer::CV_r_MotionBlurMaxLength, 0.0f, 0.25f);
	const float maxHalfPx = max(0.5f * maxLength * (float)width, 1.0f);
	// The trail lies behind the pixel: it ends where the pixel is now. (0 would centre it.)
	const float trail = 1.0f;
	const int dilateRadius = clamp_tpl((int)ceilf(maxHalfPx * (1.0f + trail) / 32.0f), 1, 12);

	static const float kSamplePairs[3] = { 6.0f, 8.0f, 12.0f };
	const float samplePairs = kSamplePairs[clamp_tpl(CRenderer::CV_r_MotionBlurQuality, 0, 2)];

	// Ones digit: debug view. Tens digit: test pattern in place of the real velocities.
	const int debugMode = max(CRenderer::CV_r_MotionBlurDebug, 0);
	const int debugViewMode = debugMode % 10;
	const float debugView = (debugViewMode >= 1 && debugViewMode <= 3) ? (float)debugViewMode : 0.0f;
	Vec4 testPattern(0, 0, 0, 0);
	if (debugMode / 10 == 1)
		testPattern = Vec4(maxHalfPx, 0, 0, 1);
	else if (debugMode / 10 == 2)
		testPattern = Vec4(0, 0, maxHalfPx / (0.5f * (float)height), 1);
	else if (debugMode / 10 == 3)
		testPattern = Vec4(maxHalfPx, 0, 10.0f, 2);
	else if (debugMode / 10 == 4)
		testPattern = Vec4(maxHalfPx, 0, 10.0f, 3);

	const Vec4 mbParams(m_v2MotionScale, maxHalfPx, debugView, samplePairs);
	const Vec4 screenParams((float)width, (float)height, 1.0f / (float)width, 1.0f / (float)height);

	static CCryNameR paramsName("vMBv2Params");
	static CCryNameR screenName("vMBv2Screen");
	static CCryNameR tileName("vMBv2Tile");
	static CCryNameR testName("vMBv2Test");
	static CCryNameR halfName("vMBv2Half");
	static CCryNameR halfLastName("vMBv2HalfLast");

	// Half extent of a trail, in pixels, from which a tile counts as long
	const float longTilePx = 16.0f;
	// x: 0 no half resolution path, 1 the full resolution passes beside one, 2 the half resolution filter
	// z: pixels of the pass per full resolution pixel
	// w: where the trail lies, see above
	const Vec4 halfParamsFull(bHalfRes ? 1.0f : 0.0f, longTilePx, 1.0f, trail);
	const Vec4 halfParamsHalf(2.0f, longTilePx, 0.5f, trail);

	{
		PROFILE_LABEL_SCOPE("MB2 PACK");

		CMotionBlur* pMB = (CMotionBlur*)PostEffectMgr()->GetEffect(EPostEffectID::MotionBlur);
		const float maxRange = 32.0f;
		const float amount = clamp_tpl<float>(pMB->m_pRadBlurAmount->GetParam() / maxRange, 0.0f, 1.0f);
		const float radius = 1.0f / clamp_tpl<float>(pMB->m_pRadBlurRadius->GetParam(), 1e-6f, 2.0f);
		const Vec4 blurDir = pMB->m_pDirectionalBlurVec->GetParamVec4();
		Vec4 dirBlurParam = Vec4(blurDir.x * (maxRange / (float)vpWidth), blurDir.y * (maxRange / (float)vpHeight), (float)vpWidth / (float)vpHeight, 1.0f);
		Vec4 radBlurParam = Vec4(pMB->m_pRadBlurScreenPosX->GetParam() * dirBlurParam.z, pMB->m_pRadBlurScreenPosY->GetParam(), radius * amount, amount);

		// The stock pass compiles the radial blur out below this threshold; here it is a
		// constant, zeroed for the same result.
		const bool bRadialBlur = amount + (blurDir.x * blurDir.x) + (blurDir.y * blurDir.y) > 1.0f / (float)vpWidth;
		if (!bRadialBlur)
		{
			dirBlurParam = Vec4(0, 0, 0, 0);
			radBlurParam = Vec4(0, 0, 0, 0);
		}

		CTexture* pVelocityObjects = GetUtils().GetVelocityObjectRT(RenderView());

		if (m_passV2Pack.IsDirty(m_v2ResourceGeneration, pVelocityObjects->GetTextureID(), width, height))
		{
			static CCryNameTSCRC techPack("MotionBlurV2Pack");
			m_passV2Pack.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2Pack.SetTechnique(pShader, techPack, 0);
			m_passV2Pack.SetRenderTarget(0, m_pTexV2VelDepth);
			m_passV2Pack.SetState(GS_NODEPTHTEST);
			m_passV2Pack.SetTexture(0, m_graphicsPipelineResources.m_pTexLinearDepth);
			m_passV2Pack.SetTexture(1, pVelocityObjects);
			m_passV2Pack.SetSampler(0, EDefaultSamplerStates::PointClamp);
			m_passV2Pack.SetRequireWorldPos(true);
		}

		static CCryNameR viewProjPrevName("mViewProjPrev");
		static CCryNameR dirBlurName("vDirectionalBlur");
		static CCryNameR radBlurName("vRadBlurParam");

		m_passV2Pack.BeginConstantUpdate();

		// Execute() hands the matrix over transposed; the shader takes it the other way round,
		// exactly as the stock pack pass does.
		mViewProjPrev.Transpose();
		m_passV2Pack.SetConstantArray(viewProjPrevName, (Vec4*)mViewProjPrev.GetData(), 4, eHWSC_Pixel);
		m_passV2Pack.SetConstant(dirBlurName, dirBlurParam, eHWSC_Pixel);
		m_passV2Pack.SetConstant(radBlurName, radBlurParam, eHWSC_Pixel);
		m_passV2Pack.SetConstant(paramsName, mbParams, eHWSC_Pixel);
		m_passV2Pack.SetConstant(screenName, screenParams, eHWSC_Pixel);
		m_passV2Pack.SetConstant(testName, testPattern, eHWSC_Pixel);

		m_passV2Pack.Execute();
	}

	{
		PROFILE_LABEL_SCOPE("MB2 TILES");

		if (m_passV2Tile8.IsDirty(m_v2ResourceGeneration, width, height))
		{
			static CCryNameTSCRC techTile8("MotionBlurV2Tile8");
			m_passV2Tile8.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2Tile8.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2Tile8.SetTechnique(pShader, techTile8, 0);
			m_passV2Tile8.SetRenderTarget(0, m_pTexV2Tile8);
			m_passV2Tile8.SetState(GS_NODEPTHTEST);
			m_passV2Tile8.SetTextureSamplerPair(0, m_pTexV2VelDepth, EDefaultSamplerStates::PointClamp);
		}

		m_passV2Tile8.BeginConstantUpdate();
		m_passV2Tile8.SetConstant(tileName, Vec4((float)(width - 1), (float)(height - 1), 0, 0), eHWSC_Pixel);
		m_passV2Tile8.Execute();

		if (m_passV2Tile32.IsDirty(m_v2ResourceGeneration, width, height))
		{
			static CCryNameTSCRC techTile32("MotionBlurV2Tile32");
			m_passV2Tile32.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2Tile32.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2Tile32.SetTechnique(pShader, techTile32, 0);
			m_passV2Tile32.SetRenderTarget(0, m_pTexV2Tile[0]);
			m_passV2Tile32.SetRenderTarget(1, m_pTexV2TileInfo[0]);
			m_passV2Tile32.SetState(GS_NODEPTHTEST);
			m_passV2Tile32.SetTextureSamplerPair(0, m_pTexV2Tile8, EDefaultSamplerStates::PointClamp);
		}

		m_passV2Tile32.BeginConstantUpdate();
		m_passV2Tile32.SetConstant(tileName, Vec4((float)(w8 - 1), (float)(h8 - 1), 0, 0), eHWSC_Pixel);
		m_passV2Tile32.SetConstant(halfName, halfParamsFull, eHWSC_Pixel);
		m_passV2Tile32.Execute();

		if (m_passV2Dilate.IsDirty(m_v2ResourceGeneration, width, height))
		{
			static CCryNameTSCRC techDilate("MotionBlurV2Dilate");
			m_passV2Dilate.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2Dilate.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2Dilate.SetTechnique(pShader, techDilate, 0);
			m_passV2Dilate.SetRenderTarget(0, m_pTexV2Tile[1]);
			m_passV2Dilate.SetRenderTarget(1, m_pTexV2TileInfo[1]);
			m_passV2Dilate.SetState(GS_NODEPTHTEST);
			m_passV2Dilate.SetTextureSamplerPair(0, m_pTexV2Tile[0], EDefaultSamplerStates::PointClamp);
			m_passV2Dilate.SetTexture(1, m_pTexV2TileInfo[0]);
		}

		m_passV2Dilate.BeginConstantUpdate();
		m_passV2Dilate.SetConstant(tileName, Vec4((float)(tileW - 1), (float)(tileH - 1), (float)dilateRadius, 0), eHWSC_Pixel);
		m_passV2Dilate.SetConstant(halfName, halfParamsFull, eHWSC_Pixel);
		m_passV2Dilate.Execute();

		if (bHalfRes)
		{
			if (m_passV2HalfMask.IsDirty(m_v2ResourceGeneration, width, height))
			{
				static CCryNameTSCRC techHalfMask("MotionBlurV2HalfMask");
				m_passV2HalfMask.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passV2HalfMask.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2HalfMask.SetTechnique(pShader, techHalfMask, 0);
				m_passV2HalfMask.SetRenderTarget(0, m_pTexV2TileHalf);
				m_passV2HalfMask.SetState(GS_NODEPTHTEST);
				m_passV2HalfMask.SetTextureSamplerPair(0, m_pTexV2TileInfo[1], EDefaultSamplerStates::PointClamp);
			}

			// A sample lands at most dilateRadius tiles from the pixel that takes it, that pixel
			// is at most one tile from a long one, and the bilinear tap reaches a texel further.
			m_passV2HalfMask.BeginConstantUpdate();
			m_passV2HalfMask.SetConstant(tileName, Vec4((float)(tileW - 1), (float)(tileH - 1), (float)(dilateRadius + 2), 0), eHWSC_Pixel);
			m_passV2HalfMask.SetConstant(halfName, halfParamsFull, eHWSC_Pixel);
			m_passV2HalfMask.Execute();
		}
	}

	{
		PROFILE_LABEL_SCOPE("MB2 FILTER");

		// Same source rule as the stock path: see the comments in Execute(). With the post
		// filter nothing writes the HDR target while it is the source - the filter and the
		// upsample write a target of their own, and the post filter reads only that - so the
		// HDR target is read as it is and the copy is not made.
		const bool bPostFilter = CRenderer::CV_r_MotionBlurPostFilter != 0;
		const bool bCopy = bCopyHDRTarget && !bPostFilter;
		if (bCopy)
		{
			m_passCopy.Execute(m_graphicsPipelineResources.m_pTexHDRTarget, m_graphicsPipelineResources.m_pTexSceneTargetR11G11B10F[0]);
		}

		CTexture* pSource = !bCopyHDRTarget ? m_graphicsPipelineResources.m_pTexHDRTargetPrev[RenderView()->GetCurrentEye()] :
		                    bCopy ? m_graphicsPipelineResources.m_pTexSceneTargetR11G11B10F[0] : m_graphicsPipelineResources.m_pTexHDRTarget;

		// With the post filter the result goes to a target of its own first, cleared so that
		// what the filter skipped reads as "not written".
		CTexture* pFiltered = m_pTexV2Filtered;
		CTexture* pFilterTarget = bPostFilter ? pFiltered : m_graphicsPipelineResources.m_pTexHDRTarget;

		if (bPostFilter)
		{
			CClearSurfacePass::Execute(pFiltered, Clr_Transparent);
		}

		if (bHalfRes)
		{
			PROFILE_LABEL_SCOPE("MB2 HALF");

			const int halfW = m_pTexV2HalfColor->GetWidth();
			const int halfH = m_pTexV2HalfColor->GetHeight();
			const Vec4 halfScreen((float)halfW, (float)halfH, 1.0f / (float)halfW, 1.0f / (float)halfH);
			const Vec4 lastTile((float)(tileW - 1), (float)(tileH - 1), 0, 0);

			if (m_passV2HalfDown.IsDirty(m_v2ResourceGeneration, pSource->GetTextureID(), width, height))
			{
				static CCryNameTSCRC techHalfDown("MotionBlurV2HalfDown");
				m_passV2HalfDown.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passV2HalfDown.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2HalfDown.SetTechnique(pShader, techHalfDown, 0);
				m_passV2HalfDown.SetRenderTarget(0, m_pTexV2HalfColor);
				m_passV2HalfDown.SetRenderTarget(1, m_pTexV2HalfVelDepth);
				m_passV2HalfDown.SetState(GS_NODEPTHTEST);
				m_passV2HalfDown.SetTextureSamplerPair(0, pSource, EDefaultSamplerStates::PointClamp);
				m_passV2HalfDown.SetTexture(1, m_pTexV2VelDepth);
				m_passV2HalfDown.SetTexture(2, m_pTexV2TileHalf);
			}

			m_passV2HalfDown.BeginConstantUpdate();
			m_passV2HalfDown.SetConstant(screenName, screenParams, eHWSC_Pixel);
			m_passV2HalfDown.SetConstant(tileName, lastTile, eHWSC_Pixel);
			m_passV2HalfDown.Execute();

			if (m_passV2HalfFilter.IsDirty(m_v2ResourceGeneration, width, height))
			{
				static CCryNameTSCRC techHalfFilter("MotionBlurV2HalfFilter");
				m_passV2HalfFilter.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passV2HalfFilter.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2HalfFilter.SetTechnique(pShader, techHalfFilter, 0);
				m_passV2HalfFilter.SetRenderTarget(0, m_pTexV2HalfFg[0]);
				m_passV2HalfFilter.SetRenderTarget(1, m_pTexV2HalfBg[0]);
				m_passV2HalfFilter.SetState(GS_NODEPTHTEST);
				m_passV2HalfFilter.SetTexture(0, m_pTexV2HalfColor);
				m_passV2HalfFilter.SetTexture(1, m_pTexV2HalfVelDepth);
				m_passV2HalfFilter.SetTexture(2, m_pTexV2Tile[1]);
				m_passV2HalfFilter.SetTexture(3, m_pTexV2TileInfo[1]);
				m_passV2HalfFilter.SetTexture(4, m_pTexV2TileHalf);
				m_passV2HalfFilter.SetSampler(0, EDefaultSamplerStates::LinearClamp);
			}

			m_passV2HalfFilter.BeginConstantUpdate();
			m_passV2HalfFilter.SetConstant(paramsName, mbParams, eHWSC_Pixel);
			m_passV2HalfFilter.SetConstant(screenName, halfScreen, eHWSC_Pixel);
			m_passV2HalfFilter.SetConstant(tileName, lastTile, eHWSC_Pixel);
			m_passV2HalfFilter.SetConstant(halfName, halfParamsHalf, eHWSC_Pixel);
			m_passV2HalfFilter.Execute();

			if (bPostFilter)
			{
				if (m_passV2HalfPostFilter.IsDirty(m_v2ResourceGeneration, width, height))
				{
					static CCryNameTSCRC techHalfPostFilter("MotionBlurV2HalfPostFilter");
					m_passV2HalfPostFilter.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
					m_passV2HalfPostFilter.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
					m_passV2HalfPostFilter.SetTechnique(pShader, techHalfPostFilter, 0);
					m_passV2HalfPostFilter.SetRenderTarget(0, m_pTexV2HalfFg[1]);
					m_passV2HalfPostFilter.SetRenderTarget(1, m_pTexV2HalfBg[1]);
					m_passV2HalfPostFilter.SetState(GS_NODEPTHTEST);
					m_passV2HalfPostFilter.SetTextureSamplerPair(0, m_pTexV2HalfFg[0], EDefaultSamplerStates::PointClamp);
					m_passV2HalfPostFilter.SetTexture(1, m_pTexV2HalfBg[0]);
					m_passV2HalfPostFilter.SetTexture(2, m_pTexV2TileHalf);
				}

				m_passV2HalfPostFilter.BeginConstantUpdate();
				m_passV2HalfPostFilter.SetConstant(tileName, lastTile, eHWSC_Pixel);
				m_passV2HalfPostFilter.Execute();
			}
		}

		if (m_passV2Filter.IsDirty(m_v2ResourceGeneration, pSource->GetTextureID(), width, height, bPostFilter))
		{
			static CCryNameTSCRC techFilter("MotionBlurV2Filter");
			m_passV2Filter.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passV2Filter.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passV2Filter.SetTechnique(pShader, techFilter, 0);
			m_passV2Filter.SetRenderTarget(0, pFilterTarget);
			m_passV2Filter.SetState(GS_NODEPTHTEST);
			m_passV2Filter.SetTexture(0, pSource);
			m_passV2Filter.SetTexture(1, m_pTexV2VelDepth);
			m_passV2Filter.SetTexture(2, m_pTexV2Tile[1]);
			m_passV2Filter.SetTexture(3, m_pTexV2TileInfo[1]);
			m_passV2Filter.SetSampler(0, EDefaultSamplerStates::LinearClamp);
		}

		m_passV2Filter.BeginConstantUpdate();
		m_passV2Filter.SetConstant(paramsName, mbParams, eHWSC_Pixel);
		m_passV2Filter.SetConstant(screenName, screenParams, eHWSC_Pixel);
		m_passV2Filter.SetConstant(tileName, Vec4((float)(tileW - 1), (float)(tileH - 1), bPostFilter ? 1.0f : 0.0f, 0), eHWSC_Pixel);
		m_passV2Filter.SetConstant(halfName, halfParamsFull, eHWSC_Pixel);
		m_passV2Filter.Execute();

		// The pixels the filter left to the half resolution path, into the same target
		if (bHalfRes)
		{
			const int nHalf = bPostFilter ? 1 : 0;

			if (m_passV2Upsample.IsDirty(m_v2ResourceGeneration, pSource->GetTextureID(), width, height, bPostFilter))
			{
				static CCryNameTSCRC techUpsample("MotionBlurV2Upsample");
				m_passV2Upsample.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passV2Upsample.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2Upsample.SetTechnique(pShader, techUpsample, 0);
				m_passV2Upsample.SetRenderTarget(0, pFilterTarget);
				m_passV2Upsample.SetState(GS_NODEPTHTEST);
				m_passV2Upsample.SetTexture(0, pSource);
				m_passV2Upsample.SetTexture(1, m_pTexV2VelDepth);
				m_passV2Upsample.SetTexture(2, m_pTexV2Tile[1]);
				m_passV2Upsample.SetTexture(3, m_pTexV2TileInfo[1]);
				m_passV2Upsample.SetTexture(4, m_pTexV2HalfFg[nHalf]);
				m_passV2Upsample.SetTexture(5, m_pTexV2HalfBg[nHalf]);
				m_passV2Upsample.SetTexture(6, m_pTexV2HalfVelDepth);
				m_passV2Upsample.SetSampler(0, EDefaultSamplerStates::LinearClamp);
			}

			m_passV2Upsample.BeginConstantUpdate();
			m_passV2Upsample.SetConstant(paramsName, mbParams, eHWSC_Pixel);
			m_passV2Upsample.SetConstant(screenName, screenParams, eHWSC_Pixel);
			m_passV2Upsample.SetConstant(tileName, Vec4((float)(tileW - 1), (float)(tileH - 1), bPostFilter ? 1.0f : 0.0f, 0), eHWSC_Pixel);
			m_passV2Upsample.SetConstant(halfName, halfParamsFull, eHWSC_Pixel);
			m_passV2Upsample.SetConstant(halfLastName, Vec4((float)(m_pTexV2HalfColor->GetWidth() - 1), (float)(m_pTexV2HalfColor->GetHeight() - 1), 0, 0), eHWSC_Pixel);
			m_passV2Upsample.Execute();
		}

		if (bPostFilter)
		{
			if (m_passV2PostFilter.IsDirty(m_v2ResourceGeneration, width, height))
			{
				static CCryNameTSCRC techPostFilter("MotionBlurV2PostFilter");
				m_passV2PostFilter.SetPrimitiveFlags(CRenderPrimitive::eFlags_None);
				m_passV2PostFilter.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2PostFilter.SetTechnique(pShader, techPostFilter, 0);
				m_passV2PostFilter.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTarget);
				m_passV2PostFilter.SetState(GS_NODEPTHTEST);
				m_passV2PostFilter.SetTextureSamplerPair(0, pFiltered, EDefaultSamplerStates::PointClamp);
			}

			m_passV2PostFilter.Execute();
		}
	}
}
