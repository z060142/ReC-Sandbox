#include "StdAfx.h"
#include "MmdShots.h"
#include "MmdSelfTest.h"
#include "MmdJson.h"

#include <CryAnimation/IAttachment.h>
#include <CryAnimation/IVertexAnimation.h>
#include <CryAnimation/IAnimationPoseModifier.h>
#include <CryRenderer/IRenderer.h>
#include <Cry3DEngine/ITimeOfDay.h>
#include <CryString/CryPath.h>

namespace CryMMD
{

//! A known, neutral lighting state: the level's own sun direction (time of day m_p.hour), but a white
//! sun, no height/volumetric fog, no colour balance, photo filter, grain or bloom, no GI multiplier,
//! colour grading (chart) off, the level's environment probes off (their captured cubemap tints every
//! material teal from below) and a fixed exposure: r_HDREyeAdaptationMode 1 (the EV path; mode 2, the
//! default, clamps the Krawczyk exposure to [MIN_EXPOSURE, MAX_EXPOSURE] and ignores the EV window) with
//! EV min = EV max = ev and no auto compensation.
//! Values are logged so the report can state them.
void ApplyNeutralLightingState(float ev, std::vector<std::pair<std::string, std::string>>& restore)
{
	ITimeOfDay* pTod = gEnv->p3DEngine->GetTimeOfDay();
	if (!pTod)
		return;
	ITimeOfDay::IVariables& vars = pTod->GetCurrentPreset().GetVariables();
	for (int i = 0; i < vars.GetVariableCount(); ++i)
	{
		ITimeOfDay::SVariableInfo info;
		if (!vars.GetVariableInfo(i, info))
			continue;
		float v[3] = { info.fValue[0], info.fValue[1], info.fValue[2] };
		bool  set = true;
		switch (info.nParamId)
		{
		case ITimeOfDay::PARAM_SUN_COLOR:                            v[0] = v[1] = v[2] = 1.0f; break;
		case ITimeOfDay::PARAM_FOG_COLOR_MULTIPLIER:
		case ITimeOfDay::PARAM_FOG_COLOR2_MULTIPLIER:
		case ITimeOfDay::PARAM_FOG_RADIAL_COLOR_MULTIPLIER:
		case ITimeOfDay::PARAM_VOLFOG_GLOBAL_DENSITY:
		case ITimeOfDay::PARAM_VOLFOG2_GLOBAL_DENSITY:
		case ITimeOfDay::PARAM_COLORGRADING_FILTERS_GRAIN:
		case ITimeOfDay::PARAM_COLORGRADING_FILTERS_PHOTOFILTER_DENSITY:
		case ITimeOfDay::PARAM_HDR_BLOOM_AMOUNT:
		case ITimeOfDay::PARAM_SUN_RAYS_VISIBILITY:
		case ITimeOfDay::PARAM_SUN_SHAFTS_VISIBILITY:
		case ITimeOfDay::PARAM_GI_MULTIPLIER:                        v[0] = v[1] = v[2] = 0.0f; break;
		case ITimeOfDay::PARAM_HDR_COLORGRADING_COLOR_SATURATION:    v[0] = 1.0f; break;
		case ITimeOfDay::PARAM_HDR_COLORGRADING_COLOR_BALANCE:       v[0] = v[1] = v[2] = 1.0f; break;
		case ITimeOfDay::PARAM_HDR_EYEADAPTATION_EV_MIN:
		case ITimeOfDay::PARAM_HDR_EYEADAPTATION_EV_MAX:             v[0] = ev; break;
		case ITimeOfDay::PARAM_HDR_EYEADAPTATION_EV_AUTO_COMPENSATION: v[0] = 0.0f; break;
		default: set = false; break;
		}
		if (!set)
			continue;
		CryLogAlways("[CryMMD] shots: neutral light: %s = %.4g %.4g %.4g (was %.4g %.4g %.4g)", info.szName, v[0], v[1], v[2],
			info.fValue[0], info.fValue[1], info.fValue[2]);
		vars.SetVariableValue(i, v);
	}
	pTod->Update(false, true);
	// Console variables are restored by RestoreCVars when the job ends; the time-of-day values are
	// re-read from the level preset by the next job's SetTime.
	const std::pair<const char*, const char*> cvars[] = {
		{ "r_ColorGrading", "0" }, { "e_Fog", "0" }, { "r_HDRGrainAmount", "0" }, { "r_DeferredShadingEnvProbes", "0" }, { "r_HDREyeAdaptationMode", "1" }
	};
	for (const auto& cv : cvars)
		if (ICVar* pVar = gEnv->pConsole->GetCVar(cv.first))
		{
			restore.emplace_back(cv.first, pVar->GetString());
			pVar->SetFromString(cv.second);
			CryLogAlways("[CryMMD] shots: neutral light: %s %s", cv.first, cv.second);
		}
}

void RestoreCVars(std::vector<std::pair<std::string, std::string>>& restore)
{
	if (!gEnv || !gEnv->pConsole)
		return;
	for (auto it = restore.rbegin(); it != restore.rend(); ++it)
		if (ICVar* pVar = gEnv->pConsole->GetCVar(it->first.c_str()))
			pVar->SetFromString(it->second.c_str());
	restore.clear();
}

namespace
{

struct SShot
{
	std::string name;
	std::string view;          //!< front, back, left, right, q34, face
	int         gbuffer = 0;   //!< r_DebugGBuffer mode (4 = albedo)
	int         variant = -1;  //!< index into SShotParams::variants
	std::string jointMorph;    //!< driver joint set to 1 through the pose
	std::string overrideMorph; //!< frame weight set to 1 through IVertexAnimation
	int         animFrame = -1;
	// results
	Vec3        camPos = ZERO;
	Vec3        camTarget = ZERO;
	float       fovDeg = 0.0f;
	bool        saved = false;
	std::string file;
};

class CShotsJob : public CJob
{
public:
	explicit CShotsJob(const SShotParams& p) : m_p(p) {}
	~CShotsJob() override
	{
		m_capture.Stop();
		SetDebugGBuffer(0);
		RestoreVariant();
		RestoreNeutral();
		RemoveEntities();
	}

