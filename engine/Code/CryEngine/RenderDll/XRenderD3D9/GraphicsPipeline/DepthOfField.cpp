// Copyright 2015-2021 Crytek GmbH / Crytek Group. All rights reserved.

#include "StdAfx.h"
#include "DepthOfField.h"
#include "D3DPostProcess.h"
#include "SceneReferredExport.h"

#include <algorithm>

// Gather v2: the tile size has to match DOFV2_TILE in DepthOfField.cfx
static const int kDofV2TileSize = 8;

float NGon_Rad(float theta, float n)
{
	return cosf(PI / n) / cosf(theta - (2 * PI / n) * floorf((n * theta + PI) / (2 * PI)));
}

// The exponent raised over the iris polygon's radius function: 0 = perfect circle, 1 = the
// exact polygon. THE single place this is decided - the gather kernel and the splat mask are
// two views of one iris and must never derive it separately.
//
// It CANNOT exceed 1. NGon_Rad is normalised so the edge midpoints sit at 1 and the corners at
// 1/cos(pi/n) - 1.08 for eight blades, but 2.0 for a triangle - so an exponent of 2 pushes a
// triangle's corners out to four times the radius and turns every corner into a spike, i.e. a
// concave three-lobed cloverleaf. A real iris opening is the INTERSECTION of the blades and is
// always convex; exponents above 1 were a "make it readable" caricature tuned on 5-9 blades and
// are not physical at any blade count.
//
// What is left is one continuous geometric fact. A curved blade bounds the opening with a
// circular ARC, and how much that arc bulges away from the polygon's chord is the ratio of the
// OPENING radius to the blade's own arc radius. The blade is a fixed piece of metal, so its arc
// radius never changes; only the opening does. Wide open the opening fills the arc and the
// outline is round; stopped down the same arc subtends a small angle across a small opening and
// reads as a straight chord, i.e. the polygon. Straight blades (curvature 0) have no arc at all
// and give the exact polygon at every aperture.
//
// The opening radius relative to wide open is exactly the pupil scale p = N_open / N_geo the
// field-pupil code already carries (1 wide open, 0.5 one stop down, 0.25 two stops down), so:
//
//     exponent = 1 - curvature * p        (0 = perfect circle, 1 = exact polygon)
//
// This is a function of the aperture at EVERY stop, not a window: the old f/1.2 - f/2.8 blend
// was an approximation of exactly this curve for a f/1.2 lens, and it wrongly forced the exact
// polygon on every lens above f/2.8, which killed the curvature control at ordinary working
// apertures. What makes a straight blade look SHARPER than a curved one beyond the outline is
// the edge; that lives in ComputeIrisEdgeSoftness below.
static float ComputeIrisShapeExponent(float pupilScale, float curvature)
{
	const float p = clamp_tpl(pupilScale, 0.0f, 1.0f);
	const float curv = clamp_tpl(curvature, 0.0f, 1.0f);
	// r_DofBokehShapeStrength scales the ROUNDING term, i.e. the reach of the blade curvature:
	// above 1 curved blades stay round further down the stops, below 1 they sharpen sooner.
	// It can no longer push past the true polygon - that is what the clamp to 1 protects.
	const float strength = clamp_tpl(CRenderer::CV_r_DofBokehShapeStrength, 0.25f, 4.0f);
	return clamp_tpl(1.0f - curv * p * strength, 0.0f, 1.0f);
}

// Soft width of the polygon's edge in the splat, in quad-local radius units. This is where the
// blade's own shape shows: a curved blade presents a rounded, slightly soft outline, a straight
// blade cuts a crisp one. It replaces the corner-stretching the exponent used to do, and unlike
// that it stays physical - the silhouette is the same convex polygon either way, only its edge
// is harder or softer. 0.06 at fully curved (the legacy hard-coded width), 0.015 at fully
// straight.
static float ComputeIrisEdgeSoftness(float curvature)
{
	const float straight = 1.0f - clamp_tpl(curvature, 0.0f, 1.0f);
	return 0.06f + (0.015f - 0.06f) * straight;
}

// Shirley's concentric mapping
Vec4 CDepthOfFieldStage::ToUnitDisk(Vec4& origin, float blades, float shapeExponent, float rotation)
{
	float phi;
	float r;
	const float a = 2 * origin.x - 1;
	const float b = 2 * origin.y - 1;
	if (abs(a) > abs(b)) // Use squares instead of absolute values
	{
		r = a;
		phi = (PI / 4.0f) * (b / (a + 1e-6f));
	}
	else
	{
		r = b;
		phi = (PI / 2.0f) - (PI / 4.0f) * (a / (b + 1e-6f));
	}

	// Shirley's mapping yields signed radii; fold the sign into the ANGLE before evaluating
	// the polygon. The legacy code multiplied the sign back into the radius instead, which
	// point-mirrors half the taps while keeping the un-mirrored polygon radius - harmless
	// for the hardcoded (centro-symmetric) 8-gon it always ran with, but it averages any
	// odd-sided polygon with its own mirror image and washes it back into a circle.
	const float finalAngle = phi + (r < 0.0f ? PI : 0.0f);

	// Rotating the radius function rotates the polygon; the tap directions themselves stay put,
	// so the disc keeps its coverage and only the flat edges turn. Same phase the diffraction
	// streaks use - one iris, one orientation.
	const float fPolyRad = powf(NGon_Rad(finalAngle - rotation, blades), shapeExponent);
	const float rr = fabsf(r) * fPolyRad;

	// .z carries the polygon's radius at this tap's ANGLE - the opening's edge in the direction
	// the tap sits in. The lens-mode gather jitters each tap inside its own cell and has to keep
	// it inside the aperture; re-deriving the polygon per tap in the shader costs an atan2 and a
	// pow 242 times a pixel, and it is a constant of the tap, so it is resolved once here.
	return Vec4(rr * cosf(finalAngle), rr * sinf(finalAngle), fPolyRad, 0.0f);
}

// Mask-domain gather kernel. When the mask is the smaller aperture, the gather taps are
// importance-sampled from the mask texture itself, so the gather's energy distribution - the
// soft halo under each sharp splat - takes the mask's silhouette instead of staying a disc.
// The texture is re-read from disk through CryPak (the GPU resource keeps no CPU copy); only
// uncompressed 32-bit single-surface power-of-two DDS masks qualify - all six engine-shipped
// bokeh masks do - and anything else keeps the polygon kernel and says so once. Taps cluster
// in the mask's open regions, which IS the physical energy concentration of a low
// transmittance mask; no extra normalization wanted.
bool CDepthOfFieldStage::EnsureMaskKernelCDF(const char* szTexName, float fIrisRadius)
{
	// Quantized so a smooth aperture pull rebuilds the pupil in steps rather than every frame
	// (a 64x64 rebuild is cheap, not free). >= 1.5 reaches past the mask's corners: no clipping.
	const float fIrisQ = min(floorf(clamp_tpl(fIrisRadius, 0.2f, 1.5f) * 20.0f + 0.5f) / 20.0f, 1.5f);

	if (m_maskCDFTexName == szTexName)
	{
		if (!m_maskPixelsValid)
			return false;                       // unusable texture, already reported once
		if (m_maskCDFValid && fabsf(fIrisQ - m_maskCDFIrisRadius) < 1e-4f)
			return true;
		return BuildMaskPupilCDF(fIrisQ);
	}

	m_maskCDFTexName = szTexName;
	m_maskCDFValid = false;
	m_maskPixelsValid = false;
	m_maskCDFIrisRadius = -1.0f;

	// The raw read lives in DiffractionKernel.cpp: the gather's CDF and the wave-optics pupil
	// are two views of the SAME shape mask, and two copies of the parser would be two sets of
	// accepted formats. The R channel is kept so the pupil rebuilds per iris step without
	// touching the file again.
	const char* szFail = nullptr;
	int w = 0, h = 0;
	if (!ReadShapeMaskDDS(szTexName, m_maskPixels, w, h, szFail))
	{
		CryLog("[DOF] gather kernel: '%s' not usable for importance sampling (%s), keeping the polygon kernel", szTexName, szFail);
		return false;
	}

	m_maskCDFWidth = w;
	m_maskCDFHeight = h;
	float fSum = 0.0f;
	for (size_t i = 0; i < (size_t)w * h; i++)
		fSum += (float)m_maskPixels[i];
	m_maskPixelsValid = true;
	CryLog("[DOF] gather kernel: importance-sampled from '%s' (%dx%d, mean=%.2f)",
	       szTexName, w, h, fSum / ((float)w * (float)h * 255.0f));

	return BuildMaskPupilCDF(fIrisQ);
}

// Pupil = mask x iris disc of radius fIrisRadius (mask units, 1 = the mask's bounding circle).
// Marginal CDF over rows + conditional per row; a half-count floor keeps fully blocked regions
// measurable so both CDFs stay invertible. Also resolves the pupil's fill fraction of the splat
// quad (which spans the pupil's bounding square), so the energy gain can divide by it and a thin
// cut-out deposits as much light as the disc it replaces - exactly, per iris step, instead of
// the old measured-average constant.
bool CDepthOfFieldStage::BuildMaskPupilCDF(float fIrisRadius)
{
	const int w = m_maskCDFWidth;
	const int h = m_maskCDFHeight;
	const float fBound = min(fIrisRadius, 1.0f);
	const float fIrisSq = fIrisRadius * fIrisRadius;

	m_maskRowCDF.resize(h);
	m_maskColCDF.resize((size_t)h * w);
	float fTotal = 0.0f;
	float fFillSum = 0.0f;
	int nFillCount = 0;
	for (int y = 0; y < h; y++)
	{
		const float fy = ((float)y + 0.5f) / (float)h * 2.0f - 1.0f;
		float fRow = 0.0f;
		for (int x = 0; x < w; x++)
		{
			const float fx = ((float)x + 0.5f) / (float)w * 2.0f - 1.0f;
			const bool bInIris = (fx * fx + fy * fy) <= fIrisSq;
			const float fPupil = bInIris ? (float)m_maskPixels[(size_t)y * w + x] : 0.0f;
			fRow += fPupil + 0.5f;
			m_maskColCDF[(size_t)y * w + x] = fRow;
			if (fabsf(fx) <= fBound && fabsf(fy) <= fBound)
			{
				fFillSum += fPupil / 255.0f;
				nFillCount++;
			}
		}
		const float fInvRow = 1.0f / fRow;
		for (int x = 0; x < w; x++)
			m_maskColCDF[(size_t)y * w + x] *= fInvRow;
		fTotal += fRow;
		m_maskRowCDF[y] = fTotal;
	}
	const float fInvTotal = 1.0f / fTotal;
	for (int y = 0; y < h; y++)
		m_maskRowCDF[y] *= fInvTotal;

	m_maskBound = fBound;
	m_maskFill = nFillCount > 0 ? max(fFillSum / (float)nFillCount, 0.02f) : 1.0f;
	m_maskCDFIrisRadius = fIrisRadius;
	m_maskCDFValid = true;
	return true;
}

// Van der Corput radical inverse in base 2; paired with (i + 0.5) / N it forms the
// Hammersley set. The mask kernel needs a low-discrepancy pattern instead of the
// stratified grid: a regular grid collapses under CDF inversion - only nSide distinct
// v values means only nSide distinct mask ROWS ever get sampled, which turns thin
// vertical structure in the mask (a note stem) into discrete horizontal bands at
// large CoC. Deterministic across frames, so no temporal noise.
static float RadicalInverse2(uint32 i)
{
	i = (i << 16) | (i >> 16);
	i = ((i & 0x00ff00ffu) << 8) | ((i & 0xff00ff00u) >> 8);
	i = ((i & 0x0f0f0f0fu) << 4) | ((i & 0xf0f0f0f0u) >> 4);
	i = ((i & 0x33333333u) << 2) | ((i & 0xccccccccu) >> 2);
	i = ((i & 0x55555555u) << 1) | ((i & 0xaaaaaaaau) >> 1);
	return (float)i * 2.3283064365386963e-10f; // * 2^-32
}

Vec4 CDepthOfFieldStage::SampleMaskKernelTap(float u, float v) const
{
	// Standard 2D CDF inversion: the marginal row CDF with v, that row's conditional column
	// CDF with u, linear interpolation inside the winning bin.
	const int w = m_maskCDFWidth;
	const int h = m_maskCDFHeight;

	int y = (int)(std::lower_bound(m_maskRowCDF.begin(), m_maskRowCDF.end(), v) - m_maskRowCDF.begin());
	y = min(y, h - 1);
	const float fPrevRow = (y > 0) ? m_maskRowCDF[y - 1] : 0.0f;
	const float fRowSpan = max(m_maskRowCDF[y] - fPrevRow, 1e-9f);
	const float fy = ((float)y + clamp_tpl((v - fPrevRow) / fRowSpan, 0.0f, 1.0f)) / (float)h;

	const float* pCol = &m_maskColCDF[(size_t)y * w];
	int x = (int)(std::lower_bound(pCol, pCol + w, u) - pCol);
	x = min(x, w - 1);
	const float fPrevCol = (x > 0) ? pCol[x - 1] : 0.0f;
	const float fColSpan = max(pCol[x] - fPrevCol, 1e-9f);
	const float fx = ((float)x + clamp_tpl((u - fPrevCol) / fColSpan, 0.0f, 1.0f)) / (float)w;

	// Same disc-space convention as the splat quad: quad-local uv to offsets. No vertical
	// flip - the gather shader's tap offsets are applied in texture space (v down), the
	// same space the mask is authored in, so the halo lines up with the splatted
	// silhouette as-is. (A negation here was verified upside-down in the engine.)
	// Taps are relative to the CoC radius, which is the pupil's BOUNDING radius: once the iris
	// is the smaller hole the mask coordinates are rescaled by it, same as the splat quad.
	const float fInvBound = 1.0f / max(m_maskBound, 1e-3f);
	const float px = (fx * 2.0f - 1.0f) * fInvBound;
	const float py = (fy * 2.0f - 1.0f) * fInvBound;

	// Mask rotation: the mask is its own element, turned independently of the iris phase. The
	// splat samples the texture through the inverse rotation, so both views turn together.
	const float c = cosf(m_maskRotation);
	const float s = sinf(m_maskRotation);
	// .z is the jitter's ceiling (see ToUnitDisk). A mask tap has no polygon behind it - the
	// silhouette is the mask's own value field, which the shader cannot invert - so the ceiling
	// is the pupil's bounding circle and the mask's shape is left to the importance sampling.
	return Vec4(px * c - py * s, px * s + py * c, 1.0f, 0.0f);
}

// Field-dependent pupil: barrel clip (cat-eye), coma and astigmatism, all expressed in PUPIL
// units so the shaders can use them without knowing the f-number.
//
// The user authors the effects "wide open"; pupilScale = N_open / N_geo is how big the pupil
// still is relative to the lens wide open. Dividing the barrel geometry by it is what makes
// stopping down remove the clipping for free: the barrel is mechanical and does not move, so a
// smaller pupil simply stops reaching it. Coma is multiplied by it instead, because third-order
// coma goes with the square of the pupil radius in ABSOLUTE terms and the shader's tap radius is
// already normalized to the pupil. Astigmatism is a focus shift, not a pupil-size effect, so it
// is aperture independent.
// Axial chromatic aberration reduced to the one number the shaders need: the radius of the
// SHRUNK channels' disc, in units of the full one. It is a ratio between wavelengths, a property
// of the glass, so it is deliberately NOT aperture scaled - the discs themselves already shrink
// with the circle of confusion, which is why stopping down hides the fringing on its own.
// See AxialChromaticSpec.md.
static float ResolveAxialChromaticScale(float amount)
{
	const float kAxial = 0.35f;   // how far the shrunk channels fall behind at amount = 1
	return 1.0f - kAxial * clamp_tpl(amount, 0.0f, 1.0f);
}

Vec4 CDepthOfFieldStage::ResolveFieldPupil(float catEye, float pupilScale, float coma, float astigmatism)
{
	const float kComa = 0.6f;    // radii a rim tap travels at coma = 1, wide open, in the corner
	const float kAstig = 0.5f;   // ellipse axis ratio at astigmatism = 1, in the corner

	const float p = clamp_tpl(pupilScale, 0.05f, 1.0f);
	const float barrel = max(CRenderer::CV_r_DofCatEyeBarrel, 0.01f);
	// The barrel's apparent offset at the frame corner can never reach the barrel radius: a lens
	// whose barrel slid past the pupil centre would not cover its own sensor, and a pinhole stop
	// on the axis has to pass light at every field position. Without this cap, stopping down
	// (p -> small) blows the offset up faster than the barrel and the corners go black - the
	// opposite of what a real lens does.
	const float reach = clamp_tpl(CRenderer::CV_r_DofCatEyeReach, 0.0f, barrel * 0.97f);

	return Vec4(reach * clamp_tpl(catEye, 0.0f, 1.0f) / p,
	            barrel / p,
	            kComa * clamp_tpl(coma, 0.0f, 1.0f) * p,
	            kAstig * clamp_tpl(astigmatism, -1.0f, 1.0f));
}

// The highlight knee, resolved in ONE place. Two passes threshold on it now - the splat, which
// deposits the excess, and (in lens mode) the downscale, which subtracts exactly that excess
// from the layers the gather is built on. If the two ever disagreed the hybrid would stop
// summing to the frame, so neither is allowed its own copy of the derivation.
// Soft knee spanning +/-50% of the threshold: wide on purpose, a hard cut makes highlights pop
// as the aperture or the focus sweeps past them.
static void ResolveHighlightKnee(float fUserThreshold, float& fThreshold, float& fKnee)
{
	fThreshold = max(fUserThreshold, 0.0f);
	fKnee = max(fThreshold * 0.5f, 0.01f);
}

