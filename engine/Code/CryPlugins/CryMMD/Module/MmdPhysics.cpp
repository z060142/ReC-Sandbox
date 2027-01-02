#include "StdAfx.h"
#include "MmdPhysics.h"
#include "MmdCharSim.h"
#include "MmdClothProbe.h"
#include "MmdShots.h"
#include "MmdJson.h"

#include <CryAnimation/IAttachment.h>
#include <CryPhysics/physinterface.h>
#include <CryPhysics/IPhysics.h>
#include <CryRenderer/IRenderer.h>
#include <Cry3DEngine/ITimeOfDay.h>
#include <CryString/CryPath.h>

#include <cmath>
#include <map>

namespace CryMMD
{
namespace
{
class CPhysJob : public CJob
{
public:
	explicit CPhysJob(const SPhysParams& p) : m_p(p) {}
	~CPhysJob() override { Cleanup(); }

	const char* Name() const override { return "mmd_phys"; }

	bool Update(float frameTime) override
	{
		UpdateVClothMode();
		// cape drape: the pose modifier for the update this frame starts (the layer -1 queue empties after every update)
		m_sim.PushDrape();
		switch (m_step)
		{
		case EStep::WaitLevel: return StepWaitLevel();
		case EStep::Spawn:     return StepSpawn();
		case EStep::Warm:      return StepWarm();
		case EStep::Run:       return StepRun();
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
		// fill light: a shadowless point light at the camera, so faces turned away from the sun are readable
		if (IEntity* pFill = m_fillId != INVALID_ENTITYID ? gEnv->pEntitySystem->GetEntity(m_fillId) : nullptr)
			pFill->SetPos(m_camTarget + (m_camPos - m_camTarget).GetNormalizedSafe(Vec3(0, 1, 0)) * 3.0f); // same distance for every view
	}

private:
	enum class EStep { WaitLevel, Spawn, Warm, Run, Shoot, Write };

	// ---------------------------------------------------------------------------------------------

	ICharacterInstance* Character() const
	{
		IEntity* pEnt = m_entityId != INVALID_ENTITYID ? gEnv->pEntitySystem->GetEntity(m_entityId) : nullptr;
		return pEnt ? pEnt->GetCharacter(0) : nullptr;
	}

	void SetCVar(const char* name, const char* value)
	{
		if (ICVar* pVar = gEnv->pConsole->GetCVar(name))
		{
			m_cvarRestore.emplace_back(name, pVar->GetString());
			pVar->SetFromString(value);
			CryLogAlways("[CryMMD] phys: %s %s", name, value);
		}
		else
			CryLogAlways("[CryMMD] phys: unknown cvar '%s'", name);
	}

	void Cleanup()
	{
		if (m_timerHeld && gEnv && gEnv->pTimer)
			gEnv->pTimer->PauseTimer(ITimer::ETIMER_GAME, false);
		m_timerHeld = false;
		if (m_vclothModeRestore >= 0 && gEnv && gEnv->pConsole)
			if (ICVar* pVar = gEnv->pConsole->GetCVar("ca_VClothMode"))
				pVar->Set(m_vclothModeRestore);
		m_vclothModeRestore = -1;
		m_capture.Stop();
		m_cameraActive = false;
		if (gEnv && gEnv->pConsole)
		{
			RestoreCVars(m_neutralRestore);
			RestoreCVars(m_cvarRestore);
		}
		if (!gEnv || !gEnv->pEntitySystem)
			return;
		m_sim.ReleaseCharacterFlags();
		m_sim.Destroy();
		if (m_entityId != INVALID_ENTITYID)
			gEnv->pEntitySystem->RemoveEntity(m_entityId);
		m_entityId = INVALID_ENTITYID;
		if (m_fillId != INVALID_ENTITYID)
			gEnv->pEntitySystem->RemoveEntity(m_fillId);
		m_fillId = INVALID_ENTITYID;
	}

	// ---------------------------------------------------------------------------------------------

	bool StepWaitLevel()
	{
		if (m_waitStart.GetValue() == 0)
			m_waitStart = gEnv->pTimer->GetAsyncTime();
		if (IsLevelReady() && gEnv->pCharacterManager && gEnv->pPhysicalWorld)
			m_step = EStep::Spawn;
		else if ((gEnv->pTimer->GetAsyncTime() - m_waitStart).GetSeconds() > 180.0f)
		{
			m_error = "no level loaded after 180 s";
			m_step = EStep::Write;
		}
		return false;
	}

	bool StepSpawn()
	{
		for (const auto& cv : m_p.cvars)
			SetCVar(cv.first.c_str(), cv.second.c_str());
		if (m_p.physics && m_p.selfStep)
		{
			// The job steps the physics itself: no world step (single-threaded physics, sys_physics 0), as in
			// the Sandbox viewport outside game mode (ESYSUPDATE_IGNORE_PHYSICS, GameEngine.cpp:1532-1535).
			SetCVar("sys_physics_enable_MT", "0");
			SetCVar("sys_physics", "0");
		}
		if (!m_p.shotDir.empty())
		{
			if (ITimeOfDay* pTod = gEnv->p3DEngine->GetTimeOfDay())
			{
				pTod->SetPaused(true);
				pTod->SetTime(m_p.hour, true);
			}
			SetCVar("r_MotionBlur", "0");
			SetCVar("r_DepthOfField", "0");
			SetCVar("r_DisplayInfo", "0");
			if (m_p.neutralLight)
				ApplyNeutralLightingState(m_p.ev, m_neutralRestore);
			if (m_p.fill > 0.0f)
			{
				SEntitySpawnParams fp;
				fp.sName = "mmd_phys_fill";
				fp.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE;
				if (IEntity* pFill = gEnv->pEntitySystem->SpawnEntity(fp))
				{
					SRenderLight light;
					light.m_Flags = DLF_DEFERRED_LIGHT | DLF_POINT;
					light.SetPosition(ZERO);
					light.SetRadius(m_p.fillRadius);
					light.SetLightColor(ColorF(m_p.fill, m_p.fill, m_p.fill, 1.0f));
					light.SetSpecularMult(0.0f);
					light.m_fHDRDynamic = 0.0f;
					pFill->LoadLight(0, &light);
					m_fillId = pFill->GetId();
					CryLogAlways("[CryMMD] phys: fill light %.4g radius %.3g at the camera", m_p.fill, m_p.fillRadius);
				}
			}
		}

		const float size = float(gEnv->p3DEngine->GetTerrainSize());
		const float x = size * 0.5f, y = size * 0.5f;
		m_origin = Vec3(x, y, gEnv->p3DEngine->GetTerrainElevation(x, y));

		SEntitySpawnParams sp;
		sp.sName = "mmd_phys_character";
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

		m_capture.Start();
		pEnt->LoadCharacter(0, m_p.cdf.c_str());
		if (m_p.castShadow)
		{
			pEnt->SetSlotFlags(0, pEnt->GetSlotFlags(0) | ENTITY_SLOT_CAST_SHADOW);
			if (IRenderNode* pNode = pEnt->GetSlotRenderNode(0))
				gEnv->p3DEngine->RegisterEntity(pNode);   // octree caster flags are set at registration (ObjectsTree.cpp:3318-3346)
		}
		ICharacterInstance* pChar = Character();
		if (!pChar)
		{
			m_loadMessages = m_capture.Take();
			m_error = "LoadCharacter failed";
			m_step = EStep::Write;
			return false;
		}
		// update flags (forced full skeleton update, CA_CharacterAuxEditor) and the attachment lists (CMmdCharSim::Init)
		{
			SMmdSimOptions o;
			o.orderedStep = m_p.orderedStep;
			o.ropeSubsteps = m_p.ropeSubsteps;
			o.worldSubsteps = m_p.substeps;
			o.post = m_p.post;
			o.limits = m_p.limits;
			o.rowFps = m_p.rowFps;
			o.ropeStiffness = m_p.ropeStiffness;
			o.ropeDamping = m_p.ropeDamping;
			o.ropeGravity = m_p.ropeGravity;
			m_sim.Init(m_entityId, m_p.cdf.c_str(), o);
			const ICVar* pDrape = gEnv->pConsole->GetCVar("mmd_drape");
			m_sim.SetDrapeOn(m_p.drape >= 0 ? m_p.drape != 0 : (!pDrape || pDrape->GetIVal() != 0));
			m_sim.PushDrape();
		}
		CollectRowChecks(pChar);
		// VCloth cannot take a zero frame and is not drawn at all with ca_VClothMode 0
		// (AttachmentVCloth.cpp RenderAttachment), so with a cloth the latched capture does not hold the game timer: every
		// rendered frame advances half an animation frame (t_FixedStep = dt / 2, two updates per frame), the job steps the
		// CryPhysics entities once per animation frame as before, pendulums and rows advance dt in total.
		m_split = (!m_sim.Cloths().empty() || m_p.split) && m_p.latch && m_p.physics;
		if (m_split)
		{
			char buf[32];
			cry_sprintf(buf, "%.9g", m_p.frameDt * 0.5f);
			SetCVar("t_FixedStep", buf);
		}
		SetPendulumsActive(pChar, false); // reset every update until the physics starts (warm frames vary)

		const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
		if (m_p.joints.empty())
			for (uint32 i = 0; i < skel.GetJointCount(); ++i)
				m_jointIds.push_back(int32(i));
		else
			for (const std::string& n : m_p.joints)
			{
				const int32 id = skel.GetJointIDByName(n.c_str());
				if (id < 0)
					m_missingJoints.push_back(n);
				else
					m_jointIds.push_back(id);
			}
		m_headId = skel.GetJointIDByName("Head");
		m_centerId = skel.GetJointIDByName("Center");
		m_lowerBodyId = skel.GetJointIDByName("LowerBody");
		m_bbox = pChar->GetAABB();

		m_loadMessages = m_capture.Take();

		if (!m_p.anim.empty())
			m_animStarted = MmdStartAnimation(pChar, m_p.anim, m_animName, m_animDuration, m_animError);
		if (m_lastFrame < 0)
			m_lastFrame = m_p.lastFrame >= 0 ? m_p.lastFrame
			            : (m_animDuration > 0.0f ? int(std::floor(m_animDuration * 30.0f + 0.5f)) : m_p.firstFrame + m_p.restFrames);
		m_frame = m_p.firstFrame - m_p.preroll;
		m_seekFrame = float(m_p.firstFrame);
		Seek(pChar, m_seekFrame);
		m_warmStart = gEnv->pTimer->GetAsyncTime();
		SetupCamera(m_p.shotViews.empty() ? "front" : m_p.shotViews.front());
		// Always look at the character: off screen it gets no full skeleton update and its ropes are disabled
		// (SkeletonPhysics.cpp SynchronizeWithPhysics; the anim flag CA_FORCE_SKELETON_UPDATE covers only playback).
		m_cameraActive = true;
		m_step = EStep::Warm;
		return false;
	}


	//! The particles of every pendulum row (joints named like RowJointName with _x00_ counted up, AttachmentManager.cpp
	//! 2085-2096), for the "capsule starts inside of proxy" count below. RowJointName is not exposed by IAttachment:
	//! read from the CDF.
	void CollectRowChecks(ICharacterInstance* pChar)
	{
		m_rowChecks.clear();
		if (m_sim.Rows().empty())
			return;
		XmlNodeRef root = gEnv->pSystem->LoadXmlFromFile(m_p.cdf.c_str());
		XmlNodeRef list = root ? root->findChild("AttachmentList") : XmlNodeRef();
		const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
		for (int i = 0; list && i < list->getChildCount(); ++i)
		{
			XmlNodeRef n = list->getChild(i);
			if (strcmp(n->getAttr("Type"), "CA_PROW"))
				continue;
			SRowCheck rc;
			rc.name = n->getAttr("AName");
			const std::string first = n->getAttr("RowJointName");
			const size_t at = first.find("_x00_");
			for (int k = 0; at != std::string::npos && k < 100; ++k)
			{
				char digits[3] = { char('0' + k / 10), char('0' + k % 10), 0 };
				std::string jn = first;
				jn.replace(at + 2, 2, digits);
				const int32 id = skel.GetJointIDByName(jn.c_str());
				if (id < 0)
					break;
				rc.joints.push_back(id);
			}
			m_rowChecks.push_back(std::move(rc));
		}
	}

	//! Replica of CPendulaRow's skip test (AttachmentPRow.cpp:333-344): a pendulum row's particle whose pivot (the row
	//! joint's position) lies within CapsuleY + 0.7 mm of one of its proxies skips that proxy in this update - the test
	//! behind the red "Capsule for '...' starts inside of proxy" label, which the engine only draws (never logs). The
	//! pivots are read from the final pose (rows never move them; a translational row before them already has), the
	//! proxies from their model-relative transform of this frame, exactly the engine's inputs with t = 1.
	//! Row step timing: at every tick of the latched run, the game timer's frame time and the time accumulator
	//! of the first pendulum row of every row run (`mmdrow_<Run>_1`); between two ticks the character was updated once, so the
	//! accumulator's change is (average frame time - steps / ROW_FPS).
	void RecordRowTiming(ICharacterInstance* pChar)
	{
		if (!m_p.rowTiming)
			return;
		IAttachmentManager* pMan = pChar->GetIAttachmentManager();
		if (m_rowTimingNames.empty())
			for (int32 i = 0, n = pMan->GetAttachmentCount(); i < n; ++i)
			{
				IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
				const string nm = pAtt->GetName();
				if (pAtt->GetType() == CA_PROW && nm.find("mmdrow_") == 0 && nm.size() > 2 && nm.substr(nm.size() - 2) == "_1")
					m_rowTimingNames.push_back(nm);
			}
		STick t;
		t.frame = m_frame;
		t.phase = m_phase;
		t.ft = gEnv->pTimer->GetFrameTime();
		t.held = m_timerHeld;
		for (const string& nm : m_rowTimingNames)
			t.acc.push_back(ReadRowAccumulator(pMan->GetInterfaceByName(nm.c_str())));
		m_ticks.push_back(std::move(t));
	}

	void CountRowStartInside(ICharacterInstance* pChar, int frame)
	{
		IAttachmentManager* pMan = pChar->GetIAttachmentManager();
		const ISkeletonPose* pPose = pChar->GetISkeletonPose();
		bool any = false;
		for (SRowCheck& rc : m_rowChecks)
		{
			IAttachment* pAtt = pMan->GetInterfaceByName(rc.name.c_str());
			if (!pAtt)
				continue;
			const RowSimulationParams& rp = pAtt->GetRowParams();
			if (rp.m_nClampMode == RowSimulationParams::TRANSLATIONAL_PROJECTION || !rp.m_nProjectionType || rp.m_vCapsule.x + rp.m_vCapsule.y == 0.0f || !rp.m_fConeAngle)
				continue;
			for (const CCryName& pn : rp.m_arrProxyNames)
			{
				const IProxy* pProxy = pMan->GetProxyInterfaceByName(pn.c_str());
				if (!pProxy)
					continue;
				const QuatT& m = pProxy->GetProxyModelRelative();
				const Vec4   loz = pProxy->GetProxyParams();
				for (int32 id : rc.joints)
				{
					const Vec3 ipos = (pPose->GetAbsJointByID(id).t - m.t) * m.q;
					const float tx = std::max(0.0f, std::fabs(ipos.x) - loz.x), ty = std::max(0.0f, std::fabs(ipos.y) - loz.y), tz = std::max(0.0f, std::fabs(ipos.z) - loz.z);
					const float dist = std::sqrt(tx * tx + ty * ty + tz * tz) - (loz.w + rp.m_vCapsule.y);
					if (dist < 0.0007f)
					{
						++rc.inside;
						++rc.perProxy[pn.c_str()];
						rc.worst = std::min(rc.worst, dist);
						any = true;
					}
				}
			}
		}
		if (any)
		{
			++m_rowInsideFrames;
			if (m_rowInsideFirst < 0)
				m_rowInsideFirst = frame;
		}
	}

	//! Pendulums, springs, rows on / off (the reset on a seek and at the start), and the VCloth mode that goes with it.
	void SetPendulumsActive(ICharacterInstance* pChar, bool on)
	{
		(void)pChar;
		m_sim.SetSimulatorsActive(on);
		// VCloth: inactive = forced skinning (ca_VClothMode 2: particles = skinned positions every step); the cloth then
		// starts from the skinned pose of the first frame. Never with a zero frame time.
		m_clothActive = m_sim.ClothActive();
		UpdateVClothMode();
	}

	void SetVClothMode(int mode)
	{
		if (ICVar* pVar = gEnv->pConsole->GetCVar("ca_VClothMode"))
		{
			if (m_vclothModeRestore < 0)
				m_vclothModeRestore = pVar->GetIVal();
			pVar->Set(mode);
		}
	}

	//! A frame with a zero game frame time (held timer) must not reach VCloth: its step sets m_dtPrev = 0 and the next
	//! step divides by it (AttachmentVCloth.cpp:2163, 1907). ca_VClothMode 0 returns from Step() before anything.
	//! The game timer's pause takes effect with the next frame, a cvar at once, so the mode is set
	//! here, at the start of every update, from this frame's game frame time. Before the run: 2 (forced skinning).
	void UpdateVClothMode()
	{
		if (m_sim.Cloths().empty() || !m_p.vclothGuard)
			return;
		const bool zero = gEnv->pTimer->GetFrameTime(ITimer::ETIMER_GAME) < 1e-4f;
		SetVClothMode(zero ? 0 : (m_clothActive ? 1 : 2));
	}

	bool HasStepSimulators() const { return !m_sim.Pendulums().empty() || !m_sim.Rows().empty() || !m_sim.Cloths().empty(); }

	//! VCloth particles of every CA_VCLOTH attachment into the sample of frame m_clothPendingFrame. Called one rendered
	//! frame after the cloth stepped (the skinning job of the stepping frame has finished; the frame in between held
	//! the cloth with ca_VClothMode 0).
	void SampleCloth(ICharacterInstance* pChar)
	{
		if (m_clothPendingFrame == INT_MIN || m_sim.Cloths().empty())
			return;
		// the skinning jobs that step the cloth run with the render thread: finish them before reading
		gEnv->pRenderer->FlushRTCommands(true, true, true);
		for (SMmdSample& s : m_samples)
			if (s.frame == m_clothPendingFrame && s.cloth.empty())
				for (const std::string& n : m_sim.Cloths())
				{
					std::vector<Vec3> pts;
					if (IAttachment* pAtt = pChar->GetIAttachmentManager()->GetInterfaceByName(n.c_str()))
						ReadVClothParticles(pAtt, pts);
					s.cloth.push_back(std::move(pts));
				}
		m_clothPendingFrame = INT_MIN;
	}

	void HoldTimer(bool hold)
	{
		if (!HasStepSimulators() || !m_p.physics || m_split)
			return;
		// (VCloth: UpdateVClothMode at the start of the next update, when the paused frame time is known)
		gEnv->pTimer->PauseTimer(ITimer::ETIMER_GAME, hold);
		m_timerHeld = hold;
	}

	bool AnimReady(ICharacterInstance* pChar) const
	{
		if (m_p.anim.empty() || !m_animStarted)
			return true;
		return MmdAnimationReady(pChar);
	}

	void Seek(ICharacterInstance* pChar, float frame)
	{
		if (!m_animStarted || m_animDuration <= 0.0f)
			return;
		MmdSeek(pChar, frame, m_animDuration);
	}

	//! The character's own physical entities only (host, articulated body, ropes / soft bodies); CMmdCharSim::Step.
	void StepPhysics(ICharacterInstance* pChar)
	{
		if (!m_p.physics || !m_p.selfStep || !m_sim.IsPhysicalized())
			return;
		pChar->FinishAnimationComputations();
		if (m_stepLogged < m_p.stepLog)
		{
			m_sim.LogStepOrder(m_frame);
			++m_stepLogged;
		}
		m_sim.SetStatFrame(m_frame);
		const int64 t0 = CryGetTicks();
		m_sim.Step(m_p.frameDt);
		m_stepSeconds += gEnv->pTimer->TicksToSeconds(CryGetTicks() - t0);
		++m_stepCount;
	}

	void Sample(ICharacterInstance* pChar, int frame)
	{
		pChar->FinishAnimationComputations();
		SMmdSample s;
		m_sim.Sample(frame, m_jointIds, m_origin, s);
		s.rewound = m_rewound;
		CountRowStartInside(pChar, frame);
		m_samples.push_back(std::move(s));
	}

	bool WantSample(int frame) const
	{
		if (frame < m_p.firstFrame)
			return m_p.dumpPreroll;
		if (m_p.sampleStep > 0 && (frame - m_p.firstFrame) % m_p.sampleStep == 0)
			return true;
		if (frame == m_lastFrame)
			return true;
		return std::find(m_p.sampleFrames.begin(), m_p.sampleFrames.end(), frame) != m_p.sampleFrames.end();
	}

	void LogCloth(ICharacterInstance* pChar, const char* where)
	{
		if (m_clothLogged >= m_p.clothLog)
			return;
		++m_clothLogged;
		for (const std::string& n : m_sim.Cloths())
			if (IAttachment* pAtt = pChar->GetIAttachmentManager()->GetInterfaceByName(n.c_str()))
				CryLogAlways("[CryMMD] phys: cloth %s frame %d phase %d (%s) avgdt %.5f: %s", n.c_str(), m_frame, m_phase, where,
				             gEnv->pTimer->GetFrameTime(), DescribeVCloth(pAtt).c_str());
	}

	bool StepWarm()
	{
		ICharacterInstance* pChar = Character();
		if (!pChar)
		{
			m_step = EStep::Write;
			return false;
		}
		LogCloth(pChar, "warm");
		Seek(pChar, m_seekFrame);
		// Streaming / first poses; no physics step yet (the ropes stay at their creation pose).
		// The animation must be active before the physics is created in its first frame's pose: a CAF that is
		// not resident yet is queued in the FIFO without CA_ACTIVATED (SkeletonAnim_BlendMan.cpp BlendManager,
		// CheckIsCAFLoaded) and the character holds its bind pose until it is - the first job after a level
		// load would otherwise physicalise (and run) in a different pose than later jobs.
		const bool animReady = AnimReady(pChar);
		if (animReady && m_animReadyFrame < 0)
		{
			m_animReadyFrame = m_warmFrames;
			m_animReadySec = (gEnv->pTimer->GetAsyncTime() - m_warmStart).GetSeconds();
		}
		++m_warmFrames;
		if ((gEnv->pTimer->GetAsyncTime() - m_warmStart).GetSeconds() > (m_p.shotDir.empty() ? 0.5f : 4.0f) && m_warmFrames > 5 &&
		    animReady && m_warmFrames > m_animReadyFrame + 2)
		{
			// Physicalise now, in the pose of the first frame: the ropes' rest targets are taken from the
			// creation pose relative to the tied part (equal to the bind pose for bind-follow rope joints),
			// and the parts start where the animation is, so no part teleports from the bind pose into the
			// first frame (that jump gave the tied rope ends a velocity that depended on the real frame time).
			pChar->FinishAnimationComputations();
			if (m_p.physics)
			{
				m_capture.Start();
				SetPendulumsActive(pChar, true);
				m_sim.Physicalize(m_origin, Quat(IDENTITY));
				m_sim.DescribePhysics(m_desc, m_origin);
				for (const SLogLine& l : m_capture.Take())
					m_loadMessages.push_back(l);
			}
			else if (m_p.pendulumsOnly)
				SetPendulumsActive(pChar, true); // nothing is physicalised or stepped; the pendulums run on the character update
			m_runStart = gEnv->pTimer->GetAsyncTime();
			m_fpsBase = m_frame, m_tick = 0;
			m_step = EStep::Run;
		}
		return false;
	}

	bool StepRun()
	{
		ICharacterInstance* pChar = Character();
		if (!pChar)
		{
			m_step = EStep::Write;
			return false;
		}
		LogCloth(pChar, "run");
		if (m_p.latch && m_p.physics)
		{
			if (m_phase == 1)
				m_lastStepFrameTime = gEnv->pTimer->GetRealFrameTime(); // the frame that stepped (and rendered) the cloth
			return StepRunLatched(pChar);
		}
		// 1. The pose processed since the last update belongs to m_frame (seek m_seekFrame, ropes after the
		//    step that preceded it).
		if (m_started && WantSample(m_frame))
			Sample(pChar, m_frame);
		if (m_started)
		{
			const float ft = gEnv->pTimer->GetRealFrameTime();
			if (m_frame >= m_p.firstFrame)
				m_frameSeconds += ft, ++m_frameCount;
		}
		if (m_started && !m_p.shotDir.empty() && m_frame >= m_p.firstFrame && m_shotFrameIdx < m_p.shotFrames.size()
		    && m_p.shotFrames[m_shotFrameIdx] == m_frame)
		{
			m_shotView = 0;
			m_shotStart = gEnv->pTimer->GetAsyncTime();
			m_shotWait = 0;
			SetupCamera(m_p.shotViews[0]);
			m_step = EStep::Shoot;
			return false;
		}
		if (m_started && m_frame >= m_lastFrame)
		{
			m_step = EStep::Write;
			return false;
		}
		// 2. Step, 3. seek the next frame.
		if (m_started)
			NextFrame();
		m_started = true;
		StepPhysics(pChar);
		m_seekFrame = float(std::max(m_frame, m_p.firstFrame));
		Seek(pChar, m_seekFrame);
		if (!m_p.shotDir.empty() && m_p.follow)
			SetupCamera(m_p.shotViews.empty() ? "front" : m_p.shotViews.front());
		return false;
	}

	//! latch:1 - two character updates per animation frame. The engine writes the rope state into the bones
	//! at the start of the animation update (SkeletonPhysics_Jobs.cpp Job_Physics_SynchronizeFromAuxPrepare)
	//! and moves the collider parts at its end, so with one update per frame the bones show the ropes of the
	//! previous step against this frame's colliders (one frame late). Here: seek f -> update (parts at f) ->
	//! step -> update again at the same seek (bones from the step at f) -> sample f.
	bool StepRunLatched(ICharacterInstance* pChar)
	{
		// The character's update of the last engine frame may still run on the job threads (measured: row accumulators read
		// torn within one tick); everything below - pendulum / row switches, rope reset, seek, physics step - waits for it,
		// or a reset lands in one update for some rows and in the next for others (runs diverging from f0).
		pChar->FinishAnimationComputations();
		RecordRowTiming(pChar);
		if (m_phase == 0)
		{
			if (m_seekReset == 2)
			{
				SetPendulumsActive(pChar, true);
				m_sim.ResetRopes();
				m_seekReset = 0;
			}
			SampleCloth(pChar);
			m_started = true;
			StepPhysics(pChar);
			Seek(pChar, m_seekFrame);
			m_phase = 1;
			HoldTimer(true); // the second update of this frame must not advance the pendulums
			return false;
		}
		if (m_tickSample && WantSample(m_frame))
		{
			Sample(pChar, m_frame);
			if (!m_sim.Cloths().empty() && (m_p.clothStep > 0 && ((m_frame - m_p.firstFrame) % m_p.clothStep == 0 || m_frame == m_lastFrame)))
				m_clothPendingFrame = m_frame;
		}
		if (m_frame >= m_p.firstFrame)
			m_frameSeconds += gEnv->pTimer->GetRealFrameTime(), ++m_frameCount;
		m_stepFrameSeconds += m_lastStepFrameTime;
		if (m_tickSample && !m_p.shotDir.empty() && m_frame >= m_p.firstFrame && m_shotFrameIdx < m_p.shotFrames.size() && m_p.shotFrames[m_shotFrameIdx] == m_frame)
		{
			if (m_split || !m_p.shotHold)
			{
				// no hold: the frame presented last is this frame's first update (camera set for it in AdvanceLatched); one
				// view per shot frame (more views would advance the cloth, and held updates relax rows), run one job per view
				ShootNow(m_p.shotViews[0]);
				++m_shotFrameIdx;
				AdvanceLatched(pChar);
				return false;
			}
			m_shotView = 0;
			m_shotStart = gEnv->pTimer->GetAsyncTime();
			m_shotWait = 0;
			SetupCamera(m_p.shotViews[0]);
			m_step = EStep::Shoot;
			return false;
		}
		AdvanceLatched(pChar);
		return false;
	}

	//! Next animation frame; with rewind:a,b the frame after a (sampled once) is b (a seek backwards: the engine's
	//! checkAnimationRewind resets a VCloth).
	void NextFrame()
	{
		if (!m_rewound && m_p.rewindAt >= 0 && m_frame == m_p.rewindAt)
		{
			m_rewound = true;
			m_frame = m_p.rewindTo;
			m_seekReset = 1;
			CryLogAlways("[CryMMD] phys: rewind %d -> %d", m_p.rewindAt, m_p.rewindTo);
			return;
		}
		++m_frame;
	}

	void AdvanceLatched(ICharacterInstance* pChar)
	{
		pChar->FinishAnimationComputations();   // as StepRunLatched: no switch / seek while an update is in flight
		if (m_frame >= m_lastFrame)
		{
			m_step = EStep::Write;
			return;
		}
		if (m_p.fps > 0)
		{
			// fps:N: an engine update every 1/N s of dance time (t_FixedStep 1/N, physics steps of 1/N); the
			// animation is sought to the fractional MMD frame of that time; a sample (and a shot) is taken on the update
			// that reaches a new MMD frame (at 144 fps up to 0.2 frame past it). No rewind in this mode.
			++m_tick;
			const double F = double(m_fpsBase) + double(m_tick) * 30.0 / double(m_p.fps);
			const int    f = int(std::floor(F + 1e-6));
			m_tickSample = f > m_frame;
			m_frame = std::max(m_frame, f);
			m_seekFrame = float(std::max(F, double(m_p.firstFrame)));
		}
		else
		{
			NextFrame();
			m_seekFrame = float(std::max(m_frame, m_p.firstFrame));
		}
		Seek(pChar, m_seekFrame);
		// startreset:1: the start of the dance is a seek too - the rows' time accumulator holds the load frames'
		// time and drains during the preroll with two steps per frame, so the state at the first frame would depend on how
		// long loading took (measured: 0.05-0.72 s backlog, capelet runs diverging from f0)
		if (m_p.startReset && !m_startResetDone && m_frame >= m_p.firstFrame)
		{
			m_startResetDone = true;
			if (m_seekReset == 0)
				m_seekReset = 1;
		}
		// Reset on a seek (what an MMD Model component does when the timeline jumps): one character update with the pendulums
		// and rows off puts their bobs on the rest axis of the new pose (AttachmentPRow.cpp:246-255, SocketSimulation), and a
		// VCloth is forced to its skinned pose; they run again from the next update; the ropes are reset with them (ResetRopes).
		if (m_seekReset == 1)
		{
			SetPendulumsActive(pChar, false);
			m_seekReset = 2;
			CryLogAlways("[CryMMD] phys: seek reset (pendulums, rows, cloth) at frame %d", m_frame);
		}
		if (!m_p.shotDir.empty() && m_p.follow)
			SetupCamera(m_p.shotViews.empty() ? "front" : m_p.shotViews.front());
		m_phase = 0;
		HoldTimer(false);
		if ((m_split || !m_p.shotHold) && !m_p.shotDir.empty() && m_shotFrameIdx < m_p.shotFrames.size() && m_p.shotFrames[m_shotFrameIdx] == m_frame)
			SetupCamera(m_p.shotViews.front());
	}

	void SetupCamera(const std::string& view)
	{
		Vec3 followBody(ZERO), followHead(ZERO);
		ICharacterInstance* pChar = Character();
		const IDefaultSkeleton* pSkel = pChar ? &pChar->GetIDefaultSkeleton() : nullptr;
		if (m_p.follow && pChar && pSkel)
		{
			const ISkeletonPose* pPose = pChar->GetISkeletonPose();
			if (m_centerId >= 0)
			{
				followBody = pPose->GetAbsJointByID(m_centerId).t - pSkel->GetDefaultAbsJointByID(uint32(m_centerId)).t;
				followBody.z = 0.0f;
			}
			if (m_headId >= 0)
				followHead = pPose->GetAbsJointByID(m_headId).t - pSkel->GetDefaultAbsJointByID(uint32(m_headId)).t;
		}
		AABB box = m_bbox;
		if (box.IsReset() || box.GetSize().GetLength() < 1e-4f)
			box = AABB(Vec3(-0.5f, -0.5f, 0.0f), Vec3(0.5f, 0.5f, 1.7f));
		const Vec3 c = box.GetCenter() + followBody;
		const float h = box.max.z - box.min.z;
		const float wxy = std::max(box.max.x - box.min.x, box.max.y - box.min.y);
		m_fovDeg = 35.0f;
		const float extent = std::max(h, wxy * 0.6f);
		float dist = (0.5f * extent * 1.15f) / tanf(DEG2RAD(m_fovDeg * 0.5f)) + 0.5f * wxy;
		Vec3 target = c;
		Vec3 dir(0, 1, 0);
		if (view == "back")          dir = Vec3(0, -1, 0);
		else if (view == "left")     dir = Vec3(-1, 0, 0);
		else if (view == "right")    dir = Vec3(1, 0, 0);
		else if (view == "q34")      dir = Vec3(-0.70710678f, 0.70710678f, 0.15f).GetNormalized();
		else if (view == "q34back")  dir = Vec3(-0.70710678f, -0.70710678f, 0.15f).GetNormalized();
		else if (view == "q34rback") dir = Vec3(0.70710678f, -0.70710678f, 0.15f).GetNormalized();
		if (view == "face" || view == "faceback")
		{
			m_fovDeg = 30.0f;
			const Vec3 head = (m_headId >= 0 && pSkel) ? pSkel->GetDefaultAbsJointByID(uint32(m_headId)).t : Vec3(0, 0, box.max.z - 0.12f);
			target = head + followHead + Vec3(0, 0, 0.05f);
			dist = 0.8f;
			if (view == "faceback")
				dir = Vec3(0, -1, 0.1f).GetNormalized();
		}
		for (const SPhysCamera& cam : m_p.cameras)
			if (view == cam.name)
			{
				m_fovDeg = cam.fovDeg;
				target = cam.target + followBody;
				dir = cam.dir.GetNormalized();
				dist = cam.dist;
				// close-ups: the camera keeps its place relative to the hips (Center position, LowerBody yaw)
				if (m_p.followRot && pChar && pSkel && m_centerId >= 0 && m_lowerBodyId >= 0)
				{
					const ISkeletonPose* pPose = pChar->GetISkeletonPose();
					const Vec3 fwd = pPose->GetAbsJointByID(m_lowerBodyId).q * Vec3(0, 1, 0);
					const Quat yaw = Quat::CreateRotationZ(atan2f(-fwd.x, fwd.y));
					const Vec3 c0 = pSkel->GetDefaultAbsJointByID(uint32(m_centerId)).t;
					target = pPose->GetAbsJointByID(m_centerId).t + yaw * (cam.target - c0);
					dir = (yaw * cam.dir).GetNormalized();
				}
			}
		m_camTarget = m_origin + target;
		m_camPos = m_camTarget + dir * dist;
	}

	void ShootNow(const std::string& view)
	{
		const std::string name = m_p.shotPrefix + "_f" + std::to_string(m_frame) + "_" + view;
		const string file = PathUtil::Make(m_p.shotDir.c_str(), (name + ".png").c_str());
		gEnv->pCryPak->MakeDir(m_p.shotDir.c_str());
		const bool ok = gEnv->pRenderer->ScreenShot(file.c_str());
		m_shotFiles.emplace_back(file.c_str(), ok);
		CryLogAlways("[CryMMD] phys: shot %s -> %s (no hold)", name.c_str(), ok ? "saved" : "FAILED");
	}

	bool StepShoot()
	{
		ICharacterInstance* pChar = Character();
		if (!pChar)
		{
			m_step = EStep::Write;
			return false;
		}
		// Hold: same seek, no physics step; the ropes keep their state.
		Seek(pChar, m_seekFrame);
		if (m_p.follow)
			SetupCamera(m_p.shotViews[m_shotView]);
		++m_shotWait;
		if ((gEnv->pTimer->GetAsyncTime() - m_shotStart).GetSeconds() < m_p.settleSec || m_shotWait < 20)
			return false;
		const std::string name = m_p.shotPrefix + "_f" + std::to_string(m_frame) + "_" + m_p.shotViews[m_shotView];
		const string file = PathUtil::Make(m_p.shotDir.c_str(), (name + ".png").c_str());
		gEnv->pCryPak->MakeDir(m_p.shotDir.c_str());
		if (m_p.shotSample)
		{
			Sample(pChar, m_frame);
			m_samples.back().held = true;
		}
		const bool ok = gEnv->pRenderer->ScreenShot(file.c_str());
		m_shotFiles.emplace_back(file.c_str(), ok);
		CryLogAlways("[CryMMD] phys: shot %s -> %s", name.c_str(), ok ? "saved" : "FAILED");
		++m_shotView;
		m_shotStart = gEnv->pTimer->GetAsyncTime();
		m_shotWait = 0;
		if (m_shotView < m_p.shotViews.size())
		{
			SetupCamera(m_p.shotViews[m_shotView]);
			return false;
		}
		++m_shotFrameIdx;
		while (m_shotFrameIdx < m_p.shotFrames.size() && m_p.shotFrames[m_shotFrameIdx] <= m_frame)
			++m_shotFrameIdx;
		SetupCamera(m_p.shotViews.front());
		m_step = EStep::Run;
		if (m_p.latch && m_p.physics)
		{
			AdvanceLatched(pChar);
			return false;
		}
		// continue exactly where Run stopped: the sample for m_frame is taken, next comes the step
		if (m_frame >= m_lastFrame)
			m_step = EStep::Write;
		else
		{
			++m_frame;
			StepPhysics(pChar);
			m_seekFrame = float(std::max(m_frame, m_p.firstFrame));
			Seek(pChar, m_seekFrame);
		}
		return false;
	}

	bool StepWrite()
	{
		ICharacterInstance* pChar = Character();
		if (pChar)
			SampleCloth(pChar);
		std::vector<SLogLine> later = m_capture.Take();
		m_capture.Stop();
		CJsonWriter w;
		w.BeginObject();
		w.String("schema", "mmd-engine-phys");
		w.Int("version", 1);
		w.String("cdf", m_p.cdf.c_str());
		w.String("error", m_error.c_str());
		w.Bool("physics", m_p.physics);
		w.Bool("pendulumsOnly", m_p.pendulumsOnly);
		w.Bool("selfStep", m_p.selfStep);
		w.Bool("editor", gEnv->IsEditor());
		w.Bool("editorGameMode", gEnv->IsEditorGameMode());
		w.Float("frameDt", m_p.frameDt);
		w.Int("substeps", m_p.substeps);
		w.Int("preroll", m_p.preroll);
		w.Int("firstFrame", m_p.firstFrame);
		w.Int("lastFrame", m_lastFrame);
		w.String("anim", m_animName.c_str());
		w.Bool("animStarted", m_animStarted);
		w.String("animError", m_animError.c_str());
		w.Float("animDurationSec", m_animDuration);
		w.Vec3("entityPosition", m_origin);
		w.Int("auxCount", m_sim.AuxCount());
		w.Int("extrasColliders", m_sim.ExtrasColliders());
		w.Int("extrasRopes", m_sim.ExtrasRopes());
		w.Int("extrasFailed", m_sim.ExtrasFailed());
		w.Float("stepSecondsTotal", m_stepSeconds);
		w.Int("stepCount", m_stepCount);
		w.Int("warmFrames", m_warmFrames);
		w.Int("animReadyWarmFrame", m_animReadyFrame);
		w.Float("animReadySec", m_animReadySec);
		w.Bool("orderedStep", m_p.orderedStep);
		w.Bool("post", m_p.post);
		w.Bool("limits", m_p.limits);
		w.Int("ropeSubsteps", m_p.ropeSubsteps);
		w.Int("ropeSubstepsTotal", int(m_sim.RopeSubstepsTotal()));
		w.Int("postRopes", m_sim.RopeCount());
		w.Int("postLimitClamps", int(m_sim.PostLimitClamps()));
		w.Int("postCollisionRotations", int(m_sim.PostCollisions()));
		w.Int("postUnresolved", int(m_sim.PostUnresolved()));
		w.Int("postStartInside", int(m_sim.PostStartInside()));
		w.Int("postMovesAbove1mm", int(m_sim.PostMoves()));
		w.Float("postMaxMove", m_sim.PostMaxMove());
		w.Bool("latch", m_p.latch);
		w.Int("drapeJoints", m_sim.DrapeJoints());
		w.Bool("drape", m_sim.DrapeOn());
		w.Bool("splitFrames", m_split);
		w.Bool("vclothGuard", m_p.vclothGuard);
		w.Int("pendulums", int(m_sim.Pendulums().size()));
		w.BeginArray("rows");
		for (const std::string& n : m_sim.Rows())
			w.String(nullptr, n.c_str());
		w.EndArray();
		{
			char crc[16];
			cry_sprintf(crc, "%08x", m_sim.CdfCrc());
			w.String("cdfCrc32", crc);
			w.Bool("shotHold", m_p.shotHold);
		}
		{
			int64 total = 0;
			for (const SRowCheck& rc : m_rowChecks)
				total += rc.inside;
			if (!m_ticks.empty())
			{
				w.BeginObject("rowTiming");
				w.BeginArray("rows");
				for (const string& nm : m_rowTimingNames)
					w.String(nullptr, nm.c_str());
				w.EndArray();
				w.BeginArray("ticks");   // [frame, phase, held, frameTime, acc per row]
				for (const STick& t : m_ticks)
				{
					w.BeginArray();
					w.Int(nullptr, t.frame); w.Int(nullptr, t.phase); w.Int(nullptr, t.held ? 1 : 0); w.Float(nullptr, t.ft);
					for (float a : t.acc)
						w.Float(nullptr, a);
					w.EndArray();
				}
				w.EndArray();
				w.EndObject();
			}
			w.BeginObject("rowStartInside");
			w.Int("particleProxyEvents", int(total));
			w.Int("frames", m_rowInsideFrames);
			w.Int("firstFrame", m_rowInsideFirst);
			w.BeginArray("perRow");
			for (const SRowCheck& rc : m_rowChecks)
			{
				w.BeginObject();
				w.String("row", rc.name.c_str());
				w.Int("particles", int(rc.joints.size()));
				w.Int("events", int(rc.inside));
				w.Float("worst", rc.worst);
				w.BeginObject("perProxy");
				for (const auto& pp : rc.perProxy)
					w.Int(pp.first.c_str(), int(pp.second));
				w.EndObject();
				w.EndObject();
			}
			w.EndArray();
			w.EndObject();
			if (!m_rowChecks.empty())
				CryLogAlways("[CryMMD] phys: rows 'capsule starts inside of proxy' (AttachmentPRow.cpp:333) %d particle-proxy events in %d sampled frames (first %d)",
				             int(total), m_rowInsideFrames, m_rowInsideFirst);
		}
		w.BeginArray("cloths");
		for (const std::string& n : m_sim.Cloths())
			w.String(nullptr, n.c_str());
		w.EndArray();
		w.Float("stepFrameSecondsTotal", m_stepFrameSeconds);
		m_sim.WritePerRopeStats(w);
		w.Float("frameSecondsTotal", m_frameSeconds);
		w.Int("frameCount", m_frameCount);
		w.BeginArray("missingJoints");
		for (const std::string& n : m_missingJoints)
			w.String(nullptr, n.c_str());
		w.EndArray();
		for (int pass = 0; pass < 2; ++pass)
		{
			const std::vector<SLogLine>& lines = pass == 0 ? m_loadMessages : later;
			w.BeginArray(pass == 0 ? "loadMessages" : "laterMessages");
			for (const SLogLine& l : lines)
			{
				if (l.severity == 0 && (pass == 1 || !strstr(l.text.c_str(), "CryMMD")))
					continue;
				w.BeginObject();
				w.Int("severity", l.severity);
				w.String("text", l.text.c_str());
				w.EndObject();
			}
			w.EndArray();
		}
		w.BeginArray("joints");
		if (pChar)
			for (int32 id : m_jointIds)
				w.String(nullptr, pChar->GetIDefaultSkeleton().GetJointNameByID(id));
		w.EndArray();
		w.BeginArray("bind");
		if (pChar)
			for (int32 id : m_jointIds)
				w.Vec3(nullptr, pChar->GetIDefaultSkeleton().GetDefaultAbsJointByID(uint32(id)).t);
		w.EndArray();
		w.Null("physicsDescriptionFollows");   // replaced by the description object below
		w.BeginArray("shots");
		for (const auto& s : m_shotFiles)
		{
			w.BeginObject();
			w.String("file", s.first.c_str());
			w.Bool("saved", s.second);
			w.EndObject();
		}
		w.EndArray();
		WriteMmdSamples(w, m_samples);
		w.EndObject();

		// "physicsDescriptionFollows": null -> "physicsDescription": {...}
		std::string out = w.Str();
		const std::string marker = "\"physicsDescriptionFollows\":null";
		const size_t at = out.find(marker);
		if (at != std::string::npos)
			out.replace(at, marker.size(), "\"physicsDescription\":" + (m_desc.Str().empty() ? std::string("null") : m_desc.Str()));
		FILE* f = nullptr;
		bool ok = false;
		if (fopen_s(&f, m_p.outJson.c_str(), "wb") == 0 && f)
		{
			ok = fwrite(out.data(), 1, out.size(), f) == out.size();
			fclose(f);
		}
		CryLogAlways("[CryMMD] phys: wrote %s (%s), %d samples, step %.3f ms/frame, frame %.3f ms",
			m_p.outJson.c_str(), ok ? "ok" : "FAILED", int(m_samples.size()),
			m_stepCount ? 1000.0 * m_stepSeconds / m_stepCount : 0.0, m_frameCount ? 1000.0 * m_frameSeconds / m_frameCount : 0.0);
		Cleanup();
		return true;
	}

	SPhysParams                 m_p;
	EStep                       m_step = EStep::WaitLevel;
	CTimeValue                  m_waitStart, m_warmStart, m_runStart, m_shotStart;
	CLogCapture                 m_capture;
	std::vector<SLogLine>       m_loadMessages;
	std::string                 m_error;
	EntityId                    m_entityId = INVALID_ENTITYID;
	EntityId                    m_fillId = INVALID_ENTITYID;
	CMmdCharSim                 m_sim;                       //!< physics, simulators, post-stabilisation (shared with the MMD Model component)
	int                         m_phase = 0;
	struct SRowCheck
	{
		std::string                  name;
		std::vector<int32>           joints;
		int64                        inside = 0;
		float                        worst = 0.0f;
		std::map<std::string, int64> perProxy;
	};
	std::vector<SRowCheck>      m_rowChecks;                 //!< "capsule starts inside of proxy" count per row (CountRowStartInside)
	int                         m_rowInsideFrames = 0, m_rowInsideFirst = -1;
	int                         m_vclothModeRestore = -1;
	int                         m_clothPendingFrame = INT_MIN;
	int                         m_clothLogged = 0;
	bool                        m_clothActive = false;
	bool                        m_split = false;            //!< latched capture without timer holds (a VCloth is present)
	float                       m_lastStepFrameTime = 0.0f;
	double                      m_stepFrameSeconds = 0.0;   //!< real time of the frames that stepped (latched mode)
	bool                        m_timerHeld = false;          //!< latch: 0 = step this frame, 1 = sample it
	int                         m_stepLogged = 0;
	Vec3                        m_origin = ZERO;
	AABB                        m_bbox = AABB(ZERO, ZERO);
	int32                       m_headId = -1, m_centerId = -1, m_lowerBodyId = -1;
	bool                        m_rewound = false;
	int                         m_seekReset = 0;         //!< 1: reset at the next seek, 2: reset update done, re-enable
	std::vector<int32>          m_jointIds;
	std::vector<std::string>    m_missingJoints;
	CJsonWriter                 m_desc;
	std::vector<SMmdSample>     m_samples;
	bool                        m_tickSample = true;
	bool                        m_startResetDone = false;   //!< fps:N - this update reached a new MMD frame
	int64                       m_tick = 0;
	int                         m_fpsBase = 0;
	struct STick { int frame = 0, phase = 0; float ft = 0.0f; bool held = false; std::vector<float> acc; };
	std::vector<STick>          m_ticks;
	std::vector<string>         m_rowTimingNames;
	std::string                 m_animName, m_animError;
	bool                        m_animStarted = false;
	float                       m_animDuration = 0.0f;
	int                         m_lastFrame = -1;
	int                         m_frame = 0;
	float                       m_seekFrame = 0;
	int                         m_warmFrames = 0;
	int                         m_animReadyFrame = -1;
	float                       m_animReadySec = -1.0f;
	bool                        m_started = false;
	double                      m_stepSeconds = 0.0, m_frameSeconds = 0.0;
	int                         m_stepCount = 0, m_frameCount = 0;
	size_t                      m_shotFrameIdx = 0, m_shotView = 0;
	int                         m_shotWait = 0;
	std::vector<std::pair<std::string, bool>> m_shotFiles;
	bool                        m_cameraActive = false;
	Vec3                        m_camPos = ZERO, m_camTarget = ZERO;
	float                       m_fovDeg = 35.0f;
	std::vector<std::pair<std::string, std::string>> m_cvarRestore, m_neutralRestore;
};

} // namespace

std::unique_ptr<CJob> CreatePhysJob(const SPhysParams& params)
{
	return std::unique_ptr<CJob>(new CPhysJob(params));
}

} // namespace CryMMD