	const char* Name() const override { return "mmd_shots"; }

	bool Update(float frameTime) override
	{
		switch (m_step)
		{
		case EStep::WaitLevel: return StepWaitLevel();
		case EStep::Spawn:     return StepSpawn();
		case EStep::Stream:    return StepStream();
		case EStep::Shoot:     return StepShoot();
		case EStep::Write:     return StepWrite();
		}
		return true;
	}

	void UpdateCamera() override
	{
		if (!m_cameraActive)
			return;
		CCamera cam = gEnv->pSystem->GetViewCamera();
		const Vec3 dir = (m_camTarget - m_camPos).GetNormalizedSafe(Vec3(0, 1, 0));
		cam.SetMatrix(Matrix34(Matrix33::CreateRotationVDir(dir), m_camPos));
		cam.SetFrustum(cam.GetViewSurfaceX(), cam.GetViewSurfaceZ(), DEG2RAD(m_fovDeg), 0.03f, 1000.0f, cam.GetPixelAspectRatio());
		gEnv->pSystem->SetViewCamera(cam);
	}

private:
	enum class EStep { WaitLevel, Spawn, Stream, Shoot, Write };

	static void SetDebugGBuffer(int mode)
	{
		if (!gEnv || !gEnv->pConsole)
			return;
		if (ICVar* pVar = gEnv->pConsole->GetCVar("r_DebugGBuffer"))
			pVar->Set(mode);
	}

	void RemoveEntities()
	{
		if (!gEnv || !gEnv->pEntitySystem)
			return;
		if (m_entityId != INVALID_ENTITYID)
			gEnv->pEntitySystem->RemoveEntity(m_entityId);
		m_entityId = INVALID_ENTITYID;
		for (EntityId id : m_refIds)
			gEnv->pEntitySystem->RemoveEntity(id);
		m_refIds.clear();
	}

