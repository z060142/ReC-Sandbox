#include "StdAfx.h"
#include "MmdCharSim.h"
#include "MmdClothProbe.h"

#include <CryAnimation/IAttachment.h>
#include <CryExtension/CryCreateClassInstance.h>
#include <CryPhysics/IPhysics.h>
#include <CryRenderer/IRenderer.h>
#include <CryString/CryPath.h>

#include <algorithm>
#include <cmath>

namespace CryMMD
{
namespace
{

const char* PeTypeName(pe_type t)
{
	switch (t)
	{
	case PE_ROPE:        return "rope";
	case PE_SOFT:        return "soft";
	case PE_ARTICULATED: return "articulated";
	case PE_LIVING:      return "living";
	case PE_RIGID:       return "rigid";
	default:             return "other";
	}
}

const char* GeomTypeName(int t)
{
	switch (t)
	{
	case GEOM_TRIMESH:  return "trimesh";
	case GEOM_CAPSULE:  return "capsule";
	case GEOM_SPHERE:   return "sphere";
	case GEOM_BOX:      return "box";
	case GEOM_CYLINDER: return "cylinder";
	default:            return "other";
	}
}

QuatT LerpPose(const QuatT& a, const QuatT& b, float f)
{
	QuatT r;
	r.t = a.t + (b.t - a.t) * f;
	r.q = Quat::CreateNlerp(a.q, b.q, f);
	return r;
}

//! CE <-> raw MMD numbers. Directions map with the converter's axis map M: (x,y,z)_mmd -> (-x,-z,y)_ce (improper,
//! det -1), so a rotation conjugates to the opposite axis: q_ce = (-M q.v, w), q_mmd = (-M^T q.v, w).
//! PMX rigid-body and joint Euler angles are ordinary right-handed rotations of the raw numbers
//! (Core/Physics.cpp PmxEuler, checked on the arm capsules' tilt).
Quat CeToMmd(const Quat& q) { return Quat(q.w, Vec3(q.v.x, -q.v.z, q.v.y)); }
Quat MmdToCe(const Quat& q) { return Quat(q.w, Vec3(q.v.x, q.v.z, -q.v.y)); }

//! Euler angles in the same convention as Bullet's matrixToEulerXYZ (btGeneric6DofConstraint): m = Rx(x) * Ry(y) * Rz(z);
//! the standard extraction, written here - not Bullet code.
Vec3 EulerXYZ(const Quat& q)
{
	const Matrix33 m(q);
	const float    s = clamp_tpl(m(0, 2), -1.0f, 1.0f);
	Vec3           a;
	a.y = asin_tpl(s);
	if (fabs_tpl(s) < 0.99999f)
	{
		a.x = atan2_tpl(-m(1, 2), m(2, 2));
		a.z = atan2_tpl(-m(0, 1), m(0, 0));
	}
	else
	{
		a.x = atan2_tpl(m(2, 1), m(1, 1));
		a.z = 0.0f;
	}
	return a;
}

Quat FromEulerXYZ(const Vec3& a)
{
	return Quat::CreateRotationX(a.x) * Quat::CreateRotationY(a.y) * Quat::CreateRotationZ(a.z);
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Post-stabilisation geometry

namespace
{

template<class TShape>
float ShapeDistanceLocal(const TShape& s, const Vec3& p)
{
	if (s.type == GEOM_SPHERE)
		return (p - s.center).GetLength() - s.r;
	if (s.type == GEOM_CAPSULE)
	{
		const float t = clamp_tpl((p - s.center) * s.axis, -s.hh, s.hh);
		return (p - (s.center + s.axis * t)).GetLength() - s.r;
	}
	if (s.type == GEOM_BOX)
	{
		const Vec3 l = s.basis * (p - s.center);
		const Vec3 q(fabs_tpl(l.x) - s.size.x, fabs_tpl(l.y) - s.size.y, fabs_tpl(l.z) - s.size.z);
		const Vec3 o(max(q.x, 0.0f), max(q.y, 0.0f), max(q.z, 0.0f));
		return o.GetLength() + min(max(q.x, max(q.y, q.z)), 0.0f);
	}
	return 1e9f;
}

template<class TShape>
float ShapeDistance(const TShape& s, const QuatT& pose, const Vec3& pWorld)
{
	const Vec3 l = (!pose.q * (pWorld - pose.t)) / max(1e-6f, s.scale);
	return ShapeDistanceLocal(s, l) * s.scale;
}

//! Outward direction (world) at a point near the primitive (central differences of the distance).
template<class TShape>
Vec3 ShapeGradient(const TShape& s, const QuatT& pose, const Vec3& pWorld)
{
	const float h = 1e-4f;
	Vec3 g(ZERO);
	for (int k = 0; k < 3; ++k)
	{
		Vec3 e(ZERO);
		e[k] = h;
		g[k] = ShapeDistance(s, pose, pWorld + e) - ShapeDistance(s, pose, pWorld - e);
	}
	return g.GetNormalizedSafe(Vec3(0, 0, 1));
}

//! Minimum signed distance of the points of segment a + c*L*t, t in (0, 1], to the primitive.
template<class TShape>
float SegmentDistance(const TShape& s, const QuatT& pose, const Vec3& a, const Vec3& c, float L, Vec3* pDeepest = nullptr)
{
	const int n = clamp_tpl(int(L / 0.01f) + 1, 4, 16);
	float     best = 1e9f;
	for (int i = 1; i <= n; ++i)
	{
		const Vec3  p = a + c * (L * float(i) / float(n));
		const float d = ShapeDistance(s, pose, p);
		if (d < best)
		{
			best = d;
			if (pDeepest)
				*pDeepest = p;
		}
	}
	return best;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Animation helpers

bool MmdStartAnimation(ICharacterInstance* pChar, const std::string& anim, std::string& outName, float& outDurationSec, std::string& outError)
{
	IAnimationSet* pSet = pChar->GetIAnimationSet();
	const char* ext = PathUtil::GetExt(anim.c_str());
	if (ext && stricmp(ext, "caf") == 0)
	{
		outName = PathUtil::GetFileName(anim.c_str()).c_str();
#ifdef EDITOR_PCDEBUGCODE
		if (pSet->GetAnimIDByName(outName.c_str()) < 0)
			pSet->AddAnimationByPath(outName.c_str(), anim.c_str(), &pChar->GetIDefaultSkeleton());
#endif
	}
	else
		outName = anim;
	const int id = pSet->GetAnimIDByName(outName.c_str());
	if (id < 0)
	{
		outError = "animation not found";
		return false;
	}
	gEnv->pCharacterManager->CAF_LoadSynchronously(pSet->GetFilePathCRCByAnimID(id));
	outDurationSec = pSet->GetDuration_sec(id);
	CryCharAnimationParams ap;
	ap.m_nLayerID = 0;
	ap.m_fTransTime = 0.0f;
	ap.m_nFlags = CA_MANUAL_UPDATE | CA_FORCE_SKELETON_UPDATE | CA_ALLOW_ANIM_RESTART | CA_REPEAT_LAST_KEY;
	const bool ok = pChar->GetISkeletonAnim()->StartAnimation(outName.c_str(), ap);
	if (!ok)
		outError = "StartAnimation failed";
	return ok;
}

bool MmdAnimationReady(ICharacterInstance* pChar)
{
	ISkeletonAnim* pAnim = pChar->GetISkeletonAnim();
	return pAnim->GetNumAnimsInFIFO(0) > 0 && pAnim->GetAnimFromFIFO(0, 0).IsActivated() != 0;
}

void MmdSeek(ICharacterInstance* pChar, float frame, float durationSec)
{
	if (durationSec <= 0.0f)
		return;
	ISkeletonAnim* pAnim = pChar->GetISkeletonAnim();
	if (pAnim->GetNumAnimsInFIFO(0) == 0)
		return;
	// at most 0.99999, the limit SetLayerNormalizedTime clamps to (SkeletonAnim_BlendMan.cpp SetAnimationNormalizedTime): with 1.0
	// the manual seek leaves the previous time at 1.0 and the current one at 0.99999, and the anim-event pass of the next update
	// sees the time run backwards (assert SkeletonAnim_BlendMan.cpp:624 on the last frame, before a loop)
	const float nt = clamp_tpl(frame / (durationSec * 30.0f), 0.0f, 0.99999f);
	pAnim->ManualSeekAnimationInFIFO(0, 0, nt, false);
	pAnim->SetLayerNormalizedTime(0, nt);
}

void WriteMmdSamples(CJsonWriter& w, const std::vector<SMmdSample>& samples)
{
	w.BeginArray("samples");
	for (const SMmdSample& s : samples)
	{
		w.BeginObject();
		w.Int("f", s.frame);
		if (s.rewound)
			w.Int("rw", 1);
		if (s.held)
			w.Int("h", 1);
		w.BeginArray("j");
		for (const QuatT& q : s.joints)
		{
			const float v[7] = { q.t.x, q.t.y, q.t.z, q.q.v.x, q.q.v.y, q.q.v.z, q.q.w };
			w.Floats(nullptr, v, 7);
		}
		w.EndArray();
		w.BeginArray("aux");
		for (const auto& pts : s.aux)
		{
			w.BeginArray();
			for (const Vec3& p : pts)
				w.Vec3(nullptr, p);
			w.EndArray();
		}
		w.EndArray();
		w.BeginArray("parts");
		for (const QuatT& q : s.parts)
		{
			const float v[7] = { q.t.x, q.t.y, q.t.z, q.q.v.x, q.q.v.y, q.q.v.z, q.q.w };
			w.Floats(nullptr, v, 7);
		}
		w.EndArray();
		if (!s.cloth.empty())
		{
			w.BeginArray("cloth");
			for (const auto& pts : s.cloth)
			{
				std::vector<float> flat;
				flat.reserve(pts.size() * 3);
				for (const Vec3& p : pts)
					flat.push_back(p.x), flat.push_back(p.y), flat.push_back(p.z);
				w.Floats(nullptr, flat.data(), int(flat.size()));
			}
			w.EndArray();
		}
		w.EndObject();
	}
	w.EndArray();
}

// ---------------------------------------------------------------------------------------------
// CMmdCharSim

ICharacterInstance* CMmdCharSim::Character() const
{
	IEntity* pEnt = m_entityId != INVALID_ENTITYID && gEnv && gEnv->pEntitySystem ? gEnv->pEntitySystem->GetEntity(m_entityId) : nullptr;
	return pEnt ? pEnt->GetCharacter(m_slot) : nullptr;
}

void CMmdCharSim::Init(EntityId entity, const char* cdf, const SMmdSimOptions& options, int slot)
{
	m_entityId = entity;
	m_slot = slot;
	m_cdf = cdf ? cdf : "";
	m_opt = options;
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	// Update every frame and always compute the full skeleton: physics sync and the rope write-back
	// only run on a full skeleton update (SkeletonPhysics_Jobs.cpp:708-712), which otherwise depends on
	// the character having been rendered in the last 5 frames (CharacterInstance.cpp:938-951); ropes of
	// a character without one are disabled (SkeletonPhysics.cpp SynchronizeWithPhysics). Physics sync
	// outside game mode needs CA_CharacterAuxEditor (lastTimeStep is 0 there).
	pChar->SetFlags(pChar->GetFlags() | CS_FLAG_UPDATE_ALWAYS);
	pChar->GetISkeletonPose()->SetForceSkeletonUpdate(ISkeletonPose::kForceSkeletonUpdatesInfinitely);
	pChar->SetCharEditMode(pChar->GetCharEditMode() | CA_CharacterAuxEditor);
	CreateEditModeGate(pChar);
	CollectAttachments(pChar);
	ReadDrape(pChar);
	ReadPartSims();
}

void CMmdCharSim::ReadPartSims()
{
	m_partSims.clear();
	m_hiddenParts.clear();
	m_hiddenPartsSet = false;
	XmlNodeRef root = gEnv->pSystem->LoadXmlFromFile(m_cdf.c_str());
	XmlNodeRef list = root ? root->findChild("AttachmentList") : XmlNodeRef();
	for (int i = 0; list && i < list->getChildCount(); ++i)
	{
		XmlNodeRef n = list->getChild(i);
		if (strcmp(n->getTag(), "MMDPartSim"))
			continue;
		SPartSim ps;
		ps.name = n->getAttr("AName");
		ps.rope = n->getAttr("Rope");
		ps.parts = SplitList(n->getAttr("Parts"), ',');
		if (!ps.name.empty() && !ps.parts.empty())
			m_partSims.push_back(ps);
	}
	if (!m_partSims.empty())
		CryLogAlways("[CryMMD] parts: %d simulators stop with their parts (%s)", int(m_partSims.size()), m_cdf.c_str());
}

bool CMmdCharSim::Suspended(const char* attachment) const
{
	for (const SPartSim& ps : m_partSims)
		if (ps.suspended && !stricmp(ps.name.c_str(), attachment))
			return true;
	return false;
}

int CMmdCharSim::SuspendedCount() const
{
	int n = 0;
	for (const SPartSim& ps : m_partSims)
		n += ps.suspended ? 1 : 0;
	return n;
}

void CMmdCharSim::SetHiddenParts(const std::vector<std::string>& hiddenAttachments)
{
	if (m_partSims.empty() || (m_hiddenPartsSet && hiddenAttachments == m_hiddenParts))
		return;
	m_hiddenParts = hiddenAttachments;
	m_hiddenPartsSet = true;
	for (SPartSim& ps : m_partSims)
	{
		bool all = !ps.parts.empty();
		for (const std::string& p : ps.parts)
			all = all && std::any_of(hiddenAttachments.begin(), hiddenAttachments.end(), [&p](const std::string& h) { return !stricmp(h.c_str(), p.c_str()); });
		ps.suspended = all;
	}
	ApplySuspension();
}

void CMmdCharSim::ApplySuspension()
{
	ICharacterInstance* pChar = Character();
	if (!pChar || m_partSims.empty())
		return;
	pChar->FinishAnimationComputations();
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	int stopped = 0, started = 0;
	for (size_t i = 0; i < m_pendulums.size(); ++i)
		if (IAttachment* pAtt = pMan->GetInterfaceByName(m_pendulums[i].c_str()))
		{
			const uint32 g = m_pendulumIsJiggle[i] ? eMmdGroup_Jiggle : eMmdGroup_Hair;
			const bool   want = m_activeOn && (m_activeGroups & g) != 0 && !Suspended(m_pendulums[i].c_str());
			if (pAtt->GetSimulationParams().m_useSimulation != want)
			{
				pAtt->GetSimulationParams().m_useSimulation = want;
				pAtt->PostUpdateSimulationParams(false, pChar->GetIDefaultSkeleton().GetJointNameByID(int32(pAtt->GetJointID())));
				++(want ? started : stopped);
			}
		}
	for (const std::string& n : m_rows)
		if (IAttachment* pAtt = pMan->GetInterfaceByName(n.c_str()))
		{
			const bool want = m_activeOn && (m_activeGroups & eMmdGroup_Sheets) != 0 && !Suspended(n.c_str());
			if (pAtt->GetRowParams().m_useSimulation != want)
			{
				pAtt->GetRowParams().m_useSimulation = want;
				++(want ? started : stopped);
			}
		}
	std::vector<QuatT> parts;
	for (SRope& r : m_ropes)
	{
		bool s = false;
		for (const SPartSim& ps : m_partSims)
			s |= ps.suspended && !ps.rope.empty() && !stricmp(ps.rope.c_str(), r.root.c_str());
		if (s == r.suspended || !r.pEnt)
			continue;
		r.suspended = s;
		pe_params_flags pf;
		if (s)
			pf.flagsOR = pef_disabled;
		else
			pf.flagsAND = ~pef_disabled;
		r.pEnt->SetParams(&pf);
		if (!s)
		{
			// back from where it was stopped: start like after a seek, hanging in its bind shape from the part it is tied to
			if (parts.empty())
				ReadParts(parts);
			ResetRope(r, parts);
		}
		++(s ? stopped : started);
	}
	if (stopped || started)
		CryLogAlways("[CryMMD] parts: %d simulators stopped, %d started again (%d of %d stopped with hidden parts)", stopped, started, SuspendedCount(),
		             int(m_partSims.size()));
}

void CMmdCharSim::CreateEditModeGate(ICharacterInstance* pChar)
{
	// the restore hook is an invisible CA_BONE attachment on the root joint whose object puts the edit mode back in
	// CAttachmentManager::UpdateSockets, the last step of the animation job; the gate (a layer -1 pose modifier) clears it before
	// the pendulum / row commands. Both share one state per character instance.
	m_gate = std::make_shared<SMmdEditModeGateState>();
	m_gateModifier = CMmdEditModeGate::CreateClassInstance();
	if (m_gateModifier)
		m_gateModifier->SetState(m_gate);
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	if (!pMan || skel.GetJointCount() == 0)
		return;
	IAttachment* pAtt = pMan->GetInterfaceByName(kMmdEditModeRestoreAttachment);
	if (!pAtt)
		pAtt = pMan->CreateAttachment(kMmdEditModeRestoreAttachment, CA_BONE, skel.GetJointNameByID(0));
	if (!pAtt)
	{
		CryLogAlways("[CryMMD] phys: cannot create the %s attachment - engine debug text stays on for %s", kMmdEditModeRestoreAttachment, m_cdf.c_str());
		return;
	}
	pAtt->SetFlags(pAtt->GetFlags() | FLAGS_ATTACH_NO_BBOX_INFLUENCE | FLAGS_ATTACH_HIDE_SHADOW_PASS);
	pAtt->AddBinding(new CMmdEditModeRestore(pChar, m_gate));   // the attachment owns and releases the object
}

void CMmdCharSim::PushEditModeGate()
{
	PushRopeLength();
	static ICVar* s_pDebugText = gEnv->pConsole->GetCVar("mmd_DebugText");
	if (!m_gateModifier || (s_pDebugText && s_pDebugText->GetIVal() != 0))
		return;
	if (ICharacterInstance* pChar = Character())
		pChar->GetISkeletonAnim()->PushPoseModifier(uint32(-1), m_gateModifier, "CryMMD_EditModeGate");
}

void CMmdCharSim::PushRopeLength()
{
	if (!m_ropeLength || !m_ropeLength->HasChains())
		return;
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	// main thread, no update in flight (every caller runs before the update it pushes for)
	static ICVar* s_pKeep = gEnv->pConsole->GetCVar("mmd_RopeKeepLength");
	m_ropeLength->m_correct = !s_pKeep || s_pKeep->GetIVal() != 0;
	// runs after PhysicsSync (SkeletonAnim_Commands.cpp:328-341), before the drape and the attachments' commands; pushed twice for
	// one update (gate pushes from BeforeSystem and Update) it changes nothing the second time
	pChar->GetISkeletonAnim()->PushPoseModifier(uint32(-1), m_ropeLength, "CryMMD_RopeLength");
}

void CMmdCharSim::RopeStretch(float& raw, float& shown, float& root, std::string& worst, std::string& rootRope)
{
	raw = m_ropeLength ? m_ropeLength->TakeRawMax() : 0.0f;
	shown = root = 0.0f;
	worst.clear();
	rootRope.clear();
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	const ISkeletonPose&    pose = *pChar->GetISkeletonPose();
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	for (const SRope& r : m_ropes)
	{
		for (size_t k = 0; k + 1 < r.chain.size(); ++k)
		{
			const float d = (pose.GetAbsJointByID(r.chain[k + 1]).t - pose.GetAbsJointByID(r.chain[k]).t).GetLength();
			const float ratio = r.len[k] > 1e-6f ? d / r.len[k] : 1.0f;
			if (ratio > shown)
			{
				shown = ratio;
				worst = r.root + "/" + std::to_string(k);
			}
		}
		if (r.chain.empty())
			continue;
		const int32 p = skel.GetJointParentIDByID(r.chain[0]);
		const float l0 = skel.GetDefaultRelJointByID(r.chain[0]).t.GetLength();
		if (p >= 0)
		{
			const float gap = fabs_tpl((pose.GetAbsJointByID(r.chain[0]).t - pose.GetAbsJointByID(p).t).GetLength() - l0);
			if (gap > root)
				root = gap, rootRope = r.root;
		}
	}
}

bool CMmdCharSim::EnsureEditMode()
{
	if (!m_gate || !m_gate->armed.exchange(false))
		return false;
	if (ICharacterInstance* pChar = Character())
		pChar->SetCharEditMode(m_gate->saved);
	return true;
}

//! <MMDDrape Sheet Joint Rotation="w,x,y,z"/> (Core/Drape.cpp DrapeCdfFragment): the joint-local drape delta; the joint's relative
//! rotation becomes bind relative x delta. The cape joints are never keyed off their bind by our motions (VMD keys on MMD-physics
//! bones are ignored), so overriding the relative rotation equals adding the delta to the animation.
void CMmdCharSim::ReadDrape(ICharacterInstance* pChar)
{
	m_drape.clear();
	m_drapePushFrame = -1;
	XmlNodeRef root = gEnv->pSystem->LoadXmlFromFile(m_cdf.c_str());
	XmlNodeRef list = root ? root->findChild("AttachmentList") : XmlNodeRef();
	if (!list)
		return;
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	int bad = 0;
	for (int i = 0; i < list->getChildCount(); ++i)
	{
		XmlNodeRef n = list->getChild(i);
		if (strcmp(n->getTag(), "MMDDrape"))
			continue;
		const int32 id = skel.GetJointIDByName(n->getAttr("Joint"));
		const std::vector<std::string> v = SplitList(n->getAttr("Rotation"), ',');
		if (id < 0 || v.size() != 4)
		{
			++bad;
			continue;
		}
		Quat d((float)atof(v[0].c_str()), (float)atof(v[1].c_str()), (float)atof(v[2].c_str()), (float)atof(v[3].c_str()));
		d.Normalize();
		const Quat rel = (skel.GetDefaultRelJointByID(uint32(id)).q * d).GetNormalized();
		m_drape.push_back(std::make_pair(id, rel));
	}
	// parents first (skeleton order), so every op sees its parent's final absolute
	std::sort(m_drape.begin(), m_drape.end(), [](const std::pair<int32, Quat>& a, const std::pair<int32, Quat>& b) { return a.first < b.first; });
	if (!m_drape.empty() || bad)
		CryLogAlways("[CryMMD] drape: %d joints from %s%s", int(m_drape.size()), m_cdf.c_str(), bad ? " (some entries name no joint)" : "");
}

void CMmdCharSim::RopeJoints(std::vector<int32>& out) const
{
	out.clear();
	if (!m_ropeLength)
		return;
	for (const CMmdRopeLength::SChain& c : m_ropeLength->Chains())
		out.insert(out.end(), c.subtree.begin(), c.subtree.end());
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
}

void CMmdCharSim::PushDrape(bool secondUpdate)
{
	PushEditModeGate();
	if (!DrapeOn())
		return;
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	if (!m_drapeQueue)
		CryCreateClassInstanceForInterface(cryiidof<IAnimationOperatorQueue>(), m_drapeQueue);
	if (!m_drapeQueue)
		return;
	// The layer -1 queue is emptied after every character update and the queue's ops after every main frame
	// (PoseModifier/OperatorQueue.cpp PushOp): push once per engine frame, before the update that frame starts.
	// A second update in the same frame (MMD Model, two updates per frame) needs the modifier again; its ops are still there.
	if (secondUpdate && m_drapePushFrame == gEnv->nMainFrameID)
	{
		pChar->GetISkeletonAnim()->PushPoseModifier(uint32(-1), m_drapeQueue, "CryMMD_Drape");
		return;
	}
	if (m_drapePushFrame == gEnv->nMainFrameID)
		return;
	m_drapePushFrame = gEnv->nMainFrameID;
	for (const auto& d : m_drape)
		m_drapeQueue->PushOrientation(uint32(d.first), IAnimationOperatorQueue::eOp_OverrideRelative, d.second);
	// the last op of a queue does not recompute its children's absolutes (OperatorQueue.cpp `if (!lastOperator)`): close with a
	// full absolute pose
	m_drapeQueue->PushComputeAbsolute();
	// runs after PhysicsSync and before the attachments' commands (SkeletonAnim_Commands.cpp:328-347): VCloth target / reset,
	// CA_PROX, rows and pendulum rest axes see the drape
	pChar->GetISkeletonAnim()->PushPoseModifier(uint32(-1), m_drapeQueue, "CryMMD_Drape");
}

void CMmdCharSim::ReleaseCharacterFlags()
{
	if (ICharacterInstance* pChar = Character())
	{
		pChar->FinishAnimationComputations();
		pChar->GetISkeletonPose()->SetForceSkeletonUpdate(0);
	}
}

void CMmdCharSim::Destroy()
{
	if (gEnv && gEnv->pEntitySystem)
		if (ICharacterInstance* pChar = Character())
		{
			pChar->FinishAnimationComputations();
			if (m_host)
				pChar->GetISkeletonPose()->DestroyCharacterPhysics();
		}
	if (m_host && gEnv && gEnv->pPhysicalWorld)
		gEnv->pPhysicalWorld->DestroyPhysicalEntity(m_host);
	m_host = nullptr;
	m_ropes.clear();
	if (m_ropeLength)
		m_ropeLength->SetChains({});
	m_shapes.clear();
	m_ropeInfo.clear();
	m_partIds.clear();
	m_auxPoints.clear();
	m_partPrev.clear();
	m_partCur.clear();
	m_auxCount = 0;
	m_extrasColliders = m_extrasRopes = m_extrasFailed = 0;
}

void CMmdCharSim::Physicalize(const Vec3& origin, const Quat& rot, bool withRopes)
{
	ICharacterInstance* pChar = Character();
	IEntity*            pEnt = gEnv->pEntitySystem->GetEntity(m_entityId);
	if (!pChar || !pEnt)
		return;
	pe_params_pos pp;
	pp.pos = origin;
	pp.q = rot;
	m_host = gEnv->pPhysicalWorld->CreatePhysicalEntity(PE_LIVING, &pp);
	pe_player_dynamics pd;
	pd.bActive = 0;
	m_host->SetParams(&pd);
	ISkeletonPose* pPose = pChar->GetISkeletonPose();
	pPose->DestroyCharacterPhysics();
	IPhysicalEntity* pCharPhys = pPose->CreateCharacterPhysics(m_host, 80.0f, -1, 70.0f, 0);
	m_auxCount = withRopes ? pPose->CreateAuxilaryPhysics(pCharPhys, pEnt->GetWorldTM(), 0) : 0;
	CryLogAlways("[CryMMD] phys: CreateCharacterPhysics -> %s, CreateAuxilaryPhysics -> %d%s", pCharPhys ? PeTypeName(pCharPhys->GetType()) : "NULL",
	             m_auxCount, withRopes ? "" : " (ropes off)");

	ApplyMmdExtras(pChar);
	for (int i = 0; IPhysicalEntity* pAux = pPose->GetCharacterPhysics(i); ++i)
	{
		if (pAux->GetType() != PE_ROPE)
			continue;
		bool any = false;
		pe_params_rope pr;
		if (!std::isnan(m_opt.ropeStiffness)) pr.stiffnessAnim = m_opt.ropeStiffness, any = true;
		if (!std::isnan(m_opt.ropeDamping))   pr.dampingAnim = m_opt.ropeDamping, any = true;
		if (any)
			pAux->SetParams(&pr);
		if (!std::isnan(m_opt.ropeGravity))
		{
			pe_simulation_params simp;
			simp.gravity = Vec3(0, 0, -m_opt.ropeGravity);
			pAux->SetParams(&simp);
			pe_params_flags pf;
			pf.flagsOR = pef_ignore_areas;
			pAux->SetParams(&pf);
		}
	}
	CollectPartsAndAux(pChar);
	BuildStabilizer(pChar);
	ApplySuspension();   // the new ropes of hidden parts
}

void CMmdCharSim::MoveHost(const Vec3& origin, const Quat& rot)
{
	if (!m_host)
		return;
	pe_params_pos pp;
	pp.pos = origin;
	pp.q = rot;
	m_host->SetParams(&pp);
}

//! The CryMMD parts of the .cdf that the engine does not read (Core/Physics.cpp PhysicsCdfFragment):
//!  - <MMDCollider Joint Bit>: the collider part gets geom_colltype bit Bit instead of bits 7..12;
//!  - rope CA_BONE MMD_CollideBits / MMD_SimDamping: the rope collides only with parts carrying one of
//!    those bits (MMD collision groups and masks), and its velocity damping (MMD body damping).
void CMmdCharSim::ApplyMmdExtras(ICharacterInstance* pChar)
{
	XmlNodeRef root = gEnv->pSystem->LoadXmlFromFile(m_cdf.c_str());
	XmlNodeRef list = root ? root->findChild("AttachmentList") : XmlNodeRef();
	if (!list)
		return;
	ISkeletonPose*          pPose = pChar->GetISkeletonPose();
	IPhysicalEntity*        pArt = pPose->GetCharacterPhysics();
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	for (int i = 0; i < list->getChildCount(); ++i)
	{
		XmlNodeRef n = list->getChild(i);
		if (!strcmp(n->getTag(), "MMDCollider") && pArt)
		{
			const int32 id = skel.GetJointIDByName(n->getAttr("Joint"));
			const uint32 bit = strtoul(n->getAttr("Bit"), nullptr, 0);
			if (id < 0)
				continue;
			pe_params_part pp;
			pp.partid = id;
			pp.flagsAND = ~0x1F80u;
			pp.flagsOR = bit;
			const bool ok = pArt->SetParams(&pp) != 0;
			++m_extrasColliders;
			if (!ok)
				++m_extrasFailed;
		}
		else if (!strcmp(n->getTag(), "Attachment") && n->haveAttr("MMD_CollideBits"))
		{
			IPhysicalEntity* pRope = pPose->GetCharacterPhysics(n->getAttr("BoneName"));
			if (!pRope || pRope == pArt)
			{
				// ropes off (withRopes false): there is no rope to apply the extras to
				if (m_auxCount > 0)
				{
					++m_extrasFailed;
					CryLogAlways("[CryMMD] phys: no rope for %s", n->getAttr("BoneName"));
				}
				continue;
			}
			m_ropeInfo[pRope] = std::make_pair(std::string(n->getAttr("BoneName")), std::string(n->getAttr("MMD_Limits")));
			pe_params_rope pr;
			pRope->GetParams(&pr);
			pe_params_flags pf;
			pRope->GetParams(&pf);
			if (pf.flags & rope_collides_with_attachment)
			{
				pe_params_rope pr2;
				pr2.flagsCollider = int(strtoul(n->getAttr("MMD_CollideBits"), nullptr, 0));
				pRope->SetParams(&pr2);
			}
			float damping = 0.0f;
			if (n->getAttr("MMD_SimDamping", damping))
			{
				pe_simulation_params simp;
				simp.damping = damping;
				pRope->SetParams(&simp);
			}
			++m_extrasRopes;
		}
	}
	CryLogAlways("[CryMMD] phys: MMD extras: %d colliders, %d ropes, %d failed", m_extrasColliders, m_extrasRopes, m_extrasFailed);
}

void CMmdCharSim::CollectPartsAndAux(ICharacterInstance* pChar)
{
	ISkeletonPose*   pPose = pChar->GetISkeletonPose();
	IPhysicalEntity* pArt = pPose->GetCharacterPhysics();
	m_partIds.clear();
	m_auxPoints.clear();
	if (pArt)
	{
		pe_status_nparts snp;
		const int n = pArt->GetStatus(&snp);
		for (int i = 0; i < n; ++i)
		{
			pe_params_part pp;
			pp.ipart = i;
			if (pArt->GetParams(&pp))
				m_partIds.push_back(pp.partid);
		}
	}
	for (int i = 0; IPhysicalEntity* pAux = pPose->GetCharacterPhysics(i); ++i)
	{
		int nPoints = 0;
		if (pAux->GetType() == PE_ROPE)
		{
			pe_params_rope pr;
			pAux->GetParams(&pr);
			nPoints = pr.nSegments + 1;
		}
		else if (pAux->GetType() == PE_SOFT)
		{
			pe_status_softvtx ssv;
			if (pAux->GetStatus(&ssv))
				nPoints = ssv.nVtx;
		}
		m_auxPoints.push_back(nPoints);
	}
}

void CMmdCharSim::DescribePhysics(CJsonWriter& w, const Vec3& origin) const
{
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	ISkeletonPose*          pPose = pChar->GetISkeletonPose();
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	w.BeginObject();
	IPhysicalEntity* pArt = pPose->GetCharacterPhysics();
	w.String("characterPhysics", pArt ? PeTypeName(pArt->GetType()) : "none");
	w.BeginArray("parts");
	if (pArt)
	{
		pe_status_nparts snp;
		const int n = pArt->GetStatus(&snp);
		for (int i = 0; i < n; ++i)
		{
			pe_params_part pp;
			pp.ipart = i;
			if (!pArt->GetParams(&pp))
				continue;
			w.BeginObject();
			w.Int("partid", pp.partid);
			w.String("joint", uint32(pp.partid) < skel.GetJointCount() ? skel.GetJointNameByID(pp.partid) : "");
			w.Float("scale", pp.scale);
			IGeometry* pGeom = pp.pPhysGeom ? pp.pPhysGeom->pGeom : nullptr;
			const int type = pGeom ? pGeom->GetType() : -1;
			w.String("geom", GeomTypeName(type));
			w.Int("flags", int(pp.flagsOR));
			w.Int("flagsCollider", int(pp.flagsColliderOR));
			if (pGeom)
			{
				if (type == GEOM_CAPSULE)
				{
					primitives::capsule c;
					pGeom->GetPrimitive(0, &c);
					w.Vec3("center", c.center); w.Vec3("axis", c.axis); w.Float("hh", c.hh); w.Float("r", c.r);
				}
				else if (type == GEOM_SPHERE)
				{
					primitives::sphere s;
					pGeom->GetPrimitive(0, &s);
					w.Vec3("center", s.center); w.Float("r", s.r);
				}
				else if (type == GEOM_BOX)
				{
					primitives::box b;
					pGeom->GetPrimitive(0, &b);
					w.Vec3("center", b.center); w.Vec3("size", b.size);
					w.Vec3("axisX", b.Basis.GetRow(0)); w.Vec3("axisY", b.Basis.GetRow(1)); w.Vec3("axisZ", b.Basis.GetRow(2));
					w.Int("oriented", b.bOriented);
				}
				else if (type == GEOM_CYLINDER)
				{
					primitives::cylinder c;
					pGeom->GetPrimitive(0, &c);
					w.Vec3("center", c.center); w.Vec3("axis", c.axis); w.Float("hh", c.hh); w.Float("r", c.r);
				}
				else
					w.Int("primitives", pGeom->GetPrimitiveCount());
			}
			w.EndObject();
		}
	}
	w.EndArray();
	w.BeginArray("aux");
	for (int i = 0; IPhysicalEntity* pAux = pPose->GetCharacterPhysics(i); ++i)
	{
		w.BeginObject();
		w.Int("index", i);
		w.String("type", PeTypeName(pAux->GetType()));
		pe_params_flags pf;
		pAux->GetParams(&pf);
		w.Int("flags", int(pf.flags));
		pe_simulation_params simp;
		if (pAux->GetParams(&simp))
		{
			w.Vec3("gravity", simp.gravity);
			w.Float("maxTimeStep", simp.maxTimeStep);
			w.Float("damping", simp.damping);
			w.Float("minEnergy", simp.minEnergy);
		}
		if (pAux->GetType() == PE_ROPE)
		{
			pe_params_rope pr;
			pAux->GetParams(&pr);
			w.Int("nSegments", pr.nSegments);
			w.Float("length", pr.length);
			w.Float("mass", pr.mass);
			w.Float("collDist", pr.collDist);
			w.Float("jointLimit", pr.jointLimit);
			w.Float("jointLimitDecay", pr.jointLimitDecay);
			w.Float("stiffnessAnim", pr.stiffnessAnim);
			w.Float("stiffnessDecayAnim", pr.stiffnessDecayAnim);
			w.Float("dampingAnim", pr.dampingAnim);
			w.Float("friction", pr.friction);
			w.Int("bTargetPoseActive", pr.bTargetPoseActive);
			w.Int("collTypes", pr.collTypes);
			w.Int("flagsCollider", pr.flagsCollider);
			w.Float("noCollDist", pr.noCollDist);
			w.Int("maxIters", pr.maxIters);
			w.Vec3("hingeAxis", pr.hingeAxis);
			w.Bool("tied0", pr.pEntTiedTo[0] != nullptr);
			w.Int("tiedPart0", pr.pEntTiedTo[0] ? pr.idPartTiedTo[0] : -1);
			w.String("tiedJoint0", pr.pEntTiedTo[0] && uint32(pr.idPartTiedTo[0]) < skel.GetJointCount() ? skel.GetJointNameByID(pr.idPartTiedTo[0]) : "");
			w.Bool("tied1", pr.pEntTiedTo[1] != nullptr);
		}
		else if (pAux->GetType() == PE_SOFT)
			w.Int("nVtx", i < int(m_auxPoints.size()) ? m_auxPoints[size_t(i)] : 0);
		// the rope's first point, to match it to a chain offline
		std::vector<Vec3> pts;
		ReadAux(pAux, i < int(m_auxPoints.size()) ? m_auxPoints[size_t(i)] : 0, pts);
		w.BeginArray("points0");
		for (const Vec3& p : pts)
			w.Vec3(nullptr, p - origin);
		w.EndArray();
		w.EndObject();
	}
	w.EndArray();
	w.EndObject();
}

void CMmdCharSim::ReadParts(std::vector<QuatT>& out) const
{
	out.assign(m_partIds.size(), QuatT(IDENTITY));
	ICharacterInstance* pChar = Character();
	IPhysicalEntity*    pArt = pChar ? pChar->GetISkeletonPose()->GetCharacterPhysics() : nullptr;
	if (!pArt)
		return;
	for (size_t i = 0; i < m_partIds.size(); ++i)
	{
		pe_status_pos sp;
		sp.partid = m_partIds[i];
		if (pArt->GetStatus(&sp))
			out[i] = QuatT(sp.q, sp.pos);
	}
}

std::vector<CMmdCharSim::SSegLimit> CMmdCharSim::ParseLimits(const std::string& s)
{
	std::vector<SSegLimit> out;
	for (const std::string& seg : SplitList(s.c_str(), ';'))
	{
		SSegLimit l;
		const std::vector<std::string> v = SplitList(seg.c_str(), ',');
		if (v.size() == 11)
		{
			float f[11];
			for (int k = 0; k < 11; ++k)
				f[k] = (float)atof(v[size_t(k)].c_str());
			l.valid = true;
			l.frame = Quat::CreateRotationY(f[1]) * Quat::CreateRotationX(f[0]) * Quat::CreateRotationZ(f[2]);
			l.mn = Vec3(f[3], f[4], f[5]);
			l.mx = Vec3(f[6], f[7], f[8]);
			l.twist = int(f[9]);
			l.aIsChild = f[10] != 0.0f;
		}
		out.push_back(l);
	}
	return out;
}

void CMmdCharSim::ReadAux(IPhysicalEntity* pAux, int n, std::vector<Vec3>& out)
{
	out.clear();
	if (n <= 0)
		return;
	if (pAux->GetType() == PE_ROPE)
	{
		out.resize(size_t(n));
		pe_status_rope sr;
		sr.pPoints = out.data();
		if (!pAux->GetStatus(&sr) || sr.nSegments + 1 != n)
			out.clear();
	}
	else if (pAux->GetType() == PE_SOFT)
	{
		// pe_status_softvtx returns the vertices in the soft entity's frame (q, pos)
		pe_status_softvtx ssv;
		if (pAux->GetStatus(&ssv))
			for (int i = 0; i < ssv.nVtx; ++i)
				out.push_back(ssv.q * ssv.pVtx[i] + ssv.pos);
	}
}

void CMmdCharSim::BuildStabilizer(ICharacterInstance* pChar)
{
	ISkeletonPose*          pPose = pChar->GetISkeletonPose();
	IPhysicalEntity*        pArt = pPose->GetCharacterPhysics();
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	m_shapes.clear();
	m_ropes.clear();
	if (pArt)
		for (size_t i = 0; i < m_partIds.size(); ++i)
		{
			pe_params_part pp;
			pp.partid = m_partIds[i];
			if (!pArt->GetParams(&pp) || !pp.pPhysGeom || !pp.pPhysGeom->pGeom)
				continue;
			SShape     s;
			IGeometry* g = pp.pPhysGeom->pGeom;
			s.partIndex = int(i);
			s.flags = pp.flagsOR;
			s.scale = pp.scale;
			s.type = g->GetType();
			if (s.type == GEOM_SPHERE)
			{
				primitives::sphere p;
				g->GetPrimitive(0, &p);
				s.center = p.center; s.r = p.r;
			}
			else if (s.type == GEOM_CAPSULE)
			{
				primitives::capsule p;
				g->GetPrimitive(0, &p);
				s.center = p.center; s.axis = p.axis.GetNormalizedSafe(Vec3(0, 0, 1)); s.hh = p.hh; s.r = p.r;
			}
			else if (s.type == GEOM_BOX)
			{
				primitives::box p;
				g->GetPrimitive(0, &p);
				s.center = p.center; s.size = p.size; s.basis = p.bOriented ? p.Basis : Matrix33(IDENTITY);
			}
			else
				continue;
			s.bound = s.type == GEOM_SPHERE ? s.r : s.type == GEOM_CAPSULE ? s.hh + s.r : s.size.GetLength();
			m_shapes.push_back(s);
		}
	ReadParts(m_partCur);
	m_partPrev = m_partCur;

	const uint32 nJoints = skel.GetJointCount();
	auto firstChild = [&](int32 id) {
		for (uint32 j = 0; j < nJoints; ++j)
			if (skel.GetJointParentIDByID(int32(j)) == id)
				return int32(j);
		return int32(-1);
	};
	for (int i = 0; IPhysicalEntity* pAux = pPose->GetCharacterPhysics(i); ++i)
	{
		if (pAux->GetType() != PE_ROPE)
			continue;
		const auto info = m_ropeInfo.find(pAux);
		if (info == m_ropeInfo.end())
			continue; // not an MMD rope (no CryMMD extras): left to the engine alone
		SRope r;
		r.pEnt = pAux;
		r.root = info->second.first;
		r.limitsAttr = info->second.second;
		pe_params_rope pr;
		pAux->GetParams(&pr);
		pe_params_flags pf;
		pAux->GetParams(&pf);
		pe_simulation_params simp;
		pAux->GetParams(&simp);
		r.nSeg = pr.nSegments;
		r.length = pr.length;
		r.margin = pr.collDist;
		r.maxTimeStep = simp.maxTimeStep > 0.0f ? simp.maxTimeStep : 0.02f;
		std::vector<int32> chain;
		for (int32 id = skel.GetJointIDByName(r.root.c_str()); id >= 0 && int(chain.size()) <= r.nSeg; id = firstChild(id))
			chain.push_back(id);
		if (int(chain.size()) != r.nSeg + 1 || r.nSeg <= 0)
		{
			CryLogAlways("[CryMMD] phys: post: rope %s: chain of %d joints for %d segments, skipped", r.root.c_str(), int(chain.size()), r.nSeg);
			continue;
		}
		for (int k = 0; k < r.nSeg; ++k)
		{
			const Vec3 a = skel.GetDefaultAbsJointByID(uint32(chain[size_t(k)])).t, b = skel.GetDefaultAbsJointByID(uint32(chain[size_t(k + 1)])).t;
			r.len.push_back((b - a).GetLength());
			r.bindDir.push_back((b - a).GetNormalizedSafe(Vec3(0, 0, -1)));
		}
		r.chain = chain;
		if (pr.pEntTiedTo[0])
			for (size_t p = 0; p < m_partIds.size(); ++p)
				if (m_partIds[p] == pr.idPartTiedTo[0])
				{
					r.tiedIndex = int(p);
					r.qTiedBindInv = !skel.GetDefaultAbsJointByID(uint32(pr.idPartTiedTo[0])).q;
				}
		if ((pf.flags & rope_collides_with_attachment) && pr.flagsCollider)
			for (size_t s = 0; s < m_shapes.size(); ++s)
				if (m_shapes[s].flags & uint32(pr.flagsCollider))
					r.shapes.push_back(int(s));
		r.lim = ParseLimits(r.limitsAttr);
		r.pts.resize(size_t(r.nSeg + 1));
		r.vel.resize(size_t(r.nSeg + 1));
		if (r.tiedIndex >= 0)
		{
			pe_status_rope sr0;
			sr0.pPoints = r.pts.data();
			if (pAux->GetStatus(&sr0) && sr0.nSegments == r.nSeg)
			{
				const QuatT& tp = m_partCur[size_t(r.tiedIndex)];
				r.tieLocal = tp.GetInverted() * r.pts[0];
				r.hasTie = true;
			}
		}
		int nLim = 0;
		for (const SSegLimit& l : r.lim)
			nLim += l.valid;
		CryLogAlways("[CryMMD] phys: post: rope %s: %d segments, tied part %d, %d colliders, %d limits, margin %.4f",
			r.root.c_str(), r.nSeg, r.tiedIndex >= 0 ? m_partIds[size_t(r.tiedIndex)] : -1, int(r.shapes.size()), nLim, r.margin);
		m_ropes.push_back(std::move(r));
	}

	// the rope length keeper's chains (every MMD rope above), each with the joints below its root, parents first
	std::vector<std::vector<int32>> children(nJoints);
	for (uint32 j = 0; j < nJoints; ++j)
	{
		const int32 p = skel.GetJointParentIDByID(int32(j));
		if (p >= 0 && uint32(p) < nJoints)
			children[size_t(p)].push_back(int32(j));
	}
	std::vector<CMmdRopeLength::SChain> chains;
	for (const SRope& r : m_ropes)
	{
		CMmdRopeLength::SChain c;
		c.joints = r.chain;
		c.rest.resize(r.chain.size(), 0.0f);
		for (size_t k = 1; k < r.chain.size(); ++k)
			c.rest[k] = skel.GetDefaultRelJointByID(r.chain[k]).t.GetLength();   // parent is chain[k - 1] (firstChild)
		c.rootRel = skel.GetDefaultRelJointByID(r.chain[0]).t;
		c.subtree.push_back(r.chain[0]);
		for (size_t q = 0; q < c.subtree.size(); ++q)
			for (const int32 ch : children[size_t(c.subtree[q])])
				c.subtree.push_back(ch);
		chains.push_back(std::move(c));
	}
	if (!m_ropeLength)
		m_ropeLength = CMmdRopeLength::CreateClassInstance();
	if (m_ropeLength)
		m_ropeLength->SetChains(std::move(chains));
}

Vec3 CMmdCharSim::ClampLimit(const SSegLimit& L, const Quat& dA, const Vec3& p, const Vec3& c, bool& clamped) const
{
	// MMD's joint limits: angles = EulerXYZ(frameA^-1 * frameB), same Euler convention as Bullet's matrixToEulerXYZ
	// (not Bullet code), with both frames attached at bind; for a rope segment B = swing * A, so the angles are those
	// of the swing expressed in the current joint frame.
	const Quat fr = CeToMmd(dA) * L.frame;
	Quat rel = !fr * CeToMmd(Quat::CreateRotationV0V1(p, c)) * fr;
	if (L.aIsChild)
		rel = !rel;
	const Vec3 e = EulerXYZ(rel);
	// MMD hands Bullet z-mirrored numbers: there the x and y angles have the opposite sign, z the same.
	const float sgn[3] = { -1.0f, -1.0f, 1.0f };
	Vec3        e2 = e;
	bool        any = false;
	for (int k = 0; k < 3; ++k)
	{
		if (k == L.twist)
			continue;
		const float lo = sgn[k] > 0 ? L.mn[k] : -L.mx[k];
		const float hi = sgn[k] > 0 ? L.mx[k] : -L.mn[k];
		const float v = clamp_tpl(e[k], lo, hi);
		if (v != e[k])
			e2[k] = v, any = true;
	}
	if (!any)
		return c;
	clamped = true;
	Quat rel2 = FromEulerXYZ(e2);
	if (L.aIsChild)
		rel2 = !rel2;
	return (MmdToCe(fr * rel2 * !fr) * p).GetNormalizedSafe(c);
}

//! Rotates the segment a + c * L about a until it is outside the colliders (the engine's line unprojection,
//! CheckCollisions). Both directions about c x (outward normal at the deepest point) are tried and the smaller
//! rotation wins; at most kMaxRot per substep - a collider that cannot be cleared within it (two colliders
//! squeezing the segment, a collider swept over it) gets the rotation within the range that leaves the most
//! room, and the rest is left to the engine's own collision.
Vec3 CMmdCharSim::ResolveCollisions(SRope& r, const Vec3& a, Vec3 c, float L, float f, bool& hard)
{
	const float kMaxRot = DEG2RAD(45.0f);
	const float kStep = DEG2RAD(3.0f);
	for (int pass = 0; pass < 3; ++pass)
	{
		bool moved = false;
		for (int si : r.shapes)
		{
			const SShape& s = m_shapes[size_t(si)];
			const QuatT   pose = LerpPose(m_partPrev[size_t(s.partIndex)], m_partCur[size_t(s.partIndex)], f);
			const Vec3    centerW = pose * (s.center * s.scale);
			if ((centerW - (a + c * (0.5f * L))).GetLength() > 0.5f * L + s.bound * s.scale + r.margin)
				continue; // cannot touch
			const float da = ShapeDistance(s, pose, a);
			// A segment that starts inside (its parent vertex was pushed in, or the collider lies over the
			// pinned root) cannot leave entirely; if the start is not deep, at least its end is rotated out so
			// the rest of the rope continues outside.
			const bool endOnly = da < 0.0f;
			if (endOnly)
			{
				++m_postStartInside;
				++r.startInside;
				if (da < -0.5f * L)
					continue;
			}
			const float need = endOnly ? r.margin : min(r.margin, da);
			auto segDist = [&](const Vec3& dir, Vec3* pDeep) {
				if (!endOnly)
					return SegmentDistance(s, pose, a, dir, L, pDeep);
				const Vec3 e = a + dir * L;
				if (pDeep)
					*pDeep = e;
				return ShapeDistance(s, pose, e);
			};
			Vec3        deep(ZERO);
			const float d0 = segDist(c, &deep);
			if (d0 >= need)
				continue;
			Vec3 axis = c ^ ShapeGradient(s, pose, deep);
			if (axis.len2() < 1e-10f)
				axis = c.GetOrthogonal();
			axis.Normalize();
			float best = 0.0f, bestD = d0, cleared = 0.0f;
			for (float th = kStep; th <= kMaxRot + 1e-4f && cleared == 0.0f; th += kStep)
				for (float sg = 1.0f; sg >= -1.0f; sg -= 2.0f)
				{
					const float dd = segDist(Quat::CreateRotationAA(sg * th, axis) * c, nullptr);
					if (dd >= need)
					{
						cleared = sg * th;
						break;
					}
					if (dd > bestD)
						bestD = dd, best = sg * th;
				}
			float th = cleared;
			if (cleared != 0.0f)
			{
				// refine between the last uncleared and the clearing angle
				float lo = (fabs_tpl(cleared) - kStep) * (cleared > 0.0f ? 1.0f : -1.0f), hi = cleared;
				for (int it = 0; it < 10; ++it)
				{
					const float mid = 0.5f * (lo + hi);
					if (segDist(Quat::CreateRotationAA(mid, axis) * c, nullptr) >= need)
						hi = mid;
					else
						lo = mid;
				}
				th = hi;
			}
			else
			{
				++m_postUnresolved;
				if (bestD < d0 + 0.0005f)
					continue;
				th = best;
			}
			c = (Quat::CreateRotationAA(th, axis) * c).GetNormalizedSafe(c);
			moved = hard = true;
			++m_postCollisions;
			++r.collisions;
		}
		if (!moved)
			break;
	}
	return c;
}

void CMmdCharSim::ResetRopes()
{
	ReadParts(m_partCur);
	m_partPrev = m_partCur;
	m_ropesStuck = false;
	for (SRope& r : m_ropes)
		ResetRope(r, m_partCur);
	CryLogAlways("[CryMMD] phys: seek reset: %d ropes back to their bind shape", int(m_ropes.size()));
}

void CMmdCharSim::ResetRope(SRope& r, const std::vector<QuatT>& parts)
{
	r.watchMark = -1;
	if (!r.hasTie || size_t(r.tiedIndex) >= parts.size())
		return;
	const QuatT& tp = parts[size_t(r.tiedIndex)];
	const Quat   dA = tp.q * r.qTiedBindInv;
	r.pts[0] = tp * r.tieLocal;
	for (int k = 0; k < r.nSeg; ++k)
		r.pts[size_t(k + 1)] = r.pts[size_t(k)] + (dA * r.bindDir[size_t(k)]).GetNormalizedSafe(Vec3(0, 0, -1)) * r.len[size_t(k)];
	for (Vec3& v : r.vel)
		v.zero();
	WriteRopeState(r);
	pe_action_reset ar;
	r.pEnt->Action(&ar);
	WriteRopeState(r);
}

void CMmdCharSim::PostStabilize(SRope& r, float f)
{
	const int      n = r.nSeg;
	pe_status_rope sr;
	sr.pPoints = r.pts.data();
	sr.pVelocities = r.vel.data();
	if (!r.pEnt->GetStatus(&sr) || sr.nSegments != n)
		return;
	Quat dA = r.qTiedBindInv;
	if (r.tiedIndex >= 0)
		dA = LerpPose(m_partPrev[size_t(r.tiedIndex)], m_partCur[size_t(r.tiedIndex)], f).q * r.qTiedBindInv;
	bool changed = false;
	for (int k = 0; k < n; ++k)
	{
		const Vec3  a = r.pts[size_t(k)];
		const Vec3  p = (dA * r.bindDir[size_t(k)]).GetNormalizedSafe(Vec3(0, 0, -1));
		const Vec3  d = r.pts[size_t(k + 1)] - a;
		const float dl = d.GetLength();
		const Vec3  c0 = dl > 1e-6f ? d / dl : p;
		Vec3        c = c0;
		bool        hard = false;
		if (m_opt.limits && size_t(k) < r.lim.size() && r.lim[size_t(k)].valid)
		{
			c = ClampLimit(r.lim[size_t(k)], dA, p, c, hard);
			m_postLimitClamps += hard;
			r.clamps += hard;
		}
		// The collision has the last word: where a collider pushes a segment past its limit (a raised shoulder
		// under the hair, the chest under the nearly-hinged stethoscope) MMD's soft Bullet limit gives way
		// too; the other order pressed the ropes into the body.
		c = ResolveCollisions(r, a, c, r.len[size_t(k)], f, hard);
		const Vec3 np = a + c * r.len[size_t(k)];
		if (hard)
		{
			const Vec3  corr = np - (a + c0 * r.len[size_t(k)]);
			const float cl = corr.GetLength();
			if (cl > 1e-6f)
			{
				const Vec3  nrm = corr / cl;
				const float vn = (r.vel[size_t(k + 1)] - r.vel[size_t(k)]) * nrm;
				if (vn < 0.0f)
					r.vel[size_t(k + 1)] -= nrm * vn;
			}
		}
		const float moved = (np - r.pts[size_t(k + 1)]).GetLength();
		if (moved > 1e-7f)
		{
			changed = true;
			m_postMaxMove = max(m_postMaxMove, moved);
			if (moved > r.maxMove)
				r.maxMove = moved, r.maxMoveFrame = m_statFrame;
			m_postMoves += moved > 1e-3f;
		}
		r.pts[size_t(k + 1)] = np;
		dA = Quat::CreateRotationV0V1(p, c) * dA;
	}
	if (changed)
		WriteRopeState(r);
}

//! Points and velocities of r into its rope entity. nSegments must come with them: while the physics thread steps the world
//! (game mode, sys_physics_enable_MT), SetParams is queued and the queue copies (nSegments + 1) points - with nSegments unused
//! (1 << 31) just one, and the rope later reads the rest of its points from whatever follows in the queue (points at
//! 1e25 / near the world origin, a strand out of the frame; a garbage start state that leaves a belt sticking up).
//! The engine's own callers always pass both (RopeRenderNode.cpp, StatObjPhys.cpp). length is passed too: with nSegments and
//! pPoints but no length, SetParams recomputes the length from the points.
void CMmdCharSim::WriteRopeState(SRope& r)
{
	pe_params_rope pr;
	pr.nSegments = r.nSeg;
	pr.length = r.length;
	pr.pPoints = strided_pointer<Vec3>(r.pts.data());
	pr.pVelocities = strided_pointer<Vec3>(r.vel.data());
	r.pEnt->SetParams(&pr);
}

void CMmdCharSim::LogStepOrder(int frame) const
{
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	ISkeletonPose*     pPose = pChar->GetISkeletonPose();
	IPhysicalEntity*   pArt = pPose->GetCharacterPhysics();
	std::string        order;
	IPhysicalEntityIt* it = gEnv->pPhysicalWorld->GetEntitiesIterator();
	for (it->MoveFirst(); !it->IsEnd(); it->Next())
	{
		IPhysicalEntity* e = it->This();
		char             b[32] = "";
		if (e == m_host)
			cry_strcpy(b, "host");
		else if (e == pArt)
			cry_strcpy(b, "art");
		else
			for (int i = 0; IPhysicalEntity* pAux = pPose->GetCharacterPhysics(i); ++i)
				if (pAux == e)
					cry_sprintf(b, "r%d", i);
		if (*b)
			order += std::string(order.empty() ? "" : " ") + b + "(" + std::to_string(gEnv->pPhysicalWorld->GetPhysicalEntityId(e)) + ")";
	}
	it->Release();
	CryLogAlways("[CryMMD] phys: steporder frame %d: %s", frame, order.c_str());
}

void CMmdCharSim::Step(float dt)
{
	ICharacterInstance* pChar = Character();
	if (!pChar || !m_host)
		return;
	pChar->FinishAnimationComputations();
	ISkeletonPose* pPose = pChar->GetISkeletonPose();
	PhysicsVars*   pVars = gEnv->pPhysicalWorld->GetPhysVars();
	const int      outOfBounds = pVars->iOutOfBounds;
	pVars->iOutOfBounds = 3;
	if (m_opt.orderedStep)
		StepOrdered(pChar, dt);
	else
	{
		std::vector<IPhysicalEntity*> ents;
		ents.push_back(m_host);
		if (IPhysicalEntity* p = pPose->GetCharacterPhysics())
			ents.push_back(p);
		for (int i = 0; IPhysicalEntity* p = pPose->GetCharacterPhysics(i); ++i)
			if ((!m_ropesStuck || std::none_of(m_ropes.begin(), m_ropes.end(), [p](const SRope& r) { return r.pEnt == p; })) &&
			    std::none_of(m_ropes.begin(), m_ropes.end(), [p](const SRope& r) { return r.pEnt == p && r.suspended; }))
				ents.push_back(p);
		pe_params_flags pf;
		pf.flagsOR = pef_update;
		for (IPhysicalEntity* p : ents)
			p->SetParams(&pf);
		const int   n = std::max(1, m_opt.worldSubsteps);
		const float sdt = dt / float(n);
		for (int s = 0; s < n; ++s)
			gEnv->pPhysicalWorld->TimeStep(sdt, ent_independent | ent_living | ent_flagged_only);
		pe_params_flags pf2;
		pf2.flagsAND = ~pef_update;
		for (IPhysicalEntity* p : ents)
			p->SetParams(&pf2);
		if (m_opt.post && !m_ropesStuck)
		{
			// world stepping: one post pass at the end of the frame
			m_partPrev = m_partCur;
			ReadParts(m_partCur);
			for (SRope& r : m_ropes)
				if (!r.suspended)
					PostStabilize(r, 1.0f);
		}
	}
	pVars->iOutOfBounds = outOfBounds;
}

//! Fixed order: host, articulated body (one step per frame: CArticulatedEntity::UpdateHistory records the
//! parts' previous and new pose, which the ropes interpolate with GetLocTransformLerped), then each rope
//! in its own substeps - what IPhysicalWorld::TimeStep does for an independent entity
//! (ProcessNextIndependentEntity: StartStep, then Step(GetMaxTimeStep) until done), minus the dependence on
//! the world's entity-list order.
void CMmdCharSim::StepOrdered(ICharacterInstance* pChar, float dt)
{
	ISkeletonPose*   pPose = pChar->GetISkeletonPose();
	IPhysicalEntity* pArt = pPose->GetCharacterPhysics();
	for (IPhysicalEntity* p : { m_host, pArt })
		if (p)
		{
			p->StartStep(dt);
			p->DoStep(dt);
		}
	m_partPrev = m_partCur;
	ReadParts(m_partCur);
	for (int i = 0; IPhysicalEntity* pAux = pPose->GetCharacterPhysics(i); ++i)
	{
		SRope* pRope = nullptr;
		for (SRope& r : m_ropes)
			if (r.pEnt == pAux)
				pRope = &r;
		if (pRope && (m_ropesStuck || pRope->suspended))
			continue;   // a rope stopped with a hidden part
		pe_simulation_params simp;
		pAux->GetParams(&simp);
		const float maxStep = simp.maxTimeStep > 0.0f ? simp.maxTimeStep : 0.02f;
		const int   n = m_opt.ropeSubsteps > 0 ? m_opt.ropeSubsteps : std::max(1, int(std::ceil(dt / maxStep - 1e-3f)));
		pAux->StartStep(dt);
		for (int s = 0; s < n; ++s)
		{
			pAux->DoStep(dt / float(n));
			if (m_opt.post && pRope)
				PostStabilize(*pRope, float(s + 1) / float(n));
		}
		m_ropeSubstepsTotal += n;
	}
}

void CMmdCharSim::CollectAttachments(ICharacterInstance* pChar)
{
	m_pendulums.clear();
	m_pendulumIsJiggle.clear();
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (int i = 0; i < pMan->GetAttachmentCount(); ++i)
	{
		IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
		if (!pAtt || pAtt->GetType() != CA_BONE)
			continue;
		const int t = pAtt->GetSimulationParams().m_nClampType;
		// springs (jiggle, SA_*) step the same way (UpdateSpringSimulation, g_AverageFrameTime) and reset the same way
		if (t == SimulationParams::PENDULUM_CONE || t == SimulationParams::PENDULUM_HINGE_PLANE || t == SimulationParams::PENDULUM_HALF_CONE ||
		    t == SimulationParams::SPRING_ELLIPSOID)
		{
			m_pendulums.push_back(pAtt->GetName());
			m_pendulumIsJiggle.push_back(strncmp(pAtt->GetName(), "mmdjig_", 7) == 0);
		}
	}
	// sheets: CA_PROW rows (step with the character update like the pendulums) and CA_VCLOTH (render-driven)
	m_rows.clear();
	m_cloths.clear();
	for (int i = 0; i < pMan->GetAttachmentCount(); ++i)
		if (IAttachment* pAtt = pMan->GetInterfaceByIndex(i))
		{
			if (pAtt->GetType() == CA_PROW)
				m_rows.push_back(pAtt->GetName());
			else if (pAtt->GetType() == CA_VCLOTH)
				m_cloths.push_back(pAtt->GetName());
		}
	if (!m_pendulums.empty() || !m_rows.empty() || !m_cloths.empty())
		CryLogAlways("[CryMMD] phys: %d pendulum, %d row, %d vcloth attachments", int(m_pendulums.size()), int(m_rows.size()), int(m_cloths.size()));
	// what the engine actually loaded (to tell runs of different CDFs / parameter files apart)
	{
		std::vector<char> bytes;
		if (FILE* f = gEnv->pCryPak->FOpen(m_cdf.c_str(), "rb"))
		{
			const size_t n = gEnv->pCryPak->FGetSize(f);
			bytes.resize(n);
			gEnv->pCryPak->FReadRaw(bytes.data(), 1, n, f);
			gEnv->pCryPak->FClose(f);
		}
		m_cdfCrc = CCrc32::Compute(static_cast<const void*>(bytes.data()), uint32(bytes.size()));
		CryLogAlways("[CryMMD] phys: cdf %s crc32 %08x (%d bytes)", m_cdf.c_str(), m_cdfCrc, int(bytes.size()));
	}
	for (const std::string& n : m_rows)
		if (IAttachment* pAtt = pMan->GetInterfaceByName(n.c_str()))
		{
			const RowSimulationParams& rp = pAtt->GetRowParams();
			CryLogAlways("[CryMMD] phys: row %s clamp %d cone %.3g coneRot %.3g,%.3g,%.3g spring %.4g damping %.4g gravity %.4g fps %d relax %u stretch %.3g capsule %.4g,%.4g proj %d proxies %d",
			             n.c_str(), int(rp.m_nClampMode), rp.m_fConeAngle, rp.m_vConeRotation.x, rp.m_vConeRotation.y, rp.m_vConeRotation.z,
			             rp.m_fJointSpring, rp.m_fDamping, rp.m_fGravity, int(rp.m_nSimFPS), rp.m_relaxationLoops, rp.m_fStretch,
			             rp.m_vCapsule.x, rp.m_vCapsule.y, rp.m_nProjectionType, int(rp.m_arrProxyNames.size()));
		}
}

void CMmdCharSim::SetSimulatorsActive(bool on, uint32 groups)
{
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	// rowfps:N: the rows' step rate set at runtime (RowSimulationParams::m_nSimFPS, read every update,
	// AttachmentPRow.cpp:260): at or above the frame rate a row steps on every update with the frame time, independent of
	// the fraction left in its accumulator by the load frames
	if (m_opt.rowFps > 0)
		for (const std::string& n : m_rows)
			if (IAttachment* pAtt = pMan->GetInterfaceByName(n.c_str()))
				pAtt->GetRowParams().m_nSimFPS = uint8(std::min(255, std::max(10, m_opt.rowFps)));
	for (size_t i = 0; i < m_pendulums.size(); ++i)
		if (IAttachment* pAtt = pMan->GetInterfaceByName(m_pendulums[i].c_str()))
		{
			const uint32 g = m_pendulumIsJiggle[i] ? eMmdGroup_Jiggle : eMmdGroup_Hair;
			pAtt->GetSimulationParams().m_useSimulation = on && (groups & g) != 0 && !Suspended(m_pendulums[i].c_str());
			pAtt->PostUpdateSimulationParams(false, pChar->GetIDefaultSkeleton().GetJointNameByID(int32(pAtt->GetJointID())));
		}
	// rows: m_useSimulation false puts the bobs on the rest axis every update (AttachmentPRow.cpp:246-255)
	for (const std::string& n : m_rows)
		if (IAttachment* pAtt = pMan->GetInterfaceByName(n.c_str()))
			pAtt->GetRowParams().m_useSimulation = on && (groups & eMmdGroup_Sheets) != 0 && !Suspended(n.c_str());
	// VCloth: the caller turns this into ca_VClothMode (inactive = forced skinning, 2)
	m_clothActive = on;
	m_activeOn = on;
	m_activeGroups = groups;
}

void CMmdCharSim::Sample(int frame, const std::vector<int32>& jointIds, const Vec3& origin, SMmdSample& s)
{
	ICharacterInstance* pChar = Character();
	s = SMmdSample();
	s.frame = frame;
	if (!pChar)
		return;
	pChar->FinishAnimationComputations();
	const ISkeletonPose* pPose = pChar->GetISkeletonPose();
	if (jointIds.empty())
		for (uint32 i = 0, n = pChar->GetIDefaultSkeleton().GetJointCount(); i < n; ++i)
			s.joints.push_back(pPose->GetAbsJointByID(int32(i)));
	else
		for (int32 id : jointIds)
			s.joints.push_back(pPose->GetAbsJointByID(id));
	ISkeletonPose* pPoseW = pChar->GetISkeletonPose();
	for (int i = 0; IPhysicalEntity* pAux = pPoseW->GetCharacterPhysics(i); ++i)
	{
		std::vector<Vec3> pts;
		ReadAux(pAux, i < int(m_auxPoints.size()) ? m_auxPoints[size_t(i)] : 0, pts);
		for (Vec3& p : pts)
			p -= origin;
		s.aux.push_back(std::move(pts));
	}
	if (IPhysicalEntity* pArt = pPoseW->GetCharacterPhysics())
		for (int partid : m_partIds)
		{
			pe_status_pos sp;
			sp.partid = partid;
			QuatT q(IDENTITY);
			if (pArt->GetStatus(&sp))
				q = QuatT(sp.q, sp.pos - origin);
			s.parts.push_back(q);
		}
}

std::string CMmdCharSim::OddRope(const Matrix34& slotTM)
{
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return "";
	const ISkeletonPose& pose = *pChar->GetISkeletonPose();
	const float          sideZ = -cos_tpl(DEG2RAD(70.0f));
	std::string          odd;
	for (SRope& r : m_ropes)
	{
		if (r.suspended)
			continue;   // stopped with a hidden part, not drawn
		// what held the rope since the last call - an MMD limit or a collider of the post-stabiliser, or a CryPhysics contact
		const int64 held = r.clamps + r.collisions + r.startInside;
		const bool  marked = r.watchMark >= 0;
		const bool  heldSince = marked && held != r.watchMark;
		r.watchMark = held;
		if (!odd.empty())
			continue;
		std::vector<Vec3> phys(size_t(r.nSeg + 1)), vel(size_t(r.nSeg + 1));
		pe_status_rope    sr;
		sr.pPoints = phys.data();
		sr.pVelocities = vel.data();
		if (!r.pEnt->GetStatus(&sr) || sr.nSegments != r.nSeg || r.chain.size() != phys.size())
			continue;
		// a rope still moving (a dance just paused: the drawn bones lag the physics by an update) or the first look after a reset /
		// playback is not judged; the watchdog is about a settled rope
		float speed = 0.0f;
		for (const Vec3& v : vel)
			speed = max(speed, v.GetLength());
		if (!marked || speed >= 0.1f)
			continue;
		float off = 0.0f;
		for (size_t k = 0; k < phys.size(); ++k)
			off = max(off, (slotTM * pose.GetAbsJointByID(r.chain[k]).t - phys[k]).GetLength());
		if (off > 0.05f)
		{
			odd = r.root + " (drawn bones off the rope)";
			continue;
		}
		const int half = max(1, r.nSeg / 2);
		int       side = 0, restSide = 0;
		// the bind shape turned with the part the rope is tied to: a pose that lays the rope's rest shape sideways (a paused dance
		// frame; ropes have angular stiffness toward it) is not odd
		// (the part id is the joint id; read from the pose, so it also holds where the world steps the ropes and m_partCur is not kept)
		const Quat dA = r.tiedIndex >= 0 && size_t(r.tiedIndex) < m_partIds.size()
		                ? Quat(slotTM) * pose.GetAbsJointByID(m_partIds[size_t(r.tiedIndex)]).q * r.qTiedBindInv : Quat(slotTM);
		for (int k = 0; k < half; ++k)
		{
			side += (phys[size_t(k + 1)] - phys[size_t(k)]).GetNormalizedSafe(Vec3(0, 0, -1)).z > sideZ;
			restSide += size_t(k) < r.bindDir.size() && (dA * r.bindDir[size_t(k)]).GetNormalizedSafe(Vec3(0, 0, -1)).z > sideZ;
		}
		// stuck sideways: at rest, nothing held it since the last look, and its rest shape in this pose hangs
		if (side == half && !heldSince && sr.nCollStat + sr.nCollDyn == 0 && restSide < half)
			odd = r.root + " (upper half sideways)";
	}
	return odd;
}

void CMmdCharSim::StickRopesSideways(const Matrix34& slotTM)
{
	for (SRope& r : m_ropes)
	{
		pe_status_rope sr;
		sr.pPoints = r.pts.data();
		if (!r.pEnt->GetStatus(&sr) || sr.nSegments != r.nSeg)
			continue;
		// outward from the entity's vertical axis through the root, horizontal
		Vec3 out = r.pts[0] - slotTM.GetTranslation();
		out.z = 0.0f;
		out = out.GetLengthSquared() > 1e-6f ? out.GetNormalized() : slotTM.GetColumn0().GetNormalizedSafe(Vec3(1, 0, 0));
		for (int k = 0; k < r.nSeg; ++k)
			r.pts[size_t(k + 1)] = r.pts[size_t(k)] + out * (size_t(k) < r.len.size() ? r.len[size_t(k)] : 0.02f);
		for (Vec3& v : r.vel)
			v.zero();
		WriteRopeState(r);
		pe_action_awake aa;
		aa.bAwake = 0;
		r.pEnt->Action(&aa);
		std::vector<Vec3> back(r.pts.size());
		pe_status_rope    sb;
		sb.pPoints = back.data();
		if (r.pEnt->GetStatus(&sb) && back.size() > 1)
			CryLogAlways("[CryMMD] ropes: %s laid out, first segment %.0f deg from straight down", r.root.c_str(),
			             RAD2DEG(acos_tpl(clamp_tpl(-(back[1] - back[0]).GetNormalizedSafe(Vec3(0, 0, -1)).z, -1.0f, 1.0f))));
	}
	m_ropesStuck = true;
	CryLogAlways("[CryMMD] ropes: %d laid out sideways and held (test aid; the next reset releases them)", int(m_ropes.size()));
}

void CMmdCharSim::LogRopes(const char* entity, const Matrix34& slotTM) const
{
	ICharacterInstance* pChar = Character();
	if (!pChar)
		return;
	const ISkeletonPose& pose = *pChar->GetISkeletonPose();
	auto angles = [](const std::vector<Vec3>& p) {
		std::string s;
		for (size_t k = 0; k + 1 < p.size(); ++k)
		{
			const Vec3 d = (p[k + 1] - p[k]).GetNormalizedSafe(Vec3(0, 0, -1));
			char b[16];
			cry_sprintf(b, "%s%.0f", k ? "," : "", RAD2DEG(acos_tpl(clamp_tpl(-d.z, -1.0f, 1.0f))));
			s += b;
		}
		return s;
	};
	for (const SRope& r : m_ropes)
	{
		std::vector<Vec3> phys(size_t(r.nSeg + 1)), drawn;
		pe_status_rope sr;
		sr.pPoints = phys.data();
		if (!r.pEnt->GetStatus(&sr) || sr.nSegments != r.nSeg)
			phys.clear();
		for (const int32 j : r.chain)
			drawn.push_back(slotTM * pose.GetAbsJointByID(j).t);
		pe_status_awake sa;
		const int awake = r.pEnt->GetStatus(&sa);
		const Vec3 tp = phys.size() > 1 ? phys.back() - phys.front() : Vec3(ZERO);
		const Vec3 td = drawn.size() > 1 ? drawn.back() - drawn.front() : Vec3(ZERO);
		const Vec3 gap = phys.size() && drawn.size() ? drawn.front() - phys.front() : Vec3(ZERO);
		CryLogAlways("[CryMMD] ropes %s %s: awake %d phys [%s] tip %.3f,%.3f,%.3f | drawn [%s] tip %.3f,%.3f,%.3f root gap %.3f | clamps %lld collisions %lld startInside %lld",
		             entity, r.root.c_str(), awake, angles(phys).c_str(), tp.x, tp.y, tp.z, angles(drawn).c_str(), td.x, td.y, td.z, gap.GetLength(),
		             (long long)r.clamps, (long long)r.collisions, (long long)r.startInside);
	}
}

void CMmdCharSim::WritePerRopeStats(CJsonWriter& w) const
{
	w.BeginArray("postPerRope");
	for (const SRope& r : m_ropes)
	{
		w.BeginObject();
		w.String("root", r.root.c_str());
		w.Float("maxMove", r.maxMove);
		w.Int("maxMoveFrame", r.maxMoveFrame);
		w.Int("clamps", int(r.clamps));
		w.Int("collisions", int(r.collisions));
		w.Int("startInside", int(r.startInside));
		w.EndObject();
	}
	w.EndArray();
}

} // namespace CryMMD
