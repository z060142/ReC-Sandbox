#include "StdAfx.h"
#include "MmdSelfTest.h"
#include "MmdJson.h"

#include <CryAnimation/IAttachment.h>
#include <CryAnimation/IVertexAnimation.h>
#include <CryAnimation/IAnimationPoseModifier.h>
#include <CryRenderer/IRenderMesh.h>
#include <CryRenderer/IShader.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryExtension/CryCreateClassInstance.h>
#include <CryString/CryPath.h>

namespace CryMMD
{

static const char kMorphSuffix[] = "_blendWeightVertex";

static const char* AttachmentTypeName(uint32 type)
{
	switch (type)
	{
	case CA_BONE:   return "CA_BONE";
	case CA_FACE:   return "CA_FACE";
	case CA_SKIN:   return "CA_SKIN";
	case CA_PROX:   return "CA_PROX";
	case CA_PROW:   return "CA_PROW";
	case CA_VCLOTH: return "CA_VCLOTH";
	default:        return "other";
	}
}

void PushMorphDriverWeights(ICharacterInstance* pChar, const std::vector<std::pair<std::string, float>>& weights,
                            std::shared_ptr<IAnimationOperatorQueue>& queue)
{
	if (!pChar || weights.empty())
		return;
	if (!queue)
		CryCreateClassInstanceForInterface(cryiidof<IAnimationOperatorQueue>(), queue);
	if (!queue)
		return;
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	bool any = false;
	for (const auto& w : weights)
	{
		const string jointName = string(w.first.c_str()) + kMorphSuffix;
		const int32 id = skel.GetJointIDByName(jointName.c_str());
		if (id < 0)
			continue;
		queue->PushPosition(uint32(id), IAnimationOperatorQueue::eOp_OverrideRelative, Vec3(w.second, 0.0f, 0.0f));
		any = true;
	}
	if (any)
		// Layer -1 = the character-wide queue, executed even when no animation layer is active
		// (CSkeletonAnim::PushPoseModifier, SkeletonAnim.cpp:102-105).
		pChar->GetISkeletonAnim()->PushPoseModifier(uint32(-1), queue, "CryMMD_MorphDriver");
}

namespace
{

class CSelfTestJob : public CJob
{
public:
	explicit CSelfTestJob(const SSelfTestParams& p) : m_p(p) {}
	~CSelfTestJob() override { m_capture.Stop(); }

	const char* Name() const override { return "mmd_selftest"; }

	bool Update(float frameTime) override
	{
		++m_frame;
		switch (m_step)
		{
		case EStep::Load:      return StepLoad();
		case EStep::Stream:    return StepStream();
		case EStep::Bind:      return StepBind();
		case EStep::Probe:     return StepProbe();
		case EStep::Reset:     return StepReset();
		case EStep::AnimStart: return StepAnimStart();
		case EStep::AnimWait:  return StepAnimWait();
		case EStep::Sample:    return StepSample();
		case EStep::Write:     return StepWrite();
		}
		return true;
	}

private:
	enum class EStep { Load, Stream, Bind, Probe, Reset, AnimStart, AnimWait, Sample, Write };

	struct SProbe
	{
		std::string name;
		int32       joint = -1;
		float       relTxSet = 0.0f;
		float       relTxAfterReset = 0.0f;
	};
	struct SSample
	{
		int                frame = 0;
		float              normalizedTime = 0.0f;
		bool               animActive = false;
		std::vector<QuatT> abs;
		std::vector<QuatT> rel;
		AABB               aabb = AABB(ZERO, ZERO); //!< ICharacterInstance::GetAABB (culling box) at this pose
	};

	// Runs the animation update for one frame, synchronously, with no time advance.
	void Process()
	{
		SAnimationProcessParams params;
		params.locationAnimation = QuatTS(IDENTITY);
		params.overrideDeltaTime = 0.0f;
		m_pChar->StartAnimationProcessing(params);
		m_pChar->FinishAnimationComputations();
	}