void CDepthOfFieldStage::Execute()
{
	FUNCTION_PROFILER_RENDERER();

	m_bWroteHDRTarget = false;

	CDepthOfField* pDofRenderTech = (CDepthOfField*)PostEffectMgr()->GetEffect(EPostEffectID::DepthOfField);
	SDepthOfFieldParams dofParams = pDofRenderTech->GetParams();

	// ---------------------------------------------------------------------------------------
	// Wave-optics glare kernel (DiffractionKernelSpec.md). Resolved and ticked BEFORE the depth
	// of field's own early-out: the glare of a point source is the diffraction pattern of the
	// pupil whether or not anything in the frame is out of focus, so a camera at hyperfocal
	// distance must still get its sunstars. The bloom stage reads the finished kernel through
	// GetDiffractionKernel(); nothing about it travels as a post param.
	{
		const bool bMaskTex = CTexture::IsTextureExist(dofParams.pBokehShapeTex);
		// The same forced-blade diagnostic the bokeh kernel honours - a triangle is unmissable
		// in a diffraction pattern too (three blades throw six rays).
		const float fKernelBlades = (CRenderer::CV_r_DofBokehQuality >= 3)
		                            ? (float)CRenderer::CV_r_DofBokehQuality
		                            : clamp_tpl(dofParams.fApertureBlades, 3.0f, 16.0f);
		const float fKernelCurvature = (CRenderer::CV_r_DofBokehQuality >= 3) ? 0.0f : dofParams.fBladeCurvature;

		SDiffractionPupilDesc pupil;
		pupil.nGridSize = clamp_tpl((int)CRenderer::CV_r_HDRDiffractionKernelSize, 256, 512);
		pupil.fBlades = fKernelBlades;
		pupil.fExponent = ComputeIrisShapeExponent(clamp_tpl(dofParams.fPupilScale, 0.0f, 1.0f), fKernelCurvature);
		pupil.fPhase = dofParams.fBladeRotation;
		// N_mask / N: the iris radius in mask units, exactly the number the splat quad and the
		// gather CDF scale the mask by. Without a mask the pupil is the bare iris polygon.
		pupil.fIrisRadius = bMaskTex ? max(dofParams.fMaskFNumber, 0.7f) / max(dofParams.fApertureFNumber, 0.7f) : 1.0f;
		pupil.fMaskRotation = dofParams.fMaskRotation;
		// p = N_open / N_geo: how far the blades have come out of the barrel. Wide open the blade
		// edges sit on the barrel, so the pupil IS the barrel circle - rings, no rays. Stop down
		// and the polygon emerges from it. This is why a lens only throws sunstars once it is
		// stopped down. Request() quantises it, and only in the range where it bites.
		pupil.fPupilScale = clamp_tpl(dofParams.fPupilScale, 0.0f, 1.0f);
		pupil.fKsa = clamp_tpl(dofParams.fSphericalAberration, -1.0f, 1.0f);
		pupil.fSaWaves = clamp_tpl(CRenderer::CV_r_HDRDiffractionSAWaves, 0.0f, 2.0f);
		if (bMaskTex)
			pupil.maskName = dofParams.pBokehShapeTex->GetName();

		// The kernel is scale free; these two turn it into pixels on the sensor. N is the
		// GEOMETRIC aperture - the smaller of the two holes light passes - because the pattern's
		// size on the sensor is lambda * N * d / L and a mask in front of the lens stops the
		// light down just as the iris does.
		m_fDiffractionNGeo = max(bMaskTex ? max(dofParams.fApertureFNumber, dofParams.fMaskFNumber)
		                                  : dofParams.fApertureFNumber, 0.7f);
		m_fDiffractionSensorWidthMM = max(dofParams.fSensorWidthMM, 1.0f);

		if (CRenderer::CV_r_HDRDiffractionKernel != 0)
			m_diffraction.Request(pupil);

		// Uploads a finished job, never waits for one. The render thread keeps drawing with the
		// previous kernel until the new one lands, which is why a blade-rotation pull cannot hitch.
		m_diffraction.Update(m_graphicsPipeline.GetUniqueIdentifierName().c_str());
	}

	if (dofParams.vFocus.w < 0.0001f)
		return;

	PROFILE_LABEL_SCOPE("DOF");

	// An EXR capture that samples the pupil (MotionBlurDofSpec.md 7.4). The render in progress was
	// taken through one point of the aperture, so the lens itself is in the average of the renders
	// and what this stage adds is only the small disc that point stands for. The pupil effects of
	// the gather and the splat describe the WHOLE opening and would be applied to every small disc
	// as if it were one: the barrel clip moves to the sum, which knows where on the opening each
	// render was, and the flaws that are not sampled are left out.
	CSceneReferredExport& pupilExporter = CSceneReferredExport::Get();
	CSceneReferredExport::SPupilRender pupilRender;
	const bool  bPupilRender = pupilExporter.GetPupilRender(m_graphicsPipeline, pupilRender);
	const float fPupilResidual = bPupilRender ? pupilRender.fResidual : 1.0f;
	// The lens as the user set it, for the capture: resolved before anything is switched off.
	const Vec4  vPupilFieldFull = ResolveFieldPupil(dofParams.fCatEye, dofParams.fPupilScale, dofParams.fComa, dofParams.fAstigmatism);
	if (bPupilRender)
	{
		if ((dofParams.fComa != 0.0f || dofParams.fAstigmatism != 0.0f || dofParams.fSphericalAberration != 0.0f ||
		     dofParams.fAxialChromatic != 0.0f || dofParams.fFieldCurvature != 0.0f) && pupilExporter.ClaimPupilFlawNotice())
		{
			CryLogAlways("[EXR] pupil sampling: coma, astigmatism, spherical and axial chromatic aberration and "
			             "field curvature are not sampled - they are off in this capture");
		}
		dofParams.fCatEye = 0.0f;
		dofParams.fComa = 0.0f;
		dofParams.fAstigmatism = 0.0f;
		dofParams.fSphericalAberration = 0.0f;
		dofParams.fAxialChromatic = 0.0f;
		dofParams.fFieldCurvature = 0.0f;
	}

	CShader* pShader = CShaderMan::s_shPostDepthOfField; // s_shPostMotionBlur;

	Vec4 vFocus = dofParams.vFocus;
	vFocus.w *= 2;  // For backwards compatibility

	float fFNumber = dofParams.fApertureFNumber;
	float fNumApertureSides = clamp_tpl(dofParams.fApertureBlades, 3.0f, 16.0f);

	// r_DepthOfFieldBokehQuality N (N >= 3): diagnostic force mode - N blades at full
	// polygon blend, independent of whatever game code feeds the params. A triangle (3)
	// is unmissable if the kernel shaping works at all.
	if (CRenderer::CV_r_DofBokehQuality >= 3)
	{
		fNumApertureSides = (float)CRenderer::CV_r_DofBokehQuality;
		fFNumber = 8.0f;
	}

	if (dofParams.bGameMode)
	{
		dofParams.vFocus.x = 1.0f / (vFocus.z + 1e-6f);
		dofParams.vFocus.y = -vFocus.y / (vFocus.z + 1e-6f);

		dofParams.vFocus.z = -1.0f / (vFocus.w + 1e-6f);
		dofParams.vFocus.w = vFocus.x / (vFocus.w + 1e-6f);
	}
	else
	{
		dofParams.vFocus.x = 1.0f / (vFocus.y + 1e-6f);
		dofParams.vFocus.y = -vFocus.z / (vFocus.y + 1e-6f);

		dofParams.vFocus.z = 1.0f / (vFocus.x + 1e-6f);
		dofParams.vFocus.w = -vFocus.z / (vFocus.x + 1e-6f);
	}

	// Iris phase, shared with the diffraction streaks so a rotating aperture turns the bokeh
	// polygon and the sunstars together.
	const float fBladeRotation = dofParams.fBladeRotation;

	// Resolved once, consumed by the gather taps below and by the splat mask in the hybrid
	// overlay. The diagnostic force mode wants the shape as readable as it gets, so it pins the
	// blades straight: no arc, exponent 1, the fully formed polygon at any aperture.
	const float fBladeCurvatureEff = (CRenderer::CV_r_DofBokehQuality >= 3) ? 0.0f : dofParams.fBladeCurvature;
	// Roundness follows the opening radius relative to wide open, which is the same pupil scale
	// the field-dependent pupil below uses - one aperture, one geometry.
	const float fIrisPupilScale = clamp_tpl(dofParams.fPupilScale, 0.0f, 1.0f);
	const float fIrisExponent = ComputeIrisShapeExponent(fIrisPupilScale, fBladeCurvatureEff);
	// The other half of the curvature knob: how crisp the polygon's edge is cut in the splat.
	const float fIrisEdgeSoft = ComputeIrisEdgeSoftness(fBladeCurvatureEff);

	// Ground truth log: what actually reaches the kernel, once per change.
	{
		static float s_lastLoggedBlades = -1.0f;
		static float s_lastLoggedFNumber = -1.0f;
		static float s_lastLoggedExponent = -1.0f;
		static float s_lastLoggedPupil = -1.0f;
		if (fabsf(fNumApertureSides - s_lastLoggedBlades) > 0.01f || fabsf(fFNumber - s_lastLoggedFNumber) > 0.01f ||
		    fabsf(fIrisExponent - s_lastLoggedExponent) > 0.01f || fabsf(fIrisPupilScale - s_lastLoggedPupil) > 0.01f)
		{
			s_lastLoggedBlades = fNumApertureSides;
			s_lastLoggedFNumber = fFNumber;
			s_lastLoggedExponent = fIrisExponent;
			s_lastLoggedPupil = fIrisPupilScale;
			CryLog("[DOF] kernel blades=%.0f fNumber=%.1f p=%.2f curv=%.2f irisExp=%.2f edgeSoft=%.3f%s",
			       fNumApertureSides, fFNumber, fIrisPupilScale, fBladeCurvatureEff, fIrisExponent, fIrisEdgeSoft,
			       CRenderer::CV_r_DofBokehQuality >= 3 ? " (FORCED)" : "");
		}
	}

	// Anamorphic squeeze. The cylindrical element compresses the pupil image horizontally, so
	// the gather kernel's horizontal reach shrinks by the same factor while the vertical reach
	// stays the spherical CoC: every out-of-focus disc becomes a vertical oval of
	// height : width = S : 1, which is the desqueezed anamorphic look. 1 = identity.
	const float fSqueeze = clamp_tpl(dofParams.fAnamorphicSqueeze, 1.0f, 2.0f);

	// Field-dependent pupil, resolved once per frame and handed to the gather and the splat
	// unchanged so the two silhouettes can never disagree. .y of the second constant carries the
	// diagnostic flag purely for symmetry with the tonemap's copy; the gather ignores it.
	const Vec4 vFieldPupil = ResolveFieldPupil(dofParams.fCatEye, dofParams.fPupilScale, dofParams.fComa, dofParams.fAstigmatism);

	// The two free lanes of the second constant carry the lens flaws that are focus errors
	// rather than pupil shapes (LensFlawsSpec.md). Field curvature is a depth scale, so it is
	// aperture independent as an error - only its VISIBILITY follows the circle of confusion,
	// which the existing focus math already does for us. Edge softness is a blur floor and does
	// go with the square of the pupil radius, hence the p^2, which is what makes it disappear
	// on stopping down without a separate aperture link.
	const float kFieldCurvature = 0.2f;   // depth error at the frame corner, per unit of curvature
	const float kEdgeSoftness = 0.35f;    // far-layer CoC floor at the corner, wide open, at softness 1
	const float pField = clamp_tpl(dofParams.fPupilScale, 0.05f, 1.0f);
	const Vec4 vFieldPupil2(fSqueeze, (CRenderer::CV_r_DofFieldDebug > 0) ? 1.0f : 0.0f,
	                        kFieldCurvature * clamp_tpl(dofParams.fFieldCurvature, -1.0f, 1.0f),
	                        kEdgeSoftness * clamp_tpl(dofParams.fEdgeSoftness, 0.0f, 1.0f) * pField * pField);

	// Axial chromatic aberration: one scale, shared by the gather and the splat so the halo and
	// the sprite can never disagree on where the coloured rim starts.
	// .y = the iris polygon's edge softness (blade curvature), riding this constant's free lane
	// because it is the one every pupil-drawing pass already receives. The gather does not read
	// it - 49 taps have no crisp edge to soften - but it is filled here as well so the two
	// copies of the constant can never differ.
	const Vec4 vAxialChromatic(ResolveAxialChromaticScale(dofParams.fAxialChromatic), fIrisEdgeSoft, 0.0f, 0.0f);

	// ---------------------------------------------------------------------------------------
	// Lens model (DofLensModelSpec.md). The component asks; the cvar may refuse; the request is
	// already restricted to the user path, where a focal length exists. When this is false not
	// one line below changes and every technique runs its stock permutation.
	// ---------------------------------------------------------------------------------------
	const bool bLensModel = (CRenderer::CV_r_DofLensModel != 0) && dofParams.bLensModel;

	// The circle of confusion in the gather's own units, as one constant.
	//
	//   c_mm(d) = f^2 / (N * (d_f - f)) * (d - d_f) / d      signed DIAMETER on the sensor
	//   c_px    = c_mm * W_px / W_sensor_mm
	//   r_unit  = 0.5 * c_px / U                             U = native px of RADIUS per unit
	//
	// so r_unit = K * (d - d_f) / d with everything else folded into K once per frame. U is not
	// a choice: it is what DofPS's own tap scale works out to, and the splat sizes itself from
	// the same number, so anything else would put the sprite and the halo at different sizes.
	//
	// N is the GEOMETRIC aperture - the smaller of the two holes light actually passes, iris or
	// shape mask - exactly as the component's GetGeometricAperture() resolves it, because a
	// mask in front of the lens shrinks the disc just as an iris does.
	// -1 = nothing logged yet, 0 = last logged OFF, 1 = last logged ON. One line per transition.
	static int s_nLastLensState = -1;
	Vec4 vDofLensModel(0.0f, 0.0f, 0.0f, 0.0f);
	float fLensGatherCap = max(CRenderer::CV_r_DofLensModelMaxCoC, 0.05f);
	float fLensSplatCap = max(CRenderer::CV_r_DofLensModelSplatMaxCoC, 1.0f);
	const float fLensKsa = clamp_tpl(dofParams.fSphericalAberration, -1.0f, 1.0f);

	const float fFrameW = (float)m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth();
	const float fFrameH = (float)m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight();
	const float fUnitPx = 4.0f * max(fFrameW / 1920.0f, fFrameH / 1080.0f);

	// The circle of confusion TEXTURE carries the physical lens, and is clipped only by the
	// largest sprite the splat may draw - because the sprite is sized from that texture, and
	// clipping it to the gather's kernel reach (which is what it used to do) made the splat cap
	// dead code and pinned every sprite inside the gather's own disc. The cvar is a native-pixel
	// DIAMETER, the texture is a RADIUS in gather units. Never below the gather's cap: a splat
	// ceiling under the kernel reach would starve the gather, which is nobody's intent.
	const float fLensPhysCapUnits = max(fLensSplatCap * 0.5f / fUnitPx, fLensGatherCap);
	// The jitter's temporal phase. A per-pixel-only jitter is fixed-pattern noise and the
	// temporal AA cannot average it - it re-accumulates the same error every frame, which is
	// the exact opposite of what the jitter was added for. The frame counter advances the
	// pattern; wrapped at 1024 so it stays an exact float and the golden-ratio phase in the
	// shader keeps full precision. r_DepthOfFieldLensModelJitter 2 pins it to 0 (a frozen
	// pattern, for telling tap structure apart from TAA ghosting).
	const bool  bStaticJitter = (CRenderer::CV_r_DofLensModelJitter > 1.5f);
	// An EXR capture that averages several renders per frame steps the phase with the render and
	// starts it again at every output frame: the pattern converges inside a frame and is the same
	// in the next, which is what the frozen phase of a one-render capture is for.
	const int   nExportPhase  = CSceneReferredExport::Get().GetSubFramePhase();
	const float fJitterFrame  = (nExportPhase >= 0) ? (float)nExportPhase
	                                                : (bStaticJitter ? 0.0f : (float)(SPostEffectsUtils::m_iFrameCounter & 1023));
	// x = that cap; y is the tap jitter amplitude and is filled per gather pass (it scales with
	// the tap spacing, which differs between the two iterations); z = the jitter's frame phase.
	Vec4 vDofLensModel2(fLensPhysCapUnits, 0.0f, fJitterFrame, 0.0f);

	// The hybrid splat is what makes the energy split below legitimate: only when it is actually
	// running is there a second consumer to hand the highlight excess to. Resolved here rather
	// than at the splat call site because the DOWNSCALE, which runs first, is the pass that has
	// to give the energy away.
	const bool bSplat = (CRenderer::CV_r_DofMode == 0);

	// The downscale's copy of the highlight constant: threshold and knee identical to the
	// sprite's (shared derivation), then z = the circle of confusion at which a sprite reaches
	// full strength and w = whether the splat runs at all. With the splat off the gather is the
	// only thing carrying light and w = 0 keeps every texel whole; the stock permutation never
	// reads any of it.
	float fSplitThreshold, fSplitKnee;
	ResolveHighlightKnee(dofParams.fHighlightThreshold, fSplitThreshold, fSplitKnee);
	const Vec4 vDownscaleHighlight(fSplitThreshold, fSplitKnee,
	                               max(CRenderer::CV_r_DofSpriteBokehFadeCoC, 0.0f),
	                               bSplat ? 1.0f : 0.0f);

	if (bLensModel)
	{
		const float f_m = max(dofParams.fLensFocalMM, 1.0f) * 0.001f;
		const bool  bMaskAperture = CTexture::IsTextureExist(dofParams.pBokehShapeTex);
		const float fNGeo = max(bMaskAperture ? max(dofParams.fApertureFNumber, dofParams.fMaskFNumber)
		                                      : dofParams.fApertureFNumber, 0.7f);
		// Focusing AT the focal length is the lens imaging infinity onto the sensor; closer than
		// that has no image at all, so the denominator is floored rather than allowed to flip.
		const float d_f = max(vFocus.z, 1.01f * f_m);
		const float fSensorW = max(dofParams.fSensorWidthMM, 1.0f);

		// 1000 turns the metres of f^2 / (d_f - f) into the millimetres the sensor is measured in.
		// A pupil capture's render keeps the disc of one point of the opening; 1 everywhere else.
		const float K = 0.5f * (f_m * f_m * 1000.0f) * fFrameW / (fNGeo * (d_f - f_m) * fSensorW * fUnitPx) * fPupilResidual;

		// The cap's sign is the debug flag: a kernel reach is positive by construction, so its
		// sign is the one free bit in a constant that has no free lane left.
		vDofLensModel = Vec4(K, d_f, (CRenderer::CV_r_DofLensModelDebug > 0) ? -fLensGatherCap : fLensGatherCap, fLensKsa);

		// One line per change, plus the uncapped reach at a one-second beat while the diagnostic
		// is on: K IS the far circle of confusion at infinity, so it says directly how far past
		// the kernel cap the physical lens is asking to go.
		static float s_lastFocal = -1.0f, s_lastN = -1.0f, s_lastFocus = -1.0f, s_lastSensor = -1.0f, s_lastKsa = -2.0f;
		if (s_nLastLensState != 1 || fabsf(dofParams.fLensFocalMM - s_lastFocal) > 0.05f ||
		    fabsf(fNGeo - s_lastN) > 0.005f || fabsf(d_f - s_lastFocus) > 0.005f ||
		    fabsf(fSensorW - s_lastSensor) > 0.005f || fabsf(fLensKsa - s_lastKsa) > 0.005f)
		{
			s_nLastLensState = 1;
			s_lastFocal = dofParams.fLensFocalMM;
			s_lastN = fNGeo;
			s_lastFocus = d_f;
			s_lastSensor = fSensorW;
			s_lastKsa = fLensKsa;
			CryLog("[DOF] lens model ON (f=%.1fmm N=%.2f df=%.2fm sensor=%.1fmm sa=%.2f K=%.2f units gatherCap=%.2f physCap=%.2f units / %.0f px)",
			       dofParams.fLensFocalMM, fNGeo, d_f, fSensorW, fLensKsa, K, fLensGatherCap,
			       fLensPhysCapUnits, fLensPhysCapUnits * fUnitPx);
		}
		if (CRenderer::CV_r_DofLensModelDebug > 0)
		{
			static CTimeValue s_lastCoCLog;
			const CTimeValue now = gEnv->pTimer->GetAsyncTime();
			if ((now - s_lastCoCLog).GetSeconds() >= 1.0f)
			{
				s_lastCoCLog = now;
				// Near side sampled at half the focus distance, which is where a foreground
				// object usually sits; the far side at infinity, which is its own maximum.
				const float dNear = max(d_f * 0.5f, 0.01f);
				CryLog("[DOF] lens model uncapped CoC: far(inf)=%.2f near(%.2fm)=%.2f units, cap=%.2f (%.0f%% clipped at infinity)",
				       K, dNear, K * (d_f - dNear) / dNear, fLensGatherCap,
				       100.0f * max(0.0f, 1.0f - fLensGatherCap / max(K, 1e-4f)));
			}
		}
	}
	else
	{
		if (s_nLastLensState == 1)
		{
			s_nLastLensState = 0;
			CryLog("[DOF] lens model OFF");
		}
		// Even off, the spherical aberration reaches the splat and the ghosts: it is a property
		// of the glass, and EvalPupilShape applies it in both permutations (at 0 it is exactly
		// 1, so the stock look is unchanged).
		vDofLensModel = Vec4(0.0f, 0.0f, fLensGatherCap, fLensKsa);
	}

	// The runtime flag every lens-mode permutation is selected by. %_RT_SAMPLE0 is the second
	// gather iteration and %_RT_SAMPLE1 the splat's depth dilation, so SAMPLE2 is the first free
	// bit in this shader.
	const uint64 nLensRTMask = bLensModel ? g_HWSR_MaskBit[HWSR_SAMPLE2] : 0;

	// Once per change, never per frame: these four user values reach the shaders as derived
	// numbers, so the log prints both sides of the derivation.
	{
		static float s_lastCatEye = -1.0f, s_lastPupilScale = -1.0f, s_lastComa = -1.0f, s_lastAstig = -2.0f;
		static float s_lastFieldCurvature = -2.0f, s_lastEdgeSoftness = -1.0f, s_lastAxial = -1.0f;
		if (fabsf(dofParams.fCatEye - s_lastCatEye) > 0.005f || fabsf(dofParams.fPupilScale - s_lastPupilScale) > 0.005f ||
		    fabsf(dofParams.fComa - s_lastComa) > 0.005f || fabsf(dofParams.fAstigmatism - s_lastAstig) > 0.005f ||
		    fabsf(dofParams.fFieldCurvature - s_lastFieldCurvature) > 0.005f || fabsf(dofParams.fEdgeSoftness - s_lastEdgeSoftness) > 0.005f ||
		    fabsf(dofParams.fAxialChromatic - s_lastAxial) > 0.005f)
		{
			s_lastCatEye = dofParams.fCatEye;
			s_lastPupilScale = dofParams.fPupilScale;
			s_lastComa = dofParams.fComa;
			s_lastAstig = dofParams.fAstigmatism;
			s_lastFieldCurvature = dofParams.fFieldCurvature;
			s_lastEdgeSoftness = dofParams.fEdgeSoftness;
			s_lastAxial = dofParams.fAxialChromatic;
			CryLog("[DOF] field pupil catEye=%.2f p=%.2f -> offset/field=%.2f barrel=%.2f coma=%.2f astig=%.2f fc=%.2f es=%.2f loca=%.2f",
			       dofParams.fCatEye, dofParams.fPupilScale, vFieldPupil.x, vFieldPupil.y, vFieldPupil.z, vFieldPupil.w,
			       vFieldPupil2.z, vFieldPupil2.w, vAxialChromatic.x);
		}
	}

	// Mask-domain gather: when the mask is the smaller aperture, the taps come from the mask
	// texture's CDF so even the soft halo takes the silhouette. The diagnostic force mode
	// keeps the polygon kernel - diagnostics outrank the mask. The splat pass makes its own
	// (unforced) domain call; the two agree everywhere outside the diagnostic.
	// Pupil = mask x iris. fIrisRadius = N_mask / N is the iris radius in mask units: above 1
	// the mask bounds the pupil and the polygon only trims what pokes past it, below 1 the iris
	// stops down THROUGH the mask, clipping it corner by corner. Once the iris sits deep inside
	// the mask's open centre the mask cannot shape anything, so the polygon kernel takes over.
	const bool  bShapeTexForGather = CRenderer::CV_r_DofBokehQuality < 3 && CTexture::IsTextureExist(dofParams.pBokehShapeTex);
	const float fIrisRadius = max(dofParams.fMaskFNumber, 0.7f) / max(dofParams.fApertureFNumber, 0.7f);
	const bool  bGatherMaskDomain = bShapeTexForGather && fIrisRadius > 0.35f;
	const bool  bMaskKernel = bGatherMaskDomain && EnsureMaskKernelCDF(dofParams.pBokehShapeTex->GetName(), fIrisRadius);
	m_maskRotation = dofParams.fMaskRotation;

	// What a pupil capture needs from the lens, every frame it is armed: the size of the opening
	// in the picture and N points spread over it - the Hammersley set through the same two
	// mappings the gather taps come from, so the average of the renders has the outline the
	// gather and the splat draw.
	if (bLensModel)
	{
		const int nPupilPoints = pupilExporter.GetPupilPointCount(m_graphicsPipeline);
		if (nPupilPoints > 0)
		{
			m_pupilPoints.resize(nPupilPoints);
			for (int i = 0; i < nPupilPoints; ++i)
			{
				const float u = ((float)i + 0.5f) / (float)nPupilPoints;
				const float v = RadicalInverse2((uint32)i);
				Vec4 t(u, v, 0.0f, 0.0f);
				const Vec4 vTap = bMaskKernel ? SampleMaskKernelTap(u, v) : ToUnitDisk(t, fNumApertureSides, fIrisExponent, fBladeRotation);
				m_pupilPoints[i] = Vec2(vTap.x, vTap.y);
			}
			// An iris is centred on the lens axis and a handful of points of it is not quite: move
			// their centre of gravity there, or everything out of focus sits a pixel or two beside
			// where the lens puts it. A mask keeps its own centre of gravity - it is part of its
			// shape, and the gather's taps carry it too.
			if (!bMaskKernel)
			{
				Vec2 vCentre(0.0f, 0.0f);
				for (const Vec2& vPoint : m_pupilPoints)
					vCentre += vPoint;
				vCentre /= (float)nPupilPoints;
				for (Vec2& vPoint : m_pupilPoints)
					vPoint -= vCentre;
			}

			CSceneReferredExport::SLensPupil lens;
			// K is the blur radius at infinity in gather units; the residual is taken out again,
			// because the capture wants the lens and not what this render kept of it.
			lens.fInfinityRadius = 2.0f * (vDofLensModel.x / fPupilResidual) * fUnitPx / fFrameW;
			lens.fFocusDistance = vDofLensModel.y;
			lens.fSqueeze = fSqueeze;
			lens.fCatEyeOffset = vPupilFieldFull.x;
			lens.fBarrel = vPupilFieldFull.y;
			pupilExporter.PublishLensPupil(lens, m_pupilPoints.data(), nPupilPoints);
		}
	}

	// Domain transitions were previously silent, which made mask-kernel dropouts (CDF
	// fallback, texture unbinds, f-number crossing) look like timing bugs. One line per
	// change, never per frame.
	static bool s_bLastMaskKernel = false;
	static bool s_bLastMaskDomain = false;
	if (bMaskKernel != s_bLastMaskKernel || bGatherMaskDomain != s_bLastMaskDomain)
	{
		s_bLastMaskKernel = bMaskKernel;
		s_bLastMaskDomain = bGatherMaskDomain;
		CryLog("[DOF] gather domain=%s (N=%.2f maskN=%.2f texValid=%d cdfOk=%d)",
		       bMaskKernel ? "MASK" : "iris",
		       dofParams.fApertureFNumber, dofParams.fMaskFNumber,
		       CTexture::IsTextureExist(dofParams.pBokehShapeTex) ? 1 : 0,
		       bMaskKernel ? 1 : 0);
	}

	Vec4 vDofParams0 = dofParams.vFocus;

	const float fNearestDofScaleBoost = dofParams.bGameMode ? CRenderer::CV_r_dofMinZBlendMult : 1.0f;
	Vec4 vDofParams1 = Vec4(CRenderer::CV_r_dofMinZ + dofParams.vMinZParams.x, CRenderer::CV_r_dofMinZScale + dofParams.vMinZParams.y, fNearestDofScaleBoost, vFocus.w);

	// For better blending later
	//
	// Scene-referred pipeline (SceneReferredSpec.md S3): both ends of this copy are ACEScg - the
	// source is the already-converted HDR target and the only consumer is this stage's own
	// composite. What it also does, on both paths, is leave $SceneTarget holding the LAST thing
	// written to it for the rest of the frame. $SceneTarget is addressable by name from material
	// shader scripts (ShaderTemplate.cpp) as the refraction source, but every refractive draw
	// happens in the forward transparent block, which CSceneRenderPass::ResolvePass re-fills from
	// the Rec.709 HDR target immediately before, and which finishes long before the conversion
	// point. So refraction reads 709 on both paths; only a shader that read $SceneTarget WITHOUT
	// triggering a resolve would see a stale frame, and that read was already stale in stock CE.
	m_passCopySceneTarget.Execute(m_graphicsPipelineResources.m_pTexHDRTarget, m_graphicsPipelineResources.m_pTexSceneTarget);

	// The sprite bokeh SOURCE BUDGET (S10, decisions/s10-sprite-bokeh-budget.md), resolved HERE -
	// before the downscale - because the downscale is the pass that hands the highlight excess to
	// the splat, and it may only hand over as much as the splat is actually going to deposit. The
	// weight map it produces is the single point of truth for both.
	CTexture* pSpriteBudgetWeight = ExecuteSpriteBudget(dofParams, vDofParams0, vDofParams1, vFieldPupil2,
	                                                    vDofLensModel, vDofLensModel2, vDownscaleHighlight,
	                                                    nLensRTMask, bSplat);
	// x = the flag both shaders branch on. At 0 neither reads the map and both are byte-identical
	// to the un-budgeted pass; the white texture is bound only so the slot is never empty.
	const Vec4 vSpriteBudgetFlag(pSpriteBudgetWeight ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
	CTexture* pSpriteBudgetBind = pSpriteBudgetWeight ? pSpriteBudgetWeight : CRendererResources::s_ptexWhite;

	static CCryNameR dofFocusParam0Name("vDofParamsFocus0");
	static CCryNameR dofFocusParam1Name("vDofParamsFocus1");
	static CCryNameR dofSpriteBudgetName("vDofSpriteBudget");
	static CCryNameR dofTapsName("g_Taps");
	static CCryNameR dofFieldPupilName("vDofFieldPupil");
	static CCryNameR dofFieldPupil2Name("vDofFieldPupil2");
	static CCryNameR dofAxialChromaticName("vDofAxialChromatic");
	static CCryNameR dofLensModelName("vDofLensModel");
	static CCryNameR dofLensModel2Name("vDofLensModel2");
	static CCryNameR dofBokehHighlightName("vDofBokehHighlight");

	// TODO: Compute shader! because the targets are not compressed / able anyway, and we can half resource allocation)
	{
		// 1st downscale stage
		{
			PROFILE_LABEL_SCOPE("DOWNSCALE LAYERS");

			// The lens model is a technique FLAG, and a flag change does not make the pass dirty
			// by itself - the variadic IsDirty is how a pass tracks an input of its own, so
			// toggling Lens Model DOF at runtime re-selects the permutation instead of leaving
			// the previously compiled one bound.
			if (m_passLayerDownscale.IsDirty(nLensRTMask, pSpriteBudgetBind->GetTextureID()))
			{
				static CCryNameTSCRC techNameDownscale("DownscaleDof");
				m_passLayerDownscale.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passLayerDownscale.SetTechnique(pShader, techNameDownscale, nLensRTMask);
				m_passLayerDownscale.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][0]);  // Near
				m_passLayerDownscale.SetRenderTarget(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][1]);  // Far
				m_passLayerDownscale.SetRenderTarget(2, m_graphicsPipelineResources.m_pTexSceneCoC[0]);      // CoC Near/Far
				m_passLayerDownscale.SetState(GS_NODEPTHTEST);
				m_passLayerDownscale.SetTextureSamplerPair(0, m_graphicsPipelineResources.m_pTexLinearDepth, EDefaultSamplerStates::PointClamp);
				m_passLayerDownscale.SetTextureSamplerPair(1, m_graphicsPipelineResources.m_pTexHDRTarget, EDefaultSamplerStates::LinearClamp);
				// The sprite budget's weight map (S10). Point sampled and 1:1 with this pass's own
				// output, so the excess this pass hands over and the excess the splat deposits are
				// scaled by the SAME texel.
				m_passLayerDownscale.SetTextureSamplerPair(2, pSpriteBudgetBind, EDefaultSamplerStates::PointClamp);
				m_passLayerDownscale.SetRequirePerViewConstantBuffer(true);
			}

			m_passLayerDownscale.BeginConstantUpdate();
			m_passLayerDownscale.SetConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
			m_passLayerDownscale.SetConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
			// Field curvature and the edge softness floor are applied inside the shared
			// ComputeCircleOfConfusion, so this pass needs the constant even though it reads
			// none of the pupil lanes. Everything downstream (tile min/max, splat sizing) is
			// built from this output, so bending focus here bends it for every consumer.
			m_passLayerDownscale.SetConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
			// The thin lens itself. Set unconditionally so the constant can never be stale in
			// the frame the permutation switches on.
			m_passLayerDownscale.SetConstant(dofLensModelName, vDofLensModel, eHWSC_Pixel);
			// The physical cap: this pass is where the circle of confusion texture is written, so
			// it is where the only clamp the texture ever takes is applied.
			m_passLayerDownscale.SetConstant(dofLensModel2Name, vDofLensModel2, eHWSC_Pixel);
			// The energy split between the gather and the hybrid splat (spec 3.3). The layers
			// used to carry each texel whole while the sprite deposited the excess above the
			// threshold on top, so a lamp was drawn at up to twice its brightness and by an
			// amount that depended on a purely aesthetic threshold. In lens mode the downscale
			// hands the excess over instead, using the sprite's own knee so that base + sprite
			// is exactly the texel - but only in proportion to the fade the sprite applies, and
			// only when the splat is actually running. This pass repacks zw of the constant for
			// that (see DownscaleDofPS); the splat's own copy is unaffected.
			m_passLayerDownscale.SetConstant(dofBokehHighlightName, vDownscaleHighlight, eHWSC_Pixel);
			m_passLayerDownscale.SetConstant(dofSpriteBudgetName, vSpriteBudgetFlag, eHWSC_Pixel);
			m_passLayerDownscale.Execute();
		}

		// 2nd downscale stage (tile min CoC)
		{
			PROFILE_LABEL_SCOPE("MIN COC DOWNSCALE");
			for (uint32 i = 1; i < MIN_DOF_COC_K; i++)
			{
				if (m_passTileMinCoC[i].IsDirty())
				{
					static CCryNameTSCRC techNameTileMinCoC("TileMinCoC");
					m_passTileMinCoC[i].SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_VS);
					m_passTileMinCoC[i].SetTechnique(pShader, techNameTileMinCoC, 0);
					m_passTileMinCoC[i].SetRenderTarget(0, m_graphicsPipelineResources.m_pTexSceneCoC[i]);  // Near
					m_passTileMinCoC[i].SetState(GS_NODEPTHTEST);
					m_passTileMinCoC[i].SetTextureSamplerPair(0, m_graphicsPipelineResources.m_pTexSceneCoC[i - 1], EDefaultSamplerStates::LinearClamp);
				}

				m_passTileMinCoC[i].BeginConstantUpdate();
				const Vec4 vParams = Vec4((float)m_graphicsPipelineResources.m_pTexSceneCoC[i - 1]->GetWidth(), (float)m_graphicsPipelineResources.m_pTexSceneCoC[i - 1]->GetHeight(),
				                          1.0f / (float)m_graphicsPipelineResources.m_pTexSceneCoC[i - 1]->GetWidth(), 1.0f / (float)m_graphicsPipelineResources.m_pTexSceneCoC[i - 1]->GetHeight());
				m_passTileMinCoC[i].SetConstant(dofFocusParam1Name, vParams, eHWSC_Vertex);
				m_passTileMinCoC[i].Execute();
			}
		}
	}

	// ---------------------------------------------------------------------------------------
	// Gather v2 (r_DepthOfFieldGatherMethod 1): tiles of its own and two coarser levels of the
	// colour layers. Lens model only. With the method at 0 none of this runs and every pass
	// below gets the constants and textures it always got.
	// ---------------------------------------------------------------------------------------
	static CCryNameR dofV2ParamsName("vDofV2Params");
	static CCryNameR dofV2TileName("vDofV2Tile");

	CTexture* const pHalfCoC = m_graphicsPipelineResources.m_pTexSceneCoC[0];
	const bool bGatherV2 = bLensModel && CRenderer::CV_r_DofGatherMethod == 1 &&
	                       AcquireV2Tiles(pHalfCoC->GetWidth(), pHalfCoC->GetHeight());
	const float fV2Cap = clamp_tpl(CRenderer::CV_r_DofGatherMaxCoC, fLensGatherCap, 32.0f);
	const int nV2Features = bGatherV2 ? (CRenderer::CV_r_DofGatherFeatures & 63) : 0;
	// x = half resolution pixels of disc radius per unit of circle of confusion
	const Vec4 vDofV2Params(fUnitPx * 0.5f, fV2Cap, (float)nV2Features, bGatherV2 ? (float)CRenderer::CV_r_DofGatherDebug : 0.0f);
	const Vec4 vDofV2TileLast((float)(m_v2TileWidth - 1), (float)(m_v2TileHeight - 1), 0.0f, 0.0f);

	if (bGatherV2)
	{
		{
			PROFILE_LABEL_SCOPE("GATHER V2 TILES");

			// Astigmatism stretches the disc along one axis and coma pushes taps outwards
			const float fReachScale = 1.0f + fabsf(vFieldPupil.w) + fabsf(vFieldPupil.z);
			const int nDilate = clamp_tpl((int)ceilf(fV2Cap * vDofV2Params.x * fReachScale / (float)kDofV2TileSize) + 1, 1, 6);

			if (m_passV2Tile.IsDirty(m_v2TileGeneration, pHalfCoC->GetTextureID()))
			{
				static CCryNameTSCRC techTile("DofV2Tile");
				m_passV2Tile.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passV2Tile.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2Tile.SetTechnique(pShader, techTile, 0);
				m_passV2Tile.SetRenderTarget(0, m_pTexV2Tile[0]);
				m_passV2Tile.SetState(GS_NODEPTHTEST);
				m_passV2Tile.SetTexture(0, pHalfCoC);
			}

			m_passV2Tile.BeginConstantUpdate();
			m_passV2Tile.SetConstant(dofV2TileName, Vec4((float)(pHalfCoC->GetWidth() - 1), (float)(pHalfCoC->GetHeight() - 1), 0.0f, 0.0f), eHWSC_Pixel);
			m_passV2Tile.Execute();

			if (m_passV2TileDilate.IsDirty(m_v2TileGeneration))
			{
				static CCryNameTSCRC techDilate("DofV2TileDilate");
				m_passV2TileDilate.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passV2TileDilate.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passV2TileDilate.SetTechnique(pShader, techDilate, 0);
				m_passV2TileDilate.SetRenderTarget(0, m_pTexV2Tile[1]);
				m_passV2TileDilate.SetState(GS_NODEPTHTEST);
				m_passV2TileDilate.SetTexture(0, m_pTexV2Tile[0]);
			}

			m_passV2TileDilate.BeginConstantUpdate();
			m_passV2TileDilate.SetConstant(dofV2ParamsName, vDofV2Params, eHWSC_Pixel);
			m_passV2TileDilate.SetConstant(dofV2TileName, Vec4(vDofV2TileLast.x, vDofV2TileLast.y, (float)nDilate, fReachScale), eHWSC_Pixel);
			m_passV2TileDilate.Execute();
		}

		if (nV2Features & 2)
		{
			PROFILE_LABEL_SCOPE("GATHER V2 LEVELS");

			// The quarter and eighth resolution targets of the screen space reflections, which
			// are done with them long before this stage runs
			for (int i = 0; i < 2; ++i)
			{
				CTexture* const pSrcNear = m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[i][0];
				CTexture* const pSrcFar = m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[i][1];

				if (m_passV2Level[i].IsDirty(pSrcNear->GetTextureID(), m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[i + 1][0]->GetTextureID()))
				{
					static CCryNameTSCRC techLevel("DofV2Level");
					m_passV2Level[i].SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
					m_passV2Level[i].SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
					m_passV2Level[i].SetTechnique(pShader, techLevel, 0);
					m_passV2Level[i].SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[i + 1][0]);
					m_passV2Level[i].SetRenderTarget(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[i + 1][1]);
					m_passV2Level[i].SetState(GS_NODEPTHTEST);
					m_passV2Level[i].SetTexture(0, pSrcNear);
					m_passV2Level[i].SetTexture(1, pSrcFar);
				}

				m_passV2Level[i].BeginConstantUpdate();
				m_passV2Level[i].SetConstant(dofV2TileName, Vec4((float)(pSrcNear->GetWidth() - 1), (float)(pSrcNear->GetHeight() - 1), 0.0f, 0.0f), eHWSC_Pixel);
				m_passV2Level[i].Execute();
			}
		}
	}

	{
		// 1st gather pass
		{
			// 49 taps over a disc the lens model is allowed to grow well past the stock four
			// units are 9 px apart, and at that spacing each tap's bilinear footprint reads as a
			// separate COPY of the source: the disc comes apart into a handful of circles trying
			// to form a triangle. 121 taps halve the spacing; the per-pixel jitter below breaks
			// what is left into noise for the temporal AA. The stock permutation keeps its 49 -
			// its reach is capped at four units, where the grid is dense enough.
			const int32 nSquareTapsSide = bLensModel ? 11 : 7;
			const float fRecipTaps = 1.0f / ((float)nSquareTapsSide - 1.0f);

			Vec4 vTaps[11 * 11];
			if (bGatherV2)
			{
				BuildV2RingTaps(vTaps, bMaskKernel, fNumApertureSides, fIrisExponent, fBladeRotation);
			}
			else
			{
				for (int32 y = 0; y < nSquareTapsSide; ++y)
				{
					for (int32 x = 0; x < nSquareTapsSide; ++x)
					{
						Vec4 t = Vec4(x * fRecipTaps, y * fRecipTaps, 0, 0);
						vTaps[x + y * nSquareTapsSide] = bMaskKernel ? SampleMaskKernelTap(((float)(x + y * nSquareTapsSide) + 0.5f) / (float)(nSquareTapsSide * nSquareTapsSide), RadicalInverse2((uint32)(x + y * nSquareTapsSide)))
						                                             : ToUnitDisk(t, fNumApertureSides, fIrisExponent, fBladeRotation);
					}
				}
			}

			// Applied to the finished tap, so both the polygon and the mask kernel take the oval.
			if (fSqueeze > 1.001f)
			{
				for (int32 i = 0; i < nSquareTapsSide * nSquareTapsSide; ++i)
					vTaps[i].x /= fSqueeze;
			}

			PROFILE_LABEL_SCOPE("FAR/NEAR LAYER");

			// Gather v2 writes the same three targets from its own technique
			CFullscreenPass& passGather = bGatherV2 ? m_passV2Gather : m_passGather0;
			const bool bV2Levels = (nV2Features & 2) != 0;

			if (bGatherV2)
			{
				if (m_passV2Gather.IsDirty(m_v2TileGeneration, bV2Levels))
				{
					static CCryNameTSCRC techDofV2("DofV2");
					m_passV2Gather.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
					m_passV2Gather.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
					m_passV2Gather.SetTechnique(pShader, techDofV2, 0);
					m_passV2Gather.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][2]);
					m_passV2Gather.SetRenderTarget(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][3]);
					m_passV2Gather.SetRenderTarget(2, m_graphicsPipelineResources.m_pTexSceneCoCTemp);
					m_passV2Gather.SetState(GS_NODEPTHTEST);

					m_passV2Gather.SetTexture(0, m_pTexV2Tile[1]);
					m_passV2Gather.SetTexture(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][0]);
					m_passV2Gather.SetTexture(2, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][1]);
					// Without the levels the shader only ever reads level 0; the slots still need a texture
					m_passV2Gather.SetTexture(3, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[bV2Levels ? 1 : 0][0]);
					m_passV2Gather.SetTexture(4, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[bV2Levels ? 1 : 0][1]);
					m_passV2Gather.SetTexture(5, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[bV2Levels ? 2 : 0][0]);
					m_passV2Gather.SetTexture(6, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[bV2Levels ? 2 : 0][1]);
					m_passV2Gather.SetSampler(0, EDefaultSamplerStates::LinearClamp);
				}
			}
			else if (m_passGather0.IsDirty(nLensRTMask))
			{
				static CCryNameTSCRC techDOF("Dof");
				m_passGather0.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passGather0.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passGather0.SetTechnique(pShader, techDOF, nLensRTMask);
				m_passGather0.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][2]);
				m_passGather0.SetRenderTarget(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][3]);
				m_passGather0.SetRenderTarget(2, m_graphicsPipelineResources.m_pTexSceneCoCTemp);
				m_passGather0.SetState(GS_NODEPTHTEST);

				m_passGather0.SetTexture(0, m_graphicsPipelineResources.m_pTexLinearDepthScaled[0]);
				m_passGather0.SetTexture(4, m_graphicsPipelineResources.m_pTexSceneCoC[MIN_DOF_COC_K - 1]);
				m_passGather0.SetSampler(0, EDefaultSamplerStates::PointClamp);

				m_passGather0.SetTexture(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][0]);
				m_passGather0.SetTexture(2, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][1]);
				m_passGather0.SetSampler(1, EDefaultSamplerStates::LinearClamp);
			}

			passGather.BeginConstantUpdate();
			vDofParams1.z = (float)(nSquareTapsSide * nSquareTapsSide);
			passGather.SetConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
			passGather.SetConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
			passGather.SetConstantArray(dofTapsName, vTaps, nSquareTapsSide * nSquareTapsSide, eHWSC_Pixel);
			passGather.SetConstant(dofFieldPupilName, vFieldPupil, eHWSC_Pixel);
			passGather.SetConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
			passGather.SetConstant(dofAxialChromaticName, vAxialChromatic, eHWSC_Pixel);
			if (bGatherV2)
			{
				// The same constant with the reach cap of v2 in place of the stock one
				passGather.SetConstant(dofLensModelName, Vec4(vDofLensModel.x, vDofLensModel.y, (vDofLensModel.z < 0.0f) ? -fV2Cap : fV2Cap, vDofLensModel.w), eHWSC_Pixel);
				passGather.SetConstant(dofV2ParamsName, vDofV2Params, eHWSC_Pixel);
				passGather.SetConstant(dofV2TileName, vDofV2TileLast, eHWSC_Pixel);
			}
			else
			{
				passGather.SetConstant(dofLensModelName, vDofLensModel, eHWSC_Pixel);
			}
			// Jitter amplitude: half the tap spacing. The taps are a square grid mapped onto the
			// unit disc, so the spacing there is 2 / side and half of it is 1 / side - the largest
			// offset that keeps a tap inside its own stratum, which is what makes the jitter
			// noise rather than a second, coarser structure.
			//
			// In the MASK domain the amplitude is quartered. The shader clamps a jittered tap
			// back to g_Taps[].z, the aperture's radius at that angle - which for a mask kernel
			// is 1, the bounding circle, because a mask silhouette has no radius function. The
			// clamp therefore does nothing there and a tap can be pushed out of the mask's open
			// area into its closed one, smearing the silhouette the mask kernel exists to keep.
			// A quarter amplitude still breaks up the tap copies inside the shape while staying
			// well within it.
			{
				const float fJitterAmount = bStaticJitter ? 1.0f : clamp_tpl(CRenderer::CV_r_DofLensModelJitter, 0.0f, 1.0f);
				Vec4 vGather0Lens2 = vDofLensModel2;
				vGather0Lens2.y = fJitterAmount / (float)nSquareTapsSide;
				if (bMaskKernel)
					vGather0Lens2.y *= 0.25f;
				passGather.SetConstant(dofLensModel2Name, vGather0Lens2, eHWSC_Pixel);
			}
			passGather.Execute();

			// The tap count is the one number that says whether the dense kernel actually reached
			// the shader, so it rides the existing kernel line.
			static int32 s_lastLoggedTaps = -1;
			static int32 s_lastLoggedJitterMode = -1;
			const int32 nJitterMode = !bLensModel ? 0
			                        : (CRenderer::CV_r_DofLensModelJitter <= 0.0f ? 1 : (bStaticJitter ? 2 : 3))
			                          | (bMaskKernel ? 4 : 0);
			if (nSquareTapsSide != s_lastLoggedTaps || nJitterMode != s_lastLoggedJitterMode)
			{
				s_lastLoggedTaps = nSquareTapsSide;
				s_lastLoggedJitterMode = nJitterMode;
				const float fLoggedJitter = bLensModel
				                          ? (bStaticJitter ? 1.0f : clamp_tpl(CRenderer::CV_r_DofLensModelJitter, 0.0f, 1.0f)) * (bMaskKernel ? 0.25f : 1.0f)
				                          : 0.0f;
				CryLog("[DOF] kernel taps=%dx%d=%d (%s) jitter=%.2f %s%s", nSquareTapsSide, nSquareTapsSide,
				       nSquareTapsSide * nSquareTapsSide, bLensModel ? "lens model" : "stock", fLoggedJitter,
				       (!bLensModel || CRenderer::CV_r_DofLensModelJitter <= 0.0f) ? "off" : (bStaticJitter ? "STATIC (no temporal phase)" : "temporal"),
				       bMaskKernel ? " [mask domain: amplitude x0.25, the polygon clamp cannot hold a mask silhouette]" : "");
			}
		}

		// 2nd gather iteration
		{
			const int32 nSquareTapsSide = 3;
			const float fRecipTaps = 1.0f / ((float)nSquareTapsSide - 1.0f);

			Vec4 vTaps[nSquareTapsSide * nSquareTapsSide];
			for (int32 y = 0; y < nSquareTapsSide; ++y)
			{
				for (int32 x = 0; x < nSquareTapsSide; ++x)
				{
					Vec4 t = Vec4(x * fRecipTaps, y * fRecipTaps, 0, 0);
					vTaps[x + y * nSquareTapsSide] = bMaskKernel ? SampleMaskKernelTap(((float)(x + y * nSquareTapsSide) + 0.5f) / (float)(nSquareTapsSide * nSquareTapsSide), RadicalInverse2((uint32)(x + y * nSquareTapsSide)))
					                                             : ToUnitDisk(t, fNumApertureSides, fIrisExponent, fBladeRotation);
				}
			}

			// Applied to the finished tap, so both the polygon and the mask kernel take the oval.
			if (fSqueeze > 1.001f)
			{
				for (int32 i = 0; i < nSquareTapsSide * nSquareTapsSide; ++i)
					vTaps[i].x /= fSqueeze;
			}

			PROFILE_LABEL_SCOPE("FAR/NEAR LAYER ITERATION");

			if (m_passGather1.IsDirty(nLensRTMask))
			{
				static CCryNameTSCRC techDOF("Dof");
				m_passGather1.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passGather1.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				// The second iteration is a hole-filling dilate in BOTH modes - it is not an
				// energy step - but it still needs the flag so its splat cap and its circle of
				// confusion conventions match the first pass.
				m_passGather1.SetTechnique(pShader, techDOF, g_HWSR_MaskBit[HWSR_SAMPLE0] | nLensRTMask);
				m_passGather1.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][0]);
				m_passGather1.SetRenderTarget(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][1]);
				m_passGather1.SetRenderTarget(2, m_graphicsPipelineResources.m_pTexSceneCoC[0]);
				m_passGather1.SetState(GS_NODEPTHTEST);

				m_passGather1.SetTexture(0, m_graphicsPipelineResources.m_pTexLinearDepthScaled[0]);
				m_passGather1.SetTexture(4, m_graphicsPipelineResources.m_pTexSceneCoC[MIN_DOF_COC_K - 1]);
				m_passGather1.SetSampler(0, EDefaultSamplerStates::PointClamp);

				m_passGather1.SetTexture(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][2]);
				m_passGather1.SetTexture(2, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][3]);
				m_passGather1.SetSampler(1, EDefaultSamplerStates::LinearClamp);
			}

			m_passGather1.BeginConstantUpdate();
			vDofParams1.z = nSquareTapsSide * nSquareTapsSide;
			m_passGather1.SetConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
			m_passGather1.SetConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
			m_passGather1.SetConstantArray(dofTapsName, vTaps, nSquareTapsSide * nSquareTapsSide, eHWSC_Pixel);
			m_passGather1.SetConstant(dofFieldPupilName, vFieldPupil, eHWSC_Pixel);
			m_passGather1.SetConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
			m_passGather1.SetConstant(dofAxialChromaticName, vAxialChromatic, eHWSC_Pixel);
			m_passGather1.SetConstant(dofLensModelName, vDofLensModel, eHWSC_Pixel);
			// No jitter on the second iteration: it is a 3x3 hole-filling dilate, not a sampling
			// of the disc, and jittering a max filter only makes the holes move.
			m_passGather1.SetConstant(dofLensModel2Name, vDofLensModel2, eHWSC_Pixel);
			m_passGather1.Execute();
		}

		// Final composition
		{
			PROFILE_LABEL_SCOPE("COMPOSITE");

			CTexture* const pV2TileBind = bGatherV2 ? m_pTexV2Tile[1].get() : CRendererResources::s_ptexBlack;

			if (m_passComposition.IsDirty(nLensRTMask, pV2TileBind->GetTextureID(), m_v2TileGeneration))
			{
				static CCryNameTSCRC techCompositeDof("CompositeDof");
				m_passComposition.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
				m_passComposition.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
				m_passComposition.SetTechnique(pShader, techCompositeDof, nLensRTMask);
				m_passComposition.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTarget);
				m_passComposition.SetState(GS_NODEPTHTEST);

				m_passComposition.SetTexture(1, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][0]);
				m_passComposition.SetTexture(2, m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][1]);
				m_passComposition.SetSampler(1, EDefaultSamplerStates::LinearClamp);

				m_passComposition.SetTexture(0, m_graphicsPipelineResources.m_pTexLinearDepth);
				m_passComposition.SetTexture(4, m_graphicsPipelineResources.m_pTexSceneTarget);
				m_passComposition.SetTexture(5, pV2TileBind);
				m_passComposition.SetSampler(0, EDefaultSamplerStates::PointClamp);
				// The composite recomputes the circle of confusion, which now needs the field
				// vector, i.e. PS_ScreenSize from the per-view constant buffer.
				m_passComposition.SetRequirePerViewConstantBuffer(true);
			}

			m_passComposition.BeginConstantUpdate();
			m_passComposition.SetConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
			m_passComposition.SetConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
			// Same reason as the downscale: the composite forms its own CoC for the far layer
			// alpha and has to bend focus with exactly the same numbers, or the blended alpha
			// disagrees with the layer it is blending.
			m_passComposition.SetConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
			m_passComposition.SetConstant(dofLensModelName, vDofLensModel, eHWSC_Pixel);
			// LensModelCoC clamps to the physical cap, so every pass that calls it needs it.
			m_passComposition.SetConstant(dofLensModel2Name, vDofLensModel2, eHWSC_Pixel);
			// z is 0 unless gather v2 runs, and the composite then does what it always did
			m_passComposition.SetConstant(dofV2ParamsName, vDofV2Params, eHWSC_Pixel);
			m_passComposition.SetConstant(dofV2TileName, vDofV2TileLast, eHWSC_Pixel);
			m_passComposition.Execute();
		}
	}

	// Hybrid (r_DepthOfFieldMode 0): the gather above has produced the blurred frame exactly
	// as mode 1 does, and the splat layer now goes ON TOP of it, adding back the scattered
	// highlight energy a gather cannot express.
	//
	// The ghosts ride the very same layers, but they are formed in the lens rather than in the
	// scene, so they are independent of the depth of field mode: with the splat off (mode 1)
	// the layer pass still runs and draws them alone. With both off nothing here executes and
	// mode 1 stops at the gather exactly as it always did.
	const bool bGhost = (dofParams.fGhostAmount > 0.001f);
	if (bSplat || bGhost)
	{
		ExecuteSplatLayers(dofParams, vDofParams0, vDofParams1, fNumApertureSides, fIrisExponent, fIrisEdgeSoft,
		                   bSplat, bGhost, bLensModel, vDofLensModel, vDofLensModel2, fLensSplatCap, vFieldPupil2,
		                   pSpriteBudgetBind, vSpriteBudgetFlag);
	}

	m_bWroteHDRTarget = true;
}

