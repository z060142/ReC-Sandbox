// Copyright 2015-2021 Crytek GmbH / Crytek Group. All rights reserved.

#pragma once

#include "Common/GraphicsPipelineStage.h"
#include "Common/FullscreenPass.h"
#include "Common/UtilityPasses.h"

class CMotionBlurStage : public CGraphicsPipelineStage
{
public:
	static const EGraphicsPipelineStage StageID = eStage_MotionBlur;

	CMotionBlurStage(CGraphicsPipeline& graphicsPipeline)
		: CGraphicsPipelineStage(graphicsPipeline)
		, m_passPacking(&graphicsPipeline)
		, m_passTileGen1(&graphicsPipeline)
		, m_passTileGen2(&graphicsPipeline)
		, m_passNeighborMax(&graphicsPipeline)
		, m_passCopy(&graphicsPipeline)
		, m_passMotionBlur(&graphicsPipeline)
		, m_passV2Pack(&graphicsPipeline)
		, m_passV2Tile8(&graphicsPipeline)
		, m_passV2Tile32(&graphicsPipeline)
		, m_passV2Dilate(&graphicsPipeline)
		, m_passV2Filter(&graphicsPipeline)
		, m_passV2PostFilter(&graphicsPipeline)
		, m_passV2HalfMask(&graphicsPipeline)
		, m_passV2HalfDown(&graphicsPipeline)
		, m_passV2HalfFilter(&graphicsPipeline)
		, m_passV2HalfPostFilter(&graphicsPipeline)
		, m_passV2Upsample(&graphicsPipeline)
		, m_passV2AccumAdd(&graphicsPipeline)
		, m_passV2AccumBlend(&graphicsPipeline)
		, m_passV2AccumResolve(&graphicsPipeline) {}

	bool IsStageActive(EShaderRenderingFlags flags) const final
	{
		return CRenderer::CV_r_MotionBlur && !gRenDev->m_nDisableTemporalEffects;
	}

	void Execute();
	void Update() final;

private:
	float ComputeMotionScale();

	// r_MotionBlurMethod 1
	bool  PrepareV2Resources(int width, int height);
	bool  PrepareV2HalfResources(int width, int height);
	void  ExecuteV2(Matrix44A mViewProjPrev, bool bCopyHDRTarget, int vpWidth, int vpHeight, bool bHalfRes);

private:
	CFullscreenPass  m_passPacking;
	CFullscreenPass  m_passTileGen1;
	CFullscreenPass  m_passTileGen2;
	CFullscreenPass  m_passNeighborMax;
	CStretchRectPass m_passCopy;
	CFullscreenPass  m_passMotionBlur;

	// r_MotionBlurMethod 1. Its own textures: $Velocity is also read and written by the snow
	// stage after this one, so the stock one keeps its format and its content.
	CFullscreenPass      m_passV2Pack;
	CFullscreenPass      m_passV2Tile8;
	CFullscreenPass      m_passV2Tile32;
	CFullscreenPass      m_passV2Dilate;
	CFullscreenPass      m_passV2Filter;
	CFullscreenPass      m_passV2PostFilter;
	_smart_ptr<CTexture> m_pTexV2VelDepth;     // full resolution. xy: half extent of the smear (px), z: depth (m), w: length
	_smart_ptr<CTexture> m_pTexV2Tile8;        // 1/8. xy: longest velocity, zw: mean velocity
	_smart_ptr<CTexture> m_pTexV2Tile[2];      // 1/32, before and after the dilation. xy: primary, zw: secondary velocity
	_smart_ptr<CTexture> m_pTexV2TileInfo[2];  // 1/32. [0] xy: mean velocity, [1] x: class, y: primary length
	_smart_ptr<CTexture> m_pTexV2Filtered;     // full resolution, filter output on its way to the post filter. a: blur amount, 0 = not written
	int                  m_v2ResourceGeneration = 0;

	// Frames since each group of textures was last used. Update() gives the memory of a group
	// back when that is long ago; the next use creates it again.
	enum EV2Group { eV2Group_Core, eV2Group_Half, eV2Group_Accum, eV2Group_Count };
	enum { eV2ReleaseAfterFrames = 120 };
	int                  m_v2IdleFrames[eV2Group_Count] = {};

	// Shutter open longer than a frame: the blurred frames of the shutter time, averaged. A slot holds the
	// mean of a few frames in a row, so that eight of them cover any shutter time.
	enum { eV2AccumSlots = 8 };
	bool  PrepareV2AccumResources(int width, int height);
	void  ExecuteV2Accumulate(float frames, bool bCut);
	CFullscreenPass      m_passV2AccumAdd;
	CFullscreenPass      m_passV2AccumBlend;
	CFullscreenPass      m_passV2AccumResolve;
	_smart_ptr<CTexture> m_pTexV2Accum[eV2AccumSlots];
	_smart_ptr<CTexture> m_pTexV2AccumFrame;                  // this frame alone, when its slot holds more than it
	float                m_v2AccumCount[eV2AccumSlots] = {};  // frames in each slot
	int                  m_v2AccumSlot = 0;                   // the one being filled
	int                  m_v2AccumFrame = -1;                 // frame of the last call
	int                  m_v2AccumGeneration = 0;
	float                m_v2MotionScale = 1.0f;              // what the pack pass stretches a frame's movement by

	// r_MotionBlurHalfRes: tiles with a long trail are filtered at half resolution, as two layers
	// (what smears over the pixel, and the pixel's own layer), and put back over the full
	// resolution picture.
	CFullscreenPass      m_passV2HalfMask;
	CFullscreenPass      m_passV2HalfDown;
	CFullscreenPass      m_passV2HalfFilter;
	CFullscreenPass      m_passV2HalfPostFilter;
	CFullscreenPass      m_passV2Upsample;
	_smart_ptr<CTexture> m_pTexV2TileHalf;      // 1/32. x: a long tile is next to this one, y: a long tile's samples can land here
	_smart_ptr<CTexture> m_pTexV2HalfColor;     // 1/2. Source colour of the nearest surface in each 2x2 block
	_smart_ptr<CTexture> m_pTexV2HalfVelDepth;  // 1/2. As $MBVelDepth, lengths in half resolution pixels
	_smart_ptr<CTexture> m_pTexV2HalfFg[2];     // 1/2, before and after the post filter. rgb: what smears over the pixel, premultiplied, a: its opacity
	_smart_ptr<CTexture> m_pTexV2HalfBg[2];     // 1/2, before and after the post filter. rgb: the pixel's own layer, a: blur amount
};