	bool StepLoad()
	{
		// In the launcher CryAnimation creates its character manager only at level load
		// (AnimationBase.cpp: ESYSTEM_EVENT_LEVEL_LOAD_START) and deletes it at level unload, so
		// wait for a loaded level - or at least for the manager - before loading anything.
		if (m_waitStart.GetValue() == 0)
			m_waitStart = gEnv->pTimer->GetAsyncTime();
		const bool waitedTooLong = (gEnv->pTimer->GetAsyncTime() - m_waitStart).GetSeconds() > 180.0f;
		if (!gEnv->pCharacterManager || (!IsLevelReady() && !gEnv->IsEditor() && !waitedTooLong))
		{
			if (waitedTooLong)
			{
				m_animError = "no character manager after 180 s";
				m_step = EStep::Write;
			}
			return false;
		}
		m_capture.Start();
		const CTimeValue t0 = gEnv->pTimer->GetAsyncTime();
		m_pChar = gEnv->pCharacterManager->CreateInstance(m_p.cdf.c_str());
		m_loadMs = (gEnv->pTimer->GetAsyncTime() - t0).GetMilliSeconds();
		m_loadMessages = m_capture.Take();
		CryLogAlways("[CryMMD] selftest: CreateInstance(%s) -> %s in %.1f ms", m_p.cdf.c_str(), m_pChar ? "ok" : "NULL", m_loadMs);
		if (!m_pChar)
		{
			m_step = EStep::Write;
			return false;
		}
		// A standalone instance is never rendered, so CSkeletonAnim::FillCommandBuffer would skip the
		// pose (and the pose modifiers) for lack of a full skeleton update (SkeletonAnim_Commands.cpp:256).
		m_pChar->GetISkeletonPose()->SetForceSkeletonUpdate(ISkeletonPose::kForceSkeletonUpdatesInfinitely);
		m_streamStart = gEnv->pTimer->GetAsyncTime();
		m_step = EStep::Stream;
		return false;
	}

	bool AllSkinsHaveMeshes()
	{
		IAttachmentManager* pMan = m_pChar->GetIAttachmentManager();
		bool all = true;
		for (int32 i = 0; i < pMan->GetAttachmentCount(); ++i)
		{
			IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
			IAttachmentObject* pObj = pAtt ? pAtt->GetIAttachmentObject() : nullptr;
			IAttachmentSkin* pSkinAtt = pObj ? pObj->GetIAttachmentSkin() : nullptr;
			ISkin* pSkin = pSkinAtt ? pSkinAtt->GetISkin() : nullptr;
			if (!pSkin)
				continue;
			pSkin->PrecacheMesh(true, int(gEnv->nMainFrameID), 0);
			if (!pSkin->GetIRenderMesh(0))
				all = false;
		}
		return all;
	}

	bool StepStream()
	{
		// With ca_StreamCHR=1 the skin render meshes stream in asynchronously; ask for them and wait.
		const float waited = (gEnv->pTimer->GetAsyncTime() - m_streamStart).GetSeconds();
		if (AllSkinsHaveMeshes() || waited > 30.0f)
		{
			m_streamSec = waited;
			m_streamComplete = waited <= 30.0f;
			m_step = EStep::Bind;
		}
		return false;
	}

	bool StepBind()
	{
		Process();
		const IDefaultSkeleton& skel = m_pChar->GetIDefaultSkeleton();
		const ISkeletonPose* pPose = m_pChar->GetISkeletonPose();
		const uint32 n = skel.GetJointCount();
		m_bindMaxPosDiff = 0.0f;
		m_bindMaxRotDiff = 0.0f;
		for (uint32 j = 0; j < n; ++j)
		{
			const QuatT& a = pPose->GetAbsJointByID(int32(j));
			const QuatT& d = skel.GetDefaultAbsJointByID(j);
			m_bindMaxPosDiff = std::max(m_bindMaxPosDiff, (a.t - d.t).GetLength());
			m_bindMaxRotDiff = std::max(m_bindMaxRotDiff, 1.0f - fabs_tpl(a.q | d.q));
		}
		m_aabb = m_pChar->GetAABB();
		m_step = m_p.probeMorphs.empty() ? EStep::AnimStart : EStep::Probe;
		return false;
	}