// The splat layers live at full resolution and are only needed by the hybrid path, so they are
// created on first use and dropped whenever the render resolution changes.
bool CDepthOfFieldStage::AcquireSplatLayers(int width, int height)
{
	if (width <= 0 || height <= 0)
		return false;

	if (m_pTexSplatLayerNear && m_pTexSplatLayerFar &&
	    m_splatLayerWidth == width && m_splatLayerHeight == height)
		return true;

	ReleaseSplatLayers();

	const uint32 flags = FT_NOMIPS | FT_DONT_STREAM | FT_USAGE_RENDERTARGET;
	const std::string nameNear = "$DofSplatLayerNear" + m_graphicsPipeline.GetUniqueIdentifierName();
	const std::string nameFar  = "$DofSplatLayerFar"  + m_graphicsPipeline.GetUniqueIdentifierName();

	m_pTexSplatLayerNear = CTexture::GetOrCreateRenderTarget(nameNear.c_str(), width, height, Clr_Transparent, eTT_2D, flags, eTF_R16G16B16A16F);
	m_pTexSplatLayerFar  = CTexture::GetOrCreateRenderTarget(nameFar.c_str(),  width, height, Clr_Transparent, eTT_2D, flags, eTF_R16G16B16A16F);

	if (!CTexture::IsTextureExist(m_pTexSplatLayerNear) || !CTexture::IsTextureExist(m_pTexSplatLayerFar))
	{
		ReleaseSplatLayers();
		return false;
	}

	m_splatLayerWidth = width;
	m_splatLayerHeight = height;
	return true;
}

