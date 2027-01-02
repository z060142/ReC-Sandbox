#include "StdAfx.h"
#include "MmdToonLight.h"
#include "CryMMDPlugin.h"

#include <CryCore/StaticInstanceList.h>
#include <CryRenderer/IRenderer.h>
#include <CryRenderer/IRenderAuxGeom.h>
#include <CrySchematyc/Env/Elements/EnvComponent.h>
#include <CrySchematyc/Env/IEnvRegistrar.h>
#include <CryString/StringUtils.h>

#include <algorithm>
#include <cstring>

namespace CryMMD
{
namespace
{

void RegisterMmdToonLightComponent(Schematyc::IEnvRegistrar& registrar)
{
	Schematyc::CEnvRegistrationScope scope = registrar.Scope(IEntity::GetEntityScopeGUID());
	scope.Register(SCHEMATYC_MAKE_ENV_COMPONENT(CMmdToonLightComponent));
}

CRY_STATIC_AUTO_REGISTER_FUNCTION(&RegisterMmdToonLightComponent);

std::vector<CMmdToonLightComponent*>& Instances()
{
	static std::vector<CMmdToonLightComponent*> s_all;
	return s_all;
}

//! The data last handed to the renderer (submitted again only when it changes).
SMmdToonLights& LastSubmitted()
{
	static SMmdToonLights s_last;
	return s_last;
}

bool& SubmittedOnce()
{
	static bool s_once = false;
	return s_once;
}

//! One log line per situation (several keys / too many modifiers), again only after it went away.
struct SOnceFlags
{
	bool keys = false;
	bool modifiers = false;
	bool backs = false;
};

SOnceFlags& Once()
{
	static SOnceFlags s_flags;
	return s_flags;
}

bool EqV4(const Vec4& a, const Vec4& b)
{
	return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

bool SameLights(const SMmdToonLights& a, const SMmdToonLights& b)
{
	if (!EqV4(a.key, b.key) || a.shadeStrength != b.shadeStrength || a.statDepth != b.statDepth || a.statSaturation != b.statSaturation ||
	    a.statHue != b.statHue || a.shadeMode != b.shadeMode || a.modifierCount != b.modifierCount || a.backCount != b.backCount)
		return false;
	for (int i = 0; i < a.modifierCount; ++i)
		if (!EqV4(a.modPosRadius[i], b.modPosRadius[i]) || !EqV4(a.modParams[i], b.modParams[i]) || !EqV4(a.modAxisU[i], b.modAxisU[i]) ||
		    !EqV4(a.modAxisV[i], b.modAxisV[i]) || !EqV4(a.modExt[i], b.modExt[i]))
			return false;
	for (int i = 0; i < a.backCount; ++i)
		if (!EqV4(a.backDir[i], b.backDir[i]) || !EqV4(a.backParams[i], b.backParams[i]) || !EqV4(a.backColor[i], b.backColor[i]))
			return false;
	return true;
}

//! Entity name order, case-insensitive, then entity id (as the light motion rule).
bool NameLess(const CMmdToonLightComponent* a, const CMmdToonLightComponent* b)
{
	const int c = stricmp(a->GetEntity()->GetName(), b->GetEntity()->GetName());
	return c != 0 ? c < 0 : a->GetEntityId() < b->GetEntityId();
}

const char* TypeName(EMmdToonLightType t)
{
	return t == EMmdToonLightType::Key ? "key" : t == EMmdToonLightType::Point ? "point" : t == EMmdToonLightType::Area ? "area" : "back";
}
const char* ActionName(EMmdToonAction a) { return a == EMmdToonAction::Fill ? "fill" : a == EMmdToonAction::Cut ? "cut" : "soften"; }
const char* BackSourceName(EMmdToonBackSource s)
{
	return s == EMmdToonBackSource::OppositeKey ? "opposite" : s == EMmdToonBackSource::OwnRotation ? "own" : "camera";
}
float ActionCode(EMmdToonAction a) { return a == EMmdToonAction::Fill ? 0.0f : a == EMmdToonAction::Cut ? 1.0f : 2.0f; }
const char* SourceName(EMmdToonKeySource s)
{
	return s == EMmdToonKeySource::Sun ? "sun" : s == EMmdToonKeySource::OwnRotation ? "own" : "camera";
}

} // namespace

CMmdToonLightComponent::~CMmdToonLightComponent()
{
	auto& all = Instances();
	all.erase(std::remove(all.begin(), all.end(), this), all.end());
}

void CMmdToonLightComponent::Initialize()
{
	auto& all = Instances();
	if (std::find(all.begin(), all.end(), this) == all.end())
		all.push_back(this);
}

void CMmdToonLightComponent::OnShutDown()
{
	auto& all = Instances();
	all.erase(std::remove(all.begin(), all.end(), this), all.end());
}

const std::vector<CMmdToonLightComponent*>& CMmdToonLightComponent::All()
{
	return Instances();
}

bool CMmdToonLightComponent::IsActive() const
{
	return m_bEnabled && m_pEntity && !m_pEntity->IsHidden() && !m_pEntity->IsInvisible();
}

void CMmdToonLightComponent::SubmitAll()
{
	if (!gEnv || !gEnv->pRenderer)
		return;
	SMmdToonLights out;

	std::vector<CMmdToonLightComponent*> keys, points, backs;
	for (CMmdToonLightComponent* p : Instances())
	{
		if (!p->IsActive())
			continue;
		(p->m_type == EMmdToonLightType::Key ? keys : p->m_type == EMmdToonLightType::Back ? backs : points).push_back(p);
	}

	// Key: the first enabled one by entity name
	if (!keys.empty())
	{
		std::sort(keys.begin(), keys.end(), NameLess);
		const CMmdToonLightComponent& k = *keys.front();
		if (keys.size() > 1 && !Once().keys)
		{
			Once().keys = true;
			CryLogAlways("[CryMMD] toon light: %d key lights are enabled; '%s' is used (the first by entity name), the others do nothing",
			             (int)keys.size(), k.GetEntity()->GetName());
		}
		const Vec3 fwd = k.GetEntity()->GetWorldTM().GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
		const Vec3 toLight = -fwd;   // the arrow shows where the light travels; N.L wants the direction toward the light
		switch (k.m_key.source)
		{
		case EMmdToonKeySource::Sun:
			break;
		case EMmdToonKeySource::OwnRotation:
			out.key = Vec4(toLight, 1.0f);
			break;
		case EMmdToonKeySource::FollowCamera:
			out.key = Vec4(toLight, 2.0f);   // read in the camera-yaw frame by the shader (x right, y forward, z up)
			break;
		}
		if (k.m_key.bShadeStrength)
			out.shadeStrength = clamp_tpl((float)k.m_key.shadeStrength, 0.0f, 3.0f);
		if (k.m_key.bStatDepth)
			out.statDepth = clamp_tpl((float)k.m_key.statDepth, -2.0f, 2.0f);
		if (k.m_key.bStatSaturation)
			out.statSaturation = clamp_tpl((float)k.m_key.statSaturation, -2.0f, 2.0f);
		if (k.m_key.bStatHue)
			out.statHue = clamp_tpl((float)k.m_key.statHue, -2.0f, 2.0f);
		if (k.m_key.bShadeMode)
			out.shadeMode = k.m_key.shadeMode == EMmdToonShadeMode::Natural ? 1 : 0;
	}
	else
		Once().keys = false;
	if (keys.size() <= 1)
		Once().keys = false;

	// Modifiers: the nearest to the camera
	if (!points.empty())
	{
		const Vec3 cam = gEnv->pSystem->GetViewCamera().GetPosition();
		std::sort(points.begin(), points.end(), [&cam](const CMmdToonLightComponent* a, const CMmdToonLightComponent* b)
		{
			const float da = a->GetEntity()->GetWorldPos().GetSquaredDistance(cam), db = b->GetEntity()->GetWorldPos().GetSquaredDistance(cam);
			return da != db ? da < db : NameLess(a, b);
		});
		if ((int)points.size() > SMmdToonLights::MaxModifiers)
		{
			if (!Once().modifiers)
			{
				Once().modifiers = true;
				CryLogAlways("[CryMMD] toon light: %d point / area lights are enabled; only the %d nearest to the camera act", (int)points.size(),
				             (int)SMmdToonLights::MaxModifiers);
			}
		}
		else
			Once().modifiers = false;
		const int n = std::min<int>((int)points.size(), SMmdToonLights::MaxModifiers);
		for (int i = 0; i < n; ++i)
		{
			const CMmdToonLightComponent& p = *points[i];
			const Matrix34 tm = p.GetEntity()->GetWorldTM();
			if (p.m_type == EMmdToonLightType::Area)
			{
				// area: rectangle in the entity's right / up plane, facing along its forward axis; shape code 1 in Params.w
				const SMmdToonAreaParams& a = p.m_area;
				out.modPosRadius[i] = Vec4(tm.GetTranslation(), std::max((float)a.radius, 0.01f));
				out.modParams[i] = Vec4(clamp_tpl((float)a.strength, 0.0f, 1.0f), std::max((float)a.falloff, 0.01f), clamp_tpl((float)a.useNormal, 0.0f, 1.0f),
				                        ActionCode(a.action) + 4.0f);
				out.modAxisU[i] = Vec4(tm.GetColumn0().GetNormalizedSafe(Vec3(1, 0, 0)), std::max(0.5f * (float)a.width, 0.001f));
				out.modAxisV[i] = Vec4(tm.GetColumn2().GetNormalizedSafe(Vec3(0, 0, 1)), std::max(0.5f * (float)a.height, 0.001f));
				const Vec3 facing = tm.GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
				out.modExt[i] = Vec4(std::max((float)a.softenAmount, 1.0f), facing.x, facing.y, facing.z);
			}
			else
			{
				const SMmdToonPointParams& pp = p.m_point;
				out.modPosRadius[i] = Vec4(tm.GetTranslation(), std::max((float)pp.radius, 0.01f));
				out.modParams[i] = Vec4(clamp_tpl((float)pp.strength, 0.0f, 1.0f), std::max((float)pp.falloff, 0.01f), clamp_tpl((float)pp.useNormal, 0.0f, 1.0f),
				                        ActionCode(pp.action));
				out.modExt[i] = Vec4(std::max((float)pp.softenAmount, 1.0f), 0.0f, 0.0f, 0.0f);
			}
		}
		out.modifierCount = n;
	}
	else
		Once().modifiers = false;

	// back light: the first enabled by entity name (the data block has room for MaxBackLights; one acts in this step)
	if (!backs.empty())
	{
		std::sort(backs.begin(), backs.end(), NameLess);
		const CMmdToonLightComponent& b = *backs.front();
		if (backs.size() > 1 && !Once().backs)
		{
			Once().backs = true;
			CryLogAlways("[CryMMD] toon light: %d back lights are enabled; '%s' is used (the first by entity name), the others do nothing",
			             (int)backs.size(), b.GetEntity()->GetName());
		}
		else if (backs.size() <= 1)
			Once().backs = false;
		const SMmdToonBackParams& bp = b.m_back;
		const Vec3 toLight = -b.GetEntity()->GetWorldTM().GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
		const float source = bp.source == EMmdToonBackSource::OppositeKey ? 3.0f : bp.source == EMmdToonBackSource::FollowCamera ? 2.0f : 1.0f;
		const float flags = (bp.innerEdges ? 1.0f : 0.0f) + (bp.bloom ? 2.0f : 0.0f) + (bp.colourMode == EMmdToonRimColour::Custom ? 4.0f : 0.0f);
		out.backDir[0] = Vec4(toLight, source);
		out.backParams[0] = Vec4(clamp_tpl((float)bp.width, 0.0f, 16.0f), clamp_tpl((float)bp.strength, 0.0f, 1.0f), clamp_tpl((float)bp.faceReduce, 0.0f, 1.0f), flags);
		out.backColor[0] = Vec4(bp.colour.r, bp.colour.g, bp.colour.b, 0.0f);
		out.backCount = (float)bp.width > 0.0f && (float)bp.strength > 0.0f ? 1 : 0;
	}
	else
		Once().backs = false;

	if (SubmittedOnce() && SameLights(out, LastSubmitted()))
		return;
	SubmittedOnce() = true;
	LastSubmitted() = out;
	gEnv->pRenderer->SetMmdToonLights(out);
}

string CMmdToonLightComponent::Describe() const
{
	const Vec3 p = m_pEntity->GetWorldPos();
	const Vec3 f = m_pEntity->GetWorldTM().GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
	string s;
	s.Format("%s %s%s at (%.2f %.2f %.2f) fwd (%.2f %.2f %.2f)", m_pEntity->GetName(), TypeName(m_type), IsActive() ? "" : " (off)", p.x, p.y,
	         p.z, f.x, f.y, f.z);
	string t;
	if (m_type == EMmdToonLightType::Key)
		t.Format(" source %s K %s depth %s sat %s hue %s mode %s", SourceName(m_key.source),
		         m_key.bShadeStrength ? string().Format("%.2f", (float)m_key.shadeStrength).c_str() : "-",
		         m_key.bStatDepth ? string().Format("%.2f", (float)m_key.statDepth).c_str() : "-",
		         m_key.bStatSaturation ? string().Format("%.2f", (float)m_key.statSaturation).c_str() : "-",
		         m_key.bStatHue ? string().Format("%.2f", (float)m_key.statHue).c_str() : "-",
		         m_key.bShadeMode ? (m_key.shadeMode == EMmdToonShadeMode::Natural ? "natural" : "toon") : "-");
	else if (m_type == EMmdToonLightType::Point)
		t.Format(" %s strength %.2f radius %.2f falloff %.2f normal %.2f soften %.1f", ActionName(m_point.action), (float)m_point.strength,
		         (float)m_point.radius, (float)m_point.falloff, (float)m_point.useNormal, (float)m_point.softenAmount);
	else if (m_type == EMmdToonLightType::Area)
		t.Format(" %s strength %.2f size %.2f x %.2f reach %.2f falloff %.2f normal %.2f soften %.1f", ActionName(m_area.action),
		         (float)m_area.strength, (float)m_area.width, (float)m_area.height, (float)m_area.radius, (float)m_area.falloff,
		         (float)m_area.useNormal, (float)m_area.softenAmount);
	else
		t.Format(" source %s width %.2f strength %.2f colour %s (%.2f %.2f %.2f) face %.2f inner %d bloom %d", BackSourceName(m_back.source),
		         (float)m_back.width, (float)m_back.strength, m_back.colourMode == EMmdToonRimColour::Custom ? "custom" : "rule", m_back.colour.r,
		         m_back.colour.g, m_back.colour.b, (float)m_back.faceReduce, m_back.innerEdges ? 1 : 0, m_back.bloom ? 1 : 0);
	return s + t;
}

void CMmdToonLightComponent::LogAll()
{
	std::vector<CMmdToonLightComponent*> all = Instances();
	std::sort(all.begin(), all.end(), NameLess);
	const Vec3 sun = gEnv->p3DEngine ? gEnv->p3DEngine->GetSunDirNormalized() : Vec3(0, 0, 1);
	CryLogAlways("[CryMMD] toon lights: %d (submitted: key source %.0f, %d modifiers, %d back); sun toward (%.3f %.3f %.3f)", (int)all.size(),
	             LastSubmitted().key.w, LastSubmitted().modifierCount, LastSubmitted().backCount, sun.x, sun.y, sun.z);
	for (const CMmdToonLightComponent* p : all)
		CryLogAlways("[CryMMD]   %s", p->Describe().c_str());
}

bool CMmdToonLightComponent::SetProperty(const char* prop, const char* value, string& message)
{
	const string k = string(prop).MakeLower();
	const string v = string(value).MakeLower();
	const float  f = (float)atof(value);
	const bool   b = v == "1" || v == "on" || v == "true";
	if (k == "enabled")
		m_bEnabled = b;
	else if (k == "type")
	{
		if (v != "key" && v != "point" && v != "area" && v != "back")
			return message = "type: key, point, area or back", false;
		m_type = v == "key" ? EMmdToonLightType::Key : v == "point" ? EMmdToonLightType::Point : v == "area" ? EMmdToonLightType::Area : EMmdToonLightType::Back;
	}
	else if (k == "source")
	{
		if (m_type == EMmdToonLightType::Back)
		{
			if (v != "opposite" && v != "own" && v != "camera")
				return message = "back source: opposite, own or camera", false;
			m_back.source = v == "opposite" ? EMmdToonBackSource::OppositeKey : v == "own" ? EMmdToonBackSource::OwnRotation : EMmdToonBackSource::FollowCamera;
		}
		else
		{
			if (v != "sun" && v != "own" && v != "camera")
				return message = "source: sun, own or camera", false;
			m_key.source = v == "sun" ? EMmdToonKeySource::Sun : v == "own" ? EMmdToonKeySource::OwnRotation : EMmdToonKeySource::FollowCamera;
		}
	}
	// key overrides: a value sets it and switches the override on, "off" switches it off
	else if (k == "k" || k == "shadestrength")
	{
		m_key.bShadeStrength = v != "off";
		if (m_key.bShadeStrength)
			m_key.shadeStrength = f;
	}
	else if (k == "depth" || k == "statdepth")
	{
		m_key.bStatDepth = v != "off";
		if (m_key.bStatDepth)
			m_key.statDepth = f;
	}
	else if (k == "sat" || k == "statsaturation")
	{
		m_key.bStatSaturation = v != "off";
		if (m_key.bStatSaturation)
			m_key.statSaturation = f;
	}
	else if (k == "hue" || k == "stathue")
	{
		m_key.bStatHue = v != "off";
		if (m_key.bStatHue)
			m_key.statHue = f;
	}
	else if (k == "mode" || k == "shademode")
	{
		if (v != "off" && v != "toon" && v != "natural")
			return message = "mode: toon, natural or off", false;
		m_key.bShadeMode = v != "off";
		m_key.shadeMode = v == "natural" ? EMmdToonShadeMode::Natural : EMmdToonShadeMode::Toon;
	}
	// point / area / back: the property of the current type (strength, width apply to the type the light has)
	else if (k == "action")
	{
		if (v != "fill" && v != "cut" && v != "soften")
			return message = "action: fill, cut or soften", false;
		const EMmdToonAction a = v == "cut" ? EMmdToonAction::Cut : v == "soften" ? EMmdToonAction::Soften : EMmdToonAction::Fill;
		(m_type == EMmdToonLightType::Area ? m_area.action : m_point.action) = a;
	}
	else if (k == "strength")
	{
		const float x = clamp_tpl(f, 0.0f, 1.0f);
		if (m_type == EMmdToonLightType::Area)
			m_area.strength = x;
		else if (m_type == EMmdToonLightType::Back)
			m_back.strength = x;
		else
			m_point.strength = x;
	}
	else if (k == "radius" || k == "reach")
		(m_type == EMmdToonLightType::Area ? m_area.radius : m_point.radius) = clamp_tpl(f, 0.01f, 50.0f);
	else if (k == "falloff")
		(m_type == EMmdToonLightType::Area ? m_area.falloff : m_point.falloff) = clamp_tpl(f, 0.01f, 8.0f);
	else if (k == "normal" || k == "usenormal")
		(m_type == EMmdToonLightType::Area ? m_area.useNormal : m_point.useNormal) = clamp_tpl(f, 0.0f, 1.0f);
	else if (k == "soften" || k == "softenamount")
		(m_type == EMmdToonLightType::Area ? m_area.softenAmount : m_point.softenAmount) = clamp_tpl(f, 1.0f, 30.0f);
	else if (k == "size")
	{
		// area: size <w> or <w>,<h>
		float w = f, h = f;
		sscanf(value, "%f,%f", &w, &h);
		m_area.width = clamp_tpl(w, 0.0f, 20.0f);
		m_area.height = clamp_tpl(h, 0.0f, 20.0f);
	}
	else if (k == "width")
	{
		if (m_type == EMmdToonLightType::Back)
			m_back.width = clamp_tpl(f, 0.0f, 16.0f);
		else
			m_area.width = clamp_tpl(f, 0.0f, 20.0f);
	}
	else if (k == "height")
		m_area.height = clamp_tpl(f, 0.0f, 20.0f);
	else if (k == "colour" || k == "color")
	{
		// back: rule, or r,g,b (0..1 display colour) = custom
		if (v == "rule")
			m_back.colourMode = EMmdToonRimColour::Rule;
		else
		{
			ColorF c = m_back.colour;
			if (sscanf(value, "%f,%f,%f", &c.r, &c.g, &c.b) != 3)
				return message = "colour: rule or r,g,b", false;
			m_back.colour = c;
			m_back.colourMode = EMmdToonRimColour::Custom;
		}
	}
	else if (k == "face" || k == "facereduce")
		m_back.faceReduce = clamp_tpl(f, 0.0f, 1.0f);
	else if (k == "inner" || k == "inneredges")
		m_back.innerEdges = b;
	else if (k == "bloom")
		m_back.bloom = b;
	else
		return message = "unknown property (enabled type source k depth sat hue mode action strength radius falloff normal soften size width height "
		                 "colour face inner bloom)", false;
	message = Describe();
	return true;
}

#ifndef RELEASE
void CMmdToonLightComponent::Render(const IEntity& entity, const IEntityComponent& component, SEntityPreviewContext& context) const
{
	IRenderAuxGeom* pAux = gEnv->pRenderer ? gEnv->pRenderer->GetIRenderAuxGeom() : nullptr;
	if (!pAux)
		return;
	const bool   active = IsActive();
	const uint8  a = active ? (context.bSelected ? 255 : 200) : 90;
	const Matrix34 tm = entity.GetWorldTM();
	const Vec3   pos = tm.GetTranslation();
	if (m_type == EMmdToonLightType::Key)
	{
		// arrow: the direction the light travels (Own Rotation); dashed-looking double arrow for Follow Camera; a ring for Sun
		const ColorB col(255, 210, 60, a);
		const Vec3 fwd = tm.GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
		const float len = 0.8f;
		if (m_key.source == EMmdToonKeySource::Sun)
		{
			const Vec3 sunTo = gEnv->p3DEngine ? gEnv->p3DEngine->GetSunDirNormalized() : Vec3(0, 0, 1);
			pAux->DrawLine(pos + sunTo * len, col, pos, col, 2.0f);
			pAux->DrawCone(pos, -sunTo, 0.06f, 0.15f, col);
		}
		else
		{
			pAux->DrawLine(pos - fwd * len, col, pos, col, 3.0f);
			pAux->DrawCone(pos, fwd, 0.07f, 0.18f, col);
			if (m_key.source == EMmdToonKeySource::FollowCamera)
			{
				const Vec3 side = tm.GetColumn0().GetNormalizedSafe(Vec3(1, 0, 0)) * 0.08f;
				pAux->DrawLine(pos - fwd * len + side, col, pos + side, col, 1.0f);
				pAux->DrawLine(pos - fwd * len - side, col, pos - side, col, 1.0f);
			}
		}
		pAux->DrawSphere(pos - fwd * len, 0.05f, col);
	}
	else if (m_type == EMmdToonLightType::Back)
	{
		// back light: orange arrow where the light travels (Own Rotation / Follow Camera); Opposite Key: a ring + the arrow of
		// the current opposite-of-sun direction (the key component's direction is not resolved here)
		const ColorB col(255, 150, 40, a);
		const Vec3 fwd = tm.GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
		const float len = 0.6f;
		Vec3 travel = fwd;
		if (m_back.source == EMmdToonBackSource::OppositeKey)
		{
			const Vec3 sunTo = gEnv->p3DEngine ? gEnv->p3DEngine->GetSunDirNormalized() : Vec3(0, 0, 1);
			travel = -Vec3(-sunTo.x, -sunTo.y, sunTo.z).GetNormalizedSafe(Vec3(0, 0, 1));
			const int nSeg = 24;
			Vec3 prev(ZERO);
			for (int i = 0; i <= nSeg; ++i)
			{
				const float ang = gf_PI2 * i / nSeg;
				const Vec3  p = pos + Vec3(cosf(ang), sinf(ang), 0) * 0.12f;
				if (i > 0)
					pAux->DrawLine(prev, col, p, col, 1.0f);
				prev = p;
			}
		}
		pAux->DrawLine(pos - travel * len, col, pos, col, 3.0f);
		pAux->DrawCone(pos, travel, 0.06f, 0.15f, col);
		pAux->DrawSphere(pos - travel * len, 0.04f, col);
	}
	else if (m_type == EMmdToonLightType::Area)
	{
		// area: the rectangle and a tick along the direction it faces (cyan fill, magenta cut, green soften)
		const ColorB col = m_area.action == EMmdToonAction::Fill ? ColorB(90, 220, 255, a) : m_area.action == EMmdToonAction::Cut ? ColorB(255, 80, 200, a) :
		                   ColorB(120, 255, 120, a);
		const Vec3 u = tm.GetColumn0().GetNormalizedSafe(Vec3(1, 0, 0)) * (0.5f * (float)m_area.width);
		const Vec3 v = tm.GetColumn2().GetNormalizedSafe(Vec3(0, 0, 1)) * (0.5f * (float)m_area.height);
		const Vec3 f = tm.GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0));
		const float w = context.bSelected ? 2.0f : 1.0f;
		const Vec3 c[4] = { pos - u - v, pos + u - v, pos + u + v, pos - u + v };
		for (int i = 0; i < 4; ++i)
			pAux->DrawLine(c[i], col, c[(i + 1) & 3], col, w);
		pAux->DrawLine(c[0], col, c[2], col, 1.0f);
		pAux->DrawLine(c[1], col, c[3], col, 1.0f);
		const float tick = std::max(0.1f, 0.25f * std::min((float)m_area.width, (float)m_area.height));
		pAux->DrawLine(pos, col, pos + f * tick, col, 2.0f);
		pAux->DrawCone(pos + f * tick, f, 0.025f, 0.06f, col);
	}
	else
	{
		const ColorB col = m_point.action == EMmdToonAction::Fill ? ColorB(90, 220, 255, a) : m_point.action == EMmdToonAction::Cut ? ColorB(255, 80, 200, a) :
		                   ColorB(120, 255, 120, a);
		const float  r = std::max((float)m_point.radius, 0.01f);
		const int    nSeg = 40;
		for (int axis = 0; axis < 3; ++axis)
		{
			Vec3 prev(ZERO);
			for (int i = 0; i <= nSeg; ++i)
			{
				const float ang = gf_PI2 * i / nSeg;
				const float c = cosf(ang) * r, s = sinf(ang) * r;
				const Vec3  o = axis == 0 ? Vec3(c, s, 0) : axis == 1 ? Vec3(c, 0, s) : Vec3(0, c, s);
				const Vec3  p = pos + o;
				if (i > 0)
					pAux->DrawLine(prev, col, p, col, context.bSelected ? 2.0f : 1.0f);
				prev = p;
			}
		}
		pAux->DrawSphere(pos, 0.04f, col);
	}
}
#endif

