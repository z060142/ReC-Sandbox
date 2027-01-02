// Copyright 2006-2021 Crytek GmbH / Crytek Group. All rights reserved.

/*=============================================================================
   ShadowUtils.h :

   Revision history:
* Created by Nick Kasyan
   =============================================================================*/

#pragma once

#define DEG2RAD_R(a) (f64(a) * (g_PI / 180.0))
#define RAD2DEG_R(a) float((f64)(a) * (180.0 / g_PI))

static const float g_fOmniShadowFov = 95.0f;
static const float g_fOmniLightFov = 90.5f;

class CPoissonDiskGen
{
	std::vector<Vec2>                   m_vSamples;

	static std::vector<CPoissonDiskGen> s_kernelSizeGens; // the size of the kernel for each entry is the index in this vector

private:
	static void RandomPoint(Vec2& p);
	void        InitSamples();

public:
	Vec2&                   GetSample(int ind);

	static CPoissonDiskGen& GetGenForKernelSize(int num);
	static void             FreeMemory();
};

enum EFrustum_Type
{
	FTYP_SHADOWOMNIPROJECTION,
	FTYP_SHADOWPROJECTION,
	FTYP_OMNILIGHTVOLUME,
	FTYP_LIGHTVOLUME,
	FTYP_MAX,
	FTYP_UNKNOWN
};

struct SRenderTileInfo;
struct SRenderViewport;

class CRenderView;

class CShadowUtils
{
public:
	static const int32 MaxCascadesNum = 4;

	// Bit flags for forward shadows.
	enum eForwardShadowFlags
	{
		eForwardShadowFlags_Cascade0           = BIT(0),
		eForwardShadowFlags_Cascade1           = BIT(1),
		eForwardShadowFlags_Cascade2           = BIT(2),
		eForwardShadowFlags_Cascade3           = BIT(3),
		eForwardShadowFlags_Cascade0_SingleTap = BIT(4),
		eForwardShadowFlags_CloudsShadows      = BIT(5),
	};

	// forward shadow textures.
	struct SShadowCascades
	{
		CTexture* pShadowMap[MaxCascadesNum];
		CTexture* pCloudShadowMap;
	};

	// forward shadow sampling parameters.
	struct SShadowCascadesSamplingInfo
	{
		Matrix44 shadowTexGen[MaxCascadesNum];
		Vec4     invShadowMapSize;
		Vec4     depthTestBias;
		Vec4     oneDivFarDist;
		Vec4     kernelRadius;
		Vec4     cloudShadowParams;
		Vec4     cloudShadowAnimParams;
		Vec4     irregKernel2d[8];
	};

	// Per-object sun shadow maps for forward receivers (r_ShadowsPerObjectForward): a forward shader that asks for them
	// (MmdFlat) takes the shadow of every per-object caster except its own render node - characters with their own shadow map
	// (out of the cascades) shadow each other but never themselves;
	// constants appended to CBPerPassForward (ForwardShading.cfi cbPerObjectShadows). The maps are copied into one Texture2DArray
	// (CSceneForwardStage::UpdatePerObjectShadowArray) bound at t51 of the forward shadow resource sets.
	static const int32 MaxForwardPerObjectShadows = 12;
	static const int32 ForwardPerObjectShadowSlot = 51;

	struct SPerObjectShadowsSamplingInfo
	{
		Matrix44 shadowTexGen[MaxForwardPerObjectShadows];
		Vec4     params[MaxForwardPerObjectShadows];   // x 1 / far, y depth bias, z filter radius (texture space), w caster id (uint bits)
		Vec4     info;                                 // x number of valid entries; y, z, w MmdShade overrides (w also the shade mode)
		Vec4     mmd;                                  // MmdShade overrides: x Stat Depth, y Stat Saturation, z Stat Hue, w Face Shape (0 = material, else value + 10)
	};

	struct SPerObjectShadowMaps
	{
		CTexture* pShadowMap[MaxForwardPerObjectShadows];
	};

	struct SShadowSamplingInfo
	{
		Matrix44 shadowTexGen;
		Matrix44 screenToShadowBasis; // normalized basis vectors in rows 0-2, basis vector scales in row 3
		Matrix44 noiseProjection;
		Matrix44 blendTexGen;
		Vec4     camPosShadowSpace;
		Vec4     blendInfo;
		Vec4     blendTcNormalize;
		float    oneDivFarDist;
		float    oneDivFarDistBlend;
		float    depthTestBias;
		float    kernelRadius;
		float    invShadowMapSize;
		float    shadowFadingDist;
	};

	struct SShadowsSetupInfo
	{
		Matrix44 ShadowMat;
		float    RecpFarDist;
	};

public:
	static void              CalcDifferentials(const CCamera& cam, float fViewWidth, float fViewHeight, float& fFragSizeX);
	static void              ProjectScreenToWorldExpansionBasis(const Matrix44r& mShadowTexGen, const CCamera& cam, const Vec2& vJitter, float fViewWidth, float fViewHeight, Vec4r& vWBasisX, Vec4r& vWBasisY, Vec4r& vWBasisZ, Vec4r& vCamPos, bool bWPos);
	static void              CalcScreenToWorldExpansionBasis(const CCamera& cam, float fViewWidth, float fViewHeight, Vec3& vWBasisX, Vec3& vWBasisY, Vec3& vWBasisZ, bool bWPos);

