// CryMMD runtime plugin - drape preview of a model's VCloth parts (see MmdDrapePreview.h).
#include "StdAfx.h"
#include "MmdDrapePreview.h"

#include <CryAnimation/ICryAnimation.h>
#include <CryAnimation/IAnimationPoseModifier.h>
#include <CryExtension/CryCreateClassInstance.h>

#include <algorithm>
#include <cstdio>

namespace CryMMD
{

namespace
{

SMmdDrapeSettings Clamped(const SMmdDrapeSettings& s)
{
	SMmdDrapeSettings c;
	c.settleSeconds = clamp_tpl(s.settleSeconds, 1.0f, 60.0f);
	c.gravityScale = clamp_tpl(s.gravityScale, 0.0f, 5.0f);
	c.collarHold = clamp_tpl(s.collarHold, 0.0f, 1.0f);
	c.marginCm = clamp_tpl(s.marginCm, 0.0f, 5.0f);
	c.armsDownDeg = clamp_tpl(s.armsDownDeg, 0.0f, 80.0f);
	return c;
}

//! Friction (velocity loss per VCloth substep) the settle ends with: the residual swing dies out before the shape is taken.
constexpr float kEndFriction = 0.15f;
//! Share of the settle time with the damping ramp.
constexpr float kRampShare = 0.4f;

} // namespace

bool CMmdDrapePreview::Start(ICharacterInstance* pChar, const SMmdDrapeSettings& settings, std::string& message)
{
	Stop(pChar);
	if (!pChar)
	{
		message = "the model is not loaded";
		return false;
	}
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (int i = 0, n = pMan->GetAttachmentCount(); i < n; ++i)
	{
		IAttachment* pAtt = pMan->GetInterfaceByIndex(i);
		if (!pAtt || pAtt->GetType() != CA_VCLOTH || pAtt->IsAttachmentHidden())
			continue;
		SCloth c;
		c.name = pAtt->GetName();
		c.pAtt = pAtt;
		if (!pAtt->GetVClothParams(c.original))
		{
			message = "CryAnimation has no VCloth read-back (IAttachment::GetVClothParams) - install the CryAnimation of this tree";
			m_cloths.clear();
			return false;
		}
		m_cloths.push_back(c);
	}
	if (m_cloths.empty())
	{
		message = "the model has no visible VCloth part (a cape switched off in Parts is not draped)";
		return false;
	}
	for (int i = 0, n = pMan->GetProxyCount(); i < n; ++i)
		if (IProxy* pProxy = pMan->GetProxyInterfaceByIndex(uint32(i)))
			if (pProxy->GetProxyPurpose() == 1)   // the colliders every VCloth of the character sees (AttachmentVCloth.cpp StartStep)
				m_proxies.push_back(SProxy{ pProxy->GetName(), pProxy->GetProxyParams() });
	m_phase = EPhase::Settling;
	Restart(pChar, settings);
	std::string names;
	for (const SCloth& c : m_cloths)
		names += (names.empty() ? "" : ", ") + c.name;
	message = "draping " + names;
	return true;
}

void CMmdDrapePreview::Restart(ICharacterInstance* pChar, const SMmdDrapeSettings& settings)
{
	if (m_phase == EPhase::Off)
		return;
	m_settings = Clamped(settings);
	m_phase = EPhase::Settling;
	m_elapsed = 0.0f;
	m_speed = 0.0f;
	m_last.clear();
	m_snapshot.clear();
	m_appliedRamp = -1.0f;
	m_poseWarned = false;
	Apply(pChar, 0.0f);
}

void CMmdDrapePreview::Apply(ICharacterInstance* pChar, float ramp)
{
	if (!pChar)
		return;
	for (SCloth& c : m_cloths)
	{
		SVClothParams p = c.original;
		p.gravityFactor = c.original.gravityFactor * m_settings.gravityScale;
		p.pullStiffness = c.original.pullStiffness * m_settings.collarHold;
		p.maxAnimDistance = 0.0f;   // no "fall back towards the skinned shape" band
		p.friction = c.original.friction + ramp * std::max(0.0f, kEndFriction - c.original.friction);
		// the simulation must run whatever the distance / frame rate (the stock fallbacks to skinning)
		p.forceSkinning = false;
		p.disableSimulationAtDistance = std::max(p.disableSimulationAtDistance, 1000.0f);
		c.pAtt->SetVClothParams(p);
	}
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (const SProxy& s : m_proxies)
		if (IProxy* pProxy = pMan->GetProxyInterfaceByName(s.name.c_str()))
		{
			Vec4 v = s.original;
			v.w += m_settings.marginCm * 0.01f;   // CA_PROX params: x half length, w radius (lozenge / sphere)
			pProxy->SetProxyParams(v);
		}
	m_appliedRamp = ramp;
}

void CMmdDrapePreview::Stop(ICharacterInstance* pChar)
{
	if (pChar && m_phase != EPhase::Off)
	{
		for (SCloth& c : m_cloths)
			c.pAtt->SetVClothParams(c.original);
		IAttachmentManager* pMan = pChar->GetIAttachmentManager();
		for (const SProxy& s : m_proxies)
			if (IProxy* pProxy = pMan->GetProxyInterfaceByName(s.name.c_str()))
				pProxy->SetProxyParams(s.original);
	}
	m_phase = EPhase::Off;
	m_cloths.clear();
	m_proxies.clear();
	m_last.clear();
	m_snapshot.clear();
	m_elapsed = 0.0f;
	m_speed = 0.0f;
	m_particles = 0;
}

void CMmdDrapePreview::PushBindPose(ICharacterInstance* pChar, int slot, const std::vector<int32>& keep)
{
	if (m_phase == EPhase::Off || !pChar || slot < 0 || slot > 1)
		return;
	m_keep = keep;
	std::shared_ptr<IAnimationOperatorQueue>& queue = m_queue[slot];
	if (!queue)
		CryCreateClassInstanceForInterface(cryiidof<IAnimationOperatorQueue>(), queue);
	if (!queue)
		return;
	// One queue per update it serves, fresh ops with every push: an operator queue double-buffers its ops and flips at every
	// Prepare (PoseModifier/OperatorQueue.cpp), so one queue pushed twice for the same update executes an empty buffer, and ops
	// pushed once serve one update only.
	const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	// Arms down: the upper arms (the converter's names of the standard MMD bones 腕) turned down about the character's forward axis
	// (+Y) at their own pivot; everything below follows (relative overrides)
	const int32 armL = m_settings.armsDownDeg > 0.0f ? skel.GetJointIDByName("Arm_L") : -1;
	const int32 armR = m_settings.armsDownDeg > 0.0f ? skel.GetJointIDByName("Arm_R") : -1;
	for (uint32 j = 0, n = skel.GetJointCount(); j < n; ++j)
	{
		if (std::binary_search(keep.begin(), keep.end(), int32(j)))
			continue;   // physics draws it (a rope): the belts hang and swing in the preview as in a dance
		Quat q = skel.GetDefaultRelJointByID(j).q;
		if (int32(j) == armL || int32(j) == armR)
		{
			// the character's left side is -X: its arm goes down turning about -Y, the right arm about +Y
			const Quat  turn = Quat::CreateRotationY(DEG2RAD(m_settings.armsDownDeg) * (int32(j) == armL ? -1.0f : 1.0f));
			const int32 parent = skel.GetJointParentIDByID(int32(j));
			const Quat  parentAbs = parent >= 0 ? skel.GetDefaultAbsJointByID(uint32(parent)).q : Quat(IDENTITY);
			q = (!parentAbs * turn * skel.GetDefaultAbsJointByID(j).q).GetNormalized();
		}
		queue->PushOrientation(j, IAnimationOperatorQueue::eOp_OverrideRelative, q);
		queue->PushPosition(j, IAnimationOperatorQueue::eOp_OverrideRelative, skel.GetDefaultRelJointByID(j).t);
	}
	queue->PushComputeAbsolute();
	pChar->GetISkeletonAnim()->PushPoseModifier(uint32(-1), queue, "CryMMD_DrapeBindPose");
}

bool CMmdDrapePreview::ReadParticles(ICharacterInstance* pChar, std::vector<std::vector<Vec3>>& out) const
{
	out.clear();
	if (!pChar)
		return false;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (const SCloth& c : m_cloths)
	{
		IAttachment* pAtt = pMan->GetInterfaceByName(c.name.c_str());
		const int    n = pAtt ? pAtt->GetVClothParticles(nullptr, 0) : 0;
		if (n <= 0)
			return false;
		std::vector<Vec3> p;
		p.resize(size_t(n), Vec3(ZERO));
		pAtt->GetVClothParticles(p.data(), n);
		out.push_back(std::move(p));
	}
	return true;
}

void CMmdDrapePreview::Update(ICharacterInstance* pChar, float frameTime, bool simulating)
{
	if (m_phase == EPhase::Off || !pChar || !simulating || frameTime <= 0.0f)
		return;
	std::vector<std::vector<Vec3>> now;
	if (!ReadParticles(pChar, now))
		return;   // not initialised yet (first frames of a cloth)
	m_particles = 0;
	std::vector<float> steps;
	for (size_t c = 0; c < now.size(); ++c)
	{
		m_particles += int(now[c].size());
		if (c < m_last.size() && m_last[c].size() == now[c].size())
			for (size_t i = 0; i < now[c].size(); ++i)
				steps.push_back((now[c][i] - m_last[c][i]).GetLength());
	}
	// 95th percentile, not the largest: one particle pressed against a collider steps a little every frame
	float p95 = 0.0f;
	if (!steps.empty())
	{
		const size_t k = std::min(steps.size() - 1, size_t(0.95 * double(steps.size())));
		std::nth_element(steps.begin(), steps.begin() + ptrdiff_t(k), steps.end());
		p95 = steps[k];
		m_maxSpeed = 100.0f * *std::max_element(steps.begin(), steps.end()) / frameTime;
	}
	const float speed = 100.0f * p95 / frameTime;
	m_speed = m_last.empty() ? speed : m_speed + (speed - m_speed) * std::min(1.0f, frameTime * 4.0f);
	m_last.swap(now);
	// the pose must be the bind pose: the largest joint deviation from the default, logged once a second (a pose modifier that
	// lost its place would show here)
	m_poseCheck += frameTime;
	if (m_poseCheck >= 1.0f && m_settings.armsDownDeg <= 0.0f)
	{
		m_poseCheck = 0.0f;
		const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
		const ISkeletonPose*    pPose = pChar->GetISkeletonPose();
		float worst = 0.0f;
		int   worstJoint = -1;
		for (uint32 j = 0, n = skel.GetJointCount(); j < n; ++j)
		{
			if (std::binary_search(m_keep.begin(), m_keep.end(), int32(j)))
				continue;   // rope bones: physics
			if (strstr(skel.GetJointNameByID(int32(j)), "_blendWeight"))   // morph weight joints are not bones
				continue;
			const QuatT& d = skel.GetDefaultAbsJointByID(j);
			const QuatT& a = pPose->GetAbsJointByID(int32(j));
			const float  dev = (a.t - d.t).GetLength();
			if (dev > worst)
				worst = dev, worstJoint = int(j);
		}
		m_poseDeviation = worst;
		if (worst > 0.05f && !m_poseWarned)   // rows / pendulums move their own joints by a few cm; a lost bind pose moves arms by decimetres
		{
			m_poseWarned = true;
			CryLogAlways("[CryMMD] drape: the pose is not the bind pose - joint %s is %.1f cm off its default", worstJoint >= 0 ? skel.GetJointNameByID(worstJoint) : "?", worst * 100.0f);
		}
	}
	if (m_phase != EPhase::Settling)
		return;
	m_elapsed += frameTime;
	const float rampStart = m_settings.settleSeconds * (1.0f - kRampShare);
	const float ramp = clamp_tpl((m_elapsed - rampStart) / (m_settings.settleSeconds * kRampShare), 0.0f, 1.0f);
	if (std::fabs(ramp - m_appliedRamp) > 0.02f || (ramp >= 1.0f && m_appliedRamp < 1.0f))
		Apply(pChar, ramp);
	if (m_elapsed >= m_settings.settleSeconds)
	{
		m_snapshot = m_last;
		m_phase = EPhase::Settled;
		CryLogAlways("[CryMMD] drape: settled after %.2f s (particle speed p95 %.2f cm/s, largest %.2f cm/s, %d particles) - Bake takes this shape", m_elapsed, m_speed, m_maxSpeed, m_particles);
	}
}

bool CMmdDrapePreview::WriteCapture(ICharacterInstance* pChar, const std::string& absPath, const char* cdf, std::string& message) const
{
	std::vector<std::vector<Vec3>> parts = m_snapshot;
	if (parts.empty() && !ReadParticles(pChar, parts))
	{
		message = "no particles to bake (the cloth has not simulated yet)";
		return false;
	}
	for (const auto& p : parts)
		for (const Vec3& v : p)
			if (!v.IsValid())
			{
				message = "a particle is not finite (the simulation exploded) - Restart with other settings";
				return false;
			}
	FILE* f = nullptr;
	{
		std::wstring w;
		for (const char* s = absPath.c_str(); *s; )
		{
			// UTF-8 -> UTF-16 (paths may hold non-ASCII folder names)
			unsigned c = (unsigned char)*s++;
			int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
			c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
			while (extra-- > 0 && *s)
				c = (c << 6) | ((unsigned char)*s++ & 0x3F);
			if (c >= 0x10000)
			{
				c -= 0x10000;
				w.push_back(wchar_t(0xD800 + (c >> 10)));
				w.push_back(wchar_t(0xDC00 + (c & 0x3FF)));
			}
			else
				w.push_back(wchar_t(c));
		}
		f = _wfopen(w.c_str(), L"wb");
	}
	if (!f)
	{
		message = "cannot write " + absPath;
		return false;
	}
	fprintf(f, "{\"schema\":\"mmd-drape-capture\",\"version\":1,\"cdf\":\"%s\",\n\"settings\":{\"settleSeconds\":%.6g,\"gravityScale\":%.6g,\"collarHold\":%.6g,\"marginCm\":%.6g,\"armsDownDeg\":%.6g,\"speedCmPerS\":%.6g},\n",
	        cdf ? cdf : "", m_settings.settleSeconds, m_settings.gravityScale, m_settings.collarHold, m_settings.marginCm, m_settings.armsDownDeg, m_speed);
	// joints the preview posed away from the bind pose: the converter refuses the bake if the cloth is skinned to one of them (or below)
	fprintf(f, "\"posedJoints\":[%s],\n\"parts\":[", m_settings.armsDownDeg > 0.0f ? "\"Arm_L\",\"Arm_R\"" : "");
	for (size_t c = 0; c < parts.size() && c < m_cloths.size(); ++c)
	{
		fprintf(f, "%s\n{\"attachment\":\"%s\",\"positions\":[", c ? "," : "", m_cloths[c].name.c_str());
		for (size_t i = 0; i < parts[c].size(); ++i)
			fprintf(f, "%s%.9g,%.9g,%.9g", i ? "," : "", parts[c][i].x, parts[c][i].y, parts[c][i].z);
		fprintf(f, "]}");
	}
	fprintf(f, "\n]}\n");
	const bool ok = fclose(f) == 0;
	if (!ok)
		message = "cannot write " + absPath;
	return ok;
}

} // namespace CryMMD