	bool StepProbe()
	{
		// Pushed pose modifiers are double-buffered; push and process for a few frames, then read.
		std::vector<std::pair<std::string, float>> weights;
		for (const std::string& name : m_p.probeMorphs)
			weights.emplace_back(name, 1.0f);
		PushMorphDriverWeights(m_pChar, weights, m_queue);
		Process();
		if (++m_probeFrames < 4)
			return false;
		const IDefaultSkeleton& skel = m_pChar->GetIDefaultSkeleton();
		for (const std::string& name : m_p.probeMorphs)
		{
			SProbe pr;
			pr.name = name;
			pr.joint = skel.GetJointIDByName((string(name.c_str()) + kMorphSuffix).c_str());
			if (pr.joint >= 0)
				pr.relTxSet = m_pChar->GetISkeletonPose()->GetRelJointByID(pr.joint).t.x;
			m_probes.push_back(pr);
		}
		m_probeFrames = 0;
		m_step = EStep::Reset;
		return false;
	}

	bool StepReset()
	{
		Process();
		if (++m_probeFrames < 4)
			return false;
		for (SProbe& pr : m_probes)
			if (pr.joint >= 0)
				pr.relTxAfterReset = m_pChar->GetISkeletonPose()->GetRelJointByID(pr.joint).t.x;
		m_step = EStep::AnimStart;
		return false;
	}

	bool StepAnimStart()
	{
		if (m_p.anim.empty())
		{
			m_step = EStep::Write;
			return false;
		}
		IAnimationSet* pSet = m_pChar->GetIAnimationSet();
		const char* ext = PathUtil::GetExt(m_p.anim.c_str());
		if (ext && stricmp(ext, "caf") == 0)
		{
			m_animName = PathUtil::GetFileName(m_p.anim.c_str()).c_str();
#ifdef EDITOR_PCDEBUGCODE
			m_animId = pSet->AddAnimationByPath(m_animName.c_str(), m_p.anim.c_str(), &m_pChar->GetIDefaultSkeleton());
			m_animAddedByPath = true;
#endif
		}
		else
		{
			m_animName = m_p.anim;
			m_animId = pSet->GetAnimIDByName(m_animName.c_str());
		}
		if (m_animId < 0)
		{
			m_animError = "animation not found in the animation set";
			m_step = EStep::Write;
			return false;
		}
		m_animFile = pSet->GetFilePathByID(m_animId) ? pSet->GetFilePathByID(m_animId) : "";
		const uint32 crc = pSet->GetFilePathCRCByAnimID(m_animId);
		m_animLoadedSync = gEnv->pCharacterManager->CAF_LoadSynchronously(crc);
		gEnv->pCharacterManager->CAF_AddRef(crc);
		m_animCrc = crc;
		m_animDuration = pSet->GetDuration_sec(m_animId);

		CryCharAnimationParams ap;
		ap.m_nLayerID = 0;
		ap.m_fTransTime = 0.0f;
		ap.m_nFlags = CA_MANUAL_UPDATE | CA_FORCE_SKELETON_UPDATE | CA_ALLOW_ANIM_RESTART;
		m_animStarted = m_pChar->GetISkeletonAnim()->StartAnimation(m_animName.c_str(), ap);
		CryLogAlways("[CryMMD] selftest: anim '%s' id %d file '%s' duration %.4f s loadedSync %d started %d",
			m_animName.c_str(), m_animId, m_animFile.c_str(), m_animDuration, m_animLoadedSync ? 1 : 0, m_animStarted ? 1 : 0);
		if (!m_animStarted)
		{
			m_animError = "StartAnimation returned false";
			m_step = EStep::Write;
			return false;
		}
		if (m_p.frames.empty())
		{
			const int last = int(m_animDuration * 30.0f + 0.5f);
			for (int f : { 0, last / 4, last / 2, (3 * last) / 4, last })
				m_p.frames.push_back(std::to_string(f));
		}
		m_waitFrames = 0;
		m_step = EStep::AnimWait;
		return false;
	}