	void ApplyVariant(int index)
	{
		RestoreVariant();
		if (index < 0 || index >= int(m_p.variants.size()))
			return;
		for (const auto& cv : m_p.variants[size_t(index)].cvars)
		{
			ICVar* pVar = gEnv->pConsole->GetCVar(cv.first.c_str());
			if (!pVar)
			{
				CryLogAlways("[CryMMD] shots: unknown cvar '%s' in variant '%s'", cv.first.c_str(), m_p.variants[size_t(index)].label.c_str());
				continue;
			}
			m_restore.emplace_back(cv.first, pVar->GetString());
			pVar->SetFromString(cv.second.c_str());
		}
	}

	void RestoreVariant()
	{
		if (!gEnv || !gEnv->pConsole)
			return;
		for (auto it = m_restore.rbegin(); it != m_restore.rend(); ++it)
			if (ICVar* pVar = gEnv->pConsole->GetCVar(it->first.c_str()))
				pVar->SetFromString(it->second.c_str());
		m_restore.clear();
	}

	void ApplyNeutralLighting() { ApplyNeutralLightingState(m_p.ev, m_neutralRestore); }
	void RestoreNeutral()       { RestoreCVars(m_neutralRestore); }

	void SpawnReferences()
	{
		for (const SShotReference& r : m_p.references)
		{
			SEntitySpawnParams sp;
			sp.sName = "mmd_shot_reference";
			sp.vPosition = m_origin + r.offset;
			sp.vScale = r.scale3.IsZero() ? Vec3(r.scale) : r.scale3;
			sp.qRotation = Quat::CreateRotationZ(DEG2RAD(r.yawDeg));
			sp.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE | (r.castShadow ? ENTITY_FLAG_CASTSHADOW : 0u);
			IEntity* pEnt = gEnv->pEntitySystem->SpawnEntity(sp);
			if (!pEnt)
				continue;
			m_refIds.push_back(pEnt->GetId());
			const int slot = pEnt->LoadGeometry(0, r.geometry.c_str());
			if (r.castShadow && slot >= 0)
				pEnt->SetSlotFlags(slot, pEnt->GetSlotFlags(slot) | ENTITY_SLOT_CAST_SHADOW);
			IMaterial* pMtl = r.material.empty() ? nullptr : gEnv->p3DEngine->GetMaterialManager()->LoadMaterial(r.material.c_str());
			if (pMtl)
				pEnt->SetMaterial(pMtl);
			AABB wb;
			pEnt->GetWorldBounds(wb);
			CryLogAlways("[CryMMD] shots: reference %s slot %d material %s -> %s at (%.2f %.2f %.2f), world box (%.2f %.2f %.2f)-(%.2f %.2f %.2f)%s",
				r.geometry.c_str(), slot, r.material.c_str(), pMtl ? pMtl->GetName() : "(own)", sp.vPosition.x, sp.vPosition.y, sp.vPosition.z,
				wb.min.x, wb.min.y, wb.min.z, wb.max.x, wb.max.y, wb.max.z, r.castShadow ? ", casts shadows" : "");
		}
	}

	ICharacterInstance* Character() const
	{
		IEntity* pEnt = m_entityId != INVALID_ENTITYID ? gEnv->pEntitySystem->GetEntity(m_entityId) : nullptr;
		return pEnt ? pEnt->GetCharacter(0) : nullptr;
	}

	bool StepWaitLevel()
	{
		if (m_waitStart.GetValue() == 0)
			m_waitStart = gEnv->pTimer->GetAsyncTime();
		if (IsLevelReady() && gEnv->pCharacterManager)
		{
			m_step = EStep::Spawn;
			return false;
		}
		if ((gEnv->pTimer->GetAsyncTime() - m_waitStart).GetSeconds() > 180.0f)
		{
			m_error = "no level loaded after 180 s";
			m_step = EStep::Write;
		}
		return false;
	}