void CDepthOfFieldStage::ReleaseSplatLayers()
{
	m_pTexSplatLayerNear.reset();
	m_pTexSplatLayerFar.reset();
	m_splatLayerWidth = 0;
	m_splatLayerHeight = 0;
}

bool CDepthOfFieldStage::AcquireV2Tiles(int halfWidth, int halfHeight)
{
	const int width = (halfWidth + kDofV2TileSize - 1) / kDofV2TileSize;
	const int height = (halfHeight + kDofV2TileSize - 1) / kDofV2TileSize;
	if (width <= 0 || height <= 0)
		return false;

	if (m_pTexV2Tile[0] && m_pTexV2Tile[1] && m_v2TileWidth == width && m_v2TileHeight == height)
		return true;

	ReleaseV2Tiles();

	const uint32 flags = FT_NOMIPS | FT_DONT_STREAM | FT_USAGE_RENDERTARGET;
	const std::string name0 = "$DofV2Tile0" + m_graphicsPipeline.GetUniqueIdentifierName();
	const std::string name1 = "$DofV2Tile1" + m_graphicsPipeline.GetUniqueIdentifierName();

	m_pTexV2Tile[0] = CTexture::GetOrCreateRenderTarget(name0.c_str(), width, height, Clr_Transparent, eTT_2D, flags, eTF_R16G16B16A16F);
	m_pTexV2Tile[1] = CTexture::GetOrCreateRenderTarget(name1.c_str(), width, height, Clr_Transparent, eTT_2D, flags, eTF_R16G16B16A16F);

	if (!CTexture::IsTextureExist(m_pTexV2Tile[0]) || !CTexture::IsTextureExist(m_pTexV2Tile[1]))
	{
		ReleaseV2Tiles();
		return false;
	}

	m_v2TileWidth = width;
	m_v2TileHeight = height;
	++m_v2TileGeneration;
	return true;
}