	bool AnimActive()
	{
		ISkeletonAnim* pAnim = m_pChar->GetISkeletonAnim();
		return pAnim->GetNumAnimsInFIFO(0) > 0 && pAnim->GetAnimFromFIFO(0, 0).IsActivated();
	}

	bool StepAnimWait()
	{
		// The animation is activated by the transition queue once its CAF is resident.
		Process();
		if (AnimActive() || ++m_waitFrames > 300)
		{
			m_animActivated = AnimActive();
			m_sampleIndex = 0;
			m_seeked = false;
			m_step = EStep::Sample;
		}
		return false;
	}

	bool StepSample()
	{
		if (m_sampleIndex >= m_p.frames.size())
		{
			m_step = EStep::Write;
			return false;
		}
		const int frame = atoi(m_p.frames[m_sampleIndex].c_str());
		const float frames = m_animDuration * 30.0f;
		const float nt = frames > 0.0f ? clamp_tpl(float(frame) / frames, 0.0f, 1.0f) : 0.0f;
		ISkeletonAnim* pAnim = m_pChar->GetISkeletonAnim();
		if (pAnim->GetNumAnimsInFIFO(0) > 0)
		{
			pAnim->ManualSeekAnimationInFIFO(0, 0, nt, false);
			pAnim->SetLayerNormalizedTime(0, nt);
		}
		Process();
		if (!m_seeked)
		{
			// Seek takes effect in the processing that follows it; take the sample one frame later.
			m_seeked = true;
			return false;
		}
		m_seeked = false;

		SSample s;
		s.frame = frame;
		s.normalizedTime = nt;
		s.animActive = AnimActive();
		s.aabb = m_pChar->GetAABB();
		const uint32 n = m_pChar->GetIDefaultSkeleton().GetJointCount();
		const ISkeletonPose* pPose = m_pChar->GetISkeletonPose();
		s.abs.resize(n);
		s.rel.resize(n);
		for (uint32 j = 0; j < n; ++j)
		{
			s.abs[j] = pPose->GetAbsJointByID(int32(j));
			s.rel[j] = pPose->GetRelJointByID(int32(j));
		}
		m_samples.push_back(std::move(s));
		++m_sampleIndex;
		return false;
	}

	void WriteSkeleton(CJsonWriter& w)
	{
		const IDefaultSkeleton& skel = m_pChar->GetIDefaultSkeleton();
		w.BeginObject("skeleton");
		w.String("modelFile", skel.GetModelFilePath());
		const uint32 n = skel.GetJointCount();
		w.Int("jointCount", n);
		w.BeginArray("joints");
		for (uint32 j = 0; j < n; ++j)
		{
			w.BeginObject();
			w.Int("index", j);
			w.String("name", skel.GetJointNameByID(int32(j)));
			w.Int("parent", skel.GetJointParentIDByID(int32(j)));
			w.QuatT("defaultAbs", skel.GetDefaultAbsJointByID(j));
			w.QuatT("defaultRel", skel.GetDefaultRelJointByID(j));
			w.EndObject();
		}
		w.EndArray();
		w.EndObject();
	}