	bool StepSpawn()
	{
		if (ITimeOfDay* pTod = gEnv->p3DEngine->GetTimeOfDay())
		{
			pTod->SetPaused(true);
			pTod->SetTime(m_p.hour, true);
		}
		gEnv->pConsole->ExecuteString("r_MotionBlur 0", true, false);
		gEnv->pConsole->ExecuteString("r_DepthOfField 0", true, false);
		gEnv->pConsole->ExecuteString("r_DisplayInfo 0", true, false);
		if (m_p.neutralLight)
			ApplyNeutralLighting();

		float x = m_p.atX, y = m_p.atY;
		if (!m_p.hasAt)
		{
			const float size = float(gEnv->p3DEngine->GetTerrainSize());
			x = y = size * 0.5f;
		}
		const float z = gEnv->p3DEngine->GetTerrainElevation(x, y);
		m_origin = Vec3(x, y, z);

		SEntitySpawnParams sp;
		sp.sName = "mmd_shot_character";
		sp.vPosition = m_origin;
		sp.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE;
		IEntity* pEnt = gEnv->pEntitySystem->SpawnEntity(sp);
		if (!pEnt)
		{
			m_error = "SpawnEntity failed";
			m_step = EStep::Write;
			return false;
		}
		m_entityId = pEnt->GetId();
		SpawnReferences();

		m_capture.Start();
		const int slot = pEnt->LoadCharacter(0, m_p.cdf.c_str());
		m_loadMessages = m_capture.Take();
		if (m_p.castShadow && slot >= 0)
		{
			pEnt->SetSlotFlags(slot, pEnt->GetSlotFlags(slot) | ENTITY_SLOT_CAST_SHADOW);
			if (IRenderNode* pNode = pEnt->GetSlotRenderNode(slot))
				gEnv->p3DEngine->RegisterEntity(pNode);   // octree caster flags are set at registration (ObjectsTree.cpp:3318-3346)
		}
		ICharacterInstance* pChar = Character();
		CryLogAlways("[CryMMD] shots: LoadCharacter(%s) slot %d -> %s at (%.2f %.2f %.2f)",
			m_p.cdf.c_str(), slot, pChar ? "ok" : "NULL", x, y, z);
		if (!pChar)
		{
			m_error = "LoadCharacter failed";
			m_step = EStep::Write;
			return false;
		}
		if (!m_p.anim.empty())
			StartAnim(pChar);

		BuildShots(pChar);
		m_streamStart = gEnv->pTimer->GetAsyncTime();
		m_step = EStep::Stream;
		// First camera: front, so the character is in view and its meshes and textures stream.
		SetupCamera(m_shots.empty() ? SShot() : m_shots.front());
		m_cameraActive = true;
		return false;
	}

	void StartAnim(ICharacterInstance* pChar)
	{
		IAnimationSet* pSet = pChar->GetIAnimationSet();
		const char* ext = PathUtil::GetExt(m_p.anim.c_str());
		if (ext && stricmp(ext, "caf") == 0)
		{
			m_animName = PathUtil::GetFileName(m_p.anim.c_str()).c_str();
#ifdef EDITOR_PCDEBUGCODE
			pSet->AddAnimationByPath(m_animName.c_str(), m_p.anim.c_str(), &pChar->GetIDefaultSkeleton());
#endif
		}
		else
			m_animName = m_p.anim;
		const int id = pSet->GetAnimIDByName(m_animName.c_str());
		if (id < 0)
		{
			m_animError = "animation not found";
			return;
		}
		gEnv->pCharacterManager->CAF_LoadSynchronously(pSet->GetFilePathCRCByAnimID(id));
		m_animDuration = pSet->GetDuration_sec(id);
		CryCharAnimationParams ap;
		ap.m_nLayerID = 0;
		ap.m_fTransTime = 0.0f;
		ap.m_nFlags = CA_MANUAL_UPDATE | CA_FORCE_SKELETON_UPDATE | CA_ALLOW_ANIM_RESTART;
		m_animStarted = pChar->GetISkeletonAnim()->StartAnimation(m_animName.c_str(), ap);
	}

