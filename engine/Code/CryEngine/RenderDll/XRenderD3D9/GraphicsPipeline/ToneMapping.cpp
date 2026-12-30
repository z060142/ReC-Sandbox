// Copyright 2016-2021 Crytek GmbH / Crytek Group. All rights reserved.

#include "StdAfx.h"
#include "ToneMapping.h"
#include "ColorGrading.h"
#include "Bloom.h"
#include "SunShafts.h"
#include "Sky.h"
#include "VolumetricClouds.h"
#include "DepthOfField.h"
#include "D3DPostProcess.h"
#include "SceneReferredExport.h"

#include <Common/RenderDisplayContext.h>
// The shared definition of the display chain's two 1D curves (S10 item 3b). Used here only for
// the axis constant the shader is fed; the exporter uses the interpolator itself.
#include <CryRenderer/SceneReferredCurves.h>

// Mechanical light loss of the field-dependent pupil, packed for HDRVignetteParams
// (.y = barrel offset per unit field height, .z = barrel radius, .w = diagnostic flag).
//
// This is the ONE place the loss is applied: the pupil is clipped by the barrel whether or not
// a pixel is in focus, so it belongs to the whole picture and not just to the blurred parts.
// The gather only reshapes its kernel and the splat divides its deposit back out, precisely so
// that this term is not counted a second time.
//
// The values are read straight off the post effect params rather than through
// CDepthOfField::GetParams(), which advances the time-of-day focus smoother on every call and
// must stay at one call per frame (see the warning in DepthOfField.h).
static Vec4 ResolveVignetteParams()
{
	const float fAmount = clamp_tpl(CRenderer::CV_r_HDRVignetteAmount, 0.0f, 4.0f);

	CPostEffectsMgr* pPostMgr = PostEffectMgr();
	if (!pPostMgr)
		return Vec4(fAmount, 0.0f, 1.0f, 0.0f);

	CEffectParam* pCatEye = pPostMgr->GetByName("Dof_User_CatEye");
	CEffectParam* pPupilScale = pPostMgr->GetByName("Dof_User_PupilScale");
	if (!pCatEye || !pPupilScale)
		return Vec4(fAmount, 0.0f, 1.0f, 0.0f);

	// Only the barrel geometry matters here: coma and astigmatism redistribute light inside the
	// pupil, they do not block any of it.
	const Vec4 vFieldPupil = CDepthOfFieldStage::ResolveFieldPupil(pCatEye->GetParam(), pPupilScale->GetParam(), 0.0f, 0.0f);

	return Vec4(fAmount, vFieldPupil.x, vFieldPupil.y, (CRenderer::CV_r_DofFieldDebug > 0) ? 1.0f : 0.0f);
}

// The EV100 at which CE's ComputeExposure() returns exactly 1.0:
//     exposure = (LIGHT_UNIT_SCALE / 1.2) * 2^-EV100 == 1  <=>  EV100 = log2(LIGHT_UNIT_SCALE / 1.2)
// = log2(10000 / 1.2) = 13.0245867. Used to pin the tone map to unit exposure on the
// scene-referred path, where the exposure has already been applied to the scene data
// (SceneReferredSpec.md D3/D6, decisions/s1-exposure-constant.md).
static const float kSceneReferredUnityEV = 13.0245867f;

// ---------------------------------------------------------------------------
// S8 - the ATMOSPHERIC CONDITION on the screen-space sun shafts
// (decisions/s8-sun-shafts-condition.md approach A, research/s8-sun-shafts-condition.md).
//
// A crepuscular ray is not a property of a bright sun. It is single scattering along the view
// ray, L = INTEGRAL sigma_s * p(theta) * E_perp * V dx, and every one of those four factors can
// be zero. CE's screen-space effect implements none of them: p(theta) is approximated by the
// radial falloff around the sun's screen position, E_perp was restored by S2, V is a
// brightness-and-depth heuristic - and sigma_s, the one that decides whether the phenomenon
// EXISTS, is simply absent. So the stock effect paints rays on a bone-dry cloudless day at
// whatever RaysAmount the level authored, which is the user's round-3 observation.
//
// Clear air to fog is a factor of 50-1000 in sigma_s; a 100 m beam in clear air is about 4 % of
// the sky it is drawn against, which is below the threshold at which anyone sees structure in a
// soft gradient. That is the whole dynamic range of the effect, and there was no term carrying
// any of it.
//
// The proxy: the fog system's own scattering coefficient at the camera, which is already on the
// render thread in per-metre units. Both SRenderViewShaderConstants members hold
// log2(e) * sigma at the viewer's height (D3DHWShader.cpp sGetVolumetricFogParams and
// sGetVolumetricFogHeightDensityParams, both of which apply the editor's x 0.01), and both are
// published UNCONDITIONALLY by the TOD - so this needs no new constant, no new plumbing and no
// dependency on whether volumetric fog is actually rendering. e_VolumetricFog only selects WHICH
// of the two systems is the one in force.
//
// The condition is the optical depth over a reference beam, saturating:
//     cond = 1 - exp(-sigma_s * L_ref)
// L_ref is the one invented number here and is labelled as one: no engine anywhere gives a
// screen-space shaft a physical formulation to borrow a value from. See
// r_ShaftAtmosphereRefLength and SceneReferredCalibration.md 3.
//
// Where this proxy is WRONG, on the record: it is the density AT THE CAMERA, not along the beam
// (a camera above a ground-fog layer reads as clear), local fog volumes never reach the global
// parameters, and there is still no occluder test. The hybrid with volumetric fog's real froxel
// shafts (approach C) has none of those problems and is the destination; this scalar is the part
// of it that can be had for one multiply.
// ---------------------------------------------------------------------------
struct SShaftAtmosphereCondition
{
	float sigmaS       = 0.0f;   //!< scattering coefficient at the camera, per metre
	float visibilityKm = 0.0f;   //!< Koschmieder visual range 3.912 / sigma_e, km
	float condition    = 1.0f;   //!< the multiplier applied to the shaft composite
	bool  bActive      = false;  //!< false = the shafts were left at the authored amount
};

static SShaftAtmosphereCondition ResolveShaftAtmosphereCondition(const CRenderView* pRenderView)
{
	SShaftAtmosphereCondition result;

	if (CRenderer::CV_r_ShaftAtmosphereCondition == 0 || pRenderView == nullptr)
		return result;

	const SRenderViewShaderConstants& PF = pRenderView->GetShaderConstants();

	// Which fog system is the one describing this scene's air. e_VolumetricFog is
	// VF_REQUIRE_APP_RESTART, so this cannot change under us mid-session.
	ICVar* pVolFogVar = gEnv->pConsole ? gEnv->pConsole->GetCVar("e_VolumetricFog") : nullptr;
	const bool bVolFog = (pVolFogVar != nullptr && pVolFogVar->GetIVal() != 0);

	// Both are log2(e) * sigma; divide the log2(e) back out exactly as the shaders do
	// (VolumeLighting.cfi). The result is extinction, per metre, at the viewer's height.
	const float kInvLog2e = 1.0f / 1.44269502f;
	const float sigmaE = max(0.0f, (bVolFog ? PF.pVolumetricFogHeightDensityParams.y
	                                        : PF.pVolumetricFogParams.y) * kInvLog2e);

	// Scattering is nearly all of extinction for water droplets and most aerosols (single-scatter
	// albedo 0.85-1.0); soot is the exception and CE has no parameter for it. VOLFOG2_INSCATTER is
	// the only albedo-shaped knob the engine exposes, default 1.0, so it doubles as the albedo for
	// both fog systems - which at every stock preset is a multiply by one. Clamped to [0,1]
	// because an albedo above 1 is not a thing, whatever the slider allows.
	const float albedo = clamp_tpl(PF.pVolumetricFogScatteringParams.x, 0.0f, 1.0f);

	result.sigmaS = sigmaE * albedo;

	// Koschmieder, for the debug readout only - it is a property of extinction, not of scattering,
	// so it is computed from sigmaE before the albedo.
	result.visibilityKm = (sigmaE > 1e-9f) ? (3.912f / sigmaE) * 0.001f : 1e6f;

	const float refLength = max(0.0f, CRenderer::CV_r_ShaftAtmosphereRefLength);
	result.condition = 1.0f - expf(-result.sigmaS * refLength);
	result.bActive = true;

	return result;
}