	void WriteAttachments(CJsonWriter& w)
	{
		const IDefaultSkeleton& skel = m_pChar->GetIDefaultSkeleton();
		IAttachmentManager* pMan = m_pChar->GetIAttachmentManager();
		w.BeginArray("attachments");
		for (int32 i = 0; i < pMan->GetAttachmentCount(); ++i)
		{
			IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
			if (!pAtt)
				continue;
			w.BeginObject();
			w.String("name", pAtt->GetName());
			w.Int("type", pAtt->GetType());
			w.String("typeName", AttachmentTypeName(pAtt->GetType()));
			w.Int("flags", pAtt->GetFlags());
			w.Bool("hidden", pAtt->IsAttachmentHidden() != 0);
			IAttachmentObject* pObj = pAtt->GetIAttachmentObject();
			if (!pObj)
			{
				w.Null("object");
				w.EndObject();
				continue;
			}
			w.BeginObject("object");
			w.Int("attachmentType", int(pObj->GetAttachmentType()));
			w.String("file", pObj->GetObjectFilePath());
			IMaterial* pBase = pObj->GetBaseMaterial(0);
			IMaterial* pRepl = pObj->GetReplacementMaterial(0);
			w.String("baseMaterial", pBase ? pBase->GetName() : "");
			w.String("replacementMaterial", pRepl ? pRepl->GetName() : "");
			IAttachmentSkin* pSkinAtt = pObj->GetIAttachmentSkin();
			ISkin* pSkin = pSkinAtt ? pSkinAtt->GetISkin() : nullptr;
			if (pSkin)
			{
				w.BeginObject("skin");
				w.String("file", pSkin->GetModelFilePath());
				w.Int("lods", pSkin->GetNumLODs());
				w.Vec3("renderMeshOffset", pSkin->GetRenderMeshOffset(0));
				IMaterial* pSkinMtl = pSkin->GetIMaterial(0);
				IMaterial* pMtl = pRepl ? pRepl : pSkinMtl;
				w.String("skinMaterial", pSkinMtl ? pSkinMtl->GetName() : "");
				if (pMtl)
				{
					w.BeginArray("subMaterials");
					for (int s = 0; s < pMtl->GetSubMtlCount(); ++s)
					{
						IMaterial* pSub = pMtl->GetSubMtl(s);
						w.BeginObject();
						w.String("name", pSub ? pSub->GetName() : "");
						IShader* pSh = pSub && pSub->GetShaderItem().m_pShader ? pSub->GetShaderItem().m_pShader : nullptr;
						w.String("shader", pSh ? pSh->GetName() : "");
						SShaderItem& si = pSub ? pSub->GetShaderItem() : pMtl->GetShaderItem();
						IRenderShaderResources* pR = si.m_pShaderResources;
						if (pR)
						{
							w.Float("alphaRef", pR->GetAlphaRef());
							w.Float("opacity", pR->GetStrengthValue(EFTT_OPACITY));
							SEfResTexture* pTex = pR->GetTexture(EFTT_DIFFUSE);
							w.String("diffuseTexture", pTex ? pTex->m_Name.c_str() : "");
							ITexture* pIT = pTex && pTex->m_Sampler.m_pITex ? pTex->m_Sampler.m_pITex : nullptr;
							w.Bool("diffuseTextureLoaded", pIT ? pIT->IsTextureLoaded() : false);
							w.String("diffuseTextureFormat", pIT ? pIT->GetFormatName() : "");
							w.Int("diffuseTextureWidth", pIT ? pIT->GetWidth() : 0);
							w.Int("diffuseTextureHeight", pIT ? pIT->GetHeight() : 0);
							w.Int("diffuseTextureMips", pIT ? pIT->GetNumMips() : 0);
							w.Float("opacityValue", pR->GetStrengthValue(EFTT_OPACITY));
							w.Bool("isTransparent", pR->IsTransparent());
							w.Bool("isAlphaTested", pR->IsAlphaTested());
						}
						w.Int("flags", pSub ? pSub->GetFlags() : 0);
						w.EndObject();
					}
					w.EndArray();
				}
				IRenderMesh* pRM = pSkin->GetIRenderMesh(0);
				if (pRM)
				{
					w.BeginObject("renderMesh");
					w.Int("vertices", pRM->GetVerticesCount());
					w.Int("indices", pRM->GetIndicesCount());
					TRenderChunkArray& chunks = pRM->GetChunks();
					w.BeginArray("chunks");
					for (size_t c = 0; c < chunks.size(); ++c)
					{
						const CRenderChunk& ch = chunks[c];
						w.BeginObject();
						w.Int("matId", ch.m_nMatID);
						IMaterial* pSub = pMtl ? pMtl->GetSubMtl(ch.m_nMatID) : nullptr;
						w.String("material", pSub ? pSub->GetName() : "");
						w.Int("firstIndex", ch.nFirstIndexId);
						w.Int("numIndices", ch.nNumIndices);
						w.Int("firstVert", ch.nFirstVertId);
						w.Int("numVerts", ch.nNumVerts);
						w.EndObject();
					}
					w.EndArray();
					w.EndObject();
				}
				else
					w.Null("renderMesh");
				const IVertexFrames* pFrames = pSkin->GetVertexFrames();
				w.BeginObject("vertexFrames");
				const uint count = pFrames ? pFrames->GetCount() : 0;
				w.Int("count", count);
				w.BeginArray("frames");
				for (uint f = 0; f < count; ++f)
				{
					const char* name = pFrames->GetNameByIndex(f);
					w.BeginObject();
					w.String("name", name);
					// CVertexAnimation::CreateFrameStates (VertexAnimation.cpp:280-296): drops the first
					// character and looks the rest up as "<rest>_blendWeightVertex".
					const string driver = (name && *name) ? string(name + 1) + kMorphSuffix : string();
					w.String("driverJoint", driver.c_str());
					w.Int("driverJointIndex", driver.empty() ? -1 : skel.GetJointIDByName(driver.c_str()));
					w.EndObject();
				}
				w.EndArray();
				w.EndObject();
				w.EndObject();
			}
			w.EndObject();
			w.EndObject();
		}
		w.EndArray();
	}