void CDepthOfFieldStage::ReleaseV2Tiles()
{
	m_pTexV2Tile[0].reset();
	m_pTexV2Tile[1].reset();
	m_v2TileWidth = 0;
	m_v2TileHeight = 0;
}

// The 121 taps of gather v2: the centre and five rings of 8, 16, 24, 32 and 40, every tap
// standing for the same area of the pupil. The shader relies on the order - the first 49 taps
// are the centre and three rings, which it spreads over the whole disc for its sparser loop.
// A mask kernel has no rings of its own: its taps are sorted by radius, which puts them in the
// same order.
void CDepthOfFieldStage::BuildV2RingTaps(Vec4* pTaps, bool bMaskKernel, float blades, float shapeExponent, float rotation) const
{
	const int nRings = 5;
	const int nTaps = 121;

	if (bMaskKernel)
	{
		for (int i = 0; i < nTaps; ++i)
			pTaps[i] = SampleMaskKernelTap(((float)i + 0.5f) / (float)nTaps, RadicalInverse2((uint32)i));

		std::sort(pTaps, pTaps + nTaps, [](const Vec4& a, const Vec4& b)
		{
			return a.x * a.x + a.y * a.y < b.x * b.x + b.y * b.y;
		});
		return;
	}

	pTaps[0] = Vec4(0.0f, 0.0f, powf(NGon_Rad(-rotation, blades), shapeExponent), 0.0f);

	int n = 1;
	for (int k = 1; k <= nRings; ++k)
	{
		const int nCount = 8 * k;
		// The rim of the disc is half a ring spacing past the last ring
		const float fRadius = (float)k / ((float)nRings + 0.5f);
		for (int j = 0; j < nCount; ++j)
		{
			// Every ring starts at another angle, so the taps do not line up along spokes
			const float fAngle = gf_PI2 * ((float)j + 0.618f * (float)k) / (float)nCount;
			const float fPolyRad = powf(NGon_Rad(fAngle - rotation, blades), shapeExponent);
			const float rr = fRadius * fPolyRad;
			pTaps[n++] = Vec4(rr * cosf(fAngle), rr * sinf(fAngle), fPolyRad, 0.0f);
		}
	}
}

// The ghost layer. Same size and format as the splat layers - the ghost draws are rasterized at
// native layer resolution, so anything smaller would only cost the discs their edges - but its
// own allocation, because it must survive past the splat overlay: it is added to the frame after
// the glare family has taken its light sources, not with the splats.
bool CDepthOfFieldStage::AcquireGhostLayer(int width, int height)
{
	if (width <= 0 || height <= 0)
		return false;

	if (m_pTexGhostLayer && m_ghostLayerWidth == width && m_ghostLayerHeight == height)
		return true;

	ReleaseGhostLayer();

	const uint32 flags = FT_NOMIPS | FT_DONT_STREAM | FT_USAGE_RENDERTARGET;
	const std::string name = "$DofGhostLayer" + m_graphicsPipeline.GetUniqueIdentifierName();

	m_pTexGhostLayer = CTexture::GetOrCreateRenderTarget(name.c_str(), width, height, Clr_Transparent, eTT_2D, flags, eTF_R16G16B16A16F);

	if (!CTexture::IsTextureExist(m_pTexGhostLayer))
	{
		ReleaseGhostLayer();
		return false;
	}

	m_ghostLayerWidth = width;
	m_ghostLayerHeight = height;
	return true;
}

void CDepthOfFieldStage::ReleaseGhostLayer()
{
	m_pTexGhostLayer.reset();
	m_ghostLayerWidth = 0;
	m_ghostLayerHeight = 0;
	m_bGhostLayerValid = false;
}

void CDepthOfFieldStage::Resize(int renderWidth, int renderHeight)
{
	// Drop them; the next hybrid frame reallocates at the new size.
	ReleaseSplatLayers();
	ReleaseGhostLayer();
	ReleaseSpriteBudgetTargets();
	ReleaseV2Tiles();
}

//////////////////////////////////////////////////////////////////////////////////////////////////
// THE SPRITE BOKEH SOURCE BUDGET (S10, decisions/s10-sprite-bokeh-budget.md)
//
// The splat pass draws one sprite per grid cell over the highlight threshold, and a threshold does
// not bound a population: under a physically lit frame "+2 stops over mid grey" is most of a
// sunlit image, and each of those cells rasterizes a disc of up to
// r_DepthOfFieldLensModelSplatMaxCoC native pixels into two blended RGBA16F targets. That is the
// reported "sprite bokeh on, frame rate gone", and it is the same failure the wave glare had
// before decisions/s8-glare-budget.md - measured there, fixed there, and never carried across to
// this pass because the DOF's energy split was assumed to govern it. It governs where the light
// GOES; it says nothing about how many sprites are drawn.
//
// Four passes, no CPU round trip in the hot path:
//
//   0. DofSpriteWeight       the grid -> (priority, weight, excess). THE weight, for both consumers.
//   1. DofSpriteSourceStats  that -> 8x8 tiles: (raw, drawn, summed excess, excess handed back)
//   2. DofSpriteStatsReduce  tiles -> a fixed 16x16
//   3. DofSpriteBudget       16x16 -> one texel, and the cutoff for the NEXT frame
//
// The cutoff step 0 reads is the PREVIOUS frame's, which is the controller's one frame of lag (the
// glare's, unchanged): a hard cut into a bright scene overshoots for two or three frames and then
// settles. r_DepthOfFieldSpriteBokehDebug 2 prints the count, so it is observable rather than
// theoretical.
//////////////////////////////////////////////////////////////////////////////////////////////////

// The first reduction block, in weight-map texels per axis.
static const int kSpriteStatsTileSize = 8;
// HARD CAP on the budget, enforced at the CONSUMER so no console value or config line can get past
// it - the glare's own lesson (decisions/s8-glare-budget.md, addendum 2026-09-05: an unbounded
// budget is what let Windows kill Sandbox as AppHangB1). A bokeh sprite is larger than a glare
// sprite and lands in two blended targets, so this is deliberately the same 4096 and not more.
static const int kSpriteMaxSourceBudget = 4096;

CTexture* CDepthOfFieldStage::ExecuteSpriteBudget(const SDepthOfFieldParams& dofParams, const Vec4& vDofParams0, const Vec4& vDofParams1,
                                                  const Vec4& vFieldPupil2, const Vec4& vLensModel, const Vec4& vLensModel2,
                                                  const Vec4& vDownscaleHighlight, uint64 nLensRTMask, bool bSplat)
{
	const int nRequestedBudget = CRenderer::CV_r_DofSpriteBokehMaxSources;
	const int nDebugMode       = CRenderer::CV_r_DofSpriteBokehDebug;

	// No splat this frame: nothing to budget, and the targets are dropped so pure gather DOF
	// (r_DepthOfFieldMode 1, the engine default) costs exactly what it always did.
	if (!bSplat)
	{
		ReleaseSpriteBudgetTargets();
		UpdateSpriteBudgetReport(0, 0, 0, 0, 0, false, 0.0f);
		return nullptr;
	}

	CTexture* pSceneTarget = m_graphicsPipelineResources.m_pTexSceneTarget;
	CTexture* pDepth       = m_graphicsPipelineResources.m_pTexLinearDepth;
	CTexture* pHalfRes     = m_graphicsPipelineResources.m_pTexHDRTargetMaskedScaled[0][0];

	if (!CTexture::IsTextureExist(pSceneTarget) || !CTexture::IsTextureExist(pDepth) || !CTexture::IsTextureExist(pHalfRes))
		return nullptr;

	// Sized to the DOWNSCALE's own target, not to the splat grid: the downscale is the other
	// consumer and the energy split has to be exact against it. On the native splat grid
	// (r_DepthOfFieldResolutionScale 1) four sprite cells therefore share one weight - see the
	// decision file, "Native grid".
	if (!AcquireSpriteBudgetTargets(pHalfRes->GetWidth(), pHalfRes->GetHeight()))
		return nullptr;

	PROFILE_LABEL_SCOPE("SPRITE BOKEH BUDGET");

	const int nBudget = (nRequestedBudget <= 0) ? kSpriteMaxSourceBudget
	                                            : min(nRequestedBudget, kSpriteMaxSourceBudget);

	static CCryNameTSCRC techSpriteWeight("DofSpriteWeight");
	static CCryNameTSCRC techSourceStats("DofSpriteSourceStats");
	static CCryNameTSCRC techStatsReduce("DofSpriteStatsReduce");
	static CCryNameTSCRC techBudget("DofSpriteBudget");
	static CCryNameR dofFocusParam0Name("vDofParamsFocus0");
	static CCryNameR dofFocusParam1Name("vDofParamsFocus1");
	static CCryNameR dofFieldPupil2Name("vDofFieldPupil2");
	static CCryNameR dofLensModelName("vDofLensModel");
	static CCryNameR dofLensModel2Name("vDofLensModel2");
	static CCryNameR dofBokehHighlightName("vDofBokehHighlight");
	static CCryNameR spriteBudgetName("vDofSpriteBudget");
	static CCryNameR spriteBudget2Name("vDofSpriteBudget2");
	static CCryNameR spriteStats0Name("vDofSpriteStats0");
	static CCryNameR spriteStats1Name("vDofSpriteStats1");
	static CCryNameR spriteBudgetNName("vDofSpriteBudgetN");

	CShader* pShader = CShaderMan::s_shPostDepthOfField;

	const int nGridW = m_pTexSpriteWeight->GetWidth();
	const int nGridH = m_pTexSpriteWeight->GetHeight();

	// The texel THIS frame's weights are measured against: the one the controller wrote last
	// frame. The chain below then writes the other half of the ping-pong.
	CTexture* pPrev = m_pTexSpriteStats[m_nSpriteStatsIndex];

	// -------- step 0: the weight map, the one number both consumers read --------
	{
		if (m_passSpriteWeight.IsDirty(nLensRTMask, pSceneTarget->GetTextureID(), pPrev->GetTextureID()))
		{
			m_passSpriteWeight.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passSpriteWeight.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passSpriteWeight.SetTechnique(pShader, techSpriteWeight, nLensRTMask);
			m_passSpriteWeight.SetRenderTarget(0, m_pTexSpriteWeight);
			m_passSpriteWeight.SetState(GS_NODEPTHTEST);
			m_passSpriteWeight.SetTextureSamplerPair(0, pSceneTarget, EDefaultSamplerStates::PointClamp);
			m_passSpriteWeight.SetTextureSamplerPair(1, pDepth, EDefaultSamplerStates::PointClamp);
			m_passSpriteWeight.SetTextureSamplerPair(2, pPrev, EDefaultSamplerStates::PointClamp);
			// The circle of confusion is derived here from the same helper the downscale uses,
			// which reads the field curvature out of the per-view constants.
			m_passSpriteWeight.SetRequirePerViewConstantBuffer(true);
		}

		// One quarter of a grid texel in this pass's UV: the four taps then land on exactly the
		// four native texels of the cell, which is the set DofBokehRefVS thresholds.
		const float fTapU = 0.25f / (float)max(nGridW, 1);
		const float fTapV = 0.25f / (float)max(nGridH, 1);
		const float fSkyWeight = clamp_tpl(CRenderer::CV_r_DofSpriteBokehSkyWeight, 0.0f, 1.0f);

		// Native pixels of disc DIAMETER per unit of circle of confusion - the sprite's own scale
		// (LensCoCUnitPixels x 2), so the sub-pixel cull in the weight pass is the sprite's cull
		// and not a second, different one.
		const float fFrameW = (float)m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth();
		const float fFrameH = (float)m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight();
		const float fDiameterPerUnit = 8.0f * max(fFrameW / 1920.0f, fFrameH / 1080.0f);

		m_passSpriteWeight.BeginConstantUpdate();
		m_passSpriteWeight.SetConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
		m_passSpriteWeight.SetConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
		m_passSpriteWeight.SetConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
		m_passSpriteWeight.SetConstant(dofLensModelName, vLensModel, eHWSC_Pixel);
		m_passSpriteWeight.SetConstant(dofLensModel2Name, vLensModel2, eHWSC_Pixel);
		// The DOWNSCALE's packing of the highlight constant (threshold, knee, fade CoC, splat on),
		// deliberately: this pass has to select the same cells the split hands energy over for.
		m_passSpriteWeight.SetConstant(dofBokehHighlightName, vDownscaleHighlight, eHWSC_Pixel);
		m_passSpriteWeight.SetConstant(spriteBudgetName, Vec4(1.0f, fSkyWeight, fTapU, fTapV), eHWSC_Pixel);
		m_passSpriteWeight.SetConstant(spriteBudget2Name, Vec4(fDiameterPerUnit, 0.0f, 0.0f, 0.0f), eHWSC_Pixel);
		m_passSpriteWeight.Execute();
	}

	// -------- steps 1-3: the cutoff controller, for the NEXT frame --------
	m_nSpriteStatsIndex ^= 1;
	CTexture* pCur = m_pTexSpriteStats[m_nSpriteStatsIndex];

	const int nTileW = m_pTexSpriteTileStats->GetWidth();
	const int nTileH = m_pTexSpriteTileStats->GetHeight();
	const int nMidW  = m_pTexSpriteStatsMid->GetWidth();
	const int nMidH  = m_pTexSpriteStatsMid->GetHeight();

	if (m_passSpriteSourceStats.IsDirty(m_pTexSpriteWeight->GetTextureID()))
	{
		m_passSpriteSourceStats.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
		m_passSpriteSourceStats.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
		m_passSpriteSourceStats.SetTechnique(pShader, techSourceStats, 0);
		m_passSpriteSourceStats.SetRenderTarget(0, m_pTexSpriteTileStats);
		m_passSpriteSourceStats.SetState(GS_NODEPTHTEST);
		m_passSpriteSourceStats.SetTextureSamplerPair(0, m_pTexSpriteWeight, EDefaultSamplerStates::PointClamp);
	}

	m_passSpriteSourceStats.BeginConstantUpdate();
	m_passSpriteSourceStats.SetConstant(spriteStats0Name,
	                                    Vec4(1.0f / (float)max(nGridW, 1), 1.0f / (float)max(nGridH, 1),
	                                         (float)kSpriteStatsTileSize, (float)kSpriteStatsTileSize), eHWSC_Pixel);
	m_passSpriteSourceStats.SetConstant(spriteStats1Name,
	                                    Vec4((float)nGridW, (float)nGridH, (float)nTileW, (float)nTileH), eHWSC_Pixel);
	m_passSpriteSourceStats.Execute();

	const int nReduceX = (nTileW + nMidW - 1) / nMidW;
	const int nReduceY = (nTileH + nMidH - 1) / nMidH;

	if (m_passSpriteStatsReduce.IsDirty(m_pTexSpriteTileStats->GetTextureID()))
	{
		m_passSpriteStatsReduce.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
		m_passSpriteStatsReduce.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
		m_passSpriteStatsReduce.SetTechnique(pShader, techStatsReduce, 0);
		m_passSpriteStatsReduce.SetRenderTarget(0, m_pTexSpriteStatsMid);
		m_passSpriteStatsReduce.SetState(GS_NODEPTHTEST);
		m_passSpriteStatsReduce.SetTextureSamplerPair(0, m_pTexSpriteTileStats, EDefaultSamplerStates::PointClamp);
	}

	m_passSpriteStatsReduce.BeginConstantUpdate();
	m_passSpriteStatsReduce.SetConstant(spriteStats0Name,
	                                    Vec4(1.0f / (float)max(nTileW, 1), 1.0f / (float)max(nTileH, 1),
	                                         (float)nReduceX, (float)nReduceY), eHWSC_Pixel);
	m_passSpriteStatsReduce.SetConstant(spriteStats1Name,
	                                    Vec4((float)nTileW, (float)nTileH, (float)nMidW, (float)nMidH), eHWSC_Pixel);
	m_passSpriteStatsReduce.Execute();

	if (m_passSpriteBudget.IsDirty(m_pTexSpriteStatsMid->GetTextureID(), pPrev->GetTextureID(), pCur->GetTextureID()))
	{
		m_passSpriteBudget.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
		m_passSpriteBudget.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
		m_passSpriteBudget.SetTechnique(pShader, techBudget, 0);
		m_passSpriteBudget.SetRenderTarget(0, pCur);
		m_passSpriteBudget.SetState(GS_NODEPTHTEST);
		m_passSpriteBudget.SetTextureSamplerPair(0, m_pTexSpriteStatsMid, EDefaultSamplerStates::PointClamp);
		m_passSpriteBudget.SetTextureSamplerPair(1, pPrev, EDefaultSamplerStates::PointClamp);
	}

	m_passSpriteBudget.BeginConstantUpdate();
	m_passSpriteBudget.SetConstant(spriteStats0Name,
	                               Vec4(1.0f / (float)max(nMidW, 1), 1.0f / (float)max(nMidH, 1),
	                                    (float)nMidW, (float)nMidH), eHWSC_Pixel);
	m_passSpriteBudget.SetConstant(spriteStats1Name,
	                               Vec4((float)nMidW, (float)nMidH, 1.0f, 1.0f), eHWSC_Pixel);
	m_passSpriteBudget.SetConstant(spriteBudgetNName, Vec4((float)nBudget, 0.0f, 0.0f, 0.0f), eHWSC_Pixel);
	m_passSpriteBudget.Execute();

	// vDownscaleHighlight.x is the highlight threshold this frame's weight pass ranked against; the
	// report needs it to turn the cutoff (a number in EXCESS over that threshold) into a brightness.
	UpdateSpriteBudgetReport(nDebugMode, nRequestedBudget, nBudget, nGridW, nGridH, true, vDownscaleHighlight.x);

	return m_pTexSpriteWeight;
}