// ---------------------------------------------------------------------------
// The camera stage's white balance (SceneReferredSpec.md S5).
//
// WB is the CAMERA'S SETTING, not a description of the scene: the scene is lit at whatever it is
// lit at, and the camera is told what to call white. So the transform is a chromatic adaptation
// FROM the temperature the camera is set to TOWARDS the neutral setting - which is why 3200 K in
// daylight comes out blue and 8000 K comes out warm, exactly as a stills camera does.
//
// The neutral is 6500 K + tint 0 evaluated through THIS SAME locus, not a tabulated D65. That
// makes the neutral setting an exact identity by construction (source white == destination white
// -> the adaptation is the identity matrix to the last bit) instead of an identity to six
// decimals, which is what "6500 = no-op" has to mean if the switch is to be provable.
//
// CCT -> xy is Kim et al.'s cubic fit to the Planckian locus (1667..25000 K), the formula
// Resolve, Nuke and every camera pipeline use. Tint is a Duv offset perpendicular to the locus
// in the CIE 1960 UCS, the space Duv is defined in; positive tint is magenta (below the locus),
// negative is green, matching the sign convention of every grading tool.
// ---------------------------------------------------------------------------
namespace
{

//! AP1 (ACEScg primaries) -> CIE XYZ with the ACES D60 white. Verified against PyOpenColorIO
//! 2.5 by tools/ocio-bake/verify_matrices.py; the same numbers CommonMath.cfi carries.
static const Matrix33 kAP1ToXYZ(
	0.66245418f, 0.13400421f, 0.15618769f,
	0.27222872f, 0.67408177f, 0.05368952f,
	-0.00557465f, 0.00406073f, 1.01033910f);

//! Bradford cone response, the chromatic adaptation transform D5 names.
static const Matrix33 kBradford(
	0.8951f, 0.2664f, -0.1614f,
	-0.7502f, 1.7135f, 0.0367f,
	0.0389f, -0.0685f, 1.0296f);

//! Kim et al. (2002) cubic fit to the Planckian locus.
static Vec2 CCTToXY(float kelvin)
{
	const float T = clamp_tpl(kelvin, 1667.0f, 25000.0f);
	const float invT = 1.0f / T;
	const float invT2 = invT * invT;
	const float invT3 = invT2 * invT;

	const float x = (T <= 4000.0f)
		? (-0.2661239e9f * invT3 - 0.2343589e6f * invT2 + 0.8776956e3f * invT + 0.179910f)
		: (-3.0258469e9f * invT3 + 2.1070379e6f * invT2 + 0.2226347e3f * invT + 0.240390f);

	const float x2 = x * x;
	const float x3 = x2 * x;

	float y;
	if (T <= 2222.0f)
		y = -1.1063814f * x3 - 1.34811020f * x2 + 2.18555832f * x - 0.20219683f;
	else if (T <= 4000.0f)
		y = -0.9549476f * x3 - 1.37418593f * x2 + 2.09137015f * x - 0.16748867f;
	else
		y = 3.0817580f * x3 - 5.87338670f * x2 + 3.75112997f * x - 0.37001483f;

	return Vec2(x, y);
}

static Vec2 XYToUV1960(const Vec2& xy)
{
	const float d = -2.0f * xy.x + 12.0f * xy.y + 3.0f;
	return Vec2(4.0f * xy.x / d, 6.0f * xy.y / d);
}

static Vec2 UV1960ToXY(const Vec2& uv)
{
	const float d = 2.0f * uv.x - 8.0f * uv.y + 4.0f;
	return Vec2(3.0f * uv.x / d, 2.0f * uv.y / d);
}

//! The white point for a (Kelvin, tint) camera setting, as XYZ normalised to Y = 1.
//! tint is -1..1; full scale is a Duv of 0.03, which is far past anything a shoot uses and
//! still short of leaving the region the locus fit is valid in.
static Vec3 CameraWhiteXYZ(float kelvin, float tint)
{
	Vec2 xy = CCTToXY(kelvin);

	if (fabsf(tint) > 1e-6f)
	{
		// The normal to the locus, taken from a finite difference along it. Duv is signed
		// positive ABOVE the locus (green); the tint control is signed positive toward magenta,
		// hence the minus.
		const Vec2 uv0 = XYToUV1960(CCTToXY(kelvin * 0.999f));
		const Vec2 uv1 = XYToUV1960(CCTToXY(kelvin * 1.001f));
		Vec2 tangent(uv1.x - uv0.x, uv1.y - uv0.y);
		const float len = sqrtf(tangent.x * tangent.x + tangent.y * tangent.y);
		if (len > 1e-9f)
		{
			tangent.x /= len;
			tangent.y /= len;
			const Vec2 normal(-tangent.y, tangent.x);
			Vec2 uv = XYToUV1960(xy);
			uv.x += normal.x * (-0.03f * tint);
			uv.y += normal.y * (-0.03f * tint);
			xy = UV1960ToXY(uv);
		}
	}

	const float y = max(xy.y, 1e-6f);
	return Vec3(xy.x / y, 1.0f, (1.0f - xy.x - xy.y) / y);
}

//! The Bradford adaptation from white src to white dst, expressed in the working space (AP1).
//! Returns the identity when the two whites coincide, which is what makes the neutral setting a
//! true no-op rather than a near-one.
static Matrix33 ResolveWhiteBalanceMatrix(float kelvin, float tint, bool bEnabled)
{
	Matrix33 identity;
	identity.SetIdentity();

	if (!bEnabled)
		return identity;

	const Vec3 src = CameraWhiteXYZ(kelvin, tint);
	const Vec3 dst = CameraWhiteXYZ(6500.0f, 0.0f);

	if (src.IsEquivalent(dst, 1e-9f))
		return identity;

	const Vec3 coneSrc = kBradford * src;
	const Vec3 coneDst = kBradford * dst;

	Matrix33 scale;
	scale.SetIdentity();
	scale.m00 = coneDst.x / max(coneSrc.x, 1e-9f);
	scale.m11 = coneDst.y / max(coneSrc.y, 1e-9f);
	scale.m22 = coneDst.z / max(coneSrc.z, 1e-9f);

	const Matrix33 catXYZ = kBradford.GetInverted() * scale * kBradford;

	// XYZ in, XYZ out; the shader multiplies AP1 values, so the adaptation is conjugated by the
	// primaries matrix. AP1 (1,1,1) is preserved exactly at the neutral setting because the
	// adaptation itself is the identity there, whatever the primaries.
	return kAP1ToXYZ.GetInverted() * catXYZ * kAP1ToXYZ;
}

} // namespace