	static void WriteMessages(CJsonWriter& w, const char* key, const std::vector<SLogLine>& lines)
	{
		int warnings = 0, errors = 0;
		w.BeginObject(key);
		w.BeginArray("lines");
		for (const SLogLine& l : lines)
		{
			warnings += l.severity == 1;
			errors += l.severity == 2;
			w.BeginObject();
			w.Int("severity", l.severity);
			w.String("text", l.text.c_str());
			w.EndObject();
		}
		w.EndArray();
		w.Int("warnings", warnings);
		w.Int("errors", errors);
		w.EndObject();
	}

	bool StepWrite()
	{
		std::vector<SLogLine> later = m_capture.Take();
		m_capture.Stop();

		CJsonWriter w;
		w.BeginObject();
		w.String("schema", "mmd-engine-selftest");
		w.Int("version", 1);
		w.String("cdf", m_p.cdf.c_str());
		ICVar* pStream = gEnv->pConsole->GetCVar("ca_StreamCHR");
		w.Int("ca_StreamCHR", pStream ? pStream->GetIVal() : -1);
		w.BeginObject("load");
		w.Bool("ok", m_pChar != nullptr);
		w.Float("createInstanceMs", m_loadMs);
		w.Float("streamWaitSec", m_streamSec);
		w.Bool("allSkinMeshesPresent", m_streamComplete);
		w.EndObject();
		WriteMessages(w, "loadMessages", m_loadMessages);
		WriteMessages(w, "laterMessages", later);
		w.String("error", m_animError.c_str());
		if (m_pChar)
		{
			w.String("instanceFile", m_pChar->GetFilePath());
			WriteSkeleton(w);
			WriteAttachments(w);
			w.BeginObject("bbox");
			w.Vec3("min", m_aabb.min);
			w.Vec3("max", m_aabb.max);
			w.EndObject();
			w.Float("bindPoseMaxPosDiff", m_bindMaxPosDiff);
			w.Float("bindPoseMaxRotDiff", m_bindMaxRotDiff);
			w.BeginArray("morphProbe");
			for (const SProbe& pr : m_probes)
			{
				w.BeginObject();
				w.String("name", pr.name.c_str());
				w.Int("jointIndex", pr.joint);
				w.Float("relTxWhileSet", pr.relTxSet);
				w.Float("relTxAfterReset", pr.relTxAfterReset);
				w.EndObject();
			}
			w.EndArray();
			if (!m_p.anim.empty())
			{
				w.BeginObject("animation");
				w.String("request", m_p.anim.c_str());
				w.String("name", m_animName.c_str());
				w.Int("id", m_animId);
				w.String("file", m_animFile.c_str());
				w.Bool("addedByPath", m_animAddedByPath);
				w.Bool("loadedSynchronously", m_animLoadedSync);
				w.Bool("started", m_animStarted);
				w.Bool("activated", m_animActivated);
				w.Float("durationSec", m_animDuration);
				w.String("error", m_animError.c_str());
				// Morph weight = relative t.x of the driver joint: the value
				// CVertexAnimation::UpdateFrameWeightsFromPose (VertexAnimation.cpp:299-313) copies.
				const IDefaultSkeleton& skel = m_pChar->GetIDefaultSkeleton();
				w.BeginArray("samples");
				for (const SSample& s : m_samples)
				{
					w.BeginObject();
					w.Int("frame", s.frame);
					w.Float("normalizedTime", s.normalizedTime);
					w.Bool("animActive", s.animActive);
					w.Vec3("aabbMin", s.aabb.min);
					w.Vec3("aabbMax", s.aabb.max);
					w.BeginArray("abs");
					for (const QuatT& q : s.abs)
					{
						const float f[7] = { q.t.x, q.t.y, q.t.z, q.q.v.x, q.q.v.y, q.q.v.z, q.q.w };
						w.Floats(nullptr, f, 7);
					}
					w.EndArray();
					w.BeginArray("rel");
					for (const QuatT& q : s.rel)
					{
						const float f[7] = { q.t.x, q.t.y, q.t.z, q.q.v.x, q.q.v.y, q.q.v.z, q.q.w };
						w.Floats(nullptr, f, 7);
					}
					w.EndArray();
					w.BeginObject("morphWeights");
					const size_t suffixLen = strlen(kMorphSuffix);
					for (uint32 j = 0; j < s.rel.size(); ++j)
					{
						const char* jn = skel.GetJointNameByID(int32(j));
						const size_t len = jn ? strlen(jn) : 0;
						if (len > suffixLen && strcmp(jn + len - suffixLen, kMorphSuffix) == 0)
							w.Float(string(jn, len - suffixLen).c_str(), s.rel[j].t.x);
					}
					w.EndObject();
					w.EndObject();
				}
				w.EndArray();
				w.EndObject();
			}
		}
		w.EndObject();

		CryPathString path;
		gEnv->pCryPak->AdjustFileName(m_p.outJson.c_str(), path, ICryPak::FLAGS_PATH_REAL | ICryPak::FLAGS_FOR_WRITING);
		gEnv->pCryPak->MakeDir(PathUtil::GetParentDirectory(path.c_str()).c_str());
		const bool ok = w.Save(path.c_str());
		CryLogAlways("[CryMMD] selftest: wrote %s (%s, %u bytes)", path.c_str(), ok ? "ok" : "FAILED", unsigned(w.Str().size()));

		if (m_animCrc)
			gEnv->pCharacterManager->CAF_Release(m_animCrc);
		m_pChar = nullptr;
		return true;
	}