	void BuildShots(ICharacterInstance* pChar)
	{
		auto add = [this](const std::string& name, const std::string& view) -> SShot&
		{
			SShot s;
			s.name = m_p.prefix + "_" + name;
			s.view = view;
			m_shots.push_back(s);
			return m_shots.back();
		};
		for (const std::string& v : m_p.views)
			add(v, v);
		for (const std::string& v : m_p.albedoViews)
			add(v + "_albedo", v).gbuffer = 4;
		for (const auto& g : m_p.gbufferViews)
			add(g.second + "_gbuf" + std::to_string(g.first), g.second).gbuffer = g.first;
		for (size_t vi = 0; vi < m_p.variants.size(); ++vi)
			for (const std::string& v : m_p.views)
				add(v + "_" + m_p.variants[vi].label, v).variant = int(vi);
		if (!m_p.morphs.empty() || !m_p.overrideMorphs.empty())
		{
			add("face_base", "face");
			for (const std::string& m : m_p.morphs)
				add("face_joint_" + m, "face").jointMorph = m;
			for (const std::string& m : m_p.overrideMorphs)
				add("face_override_" + m, "face").overrideMorph = m;
			add("face_base2", "face");
			for (const std::string& m : m_p.morphs)
			{
				SShot& s = add("face_joint_" + m + "_albedo", "face");
				s.jointMorph = m;
				s.gbuffer = 4;
			}
			add("face_base_albedo", "face").gbuffer = 4;
		}
		for (const std::string& f : m_p.animFrames)
			for (const std::string& v : m_p.animViews)
			{
				add("anim_f" + f + "_" + v, v).animFrame = atoi(f.c_str());
				if (m_p.animAlbedo)
				{
					SShot& s = add("anim_f" + f + "_" + v + "_albedo", v);
					s.animFrame = atoi(f.c_str());
					s.gbuffer = 4;
				}
			}
		for (const std::string& f : m_p.faceFrames)
			for (const std::string& v : m_p.faceViews)
			{
				add("anim_f" + f + "_" + v, v).animFrame = atoi(f.c_str());
				if (m_p.animAlbedo)
				{
					SShot& s = add("anim_f" + f + "_" + v + "_albedo", v);
					s.animFrame = atoi(f.c_str());
					s.gbuffer = 4;
				}
			}

		// Framing from the bind pose: bbox in entity space and the head joint for close-ups.
		m_bbox = pChar->GetAABB();
		if (m_bbox.IsReset() || m_bbox.GetSize().GetLength() < 1e-4f)
			m_bbox = AABB(Vec3(-0.5f, -0.5f, 0.0f), Vec3(0.5f, 0.5f, 1.7f));
		const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
		m_headId = skel.GetJointIDByName("Head");
		m_hasHead = m_headId >= 0;
		m_head = m_hasHead ? skel.GetDefaultAbsJointByID(uint32(m_headId)).t : Vec3(0, 0, m_bbox.max.z - 0.12f);
		m_centerId = skel.GetJointIDByName("Center");
		m_center = m_centerId >= 0 ? skel.GetDefaultAbsJointByID(uint32(m_centerId)).t : ZERO;
	}

	//! Offsets of the animated Center joint (body cameras) and Head joint (face camera) from their bind
	//! positions, in entity space; zero without `follow`.
	void FollowOffsets(Vec3& body, Vec3& head) const
	{
		body = head = ZERO;
		ICharacterInstance* pChar = Character();
		if (!m_p.follow || !pChar)
			return;
		const ISkeletonPose* pPose = pChar->GetISkeletonPose();
		if (m_centerId >= 0)
		{
			body = pPose->GetAbsJointByID(m_centerId).t - m_center;
			body.z = 0.0f; // keep the framing height; the feet stay in the picture
		}
		if (m_headId >= 0)
			head = pPose->GetAbsJointByID(m_headId).t - m_head;
	}