void CToneMappingStage::Execute()
{
	FUNCTION_PROFILER_RENDERER();
	PROFILE_LABEL_SCOPE("TONEMAPPING");

	CSunShaftsStage* pSunShaftsStage = m_graphicsPipeline.GetStage<CSunShaftsStage>();
	CBloomStage* pBloomStage = m_graphicsPipeline.GetStage<CBloomStage>();
	CColorGradingStage* pColorGradingStage = m_graphicsPipeline.GetStage<CColorGradingStage>();

	bool bColorGradingEnabled = pColorGradingStage->IsStageActive(EShaderRenderingFlags(0));
	bool bSunShaftsEnabled = pSunShaftsStage->IsStageActive(EShaderRenderingFlags(0));
	bool bBloomEnabled = pBloomStage->IsStageActive(EShaderRenderingFlags(0));
	bool bApplyDithering = CRenderer::CV_r_HDRDithering && CRenderer::CV_r_PostProcess;
	// (r_HDRVignetting used to gate the dead SAMPLE2 flag below and has no reader left; the
	// vignette strength travels in HDRVignetteParams.x, from r_HDRVignetteAmount.)

	// D14 (SceneReferredSpec.md): the scene-referred path takes its exposure from the cinematic
	// camera and must do so whatever r_HDREyeAdaptationMode says. The engine default is 2, the
	// legacy Krawczyk path, which reads hdrSetupParams[4] and silently ignores every EV the
	// camera writes - the sample project only works today because its .cryproject happens to set
	// 1. Rather than have the plugin write that global VF_DUMPTODISK cvar (ClearSavedBaselines()
	// would drop the latch on entering game mode and it would never be restored), the stage grows
	// a third branch and the cvar keeps its full meaning for the stock path.
	//
	// FOR S0 THIS BRANCH IS DELIBERATELY IDENTICAL TO MODE 1: the same EV-based exposure out of
	// hdrSetupParams[3], the same shader permutation. Nothing about the picture changes yet -
	// this item only decides WHERE the exposure comes from, so that S1 has exactly one place to
	// replace with the camera's pre-exposure and nothing else has to move.
	// Three gates, not one, because the bisection cvar r_SceneReferredStage has to be able to
	// stop between them (r_SceneReferredStage documentation in RendererCVars.cpp):
	//   bSceneReferred      - stage 3. THE HDRFinalPass permutation bit (SAMPLE0). It selects the
	//                         additive pre-curve sun-shaft composite (S2) AND the body of the
	//                         output transform (S4) in one flag, because the shader ties them; it
	//                         is therefore raised at the earlier of the two stages and the LUTs
	//                         below simply report size 0 until stage 5.
	//   bSceneReferredExp   - stage 2. The pre-exposure is already in the data, so the tone map
	//                         must apply none of its own (S1).
	//   bSceneReferredLook  - stage 5. The ODT and look LUTs and the colour-chart skip (S4/S5/D9).
	const bool bSceneReferred = CRendererResources::IsSceneReferredStage(3);
	const bool bSceneReferredExp = CRendererResources::IsSceneReferredStage(2);
	const bool bSceneReferredLook = CRendererResources::IsSceneReferredStage(5);

	// S6's export tap. The exporter hands back a ring slot to write this frame into, or nullptr
	// when nothing is armed - which is every frame in normal use, and the whole feature then costs
	// one branch. Only the GRADED tap changes this pass: it is an extra SV_Target1 write under
	// %_RT_SAMPLE2. The negative tap is a blit of $HDRTarget after the pass and needs no
	// permutation at all.
	CSceneReferredExport& exporter = CSceneReferredExport::Get();
	CTexture* pExportTex = CRendererResources::IsSceneReferredStage(6)
		? exporter.BeginFrame(m_graphicsPipeline,
		                      m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth(),
		                      m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight())
		: nullptr;
	const bool bExportGraded = pExportTex && exporter.WantsGradedTap();

	// The display chain's two LUTs. ccam parsed the .cube files and uploaded the 3D textures; all
	// that arrives here is a texture ID, resolved the same way the colour grading stage resolves
	// its identity chart. A size of 0 means the slot is empty - a legitimate answer for the look
	// (D10) and a visible mistake for the output transform (D13), and the shader treats them so.
	CTexture* pLmtTex = CRendererResources::s_ptexWhite3D;
	CTexture* pOdtTex = CRendererResources::s_ptexWhite3D;
	float fLmtSize = 0.0f;
	float fOdtSize = 0.0f;
	// The two 1D curves (S10 item 3b) travel as ONE N x 1 fp16 texture - R the master curve, G the
	// Sat vs Sat multiplier - resolved by exactly the same rule as the two 3D LUTs above: a size
	// of 0 means neither curve is in the picture and the shader issues no fetch at all. The 2D
	// stand-in is s_ptexWhite (not White3D) because this one is a Texture2D.
	CTexture* pCurveTex = CRendererResources::s_ptexWhite;
	float fCurveSize = 0.0f;
	if (bSceneReferredLook)
	{
		if (CPostEffectsMgr* pPostMgr = PostEffectMgr())
		{
			const auto resolveLut = [](CEffectParam* pId, CEffectParam* pSize, CTexture*& pTex, float& fSize)
			{
				if (!pId || !pSize)
					return;
				const int nId = (int)pId->GetParam();
				const float size = pSize->GetParam();
				// Both have to be there. A texture that went away under a still-published ID is
				// the one case that would sample garbage rather than nothing.
				if (nId <= 0 || size < 2.0f)
					return;
				CTexture* pCandidate = CTexture::GetByID(nId);
				if (!CTexture::IsTextureExist(pCandidate))
					return;
				pTex = pCandidate;
				fSize = size;
			};

			resolveLut(pPostMgr->GetLutLMTParam(), pPostMgr->GetLutLMTSizeParam(), pLmtTex, fLmtSize);
			resolveLut(pPostMgr->GetLutODTParam(), pPostMgr->GetLutODTSizeParam(), pOdtTex, fOdtSize);
			resolveLut(pPostMgr->GetCurveLutParam(), pPostMgr->GetCurveLutSizeParam(), pCurveTex, fCurveSize);
		}
	}

	CShader* pShader = CShaderMan::s_shHDRPostProcess;
	CTexture* pSunShaftsTex = CRendererResources::s_ptexBlack;
	CTexture* pColorChartTex = CRendererResources::s_ptexBlack;

	if (bSunShaftsEnabled)
		pSunShaftsTex = pSunShaftsStage->GetFinalOutputRT();

	if (bColorGradingEnabled)
	{
		if (CTexture* pColorChartTexTentative = pColorGradingStage->GetColorChart())
			pColorChartTex = pColorChartTexTentative;
		else
			bColorGradingEnabled = false;
	}

	// Bit 13: the scene-referred branch. It has to be in the mask or the pass is not marked dirty
	// when the switch flips and the old permutation keeps running (r_HDRDebug occupies bits 9-12).
	int featureMask = ((int)bSunShaftsEnabled << 1) | ((int)bColorGradingEnabled << 2) | ((int)bBloomEnabled << 3) |
	                  ((CRenderer::CV_r_HDREyeAdaptationMode & 0xF) << 5) | ((CRenderer::CV_r_HDRDebug & 0xF) << 9) |
	                  ((int)bSceneReferred << 13) | ((int)bExportGraded << 14) |
	                  ((int)bSceneReferredExp << 15) | ((int)bSceneReferredLook << 16);

	if (m_passToneMapping.IsDirty(featureMask, pSunShaftsTex->GetTextureID(), pColorChartTex->GetTextureID(), CRendererResources::s_ptexCurLumTexture->GetTextureID(),
	                              pLmtTex->GetTextureID(), pOdtTex->GetTextureID(), pCurveTex->GetTextureID(),
	                              bExportGraded ? pExportTex->GetTextureID() : 0))
	{
		uint64 rtMask = 0;
		if (bSceneReferred)
		{
			// Scene-referred exposure. S0: the EV path, so SAMPLE4 stays clear exactly as it does
			// in mode 1 and the shader keeps using ComputeExposure(). S1 replaces this branch.
			//
			// S2 claims SAMPLE0 as THE scene-referred permutation of HDRFinalPass. It selects the
			// additive, pre-curve sun-shaft composite instead of the stock post-saturate headroom
			// blend (decisions/s2-sun-shafts.md approach A) and it is the same bit S4's output
			// transform will branch the body of FilmMapping on, which is why it is spent here and
			// not on the exposure - S1 pinned that with a constant precisely so this bit stayed
			// free. One extra permutation of one fullscreen pass.
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE0];
		}
		else if (!bSceneReferredExp && CRenderer::CV_r_HDREyeAdaptationMode == 2)
		{
			// !bSceneReferredExp as well: between stages 2 and 3 the exposure constant below is
			// already pinned to unity, and the Krawczyk branch reads .y/.z as min and max
			// EXPOSURE rather than as an EV window - a silently wrong picture. Below stage 2
			// nothing has moved and this is the stock test.
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE4];
		}
		// D9: the colour chart is part of the stock LDR stage and is skipped whole under the
		// switch. Not setting the flag rather than binding an identity chart - the fetch and the
		// lerp go away with it, and the chart pipeline keeps running so that turning ccam off
		// restores the stock look without a rebuild.
		if (bColorGradingEnabled && !bSceneReferredLook)
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE1];
		// SAMPLE2 used to be set here for vignetting and was read NOWHERE: the gate was inverted
		// at some point and the strength constant (HDRVignetteParams.x) replaced it entirely.
		// It cost a permutation axis of this pass for nothing. Removing it invalidates every
		// cached HDRFinalPass variant, the stock ones included - which S4 does anyway - and
		// changes no pixel on either path.
		if (bBloomEnabled)
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE3];
		if (bSunShaftsEnabled)
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE5];
		if (bApplyDithering)
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE6];
		// SAMPLE2 is the S6 export permutation - the bit S4 freed when it removed the dead
		// vignette gate. With it clear the shader declares one output and this pass binds one
		// render target, exactly as it did before S6 existed.
		if (bExportGraded)
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE2];

		// TODO: CPostEffectContext::GetDstBackBufferTexture() pre-EnableAltBackBuffer()
		static CCryNameTSCRC techToneMapping("HDRFinalPass");
		m_passToneMapping.SetTechnique(pShader, techToneMapping, rtMask);
		m_passToneMapping.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexDisplayTargetDst);
		// Slot 1 is the pre-ODT value, bound ONLY while a graded capture is armed: both because
		// MaxRendertargetCount is 4 and one of them is not free to spend permanently, and because
		// an unbound SV_Target1 with the permutation still set is the silent failure the
		// featureMask bit above exists to prevent.
		m_passToneMapping.SetRenderTarget(1, bExportGraded ? pExportTex : nullptr);
		m_passToneMapping.SetState(GS_NODEPTHTEST);
		m_passToneMapping.SetFlags(CPrimitiveRenderPass::ePassFlags_RequireVrProjectionConstants);
		m_passToneMapping.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants);	// Enables reflection constants addition in the shader

		CTexture* pBloomTex = bBloomEnabled ? m_graphicsPipelineResources.m_pTexHDRFinalBloom : CRendererResources::s_ptexBlack;

		m_passToneMapping.SetSampler(0, EDefaultSamplerStates::LinearClamp);
		m_passToneMapping.SetTexture(0, m_graphicsPipelineResources.m_pTexHDRTarget);
		m_passToneMapping.SetTexture(1, CRendererResources::s_ptexCurLumTexture);
		m_passToneMapping.SetTexture(2, pBloomTex);
		m_passToneMapping.SetTexture(7, CRendererResources::s_ptexVignettingMap);
		m_passToneMapping.SetTexture(8, pColorChartTex);
		m_passToneMapping.SetTexture(9, pSunShaftsTex);

		// The display chain's LUTs. Bound unconditionally, because the branch inside the shader
		// is dynamic (a constant compare, not a permutation) and an unbound Texture3D would be a
		// hole in the resource set even on the frames the sample is skipped. White3D is the
		// harmless stand-in: 1x1x1, and never sampled while the size constant says 0.
		//
		// s1 is a NEW sampler slot. s0's LinearClamp already clamps on all three axes - every
		// default sampler state sets address W explicitly - so this is the same state on its own
		// slot rather than a new state; the 2D fetches keep s0 and the LUT keeps s1, which means
		// neither can be changed by accident for the other's sake.
		m_passToneMapping.SetTexture(3, pLmtTex);
		m_passToneMapping.SetTexture(4, pOdtTex);
		m_passToneMapping.SetSampler(1, EDefaultSamplerStates::LinearClamp);

		// The 1D curve LUT (S10 item 3b), on the same terms: bound unconditionally because the
		// branch in the shader is a constant compare and not a permutation, with s_ptexWhite as
		// the harmless 2D stand-in on the frames the size constant says 0. Its own sampler slot
		// for the same reason s1 is not s0 - the state is identical, but a slot per consumer means
		// neither can be retuned for the other's sake.
		m_passToneMapping.SetTexture(5, pCurveTex);
		m_passToneMapping.SetSampler(2, EDefaultSamplerStates::LinearClamp);

		m_passToneMapping.SetRequireWorldPos(true);
		m_passToneMapping.SetRequirePerViewConstantBuffer(true);
	}

	static CCryNameR eyeAdaptationName("HDREyeAdaptation");
	static CCryNameR vignetteParamsName("HDRVignetteParams");
	static CCryNameR filmCurveName("HDRFilmCurve");
	static CCryNameR colorBalanceName("HDRColorBalance");
	static CCryNameR bloomColorName("HDRBloomColor");
	static CCryNameR shaftsSunColName("SunShafts_SunCol");

	m_passToneMapping.BeginConstantUpdate();

	Vec4 hdrSetupParams[5];
	gEnv->p3DEngine->GetHDRSetupParams(hdrSetupParams);

	// The second read site. It must agree with the static flag above: feeding hdrSetupParams[3]
	// (EV min, EV max, EV auto compensation) to the Krawczyk branch, which reads .y/.z as min and
	// max EXPOSURE, is a silently wrong picture rather than a crash.
	Vec4 eyeAdaptationParams;
	if (bSceneReferredExp)
	{
		// S1: the exposure is already IN the data. It was applied on the light side, at the five
		// m_fAdaptedSceneScaleLBuffer sites and their companions, from the value the camera
		// published (CD3D9Renderer::LatchSceneReferredExposure), so the tone map must apply none
		// of its own or the frame is exposed twice.
		//
		// ComputeExposure() is made to return exactly 1 instead of being branched around. Its
		// result is (LIGHT_UNIT_SCALE / 1.2) * 2^-EV100 with EV100 clamped to [.x, .y], so
		// collapsing the window onto EV_unity = log2(LIGHT_UNIT_SCALE / 1.2) = 13.0246 makes it
		// unity whatever the meter reports, and .z = 0 removes the :807 scene-key tilt with it.
		// This is a constant, not a shader edit: HDRFinalPass has exactly one free static flag
		// (SAMPLE0) and S4 needs it for the output transform, so spending a permutation here to
		// save four ALU would be paying twice. Off the switch not one constant moves.
		//
		// The engine's measure passes keep running - SSR and the film grain bind their textures -
		// only their exposure is no longer consumed.
		eyeAdaptationParams = Vec4(kSceneReferredUnityEV, kSceneReferredUnityEV, 0.0f, 1.0f);
	}
	else
	{
		eyeAdaptationParams = (CRenderer::CV_r_HDREyeAdaptationMode == 2) ? hdrSetupParams[4] : hdrSetupParams[3];
	}

	m_passToneMapping.SetConstant(eyeAdaptationName, eyeAdaptationParams, eHWSC_Pixel);
	m_passToneMapping.SetConstant(vignetteParamsName, ResolveVignetteParams(), eHWSC_Pixel);
	m_passToneMapping.SetConstant(filmCurveName, hdrSetupParams[0], eHWSC_Pixel);
	m_passToneMapping.SetConstant(colorBalanceName, hdrSetupParams[2], eHWSC_Pixel);
	m_passToneMapping.SetConstant(bloomColorName, hdrSetupParams[1] * Vec4(Vec3(1.0f / 8.0f), 1.0f), eHWSC_Pixel); // Division by 8.0f was done in shader before, remove this at some point

	// Reset before the branch so that r_HDRDebug 1 never reports a stale condition from a frame
	// that had shafts to one that does not.
	m_shaftCondSigmaS = 0.0f;
	m_shaftCondVisibilityKm = 0.0f;
	m_shaftCondition = 1.0f;
	m_shaftRaysAmount = 0.0f;
	m_bShaftCondActive = false;

	Vec4 shaftsSunCol(0, 0, 0, 0);
	if (bSunShaftsEnabled)
	{
		Vec4 sunShaftParams[2];
		pSunShaftsStage->GetCompositionParams(sunShaftParams[0], sunShaftParams[1]);
		Vec3 sunColor = gEnv->p3DEngine->GetSunColor();

		// Normalize() throws the sun's magnitude away and keeps only its hue as a unit vector, so
		// on the stock path a white sun is (0.577, 0.577, 0.577) whatever the time of day, and
		// shaft brightness is SunShafts_RaysAmount and nothing else. That is a workaround for the
		// UNORM working set, not a rendering decision (research/s2-sun-shafts.md section 3): with
		// unclamped HDR sun values, multiplying a [0,1] mask by the raw sun colour would saturate
		// instantly and make the amount slider useless.
		//
		// The scene-referred path has an fp16 working set and composites before the tone curve,
		// so the magnitude can be kept - and must be, or the shafts are the one thing in the
		// frame that does not follow the aperture. The amount keeps its meaning exactly: it is
		// the fraction of the sun that the shafts carry. Its useful VALUE changes, because it is
		// now a scattering coefficient rather than a display fraction; see
		// docs/SceneReferredCalibration.md section 3.
		//
		// E3DPARAM_SUN_COLOR is the UNEXPOSED sun: the pre-exposure is applied one level down, in
		// CRenderView::GetSunLightColor(), which this does not go through. So the latched scale is
		// applied here by hand - the same value the lights used this frame - and the shafts then
		// follow T-stop, ND and the whole exposure triangle continuously, like everything else in
		// the frame.
		if (!bSceneReferred)
			sunColor.Normalize();
		else
			sunColor *= gcpRendD3D->GetSceneReferredExposure();

		sunColor.SetLerp(Vec3(sunShaftParams[0].x, sunShaftParams[0].y, sunShaftParams[0].z), sunColor, sunShaftParams[1].w);

		// S8: the atmospheric condition, and the whole of approach A - one multiply on the
		// composite constant, inside the branch that already exists. sunShaftParams[1].z is the
		// authored SunShafts_RaysAmount, which the condition turns into the MAXIMUM the shafts
		// reach in fog rather than the value they always take (D13: nothing is disabled, and the
		// slider keeps doing what the author expects, upwards).
		//
		// The condition is a property of the AIR, not of the camera, so it must not move with the
		// aperture: it multiplies the already-exposed colour, and nothing in
		// ResolveShaftAtmosphereCondition reads an exposure. If the shafts stop following T-stop
		// and ND, or start following them twice, this is not the line at fault.
		//
		// Off the scene-referred switch this line is not reached at all - :465 takes
		// sunColor.Normalize() and the stock composite - so the stock path is bit-identical by
		// construction rather than by test.
		float shaftCondition = 1.0f;
		if (bSceneReferred)
		{
			const SShaftAtmosphereCondition cond = ResolveShaftAtmosphereCondition(RenderView());
			shaftCondition = cond.condition;

			m_shaftCondSigmaS = cond.sigmaS;
			m_shaftCondVisibilityKm = cond.visibilityKm;
			m_shaftCondition = cond.condition;
			m_shaftRaysAmount = sunShaftParams[1].z;
			m_bShaftCondActive = cond.bActive;
		}

		shaftsSunCol = Vec4(sunColor * (sunShaftParams[1].z * shaftCondition), 1);
	}
	m_passToneMapping.SetConstant(shaftsSunColName, shaftsSunCol, eHWSC_Pixel);

	// The camera grading block (SceneReferredSpec.md S5). Its own six float4s rather than a
	// re-purposed HDRMiscParams / HDREyeAdaptation: DisplayDebugInfo() still prints those two by
	// their old meanings and a debug readout that lies costs more than the constants do.
	//
	// Neutral by construction when the camera publishes nothing: an identity white balance, a
	// slope of 1, an offset of 0, a power of 1 and a saturation of 1 leave the chain as
	// ACEScg -> ACEScct -> (look) -> ODT, which is D10's "pure ACES 2.0" default.
	{
		static CCryNameR wbRow0Name("SceneWBRow0");
		static CCryNameR wbRow1Name("SceneWBRow1");
		static CCryNameR wbRow2Name("SceneWBRow2");
		static CCryNameR cdlSlopeName("SceneCDLSlope");
		static CCryNameR cdlOffsetName("SceneCDLOffset");
		static CCryNameR cdlPowerName("SceneCDLPower");
		static CCryNameR curveParamsName("SceneCurveParams");

		float kelvin = 6500.0f, tint = 0.0f, saturation = 1.0f;
		bool  bWhiteBalance = false, bBypass = false;
		// The two 1D curves' gates (S10 item 3b). They come off the bus rather than being derived
		// from the control points here, because the plugin is what decided whether to bake and
		// upload the texture at all, and two independent answers to "is this curve on" is exactly
		// the state that drifts. Bypass Grade takes them out with the CDL and the LMT: a curve is
		// a creative decision, unlike the sensor clip above.
		bool  bMasterCurve = false, bSatCurve = false;
		Vec4  slope(1.0f, 1.0f, 1.0f, 0.0f), offset(0.0f, 0.0f, 0.0f, 0.0f), power(1.0f, 1.0f, 1.0f, 0.0f);

		// The sensor's full-well, in stops above mid grey, resolved to the linear level the
		// shader clips at (decisions/s8-sensor-clip.md). It rides in SceneWBRow0.w because it
		// belongs to the same step: the clip happens immediately after the white-balance matrix
		// those three rows carry, and for the reason that matters - a highlight clipped BEFORE
		// the WB gains comes out of them coloured, which is the "3200 K turns the sky blue"
		// report. Clipped after them, at one common level per channel, it stays neutral.
		//
		// Deliberately NOT under bBypass: bypassing the grade turns off WB/CDL/LMT, which are
		// creative decisions. The sensor is not one of them.
		float fSensorClipStops = 0.0f;

		if (bSceneReferred)
		{
			if (CPostEffectsMgr* pPostMgr = PostEffectMgr())
			{
				fSensorClipStops = pPostMgr->GetByNameF("Global_User_SensorClipStops");
				bBypass = pPostMgr->GetByNameF("Global_User_GradeBypass") > 0.5f;
				if (!bBypass)
				{
					bWhiteBalance = pPostMgr->GetByNameF("Global_User_GradeWBEnable") > 0.5f;
					kelvin = pPostMgr->GetByNameF("Global_User_GradeWBKelvin");
					tint = pPostMgr->GetByNameF("Global_User_GradeWBTint");
					slope = pPostMgr->GetByNameVec4("Global_User_GradeSlope");
					offset = pPostMgr->GetByNameVec4("Global_User_GradeOffset");
					power = pPostMgr->GetByNameVec4("Global_User_GradePower");
					saturation = pPostMgr->GetByNameF("Global_User_GradeSaturation");
					bMasterCurve = pPostMgr->GetByNameVec4("Global_User_CurveMasterB").y > 0.5f;
					bSatCurve = pPostMgr->GetByNameVec4("Global_User_CurveSatB").y > 0.5f;
				}
			}
		}

		// A slope or power of zero is a black frame with no error anywhere, so the floor is here
		// and not in the property range: the bus can be written from the console too.
		slope = Vec4(max(slope.x, 1e-4f), max(slope.y, 1e-4f), max(slope.z, 1e-4f), 0.0f);
		power = Vec4(max(power.x, 1e-4f), max(power.y, 1e-4f), max(power.z, 1e-4f), 0.0f);

		const Matrix33 wb = ResolveWhiteBalanceMatrix(kelvin, tint, bWhiteBalance && kelvin > 1000.0f);

		// 0.18 is the one anchor the pre-exposure guarantees (spec D6), so "N stops over grey"
		// is exposure-relative by construction and needs no re-tuning per scene or per lens.
		//
		// The ceiling is 16 and not 24 because the shader casts this level to half before the
		// min: 0.18 * 2^18.5 = 65504 is the last finite half, and one stop above that the
		// constant arrives as +Inf and the min() is silently dead - the clip would read as
		// "on" and do nothing. 16 keeps two and a half stops of margin under that edge. The
		// property only offers 4..12; this guard is for the console, which can write the bus
		// directly. (Above ~10.3 stops nothing reaches the display anyway - that is where the
		// ODT LUT's ACEScct domain ends - but the EXR tap upstream of the LUT still carries it.)
		const float fSensorClipLevel = (fSensorClipStops > 0.5f)
		                               ? 0.18f * powf(2.0f, clamp_tpl(fSensorClipStops, 4.0f, 16.0f))
		                               : 0.0f;

		m_passToneMapping.SetConstant(wbRow0Name, Vec4(wb.m00, wb.m01, wb.m02, fSensorClipLevel), eHWSC_Pixel);
		m_passToneMapping.SetConstant(wbRow1Name, Vec4(wb.m10, wb.m11, wb.m12, 0.0f), eHWSC_Pixel);
		m_passToneMapping.SetConstant(wbRow2Name, Vec4(wb.m20, wb.m21, wb.m22, 0.0f), eHWSC_Pixel);
		m_passToneMapping.SetConstant(cdlSlopeName, Vec4(slope.x, slope.y, slope.z, max(saturation, 0.0f)), eHWSC_Pixel);
		m_passToneMapping.SetConstant(cdlOffsetName, Vec4(offset.x, offset.y, offset.z, bBypass ? 0.0f : fLmtSize), eHWSC_Pixel);
		m_passToneMapping.SetConstant(cdlPowerName, Vec4(power.x, power.y, power.z, fOdtSize), eHWSC_Pixel);

		// The curve block. `.x` = 0 and the whole thing folds away in the shader - which is the
		// state every frame is in until somebody moves a control point, and the reason a neutral
		// curve is free rather than cheap. `.w` carries the Sat vs Sat axis scale from the shared
		// header so that the shader, the plugin that baked the LUT and the sidecar a capture
		// writes cannot end up with three different ideas of what "fully saturated" is.
		m_passToneMapping.SetConstant(curveParamsName,
		                              Vec4(fCurveSize,
		                                   bMasterCurve ? 1.0f : 0.0f,
		                                   bSatCurve ? 1.0f : 0.0f,
		                                   SceneReferredCurves::kSatFullScale), eHWSC_Pixel);
	}

	m_passToneMapping.Execute();

	if (pExportTex)
	{
		// The capture's own GPU cost, named so that it can be MEASURED rather than inferred
		// (research/s8-perf-and-permutations.md section 2.1). Everything the exporter does on the
		// GPU is inside this scope: the negative blit when there is one, and EndFrame()'s copy to
		// the ring's staging resource. The GRADED tap has no marker of its own and cannot have
		// one - it is an extra SV_Target1 write inside the TONEMAPPING pass above, so its cost
		// shows up as a widening of TONEMAPPING itself. Read the two together.
		PROFILE_LABEL_SCOPE("SCENE_REFERRED_EXPORT_TAP");

		// The negative: $HDRTarget as it entered this pass. Nothing in the tone map writes it, so
		// taking the copy after Execute() is the same frame - and doing it here keeps both taps in
		// one place instead of scattering the capture across the stage.
		if (!bExportGraded)
		{
			PROFILE_LABEL_SCOPE("SCENE_REFERRED_EXPORT_NEGATIVE");
			m_passExportNegativeCopy.Execute(m_graphicsPipelineResources.m_pTexHDRTarget, pExportTex);
		}

		exporter.EndFrame();
	}

	m_pColorChartTex = pColorChartTex; // Keep a ref count on color chart to make sure it is destroyed after m_passToneMapping
}