	SSelfTestParams                          m_p;
	EStep                                    m_step = EStep::Load;
	int                                      m_frame = 0;
	CTimeValue                               m_waitStart;
	CLogCapture                              m_capture;
	std::vector<SLogLine>                    m_loadMessages;
	_smart_ptr<ICharacterInstance>           m_pChar;
	float                                    m_loadMs = 0.0f;
	CTimeValue                               m_streamStart;
	float                                    m_streamSec = 0.0f;
	bool                                     m_streamComplete = false;
	float                                    m_bindMaxPosDiff = 0.0f;
	float                                    m_bindMaxRotDiff = 0.0f;
	AABB                                     m_aabb = AABB(ZERO, ZERO);
	std::shared_ptr<IAnimationOperatorQueue> m_queue;
	std::vector<SProbe>                      m_probes;
	std::string                              m_animName;
	std::string                              m_animFile;
	std::string                              m_animError;
	int                                      m_animId = -1;
	uint32                                   m_animCrc = 0;
	bool                                     m_animAddedByPath = false;
	bool                                     m_animLoadedSync = false;
	bool                                     m_animStarted = false;
	bool                                     m_animActivated = false;
	float                                    m_animDuration = 0.0f;
	int                                      m_waitFrames = 0;
	int                                      m_probeFrames = 0;
	size_t                                   m_sampleIndex = 0;
	bool                                     m_seeked = false;
	std::vector<SSample>                     m_samples;
};

} // namespace

std::unique_ptr<CJob> CreateSelfTestJob(const SSelfTestParams& params)
{
	return std::unique_ptr<CJob>(new CSelfTestJob(params));
}

} // namespace CryMMD