bool CDepthOfFieldStage::AcquireSpriteBudgetTargets(int halfWidth, int halfHeight)
{
	const int w = max(halfWidth, 1);
	const int h = max(halfHeight, 1);

	if (m_pTexSpriteWeight && m_pTexSpriteTileStats && m_pTexSpriteStatsMid &&
	    m_pTexSpriteStats[0] && m_pTexSpriteStats[1] &&
	    m_spriteBudgetWidth == w && m_spriteBudgetHeight == h)
		return true;

	ReleaseSpriteBudgetTargets();

	const uint32 flags = FT_NOMIPS | FT_DONT_STREAM | FT_USAGE_RENDERTARGET;
	const std::string id = m_graphicsPipeline.GetUniqueIdentifierName();

	// The weight map is fp16: it carries a priority and an excess, both HDR, and a weight in
	// [0,1]. Precision there is irrelevant - the weight is a crossfade the eye reads over frames.
	m_pTexSpriteWeight = CTexture::GetOrCreateRenderTarget(("$DofSpriteWeight" + id).c_str(),
	                                                       w, h, Clr_Transparent, eTT_2D, flags, eTF_R16G16B16A16F);

	// The stats chain is RGBA32F and has to be: the middle targets carry a COUNT of up to half a
	// million next to a summed HDR excess, and fp16 runs out of mantissa at 2048 - it would report
	// a population of "65504" for anything large and be believed.
	const int nTileW = (w + kSpriteStatsTileSize - 1) / kSpriteStatsTileSize;
	const int nTileH = (h + kSpriteStatsTileSize - 1) / kSpriteStatsTileSize;
	m_pTexSpriteTileStats = CTexture::GetOrCreateRenderTarget(("$DofSpriteTileStats" + id).c_str(),
	                                                          nTileW, nTileH, Clr_Transparent, eTT_2D, flags, eTF_R32G32B32A32F);
	m_pTexSpriteStatsMid  = CTexture::GetOrCreateRenderTarget(("$DofSpriteStatsMid" + id).c_str(),
	                                                          16, 16, Clr_Transparent, eTT_2D, flags, eTF_R32G32B32A32F);
	// FT_STAGE_READBACK on the 1x1 pair: a persistent staging resource is what makes the report's
	// download two-phase instead of a pipeline stall.
	const uint32 statsFlags = flags | FT_STAGE_READBACK;
	m_pTexSpriteStats[0] = CTexture::GetOrCreateRenderTarget(("$DofSpriteStats0" + id).c_str(),
	                                                         1, 1, Clr_Transparent, eTT_2D, statsFlags, eTF_R32G32B32A32F);
	m_pTexSpriteStats[1] = CTexture::GetOrCreateRenderTarget(("$DofSpriteStats1" + id).c_str(),
	                                                         1, 1, Clr_Transparent, eTT_2D, statsFlags, eTF_R32G32B32A32F);

	if (!CTexture::IsTextureExist(m_pTexSpriteWeight) || !CTexture::IsTextureExist(m_pTexSpriteTileStats) ||
	    !CTexture::IsTextureExist(m_pTexSpriteStatsMid) ||
	    !CTexture::IsTextureExist(m_pTexSpriteStats[0]) || !CTexture::IsTextureExist(m_pTexSpriteStats[1]))
	{
		ReleaseSpriteBudgetTargets();
		return false;
	}

	// A cutoff of zero is "no budget", which is the only safe thing for the first frame to read.
	CClearSurfacePass::Execute(m_pTexSpriteStats[0], Clr_Transparent);
	CClearSurfacePass::Execute(m_pTexSpriteStats[1], Clr_Transparent);
	m_nSpriteStatsIndex = 0;

	m_spriteBudgetWidth = w;
	m_spriteBudgetHeight = h;
	CryLog("[DOF] sprite bokeh budget targets acquired: %d x %d weight map, %d x %d tiles", w, h, nTileW, nTileH);
	return true;
}

void CDepthOfFieldStage::ReleaseSpriteBudgetTargets()
{
	m_pTexSpriteWeight.reset();
	// Not while a download is in flight: the staging resource is the target of a GPU copy that has
	// not necessarily retired.
	if (!m_pTexSpriteStatsInFlight)
	{
		m_pTexSpriteTileStats.reset();
		m_pTexSpriteStatsMid.reset();
		m_pTexSpriteStats[0].reset();
		m_pTexSpriteStats[1].reset();
		m_spriteBudgetWidth = 0;
		m_spriteBudgetHeight = 0;
	}
}

//////////////////////////////////////////////////////////////////////////////////////////////////
// r_DepthOfFieldSpriteBokehDebug 2 - the population, said out loud once a second.
//
// The count is the one number that decides what this pass COSTS, and until now nothing on this
// path counted anything: the user's only instrument was the frame rate. Sixteen bytes come back
// from the GPU a second, two-phase, so nothing ever blocks; the GPU milliseconds come from the
// pass's own PROFILE_LABEL_SCOPE via the render pipeline profiler, which this mode cannot switch
// on and says so rather than printing a zero that would read as "free".
//////////////////////////////////////////////////////////////////////////////////////////////////
void CDepthOfFieldStage::UpdateSpriteBudgetReport(int nDebugMode, int nRequestedBudget, int nBudget,
                                                  int nGridW, int nGridH, bool bInForce, float fThreshold)
{
	const bool bWantReport = (nDebugMode == 2 || nDebugMode == 3) && bInForce;

	if (!bWantReport)
	{
		if (!m_bSpriteReadbackIssued)
		{
			m_pTexSpriteStatsInFlight.reset();
			m_bSpriteReadbackStalled = false;
			m_fSpriteReadbackTime = 0.0f;
		}
		return;
	}

	if (gEnv->pTimer == nullptr)
		return;

	const float fNow = gEnv->pTimer->GetAsyncCurTime();

	if (m_bSpriteReadbackIssued)
	{
		CTexture* pInFlight = m_pTexSpriteStatsInFlight;
		CDeviceTexture* pDevTex = CTexture::IsTextureExist(pInFlight) ? pInFlight->GetDevTexture() : nullptr;
		if (pDevTex == nullptr)
		{
			m_bSpriteReadbackIssued = false;
			m_pTexSpriteStatsInFlight.reset();
			return;
		}

		// Not signalled yet: come back next frame. The whole point of the two-phase download is
		// that this never blocks.
		if (!pDevTex->AccessCurrStagingResource(0, false))
		{
			if ((fNow - m_fSpriteReadbackTime) > 5.0f && !m_bSpriteReadbackStalled)
			{
				m_bSpriteReadbackStalled = true;
				CryLogAlways("[DOF] sprite bokeh budget: the stats download has not signalled in 5 s - no reports");
			}
			return;
		}
		m_bSpriteReadbackStalled = false;

		float fCutoff = 0.0f, fRaw = 0.0f, fDrawn = 0.0f, fResidualFrac = 0.0f;
		const auto statsData = [&fCutoff, &fRaw, &fDrawn, &fResidualFrac](void* pData, uint32 rowPitch, uint32 slicePitch) -> bool
		{
			const float* pTexel = static_cast<const float*>(pData);
			fCutoff = pTexel[0];
			fRaw = pTexel[1];
			fDrawn = pTexel[2];
			fResidualFrac = pTexel[3];
			return true;
		};
		pDevTex->AccessCurrStagingResource(0, false, statsData);

		m_bSpriteReadbackIssued = false;
		m_pTexSpriteStatsInFlight.reset();
		// Time the cadence from the REPORT, not from the request, so a slow fence cannot turn this
		// into a per-frame download.
		m_fSpriteReadbackTime = fNow;

		// The unit every "stops" figure is in: 0.18 on the scene-referred path because the frame is
		// pre-exposed, and 0.18 / the tone map's own exposure off it (S9). Zero means the stock
		// measurement was not available this frame, in which case the threshold itself fell back to
		// its absolute reading and the report says so instead of printing stops over a mid grey
		// that is not the one in force.
		const float fMidGrey = CRendererResources::IsSceneReferredStage(5)
		                       ? CRendererResources::kSceneReferredMidGrey
		                       : CRendererResources::GetStockMidGrey();
		const float fReportGrey = (fMidGrey > 0.0f) ? fMidGrey : CRendererResources::kSceneReferredMidGrey;
		const float fInvLn2 = 1.0f / logf(2.0f);

		float fSplatMs = -1.0f, fBudgetMs = -1.0f;
		if (gcpRendD3D != nullptr)
		{
			const DynArray<RPProfilerDetailedStats>* pStats = gcpRendD3D->GetRPPDetailedStatsArray(false);
			if (pStats != nullptr)
			{
				for (const RPProfilerDetailedStats& stat : *pStats)
				{
					if (strcmp(stat.name, "HIGHLIGHT SPLATS") == 0)
						fSplatMs = stat.gpuTimeSmoothed;
					else if (strcmp(stat.name, "SPRITE BOKEH BUDGET") == 0)
						fBudgetMs = stat.gpuTimeSmoothed;
				}
			}
		}

		const float fSpriteCapPx = max(CRenderer::CV_r_DofLensModelSplatMaxCoC, 1.0f);

		CryLog("[DOF] ---- sprite bokeh sources, once a second (r_DepthOfFieldSpriteBokehDebug 2) ----");
		// fRaw counts the cells the SPLAT would draw with no budget in force: over the highlight
		// threshold AND past the sprite's own two culls (a disc at least a pixel across, and the
		// fade). It is not the plain "over the threshold" count, which is larger.
		CryLog("[DOF]   SOURCES: raw sources = %.0f of the %d x %d grid (over the highlight threshold, disc"
		       " at least a pixel across, faded in) -- one sprite each with no budget, up to %.0f x %.0f"
		       " native px per sprite (r_DepthOfFieldLensModelSplatMaxCoC)",
		       fRaw, nGridW, nGridH, fSpriteCapPx, fSpriteCapPx);
		// WHAT THE CUTOFF ACTUALLY IS. The controller ranks cells by PRIORITY = the cell's EXCESS
		// over the highlight threshold (LensHighlightExcess: working luminance MINUS the threshold,
		// soft-kneed) x the sprite's own fade x the sky weight, and the cutoff is a value on that
		// scale. It is therefore NOT an absolute luminance, and the first build's "= %+.1f stops
		// over mid grey" read a perfectly healthy frame back as "-6.7 stops over mid grey" - a
		// threshold that is itself +2 stops over grey cannot possibly select anything below grey.
		// The excess is in the frame's own working (scene-linear) units, pre-exposed on the
		// scene-referred path, so its own magnitude means nothing on its own.
		//
		// What IS meaningful is the BRIGHTNESS the cutoff stands for: a cell fully faded in and not
		// in the sky keeps a shape from threshold + cutoff upwards, and reaches its full shape at
		// threshold + 2 x cutoff (the weight pass crossfades over one doubling of the cutoff). That
		// one is worth stating in the stops over mid grey the Highlight Threshold is authored in.
		// fThreshold is THIS frame's while the stats are a frame or two old, so under a moving
		// exposure the last digits drift - not worth a history buffer for a once-a-second report.
		CryLog("[DOF]            budget %d (r_DepthOfFieldSpriteBokehMaxSources): %.0f drew a shaped disc,"
		       " cutoff %.4g of EXCESS over the highlight threshold (scene-linear, the same weight the"
		       " controller ranks by, NOT an absolute luminance) -- the other %.0f kept their LIGHT (%.1f%%"
		       " of the source excess, handed back to the GATHER and blurred there) and lost their shape",
		       nBudget, fDrawn, fCutoff,
		       max(fRaw - fDrawn, 0.0f), fResidualFrac * 100.0f);
		if (fCutoff > 0.0f && fThreshold > 0.0f)
		{
			CryLog("[DOF]            in picture terms: the highlight threshold is %.4g (%+.2f stops over mid"
			       " grey), so a cell keeps a shape from %.4g (%+.3f stops) and has its full shape from %.4g"
			       " (%+.3f stops) - a %.3f stop band at the bottom of the population, inside which a cell"
			       " draws a partly faded shape and leaves the rest of its excess in the gather",
			       fThreshold, logf(fThreshold / fReportGrey) * fInvLn2,
			       fThreshold + fCutoff, logf((fThreshold + fCutoff) / fReportGrey) * fInvLn2,
			       fThreshold + 2.0f * fCutoff, logf((fThreshold + 2.0f * fCutoff) / fReportGrey) * fInvLn2,
			       logf((fThreshold + 2.0f * fCutoff) / (fThreshold + fCutoff)) * fInvLn2);
		}
		if (fCutoff <= 0.0f)
		{
			CryLog("[DOF]            cutoff 0 = the budget is NOT binding: the whole population fits, and both"
			       " the downscale's energy split and the splat are bit-identical to the un-budgeted pass");
		}
		if (nRequestedBudget != nBudget)
		{
			CryLog("[DOF]            r_DepthOfFieldSpriteBokehMaxSources %d was CLAMPED to %d: %s",
			       nRequestedBudget, nBudget,
			       (nRequestedBudget <= 0)
			       ? "0 does not mean unlimited here - unlimited is the bug this budget exists for"
			       : "beyond a few thousand shaped discs the picture stops changing and only the frame time grows");
		}
		const float fSkyWeight = clamp_tpl(CRenderer::CV_r_DofSpriteBokehSkyWeight, 0.0f, 1.0f);
		CryLog("[DOF]            sky weight %.2f (r_DepthOfFieldSpriteBokehSkyWeight): a cell at the far plane"
		       " enters that cutoff at %.2f of its excess, so a practical in the scene wins a slot over a sky"
		       " texel of the same brightness. Priority only -- a losing cell keeps every bit of its light in"
		       " the gather, so the frame's total does not move with this number",
		       fSkyWeight, fSkyWeight);
		if (fSplatMs >= 0.0f)
		{
			CryLog("[DOF]            GPU %.2f ms in the splat draw + %.2f ms in the budget's own passes,"
			       " for %.0f sprites (%.1f us each)",
			       fSplatMs, max(fBudgetMs, 0.0f), fDrawn,
			       (fDrawn > 0.5f) ? (1000.0f * fSplatMs / fDrawn) : 0.0f);
		}
		else
		{
			CryLog("[DOF]            GPU time not measured: the render pipeline profiler is not recording."
			       " Set r_profiler 1 (or r_DisplayInfo 3) to put the splat's milliseconds on this line.");
		}
		if (fMidGrey <= 0.0f)
		{
			CryLog("[DOF]            NOTE: the stock path's mid grey is not measured this frame, so the"
			       " highlight threshold is being read as an ABSOLUTE value and the stops on the picture"
			       " terms line are nominal (the cutoff and the counts are unaffected)");
		}
		return;
	}

	if (m_fSpriteReadbackTime > 0.0f && (fNow - m_fSpriteReadbackTime) < 1.0f)
		return;

	// Our own target, downloadable where it stands - no blit.
	CTexture* pStatsTex = m_pTexSpriteStats[m_nSpriteStatsIndex];
	if (!CTexture::IsTextureExist(pStatsTex) || pStatsTex->GetDevTexture() == nullptr)
		return;

	if (m_fSpriteReadbackTime <= 0.0f)
		CryLog("[DOF] sprite bokeh budget report armed (one line group a second)");

	pStatsTex->GetDevTexture()->DownloadToStagingResource(0);
	m_pTexSpriteStatsInFlight = pStatsTex;
	m_bSpriteReadbackIssued = true;
	m_fSpriteReadbackTime = fNow;
}

//////////////////////////////////////////////////////////////////////////////////////////////////
// Lens ghosts into the frame - the ONE place they reach it (LensGhostSpec.md, section 3.4).
//
// The pipeline calls this after the half and quarter resolution downsamples of the HDR target,
// i.e. after every thresholded glare source has been extracted (diffraction streaks, the
// anamorphic flare, the front filter PSF, halation) and after auto exposure has metered, and
// before the tone map, which is the last reader of the HDR target. A ghost is an image of the
// aperture formed by a SECOND-order reflection between two lens surfaces; a flare struck off one
// would be third order, some 1/50 to 1/200 of the ghost, and invisible. So ghosts light nothing:
// they are laid onto the finished frame and nothing downstream thresholds them.
//
// Being here also means they are not motion blurred by the scene's velocities - correct, a ghost
// is formed in the glass and follows the source, not the geometry behind it - and not depth
// masked, exactly as before.
//////////////////////////////////////////////////////////////////////////////////////////////////
void CDepthOfFieldStage::ExecuteGhostComposite()
{
	// Consume-once: whoever calls this ends the frame's ghosts, and a frame in which the DOF
	// stage never ran (r_dof 0, no focus) leaves the flag false and this a no-op.
	if (!m_bGhostLayerValid)
		return;

	m_bGhostLayerValid = false;

	CTexture* pGhostLayer = m_pTexGhostLayer;
	CTexture* pHDRTarget = m_graphicsPipelineResources.m_pTexHDRTarget;
	if (!CTexture::IsTextureExist(pGhostLayer) || !CTexture::IsTextureExist(pHDRTarget))
		return;

	PROFILE_LABEL_SCOPE("LENS GHOST COMPOSITE");

	CShader* pShader = CShaderMan::s_shPostDepthOfField;

	if (m_passGhostComposition.IsDirty())
	{
		static CCryNameTSCRC techGhostCompose("DofGhostComposite");
		m_passGhostComposition.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
		m_passGhostComposition.SetTechnique(pShader, techGhostCompose, 0);
		m_passGhostComposition.SetRenderTarget(0, pHDRTarget);
		// The layer carries only the energy the ghosts deposited, so it is added, not blended.
		m_passGhostComposition.SetState(GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONE);
	}

	// Bound every frame: the layer is lazily allocated and recreated on a resolution change, so
	// its identity is not stable across the pass's cached state. 1:1 read, point sampled.
	m_passGhostComposition.SetTextureSamplerPair(0, pGhostLayer, EDefaultSamplerStates::PointClamp);

	m_passGhostComposition.BeginConstantUpdate();
	m_passGhostComposition.Execute();
}

// Rotation of an RGB colour around the grey axis, the standard 3x3 form. Luminance is preserved
// because the axis of the rotation IS the grey line, which is what makes it a usable stand-in for
// "the next lens surface has a different coating": the ghosts fan out in hue without one of them
// going dark. Negative lobes are clamped away - a rotated colour can leave the RGB cube.
static Vec3 RotateHueAroundGrey(const Vec3& c, float fAngleRad)
{
	const float fCos = cosf(fAngleRad);
	const float fSin = sinf(fAngleRad);
	const float k = 1.0f / 3.0f;
	const float s = sqrtf(k) * fSin;
	const float a = fCos + (1.0f - fCos) * k;          // diagonal
	const float b = k * (1.0f - fCos) - s;             // one off-diagonal
	const float d = k * (1.0f - fCos) + s;             // the other
	return Vec3(max(0.0f, c.x * a + c.y * b + c.z * d),
	            max(0.0f, c.x * d + c.y * a + c.z * b),
	            max(0.0f, c.x * b + c.y * d + c.z * a));
}

