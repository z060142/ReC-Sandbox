// CryMMD runtime plugin - the MMD Model's light motion.
//
// MMD has one directional light; a light motion (.mmdlight, MmdCore/LightMotion.h) is its colour and direction over the timeline.
// Here it drives the level's sun: I3DEngine::SetSunDir (appended to the interface for this) and SetSunColor, every
// frame in the plugin's BeforeRender step, after the time of day's own update and before the 3D engine renders, so the sun
// cascades, the per-object maps of MMD characters and every deferred-lit surface follow it.
// - Direction: the light's CE travel direction turned by the entity's rotation (the MMD scene is anchored on the entity, as the
//   MMD camera is); the sun direction is its negation.
// - Colour: the level's sun colour x (MMD colour / MMD's default 154/255): the default light leaves the level's sun as it is, a warm
//   key tints it, MMD's white (1.0) is 1.66x brighter - the level's exposure and units stay the level's.
// - Restore: the level's direction / colour are taken when the override starts and again whenever something else wrote them in
//   between (the time of day animating, an edit in the Environment Editor), and set back when no model wants the sun any more
//   (Light disabled, Stop in edit mode, light motion removed, model removed). Nothing of the level is written (no time of day
//   value, no property): playing does not mark the level modified.
#include "StdAfx.h"
#include "MmdModelComponent.h"

#include <Cry3DEngine/I3DEngine.h>
#include <CryString/CryPath.h>

#include <algorithm>