void CToneMappingStage::ExecuteSubFrameAccumulation()
{
	CSceneReferredExport& exporter = CSceneReferredExport::Get();
	if (!exporter.IsSubFrameCapture() || !CRendererResources::IsSceneReferredStage(6))
	{
		if (m_bSubFramePassesBound)
		{
			// The capture is over. Let go of the accumulation target, or it stays allocated for as
			// long as this stage lives.
			CFullscreenPass* const passes[] = { &m_passSubFrameFirst, &m_passSubFrameAdd, &m_passSubFrameResolve };
			for (CFullscreenPass* pPass : passes)
			{
				pPass->SetRenderTarget(0, nullptr);
				pPass->SetTexture(0, CRendererResources::s_ptexBlack);
			}
			m_bSubFramePassesBound = false;
			++m_subFrameGeneration;
		}
		return;
	}

	CTexture* pHDRTarget = m_graphicsPipelineResources.m_pTexHDRTarget;

	CSceneReferredExport::SSubFrameStep step;
	if (!exporter.BeginSubFrame(m_graphicsPipeline, pHDRTarget->GetWidth(), pHDRTarget->GetHeight(), step))
		return;

	PROFILE_LABEL_SCOPE("SCENE_REFERRED_EXPORT_SUBFRAME");

	m_bSubFramePassesBound = true;

	// One shader three ways: this render scaled by its share and written over the sum (the first
	// render of a frame), the same added to it, and the sum copied back, divided by the shares it
	// holds.
	// A capture that samples the pupil sums the same way with two more shaders: every render is
	// also weighted per pixel by whether its point of the pupil clears the lens barrel there (the
	// cat-eye), the weight is summed in alpha, and the copy back divides by it.
	enum { eTech_Plain = 0, eTech_PupilSum, eTech_PupilResolve };
	const Vec4 vSize(1.0f / (float)pHDRTarget->GetWidth(), 1.0f / (float)pHDRTarget->GetHeight(), 0.0f, 0.0f);

	const auto execute = [this, &step, &vSize](CFullscreenPass& pass, CTexture* pSrc, CTexture* pDst, bool bAdd, int nTech, float fScale)
	{
		if (pass.IsDirty(pSrc->GetTextureID(), pDst->GetTextureID(), m_subFrameGeneration, nTech))
		{
			static CCryNameTSCRC techPlain("SceneReferredSubFrame");
			static CCryNameTSCRC techPupilSum("SceneReferredSubFramePupil");
			static CCryNameTSCRC techPupilResolve("SceneReferredSubFramePupilResolve");
			const CCryNameTSCRC& techSubFrame = (nTech == eTech_PupilSum) ? techPupilSum : ((nTech == eTech_PupilResolve) ? techPupilResolve : techPlain);
			pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			pass.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			pass.SetTechnique(CShaderMan::s_shHDRPostProcess, techSubFrame, 0);
			pass.SetRenderTarget(0, pDst);
			pass.SetState(bAdd ? (GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONE) : GS_NODEPTHTEST);
			pass.SetTexture(0, pSrc);
		}

		static CCryNameR subFrameParamsName("SubFrameParams");
		static CCryNameR subFramePupilName("SubFramePupil");
		pass.BeginConstantUpdate();
		if (nTech != eTech_PupilResolve)
			pass.SetConstant(subFrameParamsName, Vec4(fScale, 0.0f, vSize.x, vSize.y), eHWSC_Pixel);
		if (nTech == eTech_PupilSum)
			pass.SetConstant(subFramePupilName, step.vPupil, eHWSC_Pixel);
		pass.Execute();
	};

	const int nSumTech = step.bPupil ? eTech_PupilSum : eTech_Plain;
	if (step.bFirst)
		execute(m_passSubFrameFirst, pHDRTarget, step.pAccum, false, nSumTech, step.fWeight);
	else
		execute(m_passSubFrameAdd, pHDRTarget, step.pAccum, true, nSumTech, step.fWeight);

	// The last render of the output frame: from here on this frame IS the average. Everything
	// below the call site - the downsamples, auto exposure, bloom, the glare family, the tone map
	// and the export tap - sees it and nothing else.
	if (step.bResolve)
		execute(m_passSubFrameResolve, step.pAccum, pHDRTarget, false, step.bPupil ? eTech_PupilResolve : eTech_Plain, step.fResolve);
}