//////////////////////////////////////////////////////////////////////////////////////////////////
// Hybrid highlight splat layer (r_DepthOfFieldMode 0)
//
// Runs AFTER the full gather above, and only adds what the gather cannot do: scattered bokeh
// discs for highlights. A gather averages its taps, so a small very bright sample gets flattened
// into its neighbourhood instead of throwing a disc; this pass puts that missing energy back.
//
// One quad per half-resolution pixel is still expanded on the GPU from SV_VertexID - no vertex
// stream at all, a plain non-indexed triangle list of width * height * 6 vertices - but the
// vertex shader now discards all but the highlights through a soft-knee luminance threshold, so
// the surviving quad count is a tiny fraction of the frame and fillrate is bounded. Each survivor
// carries only the EXCESS energy above the knee (hue preserved), which is what keeps the splat
// from double counting what the gather already spread.
//
// Splats accumulate additively into a near and a far layer, then a single fullscreen pass adds
// them onto the gathered HDR target.
//
// The internal reflection ghosts (LensGhostSpec.md) share those layers and that overlay. A ghost
// is an image of the APERTURE, which is precisely what a bokeh sprite is, so it is drawn by the
// same pixel shader and inherits the iris polygon, the shape mask and its rotation, the
// anamorphic oval, the cat-eye clip and the axial chromatic rim without a line of its own. Every
// constant that describes the pupil is therefore resolved ONCE below and handed to both draws -
// that sharing is the whole reason the two live in one function.
//////////////////////////////////////////////////////////////////////////////////////////////////
void CDepthOfFieldStage::ExecuteSplatLayers(const SDepthOfFieldParams& dofParams, const Vec4& vDofParams0, const Vec4& vDofParams1,
                                            float fNumApertureSides, float fIrisExponent, float fIrisEdgeSoft,
                                            bool bSplat, bool bGhost,
                                            bool bLensModel, const Vec4& vLensModel, const Vec4& vLensModel2, float fSplatCapPx,
                                            const Vec4& vGatherFieldPupil2, CTexture* pSpriteBudget, const Vec4& vSpriteBudgetFlag)
{
	// Two views of one constant. The splat and the ghost draws never form a circle of confusion
	// (they read the gather's), so their .z lane carries the SPRITE's own size cap; the overlay
	// pass does form one - it has to mask the far splats by exactly the sharpness the composite
	// blended the far layer with - so it takes the gather's copy unchanged, debug sign included.
	//
	// HALVED on the way in: r_DepthOfFieldLensModelSplatMaxCoC is documented and authored as a
	// DIAMETER in native pixels, while the vertex shader compares it against the quad's half
	// extent. Passing the diameter made every sprite ceiling twice what the cvar said.
	const Vec4 vSpriteLensModel(0.0f, 0.0f, fSplatCapPx * 0.5f, vLensModel.w);
	const Vec4& vLensOverlay = vLensModel;
	PROFILE_LABEL_SCOPE("HYBRID BOKEH SPLATS");

	CShader* pShader = CShaderMan::s_shPostDepthOfField;

	CTexture* pSceneTarget = m_graphicsPipelineResources.m_pTexSceneTarget;
	CTexture* pHDRTarget = m_graphicsPipelineResources.m_pTexHDRTarget;

	if (!CTexture::IsTextureExist(pSceneTarget) || !CTexture::IsTextureExist(pHDRTarget))
		return;

	// Accumulate at full resolution: at half resolution a 64x64 shape mask was drawn into a
	// quarter of the pixels and then bilinearly magnified back up, which is what smeared the
	// silhouette at native res and why supersampling (which raises the internal resolution and
	// therefore the layer resolution) appeared to fix it.
	if (!AcquireSplatLayers(pHDRTarget->GetWidth(), pHDRTarget->GetHeight()))
		return;

	CTexture* pLayerNear = m_pTexSplatLayerNear;
	CTexture* pLayerFar = m_pTexSplatLayerFar;

	// The quad GRID stays at half resolution - one candidate splat per half-res cell, so the
	// vertex count and the economics are unchanged - but the SOURCE is now the full resolution
	// scene copy (sharp, pre-DOF). The old path downscaled the scene first, which averaged a
	// small highlight into its dark neighbourhood BEFORE the threshold ever saw it; the vertex
	// shader now samples the cell's four native texels and thresholds each one, so peak energy
	// survives at native resolution - which is exactly what supersampling was accidentally
	// providing when it made the shapes readable.
	const int32 nLayerWidth = pLayerNear->GetWidth();
	const int32 nLayerHeight = pLayerNear->GetHeight();
	// r_DepthOfFieldResolutionScale >= 1: one quad per NATIVE pixel instead of one per 2x2 cell. The
	// four selection taps then all land inside the quad's own texel (they sit +/- a quarter
	// texel around its centre with a point sampler), so the per-texel excess loop degenerates
	// to an exact single-texel read and the selection granularity IS the native pixel. Costs
	// ~4x the vertex work; the sub-pixel and zero-excess early-outs keep survivors sparse.
	// Value 2 is reserved for a native resolution gather - that path runs on the pooled
	// half-resolution target chain shared with other stages (HDRTargetMaskedScaled, the
	// SceneCoC min-chain), so it needs dedicated allocations and is not part of this tier yet.
	const bool bNativeGrid = CRenderer::CV_r_DofResolutionScale >= 1;
	const int32 nWidth = bNativeGrid ? nLayerWidth : (nLayerWidth + 1) / 2;
	const int32 nHeight = bNativeGrid ? nLayerHeight : (nLayerHeight + 1) / 2;
	const uint32 nBokehVertexCount = uint32(nWidth) * uint32(nHeight) * 3 * 2;

	// Blade count and iris shape exponent arrive already resolved from Execute() - the very
	// numbers the gather taps were built from, so both views of the iris always agree.
	CTexture* pShapeTex = dofParams.pBokehShapeTex;
	const bool bShapeTexValid = CTexture::IsTextureExist(pShapeTex);

	// Ground truth for the shape texture: the name that actually arrived at the post param and
	// whether it resolved to real pixels. A name that arrives but does not resolve is a path
	// problem; no name at all is a delivery problem.
	{
		static CryFixedStringT<256> s_lastName;
		static int s_lastState = -1;
		const char* szShapeName = pShapeTex ? pShapeTex->GetName() : "";
		const int nState = bShapeTexValid ? 1 : 0;
		if (s_lastState != nState || s_lastName != szShapeName)
		{
			s_lastName = szShapeName;
			s_lastState = nState;
			if (pShapeTex)
				CryLog("[DOF] shape texture '%s' -> resolved %s (%dx%d)", szShapeName,
				       bShapeTexValid ? "yes" : "NO", pShapeTex->GetWidth(), pShapeTex->GetHeight());
			else
				CryLog("[DOF] shape texture: none bound, using procedural disc");
		}
	}

	if (!bShapeTexValid)
		pShapeTex = CRendererResources::s_ptexWhite;

	const float fTargetWidth = (float)m_graphicsPipelineResources.m_pTexHDRTarget->GetWidth();
	const float fTargetHeight = (float)m_graphicsPipelineResources.m_pTexHDRTarget->GetHeight();
	const float fAspectRatio = (1920.0f / 1080.0f) * (fTargetHeight / fTargetWidth);
	// .z = horizontal splat scale, 1 / anamorphic squeeze. The pupil image is compressed
	// horizontally by S, so the splat quad (and the mask sampled through it) is too; 1 = spherical.
	const float fSpriteSqueeze = clamp_tpl(dofParams.fAnamorphicSqueeze, 1.0f, 2.0f);
	const Vec4 vAspectRatio(fAspectRatio * (fTargetWidth / 1920.0f), fTargetHeight / 1080.0f, 1.0f / fSpriteSqueeze, CRenderer::CV_r_dofDilation);
	const Vec4 vBokehShape(fNumApertureSides, fIrisExponent, bShapeTexValid ? 1.0f : 0.0f, dofParams.fBladeRotation);

	// Pupil = mask INTERSECT iris, continuous at every f-number. The mask is a light block in
	// FRONT of the lens with its own equivalent f-number; fIrisRadius = N_mask / N is the iris
	// radius in mask units. Iris wider than the mask (> 1): the mask bounds the pupil and the
	// polygon only trims whatever of the silhouette pokes past it. Iris stopped down past the
	// mask (< 1): the polygon bounds the pupil and the mask is sampled at that scale, so the
	// silhouette is clipped corner by corner and rounded off progressively. The two apertures
	// stay two separate mechanisms (mask value field vs blade polygon); the crossover between
	// them is a physical intersection, not a swap. The fill STYLE (radial iris look vs mask
	// value field) follows whichever hole is the smaller one.
	const float fIrisRadius = bShapeTexValid ? max(dofParams.fMaskFNumber, 0.7f) / max(dofParams.fApertureFNumber, 0.7f) : 1.0f;
	const float fMaskBound  = min(fIrisRadius, 1.0f);                                  // pupil bounding radius, mask units
	const float fPolyRadius = bShapeTexValid ? fIrisRadius / fMaskBound : 1.0f;        // polygon radius, quad units
	const float fMaskLook   = bShapeTexValid ? clamp_tpl((fIrisRadius - 0.7f) / 0.6f, 0.0f, 1.0f) : 0.0f;
	const bool  bMaskDomain = bShapeTexValid && fIrisRadius > 1.0f;                    // the mask is the smaller hole (logs)
	// .w: CoC at which a splat reaches full strength (fade-in from a third of it) - keeps the
	// splat's amplitude curve in step with the gather's, which loses energy as a highlight
	// nears focus while an energy-conserving splat only gets brighter.
	const Vec4 vBokehMask(fMaskLook, fMaskBound, fPolyRadius, max(CRenderer::CV_r_DofSpriteBokehFadeCoC, 0.0f));
	// Mask rotation (cos, sin): the mask turns independently of the iris phase; the pixel shader
	// samples the texture through the inverse rotation so it matches the rotated gather taps.
	const Vec4 vBokehMask2(cosf(dofParams.fMaskRotation), sinf(dofParams.fMaskRotation), 0.0f, 0.0f);

	// Field-dependent pupil, from the same derivation the gather used - the splat has to clip
	// its silhouette with exactly the barrel the gather clipped its taps with, or the sprite and
	// the halo underneath it disagree at the frame edges. .x of the second constant is the
	// anamorphic squeeze, which the splat quad has already been narrowed by, so the pixel
	// shader's quad-local coordinate IS pupil space and needs no further correction.
	const Vec4 vFieldPupil = ResolveFieldPupil(dofParams.fCatEye, dofParams.fPupilScale, dofParams.fComa, dofParams.fAstigmatism);
	const Vec4 vFieldPupil2(fSpriteSqueeze, (CRenderer::CV_r_DofFieldDebug > 0) ? 1.0f : 0.0f, 0.0f, 0.0f);
	// Same derivation as the gather's, from the same user amount: the splat draws the shrunk
	// channels at exactly the radius the gather masks its taps to.
	// .y = the iris polygon's edge softness in quad-local radius units, resolved in Execute()
	// from blade curvature (0.06 curved, 0.015 straight) and handed down unchanged. This is
	// what a straight blade actually does differently - it cuts a crisper outline - now that
	// the shape exponent can no longer stretch the corners past the physical polygon.
	const Vec4 vAxialChromatic(ResolveAxialChromaticScale(dofParams.fAxialChromatic), fIrisEdgeSoft, 0.0f, 0.0f);

	// Resolved by the shared helper, because the gather's energy split subtracts exactly this
	// knee from the layers it builds (spec 3.3) and the two may not drift apart.
	// Soft knee spanning +/-50% of the threshold. Wide on purpose: a hard cut makes highlights
	// pop in and out one frame at a time as the aperture or the focus sweeps past them.
	float fHighlightThreshold, fHighlightKnee;
	ResolveHighlightKnee(dofParams.fHighlightThreshold, fHighlightThreshold, fHighlightKnee);
	// Energy gain of a single splat. The pixel shader divides by the disc area to conserve
	// energy; this scales the result back up, since the shape function's own integral is only
	// a fraction of its bounding square (roughly 0.47 for the procedural disc+ring, and
	// anything at all for a shape texture) - hence a user-facing knob rather than a constant.
	float fSplatEnergyGain = max(dofParams.fHighlightGain, 0.0f);

	// A shape mask passes only a fraction of its bounding square - the engine's own bokeh
	// masks average about 0.35 - so a textured splat carries that much less energy than the
	// procedural disc and reads dimmer for the same gain. Compensate by the reciprocal, which
	// is what makes a star as present as the circle it replaces rather than a faint tint on
	// top of the gather disc underneath. A measured per-texture mean would be exact, but the
	// shape texture is a GPU resource with no CPU-side copy, and a readback every time the
	// name changes is not worth it for a constant this forgiving.
	// Exact whenever the CPU-side pupil is available (the same mask pixels the gather kernel
	// samples from, clipped by the same iris radius, measured over the quad); the measured
	// engine-mask average is the fallback for textures the CPU path cannot read.
	const float kShapeMaskTransmittance = 0.35f;
	if (bShapeTexValid)
	{
		const bool bPupilKnown = EnsureMaskKernelCDF(pShapeTex->GetName(), fIrisRadius);
		fSplatEnergyGain /= bPupilKnown ? GetMaskPupilFill() : (bMaskDomain ? kShapeMaskTransmittance : 1.0f);
	}

	// Energy bookkeeping across grid tiers, one rule: a quad deposits
	// (mean excess) * gain / CoC_grid^2 per layer pixel over a disc of (CoC_grid * scale)^2
	// layer pixels, so its TOTAL is mean * gain * scale^2 - exactly the cell's worth of
	// per-source-pixel excess (scale^2 source pixels at their mean). The scale terms cancel,
	// so the SAME user gain deposits the same physical energy on the half-res grid, on the
	// native grid, and at any internal resolution. No correction factor belongs here; the
	// old grid-to-layer divide double-counted the dilution and dimmed every splat 4x.
	// .w is the diagnostic flag: the pixel shader draws the raw silhouette at full
	// strength instead of the energy-normalized deposit, so the shape is unmissable.
	// 1 and 3 draw the silhouette; 2 is the source budget's once-a-second report and must NOT
	// change the picture, or the population it is reporting on is not the one being drawn.
	const float fSpriteDebug = (CRenderer::CV_r_DofSpriteBokehDebug == 1 || CRenderer::CV_r_DofSpriteBokehDebug == 3) ? 1.0f : 0.0f;
	const Vec4 vBokehHighlight(fHighlightThreshold, fHighlightKnee, fSplatEnergyGain, fSpriteDebug);

	static CCryNameR dofFocusParam0Name("vDofParamsFocus0");
	static CCryNameR dofFocusParam1Name("vDofParamsFocus1");
	static CCryNameR dofAspectRatioName("vAspectRatio");
	static CCryNameR dofBokehShapeName("vDofBokehShape");
	static CCryNameR dofBokehHighlightName("vDofBokehHighlight");
	static CCryNameR dofBokehMaskName("vDofBokehMask");
	static CCryNameR dofBokehMask2Name("vDofBokehMask2");
	static CCryNameR dofFieldPupilName("vDofFieldPupil");
	static CCryNameR dofFieldPupil2Name("vDofFieldPupil2");
	static CCryNameR dofAxialChromaticName("vDofAxialChromatic");
	static CCryNameR dofLensModelName("vDofLensModel");
	static CCryNameR dofLensModel2Name("vDofLensModel2");
	static CCryNameR dofSpriteBudgetName("vDofSpriteBudget");

	// Ground truth log, once per change: what the splat grid and the iris actually resolve to.
	{
		static int   s_lastWidth = -1, s_lastHeight = -1, s_lastShapeBound = -1;
		static float s_lastBlades = -1.0f, s_lastBlend = -1.0f, s_lastThreshold = -1.0f;
		const int nShapeState = (bShapeTexValid ? 1 : 0) | (bMaskDomain ? 2 : 0);
		if (nWidth != s_lastWidth || nHeight != s_lastHeight || nShapeState != s_lastShapeBound ||
		    fabsf(fNumApertureSides - s_lastBlades) > 0.01f || fabsf(fIrisExponent - s_lastBlend) > 0.01f ||
		    fabsf(fHighlightThreshold - s_lastThreshold) > 0.01f)
		{
			s_lastWidth = nWidth;
			s_lastHeight = nHeight;
			s_lastShapeBound = nShapeState;
			s_lastBlades = fNumApertureSides;
			s_lastBlend = fIrisExponent;
			s_lastThreshold = fHighlightThreshold;
			CryLog("[DOF] hybrid splat grid %dx%d -> layer %dx%d (%u verts) blades=%.0f irisExp=%.2f edgeSoft=%.3f curv=%.2f rot=%.2f domain=%s (N=%.1f maskN=%.1f) thresh=%.2f shapeTex=%s",
			       nWidth, nHeight, nLayerWidth, nLayerHeight, nBokehVertexCount, fNumApertureSides,
			       fIrisExponent, fIrisEdgeSoft, dofParams.fBladeCurvature, dofParams.fBladeRotation,
			       bMaskDomain ? "MASK" : "iris", dofParams.fApertureFNumber, dofParams.fMaskFNumber,
			       fHighlightThreshold, bShapeTexValid ? "yes" : "no");
		}
	}

	// Clear the splat layers once, before the draw: it accumulates additively into them and the
	// overlay composites whatever ends up there.
	CClearSurfacePass::Execute(pLayerNear, Clr_Transparent);
	CClearSurfacePass::Execute(pLayerFar, Clr_Transparent);

	// The ghosts get a layer of their own, cleared on the frames they run. It is NOT part of the
	// splat overlay: see ExecuteGhostComposite().
	CTexture* pGhostLayer = nullptr;
	if (bGhost && AcquireGhostLayer(nLayerWidth, nLayerHeight))
	{
		pGhostLayer = m_pTexGhostLayer;
		CClearSurfacePass::Execute(pGhostLayer, Clr_Transparent);
	}

	if (bSplat && !m_pSpritePerViewCB)
	{
		m_pSpritePerViewCB = gcpRendD3D->m_DevBufMan.CreateConstantBuffer(sizeof(HLSL_PerViewGlobalConstantBuffer));
		if (m_pSpritePerViewCB)
			m_pSpritePerViewCB->SetDebugName("SpriteBokeh Per-View CB");
	}

	// Accumulate the splats
	if (bSplat && m_pSpritePerViewCB)
	{
		PROFILE_LABEL_SCOPE("HIGHLIGHT SPLATS");

		// The per-view constant buffer describes the half resolution GRID, not the render target:
		// the vertex shader uses it to walk the quad grid, to sample the source, and to turn a
		// circle of confusion into an NDC extent. NDC is resolution independent, so the same
		// geometry rasterized into the full resolution layer simply lands on four times the
		// pixels - which is the whole point of this pass.
		const SRenderViewInfo& viewInfo = m_graphicsPipeline.GetCurrentViewInfo(CCamera::eEye_Left);
		const SRenderViewport customViewport(0, 0, nWidth, nHeight);
		m_graphicsPipeline.GeneratePerViewConstantBuffer(&viewInfo, (int)m_graphicsPipeline.GetViewInfoCount(), m_pSpritePerViewCB, &customViewport);

		D3DViewPort viewport;
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = 0.0f;
		viewport.Width = (float)nLayerWidth;
		viewport.Height = (float)nLayerHeight;
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;

		m_passSpriteSplat.SetRenderTarget(0, pLayerNear);
		m_passSpriteSplat.SetRenderTarget(1, pLayerFar);
		m_passSpriteSplat.SetViewport(viewport);
		m_passSpriteSplat.BeginAddingPrimitives();

		static CCryNameTSCRC techSpriteBokeh("DofBokehRef");
		// SAMPLE1 = depth dilation, SAMPLE2 = lens model. Independent bits: the splat's lens-mode
		// permutation only changes how big a sprite is allowed to get and how the circle of
		// confusion it reads is clamped, so it composes with the dilation as it stands.
		uint64 rtMask = (CRenderer::CV_r_dofDilation > 0.001f) ? g_HWSR_MaskBit[HWSR_SAMPLE1] : 0;
		if (bLensModel)
			rtMask |= g_HWSR_MaskBit[HWSR_SAMPLE2];

		CRenderPrimitive& prim = m_spriteSplatPrimitive;
		prim.SetFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_VS | CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
		prim.SetTechnique(pShader, techSpriteBokeh, rtMask);
		prim.SetRenderState(GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONE);
		prim.SetCullMode(eCULL_None);

		// Procedural geometry: no vertex or index stream, six vertices per source pixel.
		prim.SetCustomVertexStream(~0u, EDefaultInputLayouts::Empty, 0);
		prim.SetDrawInfo(eptTriangleList, 0, 0, nBokehVertexCount);

		// Scene colour and depth are read from the vertex shader as well as the pixel shader.
		prim.SetTexture(0, pSceneTarget, EDefaultResourceViews::Default, EShaderStage_Vertex | EShaderStage_Pixel);
		prim.SetTexture(1, m_graphicsPipelineResources.m_pTexLinearDepth, EDefaultResourceViews::Default, EShaderStage_Vertex | EShaderStage_Pixel);
		prim.SetTexture(2, CRendererResources::s_ptexGrainFilterMap);
		prim.SetTexture(3, pShapeTex);
		// The gather's own circle of confusion (near = tile max, far = tile min, first min-chain
		// level - the raw level is overwritten by the second gather iteration by the time this
		// pass runs). The splat sizes itself from the SAME numbers the gather blurred with, so
		// the two never disagree on how far out of focus a highlight is.
		prim.SetTexture(4, m_graphicsPipelineResources.m_pTexSceneCoC[1], EDefaultResourceViews::Default, EShaderStage_Vertex);
		// The source budget's weight map (S10): the same texel the downscale scaled its energy
		// hand-over by, read with the same point sampler as the source (slot 0).
		prim.SetTexture(5, pSpriteBudget ? pSpriteBudget : CRendererResources::s_ptexWhite,
		                EDefaultResourceViews::Default, EShaderStage_Vertex);
		prim.SetSampler(0, EDefaultSamplerStates::PointClamp, EShaderStage_Vertex | EShaderStage_Pixel);
		prim.SetSampler(1, EDefaultSamplerStates::PointClamp, EShaderStage_Vertex | EShaderStage_Pixel);
		prim.SetSampler(2, EDefaultSamplerStates::PointWrap);
		prim.SetSampler(3, EDefaultSamplerStates::LinearClamp);

		prim.SetInlineConstantBuffer(eConstantBufferShaderSlot_PerView, m_pSpritePerViewCB, EShaderStage_Vertex | EShaderStage_Pixel);

		if (prim.Compile(m_passSpriteSplat) == CRenderPrimitive::eDirty_None)
		{
			auto& constantManager = prim.GetConstantManager();
			constantManager.BeginNamedConstantUpdate();
			constantManager.SetNamedConstant(dofFocusParam0Name, vDofParams0, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofFocusParam1Name, vDofParams1, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofAspectRatioName, vAspectRatio, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofAspectRatioName, vAspectRatio, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehShapeName, vBokehShape, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehMaskName, vBokehMask, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehMaskName, vBokehMask, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofBokehMask2Name, vBokehMask2, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehHighlightName, vBokehHighlight, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofBokehHighlightName, vBokehHighlight, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofFieldPupilName, vFieldPupil, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofFieldPupilName, vFieldPupil, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofAxialChromaticName, vAxialChromatic, eHWSC_Pixel);
			// Vertex: the sprite's own size cap. Pixel: the spherical-aberration apodization,
			// which EvalPupilShape applies in both permutations (at 0 it is exactly 1).
			constantManager.SetNamedConstant(dofLensModelName, vSpriteLensModel, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofLensModelName, vSpriteLensModel, eHWSC_Pixel);
			// The source budget's flag. Vertex only: the pixel shader draws whatever reaches it.
			constantManager.SetNamedConstant(dofSpriteBudgetName, vSpriteBudgetFlag, eHWSC_Vertex);
			constantManager.EndNamedConstantUpdate(&viewport, m_graphicsPipeline.GetCurrentRenderView());

			m_passSpriteSplat.AddPrimitive(&prim);
			m_passSpriteSplat.Execute();
		}
		else
		{
			static bool s_bWarned = false;
			if (!s_bWarned)
			{
				s_bWarned = true;
				CryLogAlways("[DOF] sprite bokeh primitive failed to compile - splat pass skipped");
			}
		}
	}

	if (bGhost && !m_pGhostPerViewCB)
	{
		m_pGhostPerViewCB = gcpRendD3D->m_DevBufMan.CreateConstantBuffer(sizeof(HLSL_PerViewGlobalConstantBuffer));
		if (m_pGhostPerViewCB)
			m_pGhostPerViewCB->SetDebugName("LensGhost Per-View CB");
	}

	// Internal reflection ghosts: one draw per ghost layer into the dedicated ghost target, with
	// the same pixel shader and the same pupil constants the splat above just resolved.
	if (bGhost && pGhostLayer && m_pGhostPerViewCB)
	{
		PROFILE_LABEL_SCOPE("LENS GHOSTS");

		static CCryNameR dofGhost0Name("vDofGhost0");
		static CCryNameR dofGhost1Name("vDofGhost1");

		// QUARTER resolution grid, one candidate ghost per 4x4 native cell: a ghost source is a
		// lamp, the sun or a hot reflection - never a lone sub-pixel highlight - and every layer
		// multiplies the vertex work by the whole grid. Its own per-view constant buffer for the
		// same reason the splat has one: the vertex shader walks its grid through it.
		const int32 nGhostWidth = max(1, (nLayerWidth + 3) / 4);
		const int32 nGhostHeight = max(1, (nLayerHeight + 3) / 4);
		const uint32 nGhostVertexCount = uint32(nGhostWidth) * uint32(nGhostHeight) * 3 * 2;

		const SRenderViewInfo& viewInfo = m_graphicsPipeline.GetCurrentViewInfo(CCamera::eEye_Left);
		const SRenderViewport ghostViewport(0, 0, nGhostWidth, nGhostHeight);
		m_graphicsPipeline.GeneratePerViewConstantBuffer(&viewInfo, (int)m_graphicsPipeline.GetViewInfoCount(), m_pGhostPerViewCB, &ghostViewport);

		D3DViewPort ghostVP;
		ghostVP.TopLeftX = 0.0f;
		ghostVP.TopLeftY = 0.0f;
		ghostVP.Width = (float)nLayerWidth;
		ghostVP.Height = (float)nLayerHeight;
		ghostVP.MinDepth = 0.0f;
		ghostVP.MaxDepth = 1.0f;

		// Target 0 is the ghost layer; DofBokehRefPS is an MRT shader and its far output must
		// still land somewhere, so the far splat layer keeps that slot - the ghost quads carry
		// QuadPos.z = 1, so what they write there is exactly zero.
		m_passGhostSplat.SetRenderTarget(0, pGhostLayer);
		m_passGhostSplat.SetRenderTarget(1, pLayerFar);
		m_passGhostSplat.SetViewport(ghostVP);
		m_passGhostSplat.BeginAddingPrimitives();

		static CCryNameTSCRC techGhost("DofBokehGhost");

		const int nGhostCount = clamp_tpl(dofParams.nGhostCount, 1, kMaxGhostLayers);
		const float fGhostThreshold = max(dofParams.fGhostThreshold, 0.0f);
		// Same soft knee proportion the splat uses, for the same reason: a hard cut makes a
		// source pop its whole chain in and out one frame at a time as the camera moves.
		const float fGhostKnee = max(fGhostThreshold * 0.5f, 0.01f);
		// A ghost is an image of the aperture, so it shrinks with the iris exactly as the pupil
		// does - that is the point of the pupil scale here, and it is the only aperture link the
		// chain needs. 1 = 5% of the frame height wide open.
		const float fGhostRadiusBase = dofParams.fGhostSize * fTargetHeight * 0.05f * dofParams.fPupilScale;
		const Vec3 vGhostTint(dofParams.vGhostTint.x, dofParams.vGhostTint.y, dofParams.vGhostTint.z);

		int nDrawn = 0;
		for (int i = 0; i < nGhostCount; ++i)
		{
			const float t = (float)i / (float)max(nGhostCount - 1, 1);
			// The chain runs from near the centre to past the opposite edge, growing as it goes.
			const float fK = dofParams.fGhostSpread * (0.3f + (1.6f - 0.3f) * t);
			const float fRadiusPx = fGhostRadiusBase * (0.6f + (1.4f - 0.6f) * t);
			// Different coatings on different surfaces, at the price of one CPU matrix: one base
			// tint from the user and the rest fanned out around it in hue.
			// The hue fan is a Rec.709 operation on a Rec.709-authored colour, so it happens
			// first and in that space; only the RESULT crosses into the working space, at the
			// one place it is uploaded (SceneReferredSpec.md S3 deviation 5). Doing it the other
			// way round would rotate hue about the wrong axis and move the coating colours.
			const Vec3 cTint = CRendererResources::ToWorkingSpace(
				RotateHueAroundGrey(vGhostTint, (float)i * dofParams.fGhostHueSpread * DEG2RAD(120.0f)));

			const Vec4 vGhost0(fK, fRadiusPx, fGhostThreshold, fGhostKnee);
			// Energy of a ghost goes with the AREA of the aperture, like everything else the lens
			// passes: the pixel shader spreads a fixed energy over the disc, and the disc area is
			// itself proportional to p^2, so without this factor a ghost got 1/p^2 brighter as the
			// iris closed - blazing specks at f/8 that then fed the streak threshold. With it the
			// per-pixel brightness relative to the scene is what the coating decides and stays
			// put at every f-number; the ghost only shrinks and hardens, as on a real lens.
			// The bokeh splat's user gain (vDofBokehHighlight.z, applied in the shared pixel
			// shader) is divided back out so a lens preset's ghosts do not move with its
			// highlight gain; the pupil-fill correction inside that constant is kept, since a
			// ghost is the same silhouette. kGhostGain = 3 puts amount 1 at the splat's default.
			const float kGhostGain = 3.0f;
			const float fGhostEnergy = dofParams.fGhostAmount * dofParams.fPupilScale * dofParams.fPupilScale
			                           * kGhostGain / max(dofParams.fHighlightGain, 0.05f);
			const Vec4 vGhost1(cTint.x, cTint.y, cTint.z, fGhostEnergy);

			CRenderPrimitive& ghostPrim = m_ghostPrimitives[i];
			ghostPrim.SetFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_VS | CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			ghostPrim.SetTechnique(pShader, techGhost, 0);
			ghostPrim.SetRenderState(GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONE);
			ghostPrim.SetCullMode(eCULL_None);

			ghostPrim.SetCustomVertexStream(~0u, EDefaultInputLayouts::Empty, 0);
			ghostPrim.SetDrawInfo(eptTriangleList, 0, 0, nGhostVertexCount);

			// The same bindings as the splat. Depth (t1) and the gather's CoC (t4) are dead
			// weight for a ghost - it is formed in the lens, not in the scene - but the pixel
			// shader's resource layout is shared, so the slots stay filled.
			ghostPrim.SetTexture(0, pSceneTarget, EDefaultResourceViews::Default, EShaderStage_Vertex | EShaderStage_Pixel);
			ghostPrim.SetTexture(1, m_graphicsPipelineResources.m_pTexLinearDepth, EDefaultResourceViews::Default, EShaderStage_Vertex | EShaderStage_Pixel);
			ghostPrim.SetTexture(2, CRendererResources::s_ptexGrainFilterMap);
			ghostPrim.SetTexture(3, pShapeTex);
			ghostPrim.SetTexture(4, m_graphicsPipelineResources.m_pTexSceneCoC[1], EDefaultResourceViews::Default, EShaderStage_Vertex);
			ghostPrim.SetSampler(0, EDefaultSamplerStates::PointClamp, EShaderStage_Vertex | EShaderStage_Pixel);
			ghostPrim.SetSampler(1, EDefaultSamplerStates::PointClamp, EShaderStage_Vertex | EShaderStage_Pixel);
			ghostPrim.SetSampler(2, EDefaultSamplerStates::PointWrap);
			ghostPrim.SetSampler(3, EDefaultSamplerStates::LinearClamp);

			ghostPrim.SetInlineConstantBuffer(eConstantBufferShaderSlot_PerView, m_pGhostPerViewCB, EShaderStage_Vertex | EShaderStage_Pixel);

			if (ghostPrim.Compile(m_passGhostSplat) != CRenderPrimitive::eDirty_None)
				continue;

			auto& constantManager = ghostPrim.GetConstantManager();
			constantManager.BeginNamedConstantUpdate();
			// Vertex: where this layer sits, how big it is and what it is made of.
			constantManager.SetNamedConstant(dofGhost0Name, vGhost0, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofGhost1Name, vGhost1, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofAspectRatioName, vAspectRatio, eHWSC_Vertex);
			constantManager.SetNamedConstant(dofFieldPupilName, vFieldPupil, eHWSC_Vertex);
			// Pixel: the shared pupil description, byte for byte what the splat draw got.
			constantManager.SetNamedConstant(dofAspectRatioName, vAspectRatio, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehShapeName, vBokehShape, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehMaskName, vBokehMask, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehMask2Name, vBokehMask2, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofBokehHighlightName, vBokehHighlight, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofFieldPupilName, vFieldPupil, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofFieldPupil2Name, vFieldPupil2, eHWSC_Pixel);
			constantManager.SetNamedConstant(dofAxialChromaticName, vAxialChromatic, eHWSC_Pixel);
			// A ghost is an image of the aperture drawn by the splat's own pixel shader, so it
			// inherits the apodization along with everything else that shapes the pupil.
			constantManager.SetNamedConstant(dofLensModelName, vSpriteLensModel, eHWSC_Pixel);
			constantManager.EndNamedConstantUpdate(&ghostVP, m_graphicsPipeline.GetCurrentRenderView());

			m_passGhostSplat.AddPrimitive(&ghostPrim);
			++nDrawn;
		}

		if (nDrawn > 0)
		{
			m_passGhostSplat.Execute();
			// Hand the layer to ExecuteGhostComposite(), which the pipeline calls once the glare
			// family has taken its sources from the HDR target.
			m_bGhostLayerValid = true;
		}

		// Ground truth log, once per change: what the chain actually resolves to.
		{
			static int   s_lastCount = -1;
			static float s_lastAmount = -1.0f, s_lastSpread = -1.0f, s_lastSize = -1.0f, s_lastThresh = -1.0f;
			if (nGhostCount != s_lastCount ||
			    fabsf(dofParams.fGhostAmount - s_lastAmount) > 0.005f ||
			    fabsf(dofParams.fGhostSpread - s_lastSpread) > 0.005f ||
			    fabsf(dofParams.fGhostSize - s_lastSize) > 0.005f ||
			    fabsf(fGhostThreshold - s_lastThresh) > 0.05f)
			{
				s_lastCount = nGhostCount;
				s_lastAmount = dofParams.fGhostAmount;
				s_lastSpread = dofParams.fGhostSpread;
				s_lastSize = dofParams.fGhostSize;
				s_lastThresh = fGhostThreshold;
				CryLog("[DOF] ghosts n=%d amount=%.2f spread=%.2f size=%.2f thresh=%.1f",
				       nGhostCount, dofParams.fGhostAmount, dofParams.fGhostSpread,
				       dofParams.fGhostSize, fGhostThreshold);
			}
		}
	}

	// Normalize the accumulated layers and composite them over the scene copy. Only the SPLAT
	// writes these layers now, so with the splat off (mode 1, ghosts alone) they are empty and
	// this fullscreen pass would add nothing but its own cost.
	if (bSplat)
	{
		PROFILE_LABEL_SCOPE("SPLAT OVERLAY");

		const uint64 nOverlayRTMask = bLensModel ? g_HWSR_MaskBit[HWSR_SAMPLE2] : 0;
		if (m_passSpriteComposition.IsDirty(nOverlayRTMask))
		{
			static CCryNameTSCRC techSpriteCompose("RefDofMbNormalizePass");
			m_passSpriteComposition.SetPrimitiveFlags(CRenderPrimitive::eFlags_ReflectShaderConstants_PS);
			m_passSpriteComposition.SetPrimitiveType(CRenderPrimitive::ePrim_ProceduralTriangle);
			m_passSpriteComposition.SetTechnique(pShader, techSpriteCompose, nOverlayRTMask);
			m_passSpriteComposition.SetRenderTarget(0, m_graphicsPipelineResources.m_pTexHDRTarget);
			// Additive overlay: the HDR target already holds the gathered frame, and the splat
			// layer only carries the extra highlight energy that has to be added on top of it.
			// Where no highlight survived the threshold the layer is zero, so mode 0 collapses
			// to exactly mode 1 in ordinary scenes.
			m_passSpriteComposition.SetState(GS_NODEPTHTEST | GS_BLSRC_ONE | GS_BLDST_ONE);
		}

		// Bound every frame: the layers are lazily allocated and are recreated on a resolution
		// change, so their identity is not stable across the pass's cached state. Point sampled
		// - the layer and the target are the same size now, so this is a 1:1 read.
		m_passSpriteComposition.SetTextureSamplerPair(0, pLayerNear, EDefaultSamplerStates::PointClamp);
		m_passSpriteComposition.SetTextureSamplerPair(1, pLayerFar, EDefaultSamplerStates::PointClamp);
		m_passSpriteComposition.SetTextureSamplerPair(3, m_graphicsPipelineResources.m_pTexLinearDepth, EDefaultSamplerStates::PointClamp);

		m_passSpriteComposition.BeginConstantUpdate();
		m_passSpriteComposition.SetConstant(dofFocusParam0Name, vDofParams0, eHWSC_Pixel);
		m_passSpriteComposition.SetConstant(dofFocusParam1Name, vDofParams1, eHWSC_Pixel);
		m_passSpriteComposition.SetConstant(dofLensModelName, vLensOverlay, eHWSC_Pixel);
		// It forms a circle of confusion of its own through LensModelCoC, so it takes the same
		// physical cap the downscale and the composite clamp to.
		m_passSpriteComposition.SetConstant(dofLensModel2Name, vLensModel2, eHWSC_Pixel);
		// The GATHER's copy: the overlay's far mask has to agree with the composite's far blend
		// down to the field curvature and the edge softness floor, which the splat's own copy of
		// this constant deliberately does not carry.
		m_passSpriteComposition.SetConstant(dofFieldPupil2Name, vGatherFieldPupil2, eHWSC_Pixel);
		m_passSpriteComposition.Execute();
	}
}