	static void              GetProjectiveTexGen(const SRenderLight* pLight, int nFace, Matrix44A* mTexGen);
	static void              GetCubemapFrustumForLight(const SRenderLight* pLight, int nS, float fFov, Matrix44A* pmProj, Matrix44A* pmView, bool bProjLight);

	static void              GetShadowMatrixForObject(Matrix44A& mLightProj, Matrix44A& mLightView, Vec4& vFrustumInfo, Vec3 vLightSrcRelPos, const AABB& aabb);
	static AABB              GetShadowMatrixForCasterBox(Matrix44A& mLightProj, Matrix44A& mLightView, ShadowMapFrustum* lof, float fFarPlaneOffset = 0);
	static void              GetCubemapFrustum(EFrustum_Type eFrustumType, const ShadowMapFrustum* pFrust, int nS, Matrix44A* pmProj, Matrix44A* pmView, Matrix33* pmLightRot = NULL);

	static Matrix34          GetAreaLightMatrix(const SRenderLight* pLight, Vec3 vScale);

	static void              mathMatrixLookAtSnap(Matrix44A* pMatr, const Vec3& Eye, const Vec3& At, ShadowMapFrustum* pFrust);
	static void              GetShadowMatrixOrtho(Matrix44A& mLightProj, Matrix44A& mLightView, const Matrix44A& mViewMatrix, ShadowMapFrustum* lof, bool bViewDependent);

	static void              GetIrregKernel(float sData[][4], int nSamplesNum);

	static bool              GetSubfrustumMatrix(Matrix44A& result, const ShadowMapFrustum* pFullFrustum, const ShadowMapFrustum* pSubFrustum);

	static Matrix44          GetClipToTexSpaceMatrix(const ShadowMapFrustum* pFrustum, int nSide);

	// setup shader constants, return the validity of the textures for forward sun shadow, and return the textures and the shader runtime flags.
	static bool SetupShadowsForFog(SShadowCascades& shadowCascades, const CRenderView* pRenderView);

	// set the sampler-states and textures for forward sun shadow to RenderPass.
	template<class RenderPassType>
	static void SetShadowSamplingContextToRenderPass(
	  RenderPassType& pass,
	  int32 linearClampComparisonSamplerSlot,
	  int32 pointWrapSamplerSlot,
	  int32 pointClampSamplerSlot,
	  int32 bilinearWrapSamplerSlot,
	  int32 shadowNoiseTextureSlot);

	// set the textures for forward sun shadow to RenderPass.
	template<class RenderPassType>
	static void SetShadowCascadesToRenderPass(
	  RenderPassType& pass,
	  int32 startShadowMapsTexSlot,
	  int32 cloudShadowTexSlot,
	  const SShadowCascades& shadowCascades);

	// return the validity of all cascade textures for forward sun shadow, and return the textures.
	static bool GetShadowCascades(SShadowCascades& shadowCascades, const CRenderView* pRenderView);

	// return the validity of all sun shadow cascades, and shadow sampling info for forward rendering.
	static bool                GetShadowCascadesSamplingInfo(SShadowCascadesSamplingInfo& samplingInfo, const CRenderView* pRenderView);

	// Per-object maps for forward receivers (see SPerObjectShadowsSamplingInfo), nearest casters first; only maps with the size
	// and format of the first one (they share one texture array). With bEnabled false (or no per-object frustum) the count is 0.
	static void GetForwardPerObjectShadows(SPerObjectShadowsSamplingInfo& samplingInfo, SPerObjectShadowMaps& maps, const CRenderView* pRenderView, bool bEnabled);

	// 32-bit id of a render node as the forward pass compares it (CD_CustomData2.z of every compiled object; 0 = none).
	static uint32 GetShadowCasterId(const void* pRenderNode)
	{
		if (!pRenderNode)
			return 0;
		const uint64 p = (uint64)(UINT_PTR)pRenderNode;
		const uint32 id = uint32(p >> 3) ^ uint32(p >> 35);
		return id ? id : 1u;
	}

	static SShadowSamplingInfo GetDeferredShadowSamplingInfo(ShadowMapFrustum* pFr, int nSide, const CCamera& cam, const SRenderViewport& viewport, const Vec2& subpixelOffset);

	CShadowUtils();
	~CShadowUtils();

private:
	static void GetForwardShadowSamplingInfo(SShadowSamplingInfo& samplingInfo, Matrix44& lightViewProj, const ShadowMapFrustum* pFr, int nSide);

private:
	// Currently forced to use always ID 0 for sun (if sun present)
	static const int nSunLightID = 0;
};