	void SetupCamera(const SShot& s)
	{
		Vec3 followBody, followHead;
		FollowOffsets(followBody, followHead);
		const Vec3 c = m_bbox.GetCenter() + followBody;
		const float h = m_bbox.max.z - m_bbox.min.z;
		const float wxy = std::max(m_bbox.max.x - m_bbox.min.x, m_bbox.max.y - m_bbox.min.y);
		m_fovDeg = 35.0f;
		const float extent = std::max(h, wxy * 0.6f);
		const float d = m_p.distScale * (0.5f * extent * 1.15f) / tanf(DEG2RAD(m_fovDeg * 0.5f)) + 0.5f * wxy;
		Vec3 target = c;
		Vec3 dir(0, 1, 0);   // from target to camera; the character faces +Y
		if (s.view == "back")
			dir = Vec3(0, -1, 0);
		else if (s.view == "left")    // the model's left side is -X
			dir = Vec3(-1, 0, 0);
		else if (s.view == "right")
			dir = Vec3(1, 0, 0);
		else if (s.view == "q34")
			dir = Vec3(-0.70710678f, 0.70710678f, 0.15f).GetNormalized();
		else if (s.view == "q34back")
			dir = Vec3(-0.70710678f, -0.70710678f, 0.15f).GetNormalized();
		float dist = d;
		if (s.view == "face" || s.view == "face34" || s.view == "face34r")
		{
			m_fovDeg = 30.0f;
			target = m_head + followHead + Vec3(0, 0, 0.09f);
			dist = 0.62f * m_p.distScale;
			if (s.view == "face34")        // from the model's left (-X), as q34
				dir = Vec3(-0.70710678f, 0.70710678f, 0.15f).GetNormalized();
			else if (s.view == "face34r")  // from the model's right (+X), the side of the neutral sun
				dir = Vec3(0.70710678f, 0.70710678f, 0.15f).GetNormalized();
		}
		for (const SShotCamera& cam : m_p.cameras)
			if (s.view == cam.name)
			{
				m_fovDeg = cam.fovDeg;
				target = cam.target + followBody;
				dir = cam.dir.GetNormalized();
				dist = cam.dist;
			}
		m_camTarget = m_origin + target;
		m_camPos = m_camTarget + dir * dist;
	}

	bool StepStream()
	{
		// Give streaming a head start with the first camera; skins and textures stream while in view.
		if ((gEnv->pTimer->GetAsyncTime() - m_streamStart).GetSeconds() > std::max(4.0f, m_p.settleSec * 2.0f))
		{
			m_shotIndex = 0;
			m_shotStart = gEnv->pTimer->GetAsyncTime();
			ApplyShot(m_shots.empty() ? SShot() : m_shots[0]);
			m_step = m_shots.empty() ? EStep::Write : EStep::Shoot;
		}
		DriveCharacter();
		return false;
	}

	void ApplyShot(const SShot& s)
	{
		SetupCamera(s);
		SetDebugGBuffer(s.gbuffer);
		ApplyVariant(s.variant);
		ICharacterInstance* pChar = Character();
		if (!pChar)
			return;
		IAttachmentManager* pMan = pChar->GetIAttachmentManager();
		for (int32 i = 0; i < pMan->GetAttachmentCount(); ++i)
		{
			IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
			IAttachmentObject* pObj = pAtt ? pAtt->GetIAttachmentObject() : nullptr;
			IAttachmentSkin* pSkinAtt = pObj ? pObj->GetIAttachmentSkin() : nullptr;
			IVertexAnimation* pVA = pSkinAtt ? pSkinAtt->GetIVertexAnimation() : nullptr;
			ISkin* pSkin = pSkinAtt ? pSkinAtt->GetISkin() : nullptr;
			if (!pVA || !pSkin)
				continue;
			if (!s.overrideMorph.empty())
			{
				pVA->OverrideFrameWeights(true);
				pVA->ClearAllFramesWeight();
				pVA->OverrideFrameWeightByName(pSkin, s.overrideMorph.c_str(), 1.0f);
			}
			else
			{
				pVA->ClearAllFramesWeight();
				pVA->OverrideFrameWeights(false);
			}
		}
	}