void CToneMappingStage::ExecuteDebug()
{
	FUNCTION_PROFILER_RENDERER();
	PROFILE_LABEL_SCOPE("TONEMAPPING-DEBUG");

	CShader* pShader = CShaderMan::s_shHDRPostProcess;

	int featureMask = ((CRenderer::CV_r_HDRDebug & 0xF) << 9);

	if (m_passToneMapping.IsDirty(featureMask, CRendererResources::s_ptexCurLumTexture->GetTextureID()))
	{
		uint64 rtMask = 0;

		// Supported HDR Debugging options
		if (CRenderer::CV_r_HDRDebug == 2)
			rtMask |= g_HWSR_MaskBit[HWSR_DEBUG0];
		if (CRenderer::CV_r_HDRDebug == 3)
			rtMask |= g_HWSR_MaskBit[HWSR_DEBUG1];

		static CCryNameTSCRC techToneMapping("HDRFinalDebugPass");
		const auto primFlags = CRenderer::CV_r_HDRDebug == 2 ? CRenderPrimitive::eFlags_ReflectShaderConstants_PS : CRenderPrimitive::eFlags_None;

		// TODO: CPostEffectContext::GetDstBackBufferTexture() pre-EnableAltBackBuffer()
		m_passToneMapping.SetTechnique(pShader, techToneMapping, rtMask);
		m_passToneMapping.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexDisplayTargetDst);
		m_passToneMapping.SetState(GS_NODEPTHTEST);
		m_passToneMapping.SetFlags(CPrimitiveRenderPass::ePassFlags_RequireVrProjectionConstants);
		m_passToneMapping.SetPrimitiveFlags(primFlags);
		m_passToneMapping.SetSampler(0, EDefaultSamplerStates::LinearClamp);
		m_passToneMapping.SetTexture(0, m_graphicsPipelineResources.m_pTexHDRTarget);
		m_passToneMapping.SetTexture(1, CRendererResources::s_ptexCurLumTexture);
		m_passToneMapping.SetRequireWorldPos(true);
		m_passToneMapping.SetRequirePerViewConstantBuffer(true);
	}

	if (CRenderer::CV_r_HDRDebug == 2)
	{
		m_passToneMapping.BeginConstantUpdate();

		Vec4 hdrSetupParams[5];
		gEnv->p3DEngine->GetHDRSetupParams(hdrSetupParams);

		static CCryNameR eyeAdaptationName("HDREyeAdaptation");
	static CCryNameR vignetteParamsName("HDRVignetteParams");
		m_passToneMapping.SetConstant(eyeAdaptationName, CRenderer::CV_r_HDREyeAdaptationMode == 2 ? hdrSetupParams[4] : hdrSetupParams[3], eHWSC_Pixel);
	m_passToneMapping.SetConstant(vignetteParamsName, ResolveVignetteParams(), eHWSC_Pixel);
	}

	m_passToneMapping.Execute();
}

void CToneMappingStage::ExecuteFixedExposure(CTexture* pColorTex, CTexture* pDepthTex)
{
	PROFILE_LABEL_SCOPE("TONEMAPPING_FIXED_EXPOSURE");

//	ASSERT_LEGACY_PIPELINE
	return;

	// TODO: CPostEffectContext::GetDstBackBufferTexture() pre-EnableAltBackBuffer()
	CTexture* pSrcTex = m_graphicsPipelineResources.m_pTexHDRTarget;
	CTexture* pDstTex = m_graphicsPipelineResources.m_pTexDisplayTargetDst;

	auto& pass = m_passFixedExposureToneMapping;

	{
		uint64 rtMask = 0;
		static CCryNameTSCRC techToneMapping("HDRFinalPassFixedExposure");
		pass.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_VS);
		pass.SetTechnique(CShaderMan::s_shHDRPostProcess, techToneMapping, rtMask);
		pass.SetRenderTarget(0, pDstTex);
		pass.SetState(GS_NODEPTHTEST);
		pass.SetFlags(CPrimitiveRenderPass::ePassFlags_RequireVrProjectionConstants);

		pass.SetTextureSamplerPair(0, pSrcTex, EDefaultSamplerStates::LinearClamp);
		pass.SetRequireWorldPos(true);
		pass.SetRequirePerViewConstantBuffer(true);
	}

	pass.BeginConstantUpdate();