namespace CryMMD
{

namespace
{

struct SSunOverride
{
	bool     active = false;
	EntityId owner = INVALID_ENTITYID;
	Vec3     levelDir = Vec3(0, 0, 1);   //!< the level's own sun direction (normalised, towards the sun)
	Vec3     levelColor = Vec3(1, 1, 1); //!< the level's own sun colour
	Vec3     lastDir = Vec3(0, 0, 1);    //!< what we set last (as the engine stores it)
	Vec3     lastColor = Vec3(1, 1, 1);
};

SSunOverride& Sun()
{
	static SSunOverride s;
	return s;
}

void RestoreSun(const char* why)
{
	SSunOverride& s = Sun();
	if (!s.active)
		return;
	if (I3DEngine* p3D = gEnv->p3DEngine)
	{
		// only what is still ours: a value someone else wrote since our last frame stays
		if (p3D->GetRealtimeSunDirNormalized().IsEquivalent(s.lastDir, 1e-5f))
			p3D->SetSunDir(s.levelDir);
		if (p3D->GetSunColor().IsEquivalent(s.lastColor, 1e-6f))
			p3D->SetSunColor(s.levelColor);
	}
	CryLogAlways("[CryMMD] light: the level's sun is back (%s): direction (%.3f %.3f %.3f), colour (%.3f %.3f %.3f)", why, s.levelDir.x, s.levelDir.y,
	             s.levelDir.z, s.levelColor.x, s.levelColor.y, s.levelColor.z);
	s = SSunOverride();
}

std::vector<uint8> ReadGameFile(const char* path)
{
	std::vector<uint8> bytes;
	if (FILE* f = gEnv->pCryPak->FOpen(path, "rb"))
	{
		bytes.resize(gEnv->pCryPak->FGetSize(f));
		if (!bytes.empty() && gEnv->pCryPak->FReadRawAll(bytes.data(), bytes.size(), f) != bytes.size())
			bytes.clear();
		gEnv->pCryPak->FClose(f);
	}
	return bytes;
}

} // namespace

void CMmdModelComponent::LoadLight()
{
	m_loadedLight = m_light.motion.c_str();
	m_lastLight = m_light;
	m_lightMotion = mmd::light::Motion();
	m_lightError.clear();
	m_lightFrame = -1.0f;
	if (!m_loadedLight.empty())
	{
		const std::vector<uint8> bytes = ReadGameFile(m_loadedLight.c_str());
		if (bytes.empty())
			m_lightError = "cannot read " + m_loadedLight;
		else if (!mmd::light::Read(bytes.data(), bytes.size(), m_lightMotion, m_lightError))
			m_lightMotion = mmd::light::Motion();
		else if (m_lightMotion.keys.empty())
			m_lightError = "the light motion has no keys";
		if (!m_lightError.empty())
			CryLogAlways("[CryMMD] model %s: light '%s': %s", m_pEntity->GetName(), m_loadedLight.c_str(), m_lightError.c_str());
		else
			CryLogAlways("[CryMMD] model %s: light %s, %d keys, to frame %u", m_pEntity->GetName(), m_loadedLight.c_str(), int(m_lightMotion.keys.size()),
			             m_lightMotion.LastFrame());
	}
	UpdateFrameCount();
}

void CMmdModelComponent::SetLightMotion(const char* mmdlight)
{
	m_light.motion = mmdlight ? mmdlight : "";
	LoadLight();
	m_lastLight = m_light;
}

void CMmdModelComponent::SetLightEnabled(bool on)
{
	m_light.bEnabled = on;
	m_lastLight = m_light;
	if (!on)
		m_lightDriving = false;   // the sun goes back in this frame's BeforeRender step
	CryLogAlways("[CryMMD] model %s: light %s", m_pEntity->GetName(), on ? "enabled" : "disabled (the level's own sun)");
}

bool CMmdModelComponent::WantsLight() const
{
	if (!m_light.bEnabled || !HasLight() || m_state == EState::None)
		return false;
	return !gEnv->IsEditing() || m_lightLive;
}

void CMmdModelComponent::ReleaseLight(const char* why)
{
	SSunOverride& s = Sun();
	if (s.active && s.owner == GetEntityId())
		RestoreSun(why);
	m_lightDriving = false;
}

std::string CMmdModelComponent::LightStatus() const
{
	char b[512];
	if (!HasLight())
		cry_sprintf(b, "light %s", m_loadedLight.empty() ? "none" : ("FAILED: " + m_lightError).c_str());
	else
		cry_sprintf(b, "light %s (%d keys, to frame %u) %s%s at %.2f: sun (%.3f %.3f %.3f) colour x(%.3f %.3f %.3f)", m_loadedLight.c_str(),
		            int(m_lightMotion.keys.size()), m_lightMotion.LastFrame(), m_light.bEnabled ? "enabled" : "disabled",
		            m_lightDriving ? ", driving the sun" : (WantsLight() ? (", waiting - " + (m_lightOwner.empty() ? std::string("next frame") : m_lightOwner + " drives the sun (first by name)")).c_str() : ", idle (level sun)"), m_lightFrame, m_lightSunDir.x, m_lightSunDir.y,
		            m_lightSunDir.z, m_lightScale.x, m_lightScale.y, m_lightScale.z);
	return b;
}

void CMmdModelComponent::ApplyLightAll()
{
	I3DEngine* p3D = gEnv->p3DEngine;
	// one rule wherever the models come from (registration order changed with level load, re-import, game mode): of the
	// models that want the sun, the one whose entity name sorts first wins; ties by entity id
	std::vector<CMmdModelComponent*> wanting;
	for (CMmdModelComponent* p : Instances())
	{
		p->m_lightDriving = false;
		p->m_lightOwner.clear();
		if (p->WantsLight())
			wanting.push_back(p);
	}
	std::sort(wanting.begin(), wanting.end(), [](CMmdModelComponent* a, CMmdModelComponent* b)
	{
		const int c = stricmp(a->m_pEntity->GetName(), b->m_pEntity->GetName());
		return c != 0 ? c < 0 : a->GetEntityId() < b->GetEntityId();
	});
	CMmdModelComponent* pOwner = wanting.empty() ? nullptr : wanting.front();
	{
		// one line whenever the set of models that want the sun changes (not every frame)
		static string s_lastSet;
		string set;
		for (CMmdModelComponent* p : wanting)
			set += string(p->m_pEntity->GetName()) + "=" + p->m_light.motion.c_str() + ";";
		if (set != s_lastSet)
		{
			s_lastSet = set;
			if (wanting.size() > 1)
			{
				string others;
				for (size_t i = 1; i < wanting.size(); ++i)
					others += string(i > 1 ? ", " : "") + wanting[i]->m_pEntity->GetName() + " (" + wanting[i]->m_light.motion.c_str() + ")";
				CryLogAlways("[CryMMD] light: %d models want the sun; %s (%s) drives it - first entity name in alphabetical order; waiting: %s",
				             int(wanting.size()), pOwner->m_pEntity->GetName(), pOwner->m_light.motion.c_str(), others.c_str());
			}
		}
	}
	for (size_t i = 1; i < wanting.size(); ++i)
		wanting[i]->m_lightOwner = pOwner->m_pEntity->GetName();
	SSunOverride& s = Sun();
	if (!pOwner || !p3D)
	{
		if (s.active)
			RestoreSun(!pOwner ? "no light motion plays" : "no 3D engine");
		return;
	}
	const Vec3 curDir = p3D->GetRealtimeSunDirNormalized();
	const Vec3 curColor = p3D->GetSunColor();
	if (!s.active)
	{
		s.active = true;
		s.levelDir = curDir;
		s.levelColor = curColor;
		CryLogAlways("[CryMMD] light: model %s drives the sun (the level's: direction (%.3f %.3f %.3f), colour (%.3f %.3f %.3f))", pOwner->m_pEntity->GetName(),
		             curDir.x, curDir.y, curDir.z, curColor.x, curColor.y, curColor.z);
	}
	else
	{
		// written by someone else since our last frame (time of day update, Environment Editor): that is the level's sun now
		if (!curDir.IsEquivalent(s.lastDir, 1e-5f))
			s.levelDir = curDir;
		if (!curColor.IsEquivalent(s.lastColor, 1e-6f))
			s.levelColor = curColor;
		if (s.owner != pOwner->GetEntityId())
			CryLogAlways("[CryMMD] light: model %s drives the sun now", pOwner->m_pEntity->GetName());
	}
	s.owner = pOwner->GetEntityId();

	CMmdModelComponent& m = *pOwner;
	m.m_lightFrame = m.m_shownFrame;   // the timeline frame of the drawn pose, like the MMD camera
	const mmd::light::State st = mmd::light::Evaluate(m.m_lightMotion, m.m_lightFrame);
	double sunCe[3], scale[3];
	st.SunDir(sunCe);
	st.ColorScale(scale);
	const Quat rot = Quat(m.m_pEntity->GetWorldTM()).GetNormalized();
	Vec3       sun = rot * Vec3((float)sunCe[0], (float)sunCe[1], (float)sunCe[2]);
	sun.NormalizeSafe(Vec3(0, 0, 1));
	const Vec3 colorScale((float)scale[0], (float)scale[1], (float)scale[2]);
	m.m_lightSunDir = sun;
	m.m_lightScale = colorScale;
	m.m_lightDriving = true;
	p3D->SetSunDir(sun);
	p3D->SetSunColor(s.levelColor.CompMul(colorScale));
	s.lastDir = p3D->GetRealtimeSunDirNormalized();
	s.lastColor = p3D->GetSunColor();
}

} // namespace CryMMD