	void DriveCharacter()
	{
		ICharacterInstance* pChar = Character();
		if (!pChar)
			return;
		const SShot* pShot = (m_step == EStep::Shoot && m_shotIndex < m_shots.size()) ? &m_shots[m_shotIndex] : nullptr;
		if (pShot && !pShot->jointMorph.empty())
		{
			std::vector<std::pair<std::string, float>> w;
			w.emplace_back(pShot->jointMorph, 1.0f);
			PushMorphDriverWeights(pChar, w, m_queue);
		}
		if (m_animStarted && m_animDuration > 0.0f)
		{
			ISkeletonAnim* pAnim = pChar->GetISkeletonAnim();
			if (pAnim->GetNumAnimsInFIFO(0) > 0)
			{
				const int frame = pShot && pShot->animFrame >= 0 ? pShot->animFrame : 0;
				const float nt = clamp_tpl(float(frame) / (m_animDuration * 30.0f), 0.0f, 1.0f);
				pAnim->ManualSeekAnimationInFIFO(0, 0, nt, false);
				pAnim->SetLayerNormalizedTime(0, nt);
			}
		}
	}

	bool StepShoot()
	{
		DriveCharacter();
		if (m_p.follow && m_shotIndex < m_shots.size())
			SetupCamera(m_shots[m_shotIndex]); // the pose of this frame's seek is in place after a frame
		++m_shotFrames;
		const float waited = (gEnv->pTimer->GetAsyncTime() - m_shotStart).GetSeconds();
		if (waited < m_p.settleSec || m_shotFrames < 30)
			return false;

		SShot& s = m_shots[m_shotIndex];
		s.camPos = m_camPos;
		s.camTarget = m_camTarget;
		s.fovDeg = m_fovDeg;
		const string file = PathUtil::Make(m_p.outDir.c_str(), (s.name + ".png").c_str());
		gEnv->pCryPak->MakeDir(m_p.outDir.c_str());
		s.saved = gEnv->pRenderer->ScreenShot(file.c_str());
		s.file = file.c_str();
		CryLogAlways("[CryMMD] shots: %s -> %s", s.name.c_str(), s.saved ? "saved" : "FAILED");

		++m_shotIndex;
		m_shotFrames = 0;
		m_shotStart = gEnv->pTimer->GetAsyncTime();
		if (m_shotIndex >= m_shots.size())
		{
			m_step = EStep::Write;
			return false;
		}
		ApplyShot(m_shots[m_shotIndex]);
		return false;
	}