#if 0
	// parameter for filmic response curve.
	static CCryNameR filmCurveName("HDRFilmCurve");
	Vec4 hdrSetupParams[5];
	gEnv->p3DEngine->GetHDRSetupParams(hdrSetupParams);
	pass.SetConstant(filmCurveName, hdrSetupParams[0], eHWSC_Pixel);
#endif

	pass.Execute();
}

void CToneMappingStage::DisplayDebugInfo()
{
	if (CRenderer::CV_r_HDRDebug != 1)
		return;

	float fLuminance = -1.f;
	float fIlluminance = -1.f;

	CDeviceTexture* pSrcDevTex = CRendererResources::s_ptexHDRToneMaps[0]->GetDevTexture();
	CRY_ASSERT(pSrcDevTex);

	// Read back data
	const auto readbackData = [&fLuminance, &fIlluminance](void* pData, uint32 rowPitch, uint32 slicePitch) -> bool
	{
		CryHalf* pDataHalf = (CryHalf*)pData;
		fLuminance = CryConvertHalfToFloat(pDataHalf[0]);
		fIlluminance = CryConvertHalfToFloat(pDataHalf[1]);
		return true;
	};

	pSrcDevTex->DownloadToStagingResource(0, readbackData);

	// Display data
	char str[256];
	sprintf(str, "Average Luminance (cd/m2): %.2f", fLuminance * RENDERER_LIGHT_UNIT_SCALE);
	IRenderAuxText::DrawText(Vec3(5, 35, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
	uint32 illum = (uint32)(fIlluminance * RENDERER_LIGHT_UNIT_SCALE);
	sprintf(str, "Estimated Illuminance (lux): %03d,%03d", illum / 1000, illum % 1000);
	IRenderAuxText::DrawText(Vec3(5, 55, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

	// Which pipeline drew this frame, and whether the preview gate let the scene-referred path run
	// in it (research/s8-editor-pipelines.md). On the level viewport this reads "yes" and is
	// unremarkable; the reason it is here is the other case - a user who sees a stock-looking
	// picture with the camera ticked can tell in one glance whether the gate refused this render
	// (a minimap bake, a preview) or whether the camera is simply not asking.
	sprintf(str, "pipeline: %s scene-referred: %s",
	        CRendererResources::GetSceneReferredPipelineName(),
	        (CRendererResources::IsSceneReferredPipelineGateOpen() && CRendererResources::IsSceneReferredRequested()) ? "yes" : "no");
	IRenderAuxText::DrawText(Vec3(5, 15, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

	Vec4 vHDRSetupParams[5];
	gEnv->p3DEngine->GetHDRSetupParams(vHDRSetupParams);

	// The same three-way choice as Execute(), or the overlay reports an exposure the shader is
	// not using. Both formulas below are CPU replicas of FilmMapping() / ComputeExposure() and
	// have to be kept in step with the shader by hand.
	// The exposure gate (stage 2), matching the branch Execute() actually took.
	const bool bSceneReferred = CRendererResources::IsSceneReferredStage(2);

	if (!bSceneReferred && CRenderer::CV_r_HDREyeAdaptationMode == 2)
	{
		// Compute scene key and exposure in the same way as in the tone mapping shader
		float sceneKey = 1.03f - 2.0f / (2.0f + log(fLuminance + 1.0f) / log(2.0f));
		float exposure = clamp_tpl<float>(sceneKey / fLuminance, vHDRSetupParams[4].y, vHDRSetupParams[4].z);

		sprintf(str, "Exposure: %.2f  SceneKey: %.2f", exposure, sceneKey);
		IRenderAuxText::DrawText(Vec3(5, 75, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
	}
	else if (bSceneReferred)
	{
		// On this path the printed numbers must describe the pre-exposure the camera actually
		// applied, not a formula the shader no longer evaluates. The latched scale is the one the
		// light sites used this frame; its EV100 is the inverse of the saturation-based mapping,
		// EV100 = log2(LIGHT_UNIT_SCALE / (1.2 * scale)). The metered EV is printed beside it with
		// C = 120*pi (the constant that puts an 18 % reflector under the metered illuminance on
		// 0.18), so the gap between the two IS the exposure error - which is what AUTO drives to 0.
		const float scale = gcpRendD3D->GetSceneReferredExposure();
		const float appliedEV = logf(RENDERER_LIGHT_UNIT_SCALE / (1.2f * max(scale, 1e-12f))) / logf(2.0f);

		// The metered EV has to be computed from the ABSOLUTE illuminance the AUTO loop is
		// actually fed - m_fSceneReferredMeteredIlluminance, with the pre-exposure of the sampled
		// frame already divided out - and NOT from fIlluminance, which is what the meter texture
		// holds and is therefore still exposed. Printing the exposed one made the gap between
		// "metered" and "applied" read as an exposure error of exactly the applied exposure,
		// which is the one thing this overlay exists to rule out.
		// On the HISTOGRAM path (r_SceneReferredMeterHistogram 1, the default) the scalar meter is
		// deliberately published as 0, so this formula printed log2(1e-12 ...) = "-28.49" - a
		// number that looks like a broken meter and is only the absence of one. There the metered
		// EV is the camera's band reduction, which comes back over the bus as MeterTargetEV.
		const float absoluteIllum = gcpRendD3D->m_fSceneReferredMeteredIlluminance;
		const SSceneReferredMeterHistogram& hist = gcpRendD3D->m_sceneReferredMeterHistogram;
		const bool bHistogramLive = (hist.sampleId != 0 && hist.totalWeight > 0.0f);
		float meteredEV = 0.0f;
		bool bMetered = false;
		if (bHistogramLive)
		{
			if (CPostEffectsMgr* pPostMgr = PostEffectMgr())
				meteredEV = pPostMgr->GetByNameF("Global_User_MeterTargetEV");
			bMetered = (meteredEV != 0.0f);
		}
		else if (absoluteIllum > 0.0f)
		{
			meteredEV = logf(absoluteIllum * RENDERER_LIGHT_UNIT_SCALE * 100.0f / (120.0f * gf_PI)) / logf(2.0f);
			bMetered = true;
		}

		if (bMetered)
			sprintf(str, "Scene-referred EV: %.2f  (metered EV: %.2f%s)  pre-exposure x%.4g", appliedEV, meteredEV, bHistogramLive ? ", histogram band" : ", log-mean", scale);
		else
			sprintf(str, "Scene-referred EV: %.2f  (metered EV: n/a - %s)  pre-exposure x%.4g", appliedEV, bHistogramLive ? "camera has not published a target yet" : "no meter sample / Manual", scale);
		IRenderAuxText::DrawText(Vec3(5, 75, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

		DisplaySceneReferredMeterInfo(appliedEV);
		DisplaySceneReferredCoverage();
		DisplayShaftConditionInfo();
	}
	else
	{
		float exposure = log(fIlluminance * RENDERER_LIGHT_UNIT_SCALE * 100.0f / 330.0f) / log(2.0f);
		float sceneKey = log(fIlluminance * RENDERER_LIGHT_UNIT_SCALE + 1.0f) / log(10.0f);
		float autoCompensation = (clamp_tpl<float>(sceneKey, 0.1f, 5.2f) - 3.0f) / 2.0f * vHDRSetupParams[3].z;
		float finalExposure = clamp_tpl<float>(exposure - autoCompensation, vHDRSetupParams[3].x, vHDRSetupParams[3].y);

		sprintf(str, "Measured EV: %.1f  Auto-EC: %.1f  Final EV: %.1f", exposure, autoCompensation, finalExposure);
		IRenderAuxText::DrawText(Vec3(5, 75, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
	}

	DisplaySkyboxUnitInfo();
}

// The AUTO exposure loop, laid out end to end (SceneReferredSpec.md D2/D7).
//
// The loop is a feed-FORWARD chain, not a feedback one: the meter samples a pre-exposed frame,
// the stage divides out the exposure that was in force for THAT frame, and the camera converts an
// absolute illuminance into an EV. Every one of those four numbers has to be visible, because a
// runaway can start at any of them and they are indistinguishable from the picture:
//
//   raw          the meter texture as it came back - PRE-EXPOSED engine units. Collapsing to
//                ~1e-6 here is the signature of taps being read as black (the fp16 Inf case the
//                measure pass's ceiling now prevents).
//   /exposure    the pre-exposure recorded when THAT download was issued. If this does not track
//                the applied scale one frame behind, the bookkeeping is wrong and the loop will
//                oscillate or ratchet.
//   = absolute   what the camera is actually fed. It should barely move when the aperture does;
//                if it moves WITH the exposure, the division is not working.
//   target EV    what that absolute illuminance asks for, at C = 120*pi.
//   applied EV   what the camera settled on: the smoothed EV plus the mode's bias, after the
//                Auto EV Min/Max clamp. target and applied converging is the loop working;
//                applied pinned at a limit while target sits far away is the loop having lost.
// Why the camera's AUTO loop is not moving the EV, in words. The codes are the Cinematic
// Camera's EMeterHold, published as Global_User_MeterHold; anything the camera has not published
// yet reads 0 on the bus, which is why 0 is worded as an observation and not as a promise.
static const char* MeterHoldReason(int nHold)
{
	switch (nHold)
	{
	case 0:  return "LIVE";
	case 1:  return "HOLDING: no sample yet (readback not back / meter retired)";
	case 2:  return "HOLDING: histogram total is zero";
	case 3:  return "HOLDING: band collected no weight";
	case 4:  return "HOLDING: band entirely in bin 0 (black source?)";
	case 5:  return "HOLDING: band entirely in bin 63 (Inf / clipped)";
	case 6:  return "HOLDING: result NaN or outside 1e-10..1e3";
	case 7:  return "HOLDING: Auto Exposure Lock";
	case 8:  return "LIVE (log-mean fallback drives, band n/a)";
	case 9:  return "MANUAL (not metering)";
	default: return "HOLDING: unknown reason";
	}
}

void CToneMappingStage::DisplaySceneReferredMeterInfo(float appliedEV)
{
	const SSceneReferredMeterHistogram& hist = gcpRendD3D->m_sceneReferredMeterHistogram;
	const bool bHistogram = (hist.sampleId != 0 && hist.totalWeight > 0.0f);

	char str[512];

	if (bHistogram)
	{
		// The bins as a 64-character bar, one character per bin, log-scaled against the fullest
		// bin so that a scene with one dominant band still shows the tails. This is the picture of
		// the measurement itself: a spike hard against the right edge is the sun in bin 63 (which
		// the band discards, and that is the point), a spike hard left is a black frame, and a
		// broad hump straddling the middle is a scene the meter can actually read.
		static const char* const kRamp = " .:-=+*#%@";
		const int nRampMax = 9;

		float fPeak = 0.0f;
		for (int i = 0; i < SSceneReferredMeterHistogram::kBinCount; ++i)
			fPeak = max(fPeak, hist.bins[i]);

		char bar[SSceneReferredMeterHistogram::kBinCount + 1];
		for (int i = 0; i < SSceneReferredMeterHistogram::kBinCount; ++i)
		{
			const float f = (fPeak > 0.0f) ? (hist.bins[i] / fPeak) : 0.0f;
			const int level = (f <= 0.0f) ? 0 : (int)(logf(1.0f + f * 255.0f) / logf(256.0f) * nRampMax + 0.5f);
			bar[i] = kRamp[clamp_tpl(level, 0, nRampMax)];
		}
		bar[SSceneReferredMeterHistogram::kBinCount] = 0;

		static const char* const kModeNames[3] = { "Average", "CentreWeighted", "Spot" };
		const char* szMode = kModeNames[min(hist.meteringMode, 2u)];

		// The WEIGHTED SAMPLE COUNT, in texel-equivalents, and what share of the metered frame it
		// is. This is the number that proves the mask is live even when the picture barely moves:
		// Average reads 100 %, Centre-weighted about a third (a Gaussian of sigma 1/5 frame height
		// on a 0.2 pedestal), Spot about 2 %. A mode change that does not move this number means
		// the mask never reached the accumulation, which is exactly the failure this line was
		// added for.
		const CTexture* pMeterSrc = m_graphicsPipelineResources.m_pTexHDRTargetScaled[1][0];
		const float fFrameTexels = CTexture::IsTextureExist(pMeterSrc)
		                           ? (float)(pMeterSrc->GetWidth() * pMeterSrc->GetHeight())
		                           : 0.0f;
		const float fSamples = hist.totalWeight / 256.0f; // SCENE_METER_HIST_WEIGHT_Q
		const float fCoverage = (fFrameTexels > 0.0f) ? (100.0f * fSamples / fFrameTexels) : 0.0f;

		// The sky, twice: its share of the FRAME and its share of the METER after Sky Weight
		// (decisions/s8-metering-sky.md). Ground dark with "sky 55% of frame -> 14% of meter" on
		// this line means the sky is not what is pulling the exposure, and the search moves on.
		sprintf(str, "  meter histogram [%s] mode %u %s   weight %.0f texels (%.1f%% of frame)   sky %.0f%% of frame x %.2f = %.0f%% of meter   %+.0f..%+.0f stops over grey, %.2f/bin",
		        bar, hist.meteringMode, szMode, fSamples, fCoverage,
		        100.0f * hist.skyFraction, hist.skyWeight, 100.0f * hist.skyMeterShare,
		        hist.logMinStops, hist.logMaxStops,
		        (hist.logMaxStops - hist.logMinStops) / (float)SSceneReferredMeterHistogram::kBinCount);
		IRenderAuxText::DrawText(Vec3(5, 115, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

		// What the CAMERA made of those bins. The band edges and the target EV come back over the
		// post-effect bus because the reduction lives in the camera, where the percentiles are;
		// printing them beside the applied EV is what separates "the meter read the wrong thing"
		// from "the loop has not caught up yet" from "the clamp is holding it".
		float fBandLow = 0.0f, fBandHigh = 0.0f, fBandMean = 0.0f, fTargetEV = 0.0f;
		int nHold = 0;
		if (CPostEffectsMgr* pPostMgr = PostEffectMgr())
		{
			fBandLow = pPostMgr->GetByNameF("Global_User_MeterBandLow");
			fBandHigh = pPostMgr->GetByNameF("Global_User_MeterBandHigh");
			fBandMean = pPostMgr->GetByNameF("Global_User_MeterBandMean");
			fTargetEV = pPostMgr->GetByNameF("Global_User_MeterTargetEV");
			nHold = (int)(pPostMgr->GetByNameF("Global_User_MeterHold") + 0.5f);
		}

		// The band edges in the SAME units as the bar above - exposed stops over mid grey - so
		// that the eye can place them on the bins, with the absolute luminance beside them.
		const float fExp = max(hist.exposureAtCapture, 1e-12f);
		const float fLoStops = (fBandLow > 0.0f) ? log2f(fBandLow * fExp / 0.18f) : 0.0f;
		const float fHiStops = (fBandHigh > 0.0f) ? log2f(fBandHigh * fExp / 0.18f) : 0.0f;

		// The renderer's own verdict on the bins, independent of the camera: if the whole weight
		// sits in a saturating bucket the MEASUREMENT is degenerate, whatever the camera does with
		// it. Bin 0 owning everything is the signature of the source being read as black - an SRV
		// the runtime nulled because the texture was still a render target (the f2d30f98 bug) -
		// and bin 63 owning everything is a source of Inf.
		const char* szBins = "";
		if (hist.bins[0] >= hist.totalWeight * 0.999f)
			szBins = "  !! ALL WEIGHT IN BIN 0 - source read as BLACK (SRV nulled / unbound?)";
		else if (hist.bins[SSceneReferredMeterHistogram::kBinCount - 1] >= hist.totalWeight * 0.999f)
			szBins = "  !! ALL WEIGHT IN BIN 63 - source is Inf / clipped";

		sprintf(str, "  meter: total %.0f texels | band %+.2f..%+.2f stops (%.0f..%.0f cd/m2) mean %+.2f stops | target EV %.2f applied %.2f | %s%s",
		        fSamples, fLoStops, fHiStops,
		        fBandLow * RENDERER_LIGHT_UNIT_SCALE, fBandHigh * RENDERER_LIGHT_UNIT_SCALE,
		        fBandMean, fTargetEV, appliedEV, MeterHoldReason(nHold), szBins);
		IRenderAuxText::DrawText(Vec3(5, 135, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
		return;
	}

	const float raw = gcpRendD3D->m_fSceneReferredMeterRaw;
	const float exposureAtCapture = gcpRendD3D->m_fSceneReferredMeterExposure;
	const float absolute = gcpRendD3D->m_fSceneReferredMeteredIlluminance;
	const float targetEV = (absolute > 0.0f)
	                       ? logf(absolute * RENDERER_LIGHT_UNIT_SCALE * 100.0f / (120.0f * gf_PI)) / logf(2.0f)
	                       : 0.0f;

	sprintf(str, "  meter raw %.4g / exposure %.4g = %.4g (%.0f lux) -> target EV %.2f, applied EV %.2f%s",
	        raw, exposureAtCapture, absolute, absolute * RENDERER_LIGHT_UNIT_SCALE,
	        targetEV, appliedEV,
	        gcpRendD3D->m_bSceneReferredMeterRejected ? "  [SAMPLE REFUSED - holding]" : "");
	IRenderAuxText::DrawText(Vec3(5, 115, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

	// The mode is printed on the fallback line too, and with a warning, because the mode is a
	// CAMERA control that has no effect at all on this path: the log-mean meter has no mask. Not
	// saying so is what let "Metering Mode does nothing" look like a camera bug for a fortnight.
	float fBusMode = 0.0f;
	int nHold = 0;
	if (CPostEffectsMgr* pPostMgr = PostEffectMgr())
	{
		fBusMode = pPostMgr->GetByNameF("Global_User_MeterMode");
		nHold = (int)(pPostMgr->GetByNameF("Global_User_MeterHold") + 0.5f);
	}

	sprintf(str, "  LOG-MEAN meter (r_SceneReferredMeterHistogram 0): ceiling %.4g (%.0f stops over grey); stock adaptation bypassed; Metering Mode %d IGNORED (no mask on this path) | %s",
	        CRendererResources::GetSceneReferredMeterCeiling(), CRendererResources::kSceneReferredMeterCeilingStops,
	        (int)(fBusMode + 0.5f), MeterHoldReason(nHold));
	IRenderAuxText::DrawText(Vec3(5, 135, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
}

// WHICH contributors the pre-exposure actually reaches (SceneReferredSpec.md D3, S8).
//
// The exposure is applied on the LIGHT side, at the m_fAdaptedSceneScaleLBuffer sites, the sky
// stage, and the per-view CV_SceneExposure that the forward and emissive writers multiply by. A
// contributor that goes round all three - the legacy fog's inscatter colour, and until S8 batch 1
// SVOGI's cone-trace result - is exposure-INVARIANT, which does not look like a bug. It looks like the aperture
// having no effect on the shadows, because the thing filling the shadows is the one thing not
// following, and it is a symptom nothing in the picture explains.
//
// So the frame says so itself, computed from the live switch and cvar state rather than from a
// comment that can go stale. A cross does not mean broken; it means "this one is still on the S8
// list, and if the shadows do not respond, it is this".
void CToneMappingStage::DisplaySceneReferredCoverage()
{
	const auto cvarOn = [](const char* szName) -> bool
	{
		ICVar* pVar = gEnv->pConsole ? gEnv->pConsole->GetCVar(szName) : nullptr;
		return pVar != nullptr && pVar->GetIVal() != 0;
	};

	// Only what is actually contributing to THIS frame is listed: a line full of crosses for
	// features that are switched off would send the reader chasing the wrong one.
	const bool bSvo   = cvarOn("e_svoTI_Apply") && cvarOn("e_svoTI_Active");
	const bool bFog   = cvarOn("e_Fog");
	const bool bVFog  = cvarOn("e_VolumetricFog");
	const bool bSnow  = cvarOn("r_Snow");
	// The same predicate CVolumetricCloudsStage::IsStageActive uses, so the line cannot claim the
	// pass ran on a frame where it did not.
	const bool bClouds = gcpRendD3D->m_bVolumetricCloudsEnabled;

	char str[384];
	cry_sprintf(str, "  pre-exposure reaches: sun+lights YES  probes YES (tint; re-bake for PI)  sky YES (see sky line)  forward/emissive YES");
	IRenderAuxText::DrawText(Vec3(5, 155, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

	// The sky, MEASURED rather than promised (2026-09-08). "sky YES" stayed YES for a fortnight
	// while the sky region of an outdoor frame was exposure-invariant, because the dome was
	// exposed and the thing actually painting the far plane - the volumetric fog's analytical
	// segment - was not. So this line prints what the sky pass uploaded this frame: which
	// technique ran, the factor its constants were multiplied by, the dome straight up in
	// unexposed cd/m2 and in the target, the sun peak after the cap, and the cap - and then says
	// who owns the far plane when volumetric fog is on, so the next reader looks in the right
	// place first. Every number is from CSkyStage's own upload, not recomputed from cvars.
	if (const CSkyStage* pSky = m_graphicsPipeline.GetStage<CSkyStage>())
	{
		const CSkyStage::SSceneReferredDebug& sky = pSky->GetSceneReferredDebug();
		const char* szPath = (sky.bProcedural && sky.bSkybox) ? "Nishita+skybox" : sky.bProcedural ? "Nishita" : sky.bSkybox ? "skybox" : "NONE (black)";
		if (sky.bProcedural)
		{
			cry_sprintf(str, "  sky [%s] x%.4g: zenith %.0f cd/m2 unexposed -> %.4g in target (%+.1f stops vs grey), sun peak %.4g (cap %.4g)%s",
			            szPath, sky.exposureApplied,
			            sky.zenithNits, sky.zenithExposed,
			            (sky.zenithExposed > 0.0f) ? log2f(sky.zenithExposed / 0.18f) : -99.0f,
			            sky.sunPeakExposed, sky.peakCapExposed,
			            bVFog ? "  | far plane = vol-fog inscatter (sun x albedo, exposed)" : "");
		}
		else
		{
			cry_sprintf(str, "  sky [%s] x%.4g (cap %.4g)%s", szPath, sky.exposureApplied, sky.peakCapExposed,
			            bVFog ? "  | far plane = vol-fog inscatter (sun x albedo, exposed)" : "");
		}
		IRenderAuxText::DrawText(Vec3(5, 215, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
	}

	// Ambient light entities have two possible meanings and the overlay must say which one is in
	// force, or the reader cannot tell a fill light that is not following the aperture from a
	// modulator that is behaving correctly by doing nothing. Read from the SAME 3DEngine mirror
	// that CRenderView::AddDeferredLight routes on (E3DPARAM_SCENE_REFERRED), never from a second
	// gate that could disagree with it.
	bool bAmbientAsFill = false;
	if (gEnv->p3DEngine)
	{
		Vec3 v(0.0f, 0.0f, 0.0f);
		gEnv->p3DEngine->GetGlobalParameter(E3DPARAM_SCENE_REFERRED, v);
		bAmbientAsFill = v.x > 0.5f;
	}

	cry_sprintf(str, "    ... SVOGI %s  global fog %s  volumetric fog %s  clouds %s  snow %s  | ambient lights: %s",
	            bSvo  ? "YES (ApplyGI+SvoGiFog)"      : "YES (off)",
	            bFog  ? "YES"                         : "YES (off)",
	            bVFog ? "YES (sun+emission+analytical far)" : "YES (off)",
	            bClouds ? "YES (see cloud line)"      : "YES (off)",
	            bSnow ? "YES (flakes+709->AP1)"       : "YES (off)",
	            bAmbientAsFill ? "YES (routed as fill lights, shadows on)" : "n/a, they modulate");
	IRenderAuxText::DrawText(Vec3(5, 175, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);

	// The clouds, MEASURED rather than promised (2026-09-09). "clouds YES" was true of three of the
	// pass's four radiance terms; the fourth - the atmospheric Rayleigh haze the cloud pass
	// accumulates on every ray that reaches the cloud deck and composites ADDITIVELY over the whole
	// sky - was exposure-invariant, so stopping down darkened the sky until it hit that constant and
	// then stopped. All four are printed in exposed engine units beside the factor that was applied
	// to them, so a term that stops moving with the aperture is visible in one glance. The zenith
	// haze is the CPU evaluation of the shader's own arithmetic straight up; it is the number that
	// used to sit still.
	if (const CVolumetricCloudsStage* pClouds = m_graphicsPipeline.GetStage<CVolumetricCloudsStage>())
	{
		const CVolumetricCloudsStage::SSceneReferredDebug& cl = pClouds->GetSceneReferredDebug();
		if (!bClouds)
		{
			cry_sprintf(str, "  clouds [off]");
		}
		else if (!cl.bActive)
		{
			cry_sprintf(str, "  clouds [on, no upload yet this session]");
		}
		else
		{
			const float sunLum = 0.2126f * cl.sunExposed.x + 0.7152f * cl.sunExposed.y + 0.0722f * cl.sunExposed.z;
			const float skyLum = 0.2126f * cl.skyExposed.x + 0.7152f * cl.skyExposed.y + 0.0722f * cl.skyExposed.z;
			cry_sprintf(str, "  clouds [on] x%.4g: sun %.4g  sky %.4g  atmos-sun %.4g  zenith haze %.4g exposed (%+.1f stops vs grey)  cloud edge fade %s (ReCS, all cameras)  | Rayleigh k %.3g/m unexposed by design",
			            cl.exposureApplied, sunLum, skyLum, cl.atmosSunExposed,
			            cl.zenithHazeExposed,
			            (cl.zenithHazeExposed > 0.0f) ? log2f(cl.zenithHazeExposed / 0.18f) : -99.0f,
			            cl.bSkyRayUnclamped ? "yes" : "no",
			            cl.rayleighCoeff.y);
		}
		IRenderAuxText::DrawText(Vec3(5, 235, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
	}
}

// The sun-shaft atmospheric condition, as it was actually applied (S8,
// decisions/s8-sun-shafts-condition.md step 3).
//
// This exists so the acceptance is READ rather than judged by eye. The round-3 lesson was that an
// unmeasured shaft term is exactly how the shafts went wrong the first time: the picture cannot
// tell you whether a faint shaft is a correct clear-air condition or a broken amount, and the two
// have opposite fixes. Four numbers settle it - what the air is (sigma_s and the visibility it
// implies, which is the number a level author recognises), what the condition made of it, and the
// authored amount beside the effective one.
//
// The values are the ones Execute() used this frame, not a recomputation.
void CToneMappingStage::DisplayShaftConditionInfo()
{
	char str[256];

	if (!m_bShaftCondActive)
	{
		cry_sprintf(str, "  shafts: atmosphere condition OFF (r_ShaftAtmosphereCondition 0, or no shafts this frame) - rays amount %.4f used as authored",
		            m_shaftRaysAmount);
	}
	else
	{
		cry_sprintf(str, "  shafts: sigma_s %.4g /m (visibility ~%.2f km), condition %.4f (x), rays amount %.4f -> effective %.4f",
		            m_shaftCondSigmaS, m_shaftCondVisibilityKm, m_shaftCondition,
		            m_shaftRaysAmount, m_shaftRaysAmount * m_shaftCondition);
	}

	IRenderAuxText::DrawText(Vec3(5, 195, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
}

// The skybox unit readout (SceneReferredSpec.md S2, decisions/s2-sky-scale.md).
//
// The decision note asks for the times-ten at Renderer.cpp:4007 to be PROVEN before it is
// changed, by measuring the illuminance a sky of known lux actually delivers. That measurement
// needs a running engine, so this is the instrument for it: it prints, side by side, what the
// time of day was AUTHORED with and what the renderer is actually about to multiply the sky
// texture by, both converted to real units.
//
//   authored lux  - recovered from E3DPARAM_SKY_SKYBOX_EMITTANCE, which is the authored
//                   "Skybox / Intensity (lux)" after ConvertIlluminanceToLightColor's
//                   / RENDERER_LIGHT_UNIT_SCALE and / PI. Multiplying both back out is exact.
//   used cd/m2    - m_SkyInfo.m_vSkyBoxEmittance as UpdateSkyInfo() left it (the times-ten, plus
//                   the sky material's emittance if one is authored), in cd/m^2.
//   implied lux   - the illuminance a uniform sky of that luminance delivers on a horizontal
//                   surface, E = PI * L. THIS IS THE NUMBER TO COMPARE: with the times-ten
//                   gated off it equals the authored lux; with it on it is ten times larger.
//
// Luminance is taken as the maximum channel rather than a weighted luminance so that a tinted
// sky colour does not muddy the ratio being checked.
void CToneMappingStage::DisplaySkyboxUnitInfo()
{
	Vec3 authored(0.0f, 0.0f, 0.0f);
	gEnv->p3DEngine->GetGlobalParameter(E3DPARAM_SKY_SKYBOX_EMITTANCE, authored);

	const auto threadID = gRenDev->GetRenderThreadID();
	const Vec3& used = gcpRendD3D->m_p3DEngineCommon[threadID].m_SkyInfo.m_vSkyBoxEmittance;

	// Exact inverse of ConvertIlluminanceToLightColor(lux, colour, true) on the brightest channel.
	const float authoredLux = max(max(authored.x, authored.y), authored.z) * gf_PI * RENDERER_LIGHT_UNIT_SCALE;
	const float usedNits = max(max(used.x, used.y), used.z) * RENDERER_LIGHT_UNIT_SCALE;
	const float impliedLux = usedNits * gf_PI;

	char str[256];
	sprintf(str, "Skybox: authored %.0f lux -> renderer %.0f cd/m2 (implies %.0f lux, ratio %.2fx)%s",
	        authoredLux, usedNits, impliedLux,
	        (authoredLux > 1e-3f) ? (impliedLux / authoredLux) : 0.0f,
	        gcpRendD3D->m_p3DEngineCommon[threadID].m_SkyInfo.m_bApplySkyBox ? "" : "  [no sky texture: term unused]");
	IRenderAuxText::DrawText(Vec3(5, 95, 1), IRenderAuxText::ASize(1.0f), ColorF(1, 0, 1, 1), eDrawText_800x600 | eDrawText_2D, str);
}