//////////////////////////////////////////////////////////////////////////
// mmd_toonlight console command

namespace
{

CMmdToonLightComponent* FindToonLight(const char* name)
{
	for (CMmdToonLightComponent* p : Instances())
		if (p->GetEntity() && stricmp(p->GetEntity()->GetName(), name) == 0)
			return p;
	return nullptr;
}

void CmdToonLight(IConsoleCmdArgs* pArgs)
{
	const int n = pArgs->GetArgCount();
	const string sub = n > 1 ? string(pArgs->GetArg(1)).MakeLower() : string("list");
	if (sub == "list")
	{
		CMmdToonLightComponent::LogAll();
		return;
	}
	if (sub == "spawn" && n >= 4)
	{
		// runtime entity (not saved): mmd_toonlight spawn <name> key|point|area|back x,y,z [yaw [pitch]]
		if (FindToonLight(pArgs->GetArg(2)))
		{
			CryLogAlways("[CryMMD] mmd_toonlight: '%s' exists", pArgs->GetArg(2));
			return;
		}
		Vec3 at(ZERO);
		sscanf(n > 4 ? pArgs->GetArg(4) : "0,0,0", "%f,%f,%f", &at.x, &at.y, &at.z);
		const float yaw = n > 5 ? (float)atof(pArgs->GetArg(5)) : 0.0f;
		const float pitch = n > 6 ? (float)atof(pArgs->GetArg(6)) : 0.0f;
		SEntitySpawnParams sp;
		sp.sName = pArgs->GetArg(2);
		sp.vPosition = at;
		sp.qRotation = Quat::CreateRotationZ(DEG2RAD(yaw)) * Quat::CreateRotationX(DEG2RAD(pitch));
		sp.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE;
		IEntity* pEnt = gEnv->pEntitySystem->SpawnEntity(sp);
		if (!pEnt)
		{
			CryLogAlways("[CryMMD] mmd_toonlight: SpawnEntity failed");
			return;
		}
		CMmdToonLightComponent* p = pEnt->GetOrCreateComponent<CMmdToonLightComponent>();
		const string ty = string(pArgs->GetArg(3)).MakeLower();
		p->m_type = ty == "key" ? EMmdToonLightType::Key : ty == "area" ? EMmdToonLightType::Area : ty == "back" ? EMmdToonLightType::Back : EMmdToonLightType::Point;
		CryLogAlways("[CryMMD] mmd_toonlight: spawned %s", p->Describe().c_str());
		return;
	}
	if ((sub == "set" && n >= 5) || (sub == "rot" && n >= 4) || (sub == "move" && n >= 4))
	{
		CMmdToonLightComponent* p = FindToonLight(pArgs->GetArg(2));
		if (!p)
		{
			CryLogAlways("[CryMMD] mmd_toonlight: no toon light '%s'", pArgs->GetArg(2));
			return;
		}
		IMmdEditHost* pHost = CCryMMDPlugin::Get() ? CCryMMDPlugin::Get()->EditHost() : nullptr;
		if (pHost)
		{
			pHost->BeginSavedEdit("MMD Toon Light");
			pHost->BeforeSavedChange(*p->GetEntity());
		}
		string msg;
		bool ok = true;
		if (sub == "set")
			ok = p->SetProperty(pArgs->GetArg(3), pArgs->GetArg(4), msg);
		else if (sub == "rot")
		{
			// mmd_toonlight rot <name> <yaw> [pitch]: forward = where the light travels
			const float yaw = (float)atof(pArgs->GetArg(3));
			const float pitch = n > 4 ? (float)atof(pArgs->GetArg(4)) : 0.0f;
			p->GetEntity()->SetRotation(Quat::CreateRotationZ(DEG2RAD(yaw)) * Quat::CreateRotationX(DEG2RAD(pitch)));
			msg = p->Describe();
		}
		else
		{
			Vec3 at(ZERO);
			sscanf(pArgs->GetArg(3), "%f,%f,%f", &at.x, &at.y, &at.z);
			p->GetEntity()->SetPos(at);
			msg = p->Describe();
		}
		if (pHost)
			pHost->EndSavedEdit();
		CryLogAlways("[CryMMD] mmd_toonlight: %s%s", ok ? "" : "failed: ", msg.c_str());
		return;
	}
	if (sub == "remove" && n >= 3)
	{
		CMmdToonLightComponent* p = FindToonLight(pArgs->GetArg(2));
		if (p && (p->GetEntity()->GetFlags() & ENTITY_FLAG_NO_SAVE))
		{
			gEnv->pEntitySystem->RemoveEntity(p->GetEntityId());
			CryLogAlways("[CryMMD] mmd_toonlight: removed %s", pArgs->GetArg(2));
		}
		else
			CryLogAlways("[CryMMD] mmd_toonlight: '%s' is not a spawned toon light (level objects: set enabled 0)", pArgs->GetArg(2));
		return;
	}
	CryLogAlways("usage: mmd_toonlight list | spawn <name> key|point|area|back x,y,z [yaw [pitch]] | set <name> <property> <value> | "
	             "rot <name> <yaw> [pitch] | move <name> x,y,z | remove <name>");
}

} // namespace

void RegisterMmdToonLightCommands()
{
	REGISTER_COMMAND("mmd_toonlight", CmdToonLight, VF_NULL,
		"mmd_toonlight list | spawn <name> key|point|area|back x,y,z [yaw [pitch]] | set <name> <property> <value> | rot <name> <yaw> [pitch] | "
		"move <name> x,y,z | remove <name> - MMD Toon Lights. Properties: enabled 0|1, type key|point|area|back, "
		"source sun|own|camera (key) / opposite|own|camera (back), k / depth / sat / hue <value|off>, mode toon|natural|off (key overrides), "
		"action fill|cut|soften, strength, radius (area: reach), falloff, normal, soften <amount> (point, area), size w[,h] / width / height "
		"(area; back: width = rim pixels at 1080 lines), colour rule|r,g,b, face <0..1>, inner 0|1, bloom 0|1 (back)");
}

void UnregisterMmdToonLightCommands()
{
	if (gEnv && gEnv->pConsole)
		gEnv->pConsole->RemoveCommand("mmd_toonlight");
}

} // namespace CryMMD