	bool StepWrite()
	{
		std::vector<SLogLine> later = m_capture.Take();
		m_capture.Stop();
		SetDebugGBuffer(0);
		RestoreVariant();
		RestoreNeutral();
		m_cameraActive = false;

		CJsonWriter w;
		w.BeginObject();
		w.String("schema", "mmd-engine-shots");
		w.Int("version", 1);
		w.String("cdf", m_p.cdf.c_str());
		w.String("error", m_error.c_str());
		w.Vec3("entityPosition", m_origin);
		w.Float("hour", m_p.hour);
		w.Bool("neutralLight", m_p.neutralLight);
		w.Float("ev", m_p.ev);
		w.Vec3("sunDir", gEnv->p3DEngine->GetSunDirNormalized());
		w.BeginObject("bboxAtLoad");
		w.Vec3("min", m_bbox.min);
		w.Vec3("max", m_bbox.max);
		w.EndObject();
		w.Bool("hasHeadJoint", m_hasHead);
		w.Vec3("headJoint", m_head);
		w.String("anim", m_animName.c_str());
		w.Bool("animStarted", m_animStarted);
		w.Float("animDurationSec", m_animDuration);
		w.String("animError", m_animError.c_str());
		for (int pass = 0; pass < 2; ++pass)
		{
			const std::vector<SLogLine>& lines = pass == 0 ? m_loadMessages : later;
			w.BeginArray(pass == 0 ? "loadMessages" : "laterMessages");
			for (const SLogLine& l : lines)
			{
				if (pass == 1 && l.severity == 0)
					continue;   // keep only warnings/errors after the load
				w.BeginObject();
				w.Int("severity", l.severity);
				w.String("text", l.text.c_str());
				w.EndObject();
			}
			w.EndArray();
		}
		w.BeginArray("shots");
		for (const SShot& s : m_shots)
		{
			w.BeginObject();
			w.String("name", s.name.c_str());
			w.String("view", s.view.c_str());
			w.Bool("albedo", s.gbuffer == 4);
			w.Int("gbuffer", s.gbuffer);
			w.String("variant", s.variant >= 0 ? m_p.variants[size_t(s.variant)].label.c_str() : "");
			w.String("jointMorph", s.jointMorph.c_str());
			w.String("overrideMorph", s.overrideMorph.c_str());
			w.Int("animFrame", s.animFrame);
			w.Vec3("camPos", s.camPos);
			w.Vec3("camTarget", s.camTarget);
			w.Float("fovDeg", s.fovDeg);
			w.Bool("saved", s.saved);
			w.String("file", s.file.c_str());
			w.EndObject();
		}
		w.EndArray();
		w.EndObject();

		gEnv->pCryPak->MakeDir(m_p.outDir.c_str());
		const string manifest = PathUtil::Make(m_p.outDir.c_str(), (m_p.prefix + "_shots.json").c_str());
		const bool ok = w.Save(manifest.c_str());
		CryLogAlways("[CryMMD] shots: wrote %s (%s)", manifest.c_str(), ok ? "ok" : "FAILED");

		RemoveEntities();
		return true;
	}

	SShotParams                              m_p;
	EStep                                    m_step = EStep::WaitLevel;
	CTimeValue                               m_waitStart;
	CTimeValue                               m_streamStart;
	CTimeValue                               m_shotStart;
	CLogCapture                              m_capture;
	std::vector<SLogLine>                    m_loadMessages;
	std::string                              m_error;
	EntityId                                 m_entityId = INVALID_ENTITYID;
	Vec3                                     m_origin = ZERO;
	AABB                                     m_bbox = AABB(ZERO, ZERO);
	bool                                     m_hasHead = false;
	Vec3                                     m_head = ZERO;
	int32                                    m_headId = -1;
	int32                                    m_centerId = -1;
	Vec3                                     m_center = ZERO;
	std::vector<EntityId>                    m_refIds;
	std::vector<std::pair<std::string, std::string>> m_restore;
	std::vector<std::pair<std::string, std::string>> m_neutralRestore;
	std::vector<SShot>                       m_shots;
	size_t                                   m_shotIndex = 0;
	int                                      m_shotFrames = 0;
	bool                                     m_cameraActive = false;
	Vec3                                     m_camPos = ZERO;
	Vec3                                     m_camTarget = ZERO;
	float                                    m_fovDeg = 35.0f;
	std::shared_ptr<IAnimationOperatorQueue> m_queue;
	std::string                              m_animName;
	std::string                              m_animError;
	bool                                     m_animStarted = false;
	float                                    m_animDuration = 0.0f;
};

} // namespace

std::unique_ptr<CJob> CreateShotsJob(const SShotParams& params)
{
	return std::unique_ptr<CJob>(new CShotsJob(params));
}

} // namespace CryMMD
