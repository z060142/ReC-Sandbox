// CryMMD runtime plugin - console commands of the MMD Model component and the `mmd_record` job.
//
// Every command takes an optional entity name as its last argument; without one it acts on the MMD Model selected in
// the editor (ERF_SELECTED on the component's render node), else on the only / first MMD Model of the level.
// Transport commands (play, pause, stop, seek, record) change the running state only. Commands that change a saved property (speed,
// loop, physics, shadow, outline, parts, attach, group, music, light) run as one edit of the editor's host (CSavedEdit): in
// Sandbox one undo step and the objects marked modified, so Save keeps them - as an edit in the MMD Tool pane.
#include "StdAfx.h"
#include "MmdModelCommands.h"
#include "MmdModelComponent.h"
#include "MmdClothProbe.h"
#include "MmdJson.h"
#include "MmdRecorder.h"

#include <CryAnimation/IAttachment.h>
#include <CryRenderer/IRenderer.h>
#include <CryString/CryPath.h>
#include <CrySystem/ConsoleRegistration.h>
#include <CryCore/Platform/CryWindows.h>
#include <DefaultComponents/Cameras/CameraComponent.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace CryMMD
{
namespace
{

bool IsSelected(CMmdModelComponent* p)
{
	IEntity* pEnt = p->GetEntity();
	if (p->Slot() < 0)
		return false;
	IRenderNode* pNode = pEnt->GetSlotRenderNode(p->Slot());
	return pNode && (pNode->GetRndFlags() & ERF_SELECTED) != 0;
}

//! The model a command acts on: by entity name, else the selected one, else the first.
CMmdModelComponent* FindModel(const char* name)
{
	auto& all = CMmdModelComponent::Instances();
	if (name && *name)
	{
		for (CMmdModelComponent* p : all)
			if (!stricmp(p->GetEntity()->GetName(), name))
				return p;
		CryLogAlways("[CryMMD] no MMD Model on an entity named '%s'", name);
		return nullptr;
	}
	for (CMmdModelComponent* p : all)
		if (IsSelected(p))
			return p;
	if (all.empty())
		CryLogAlways("[CryMMD] no MMD Model in the level");
	return all.empty() ? nullptr : all.front();
}

//! one console command's change of saved properties: through the editor's host (EditorMMD: undo step, object modified), alone
//! without one (launcher). Touch each model before its properties change.
class CSavedEdit
{
public:
	explicit CSavedEdit(const char* what) : m_pHost(CCryMMDPlugin::Get()->EditHost())
	{
		if (m_pHost)
			m_pHost->BeginSavedEdit(what);
	}
	~CSavedEdit()
	{
		if (m_pHost)
			m_pHost->EndSavedEdit();
	}
	void Touch(CMmdModelComponent* p)
	{
		if (m_pHost && p)
			m_pHost->BeforeSavedChange(*p->GetEntity());
	}
	//! The model and every member of its group (group-wide settings: speed, loop).
	void TouchGroup(CMmdModelComponent* p)
	{
		if (!p)
			return;
		const std::vector<CMmdModelComponent*> members = p->GroupName()[0] ? CMmdModelComponent::GroupMembers(p->GroupName()) : std::vector<CMmdModelComponent*>();
		if (members.empty())
			Touch(p);
		for (CMmdModelComponent* m : members)
			Touch(m);
	}

private:
	IMmdEditHost* m_pHost;
};

//! Entity name argument at index i (optional).
const char* NameArg(IConsoleCmdArgs* pArgs, int i)
{
	return pArgs->GetArgCount() > i ? pArgs->GetArg(i) : nullptr;
}

void CmdPlay(IConsoleCmdArgs* a)
{
	if (auto* p = FindModel(NameArg(a, 1)))
	{
		if (p->Play())
			CryLogAlways("[CryMMD] %s: play from %.1f", p->GetEntity()->GetName(), p->PendingFrame());
		else
			CryLogAlways("[CryMMD] %s: already playing (at %.1f)", p->GetEntity()->GetName(), p->PendingFrame());
	}
}
void CmdPause(IConsoleCmdArgs* a)  { if (auto* p = FindModel(NameArg(a, 1))) { p->Pause(); CryLogAlways("[CryMMD] %s: paused at %.1f", p->GetEntity()->GetName(), p->PendingFrame()); } }
void CmdStop(IConsoleCmdArgs* a)   { if (auto* p = FindModel(NameArg(a, 1))) p->Stop(); }
void CmdReset(IConsoleCmdArgs* a)  { if (auto* p = FindModel(NameArg(a, 1))) p->ResetPhysics(); }
void CmdRebuild(IConsoleCmdArgs* a) { if (auto* p = FindModel(NameArg(a, 1))) p->RequestRebuild(); }
void CmdRopes(IConsoleCmdArgs* a)
{
	// "mmd_ropes stick [entity]" - test aid for the paused-rope watchdog (ropes laid out sideways and held until the next reset)
	const bool stick = a->GetArgCount() >= 2 && !stricmp(a->GetArg(1), "stick");
	const int  nameArg = stick ? 2 : 1;
	for (CMmdModelComponent* p : CMmdModelComponent::Instances())
		if (a->GetArgCount() <= nameArg || !stricmp(p->GetEntity()->GetName(), a->GetArg(nameArg)))
		{
			if (ICharacterInstance* pChar = p->GetEntity()->GetCharacter(p->Slot()))
				pChar->FinishAnimationComputations();
			if (stick)
				p->Sim().StickRopesSideways(p->GetEntity()->GetSlotWorldTM(p->Slot()));
			else
				p->Sim().LogRopes(p->GetEntity()->GetName(), p->GetEntity()->GetSlotWorldTM(p->Slot()));
		}
}

void CmdStatus(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		for (CMmdModelComponent* p : CMmdModelComponent::Instances())
			CryLogAlways("[CryMMD] status %s", p->Status().c_str());
		if (CMmdModelComponent::Instances().empty())
			CryLogAlways("[CryMMD] status: no MMD Model in the level");
		return;
	}
	if (auto* p = FindModel(a->GetArg(1)))
		CryLogAlways("[CryMMD] status %s", p->Status().c_str());
}

void CmdSeek(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_seek <frame> [entity]");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		p->SeekTo((float)atof(a->GetArg(1)));
		CryLogAlways("[CryMMD] %s: seek %s", p->GetEntity()->GetName(), a->GetArg(1));
	}
}

void CmdSpeed(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_speed <x> [entity]");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		// the Speed property as the MMD Tool sets it (the whole group), saved
		CSavedEdit edit("MMD speed");
		edit.TouchGroup(p);
		CCryMMDPlugin::Get()->ModelCommand(*p->GetEntity(), EMmdModelCommand::SetSpeed, (float)atof(a->GetArg(1)), 0u);
	}
}

void CmdShadow(IConsoleCmdArgs* a)
{
	// the Rendering > Cast Shadows property (saved with the level, as an inspector edit)
	static const char* const names[] = { "none", "low", "medium", "high", "veryhigh" };
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_shadow <none|low|medium|high|veryhigh|0-4> [entity]");
		return;
	}
	int spec = -1;
	for (int i = 0; i < 5; ++i)
		if (!stricmp(a->GetArg(1), names[i]))
			spec = i;
	if (spec < 0 && a->GetArg(1)[0] >= '0' && a->GetArg(1)[0] <= '4' && !a->GetArg(1)[1])
		spec = a->GetArg(1)[0] - '0';
	if (spec < 0)
	{
		CryLogAlways("[CryMMD] mmd_shadow: unknown value '%s'", a->GetArg(1));
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		CSavedEdit edit("MMD cast shadows");
		edit.Touch(p);
		p->SetCastShadowSpec(EMmdShadowSpec(spec));
	}
}

void CmdOutline(IConsoleCmdArgs* a)
{
	// the Rendering > Outline property (saved with the level, as an inspector edit). 0 / 1: off / inside.
	static const char* const names[] = { "off", "inside", "outside" };
	int mode = -1;
	if (a->GetArgCount() >= 2)
	{
		for (int i = 0; i < 3; ++i)
			if (!stricmp(a->GetArg(1), names[i]) || (a->GetArg(1)[0] == char('0' + i) && !a->GetArg(1)[1]))
				mode = i;
	}
	if (mode < 0)
	{
		CryLogAlways("mmd_outline <off|inside|outside> [entity]   (or 0 | 1 | 2)");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		CSavedEdit edit("MMD outline");
		edit.Touch(p);
		p->SetOutline(EMmdOutlineMode(mode));
	}
}

void CmdOutlineWidth(IConsoleCmdArgs* a)
{
	// the Rendering > Outline Width property (scale of both outline modes' line width)
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_outlinewidth <scale> [entity]   (1 = default, about 1.2 px at 1080 lines for PMX edge 1)");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		CSavedEdit edit("MMD outline width");
		edit.Touch(p);
		p->SetOutlineWidth((float)atof(a->GetArg(1)));
	}
}

void CmdMorph(IConsoleCmdArgs* a)
{
	// runtime override of a material / group morph weight (not saved); the dance's own weights apply again after "off"
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_morph list [entity] | mmd_morph clear [entity] | mmd_morph <morph> <weight|off> [entity]   (material and group "
		             "morphs that reach material morphs: id, PMX name or PMX index; vertex / UV morphs: id)");
		return;
	}
	const char* what = a->GetArg(1);
	const bool  list = !stricmp(what, "list"), clear = !stricmp(what, "clear");
	auto* p = FindModel(NameArg(a, list || clear ? 2 : 3));
	if (!p)
		return;
	CMmdMaterialMorphs& mm = p->MaterialMorphs();
	const char* ent = p->GetEntity()->GetName();
	if (list)
	{
		const string uv = p->DescribeUvMorphs();
		if (mm.Empty() && uv.empty())
		{
			CryLogAlways("[CryMMD] %s: no material or UV morphs (none in the PMX, or imported by an older version: re-import / Rebuild)", ent);
			return;
		}
		const string text = (mm.Empty() ? string() : mm.Describe()) + uv;
		CryLogAlways("[CryMMD] %s: material / UV morphs", ent);
		for (int start = 0, end; start < (int)text.length(); start = end + 1)
		{
			end = (int)text.find('\n', start);
			if (end < 0)
				end = (int)text.length();
			CryLogAlways("%s", text.substr(start, end - start).c_str());
		}
		return;
	}
	if (clear)
	{
		mm.ClearOverrides();
		p->ClearFrameMorphOverrides();
		CryLogAlways("[CryMMD] %s: morph overrides cleared", ent);
		return;
	}
	if (a->GetArgCount() < 3)
	{
		CryLogAlways("mmd_morph <morph> <weight|off> [entity]");
		return;
	}
	string msg;
	const bool off = !stricmp(a->GetArg(2), "off");
	const float w = (float)atof(a->GetArg(2));
	// a material / group morph first, else a vertex / UV morph by id (its weight joint in the pose)
	bool ok = !mm.Empty() && (off ? mm.ClearOverride(what, msg) : mm.SetOverride(what, w, msg));
	bool frame = false;
	if (!ok)
	{
		if (off)
		{
			frame = ok = p->ClearFrameMorphOverride(what);
			if (!ok)
				msg.Format("no override for '%s'", what);
		}
		else
			frame = ok = p->SetFrameMorphOverride(what, w, msg);
	}
	if (!ok)
		CryLogAlways("[CryMMD] %s: %s", ent, msg.c_str());
	else
		CryLogAlways("[CryMMD] %s: %s morph %s %s", ent, frame ? "vertex / UV" : "material", what, off ? "back to the dance" : a->GetArg(2));
}

void CmdPart(IConsoleCmdArgs* a)
{
	// part switches (saved with the entity: MMD Model > Parts > Hidden)
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_part list [entity] | mmd_part <part> on|off [entity] | mmd_part all on [entity]   (part: key, name or attachment; "
		             "toggle parts: on = shown = the morph not applied)");
		return;
	}
	const char* what = a->GetArg(1);
	const bool  list = !stricmp(what, "list");
	auto* p = FindModel(NameArg(a, list ? 2 : 3));
	if (!p)
		return;
	const char* ent = p->GetEntity()->GetName();
	if (list)
	{
		const std::string text = p->Parts().Describe();
		CryLogAlways("[CryMMD] %s: %d parts, hidden '%s'", ent, int(p->Parts().Parts().size()), p->PartsHidden());
		for (size_t start = 0, end; start < text.size(); start = end + 1)
		{
			end = text.find('\n', start);
			if (end == std::string::npos)
				end = text.size();
			CryLogAlways("%s", text.substr(start, end - start).c_str());
		}
		return;
	}
	if (a->GetArgCount() < 3 || (stricmp(a->GetArg(2), "on") && stricmp(a->GetArg(2), "off")))
	{
		CryLogAlways("mmd_part <part> on|off [entity]");
		return;
	}
	const bool on = !stricmp(a->GetArg(2), "on");
	if (stricmp(what, "all") && p->Parts().Find(what) < 0)
	{
		CryLogAlways("[CryMMD] %s: no part '%s' (mmd_part list)", ent, what);
		return;
	}
	CSavedEdit edit("MMD Model part");   // saved as an MMD Tool switch
	edit.Touch(p);
	if (!stricmp(what, "all"))
	{
		p->SetPartsHidden("");
		CryLogAlways("[CryMMD] %s: every part shown", ent);
		return;
	}
	// a toggle part is "on" when the model looks as authored (its morph not applied), as every other part
	string msg;
	if (!p->SetPartOff(what, !on, msg))
		CryLogAlways("[CryMMD] %s: %s", ent, msg.c_str());
	else
		CryLogAlways("[CryMMD] %s: part %s %s (hidden '%s')", ent, what, on ? "on" : "off", p->PartsHidden());
}

void CmdAttach(IConsoleCmdArgs* a)
{
	// outside parent (saved with the entity: MMD Model > Attach)
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_attach <model> <target|none> [bone] [x y z [rx ry rz]] [keep]   (bone: joint or PMX name, default the right hand; "
		             "offset metres / degrees in the bone's frame; keep: the offset that keeps the model where it is now) | mmd_attach <model>: the state");
		return;
	}
	IEntity* pEnt = gEnv->pEntitySystem->FindEntityByName(a->GetArg(1));
	CMmdModelComponent* p = pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
	if (!p)
	{
		CryLogAlways("[CryMMD] no MMD Model on an entity named '%s'", a->GetArg(1));
		return;
	}
	if (a->GetArgCount() == 2)
	{
		const SMmdAttachParams& s = p->AttachParams();
		CryLogAlways("[CryMMD] %s: %s", pEnt->GetName(), !s.target.c_str()[0] ? "not attached"
		             : string().Format("attached to %s:%s offset (%.4f %.4f %.4f) m (%.2f %.2f %.2f) deg, %s", s.target.c_str(), s.bone.c_str(),
		                               s.position.x, s.position.y, s.position.z, s.rotation.x, s.rotation.y, s.rotation.z,
		                               p->AttachFollowing() ? "following" : ("not following: " + p->AttachMessage()).c_str()).c_str());
		return;
	}
	bool keep = false;
	std::vector<string> rest;
	for (int i = 3; i < a->GetArgCount(); ++i)
	{
		if (!stricmp(a->GetArg(i), "keep"))
			keep = true;
		else
			rest.push_back(a->GetArg(i));
	}
	string bone;
	size_t first = 0;
	if (!rest.empty())
	{
		char* end = nullptr;
		strtod(rest[0].c_str(), &end);
		if (!end || *end)   // not a number: the bone
			bone = rest[first++];
	}
	float off[6] = { 0, 0, 0, 0, 0, 0 };
	const size_t nums = rest.size() - first;
	if (nums != 0 && nums != 3 && nums != 6)
	{
		CryLogAlways("mmd_attach <model> <target> [bone] [x y z [rx ry rz]] [keep]");
		return;
	}
	for (size_t i = 0; i < nums; ++i)
		off[i] = (float)atof(rest[first + i].c_str());
	string msg;
	CSavedEdit edit("MMD attach");
	edit.Touch(p);
	p->SetAttach(a->GetArg(2), bone.c_str(), off, keep, msg);
	CryLogAlways("[CryMMD] %s: %s", pEnt->GetName(), msg.c_str());
}

void CmdLoop(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_loop <0|1> [entity]");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		// the Loop property as the MMD Tool sets it (the whole group), saved
		CSavedEdit edit("MMD loop");
		edit.TouchGroup(p);
		CCryMMDPlugin::Get()->ModelCommand(*p->GetEntity(), EMmdModelCommand::SetLoop, atoi(a->GetArg(1)) != 0 ? 1.0f : 0.0f, 0u);
	}
}

void CmdSource(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_source <pmx> [entity]");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
		p->SetSourcePmx(a->GetArg(1));
}

//! mmd_physics <all|hair|sheets|jiggle|ropes|off|on> <0|1> [entity]
void CmdPhysics(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 3)
	{
		CryLogAlways("mmd_physics <all|hair|sheets|jiggle|ropes> <0|1> [entity]   (all 0 = secondary motion off)");
		return;
	}
	auto* p = FindModel(NameArg(a, 3));
	if (!p)
		return;
	const std::string g = a->GetArg(1);
	const bool        on = atoi(a->GetArg(2)) != 0;
	uint32 groups = p->Groups();
	bool   physicsOn = p->PhysicsOn();
	uint32 bit = 0;
	if (g == "hair") bit = eMmdGroup_Hair;
	else if (g == "sheets") bit = eMmdGroup_Sheets;
	else if (g == "jiggle") bit = eMmdGroup_Jiggle;
	else if (g == "ropes") bit = eMmdGroup_Ropes;
	if (g == "all")
		physicsOn = on;
	else if (bit)
		groups = on ? (groups | bit) : (groups & ~bit);
	else
	{
		CryLogAlways("[CryMMD] mmd_physics: unknown group '%s'", g.c_str());
		return;
	}
	{
		// the Physics properties as the MMD Tool sets them, saved
		CSavedEdit edit("MMD physics");
		edit.Touch(p);
		p->Command(EMmdModelCommand::SetPhysics, physicsOn ? 1.0f : 0.0f, groups);   // eMmdGroup_* bits = eMmdModelGroup_* bits
	}
	CryLogAlways("[CryMMD] %s: physics %s, groups %x", p->GetEntity()->GetName(), physicsOn ? "on" : "off", groups);
}

//! Spawns once the level is ready (a +mmd_spawn on the launcher command line runs before the level is loaded).
class CSpawnJob : public CJob
{
public:
	CSpawnJob(const std::string& cdf, const std::string& motion, const std::string& name, const std::string& pmx, bool play, bool physics, bool hasAt, const Vec3& at, float yaw,
	          const std::string& camera, const std::string& group, float offset, const std::string& light)
		: m_cdf(cdf), m_motion(motion), m_name(name), m_pmx(pmx), m_camera(camera), m_group(group), m_light(light), m_play(play), m_physics(physics), m_hasAt(hasAt), m_at(at),
		m_yaw(yaw), m_offset(offset) {}
	const char* Name() const override              { return "mmd_spawn"; }
	bool        ManagesVClothMode() const override { return false; }
	bool Update(float) override
	{
		if (!IsLevelReady() || !gEnv->pEntitySystem)
			return false;
		Vec3 at = m_at;
		if (!m_hasAt)
		{
			const float size = float(gEnv->p3DEngine->GetTerrainSize());
			at = Vec3(size * 0.5f, size * 0.5f, gEnv->p3DEngine->GetTerrainElevation(size * 0.5f, size * 0.5f));
		}
		SEntitySpawnParams sp;
		sp.sName = m_name.c_str();
		sp.vPosition = at;
		sp.qRotation = Quat::CreateRotationZ(DEG2RAD(m_yaw));
		sp.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE;
		IEntity* pEnt = gEnv->pEntitySystem->SpawnEntity(sp);
		if (!pEnt)
		{
			CryLogAlways("[CryMMD] mmd_spawn: SpawnEntity failed");
			return true;
		}
		CMmdModelComponent* p = pEnt->GetOrCreateComponent<CMmdModelComponent>();
		if (!m_pmx.empty())
			p->SetSourcePmx(m_pmx.c_str());
		if (!m_group.empty())
			p->SetGroup(m_group.c_str());
		if (m_offset != 0.0f)
			p->SetGroupOffset(m_offset);
		p->Configure(m_cdf.c_str(), m_motion.c_str(), m_play);
		if (!m_physics)
			p->SetGroups(p->Groups(), false);
		if (!m_camera.empty())
			p->SetCameraMotion(m_camera.c_str());
		if (!m_light.empty())
			p->SetLightMotion(m_light.c_str());
		CryLogAlways("[CryMMD] mmd_spawn: %s at %.2f,%.2f,%.2f yaw %.1f%s%s%s", m_name.c_str(), at.x, at.y, at.z, m_yaw, m_physics ? "" : " (secondary motion off)",
		             m_camera.empty() ? "" : ", camera ", m_camera.c_str());
		return true;
	}

private:
	std::string m_cdf, m_motion, m_name, m_pmx, m_camera, m_group, m_light;
	bool        m_play, m_physics, m_hasAt;
	Vec3        m_at;
	float       m_yaw;
	float       m_offset;
};

//! mmd_spawn <cdf> [motion|none] [name] [play:0|1] [at:x,y,z] [yaw:deg] - an entity with an MMD Model (not saved).
void CmdSpawn(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_spawn <cdf> [motion|none] [name] [play:0|1] [physics:0|1] [at:x,y,z] [yaw:deg] [pmx:path] [camera:<.mmdcam>] [light:<.mmdlight>] [group:<name>] [offset:<frames>]");
		return;
	}
	std::string motion, name = "mmd_model", pmx, camera, group, light;
	float       offset = 0.0f;
	bool        play = true, physics = true;
	Vec3        at(ZERO);
	bool        hasAt = false;
	float       yaw = 0.0f;
	int         positional = 0;
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* s = a->GetArg(i);
		if (!strncmp(s, "play:", 5))
			play = atoi(s + 5) != 0;
		else if (!strncmp(s, "physics:", 8))
			physics = atoi(s + 8) != 0;
		else if (!strncmp(s, "at:", 3))
		{
			const std::vector<std::string> v = SplitList(s + 3);
			if (v.size() == 3)
				at = Vec3((float)atof(v[0].c_str()), (float)atof(v[1].c_str()), (float)atof(v[2].c_str())), hasAt = true;
		}
		else if (!strncmp(s, "yaw:", 4))
			yaw = (float)atof(s + 4);
		else if (!strncmp(s, "pmx:", 4))
			pmx = s + 4;
		else if (!strncmp(s, "camera:", 7))
			camera = s + 7;
		else if (!strncmp(s, "light:", 6))
			light = s + 6;
		else if (!strncmp(s, "group:", 6))
			group = s + 6;
		else if (!strncmp(s, "offset:", 7))
			offset = (float)atof(s + 7);
		else if (positional == 0)
			motion = (!stricmp(s, "none") || !strcmp(s, "-")) ? "" : s, ++positional;
		else if (positional == 1)
			name = s, ++positional;
	}
	CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CSpawnJob(a->GetArg(1), motion, name, pmx, play, physics, hasAt, at, yaw, camera, group, offset, light)));
	CryLogAlways("[CryMMD] queued mmd_spawn %s", name.c_str());
}

// ---------------------------------------------------------------------------------------------
// Group dance: mmd_group

//! mmd_group <group> watch <seconds>: the largest drawn-frame spread of the group's playing members over the time (queued; one line).
class CGroupWatchJob : public CJob
{
public:
	CGroupWatchJob(const std::string& group, float seconds) : m_group(group), m_sec(seconds) {}
	const char* Name() const override              { return "mmd_group watch"; }
	bool        ManagesVClothMode() const override { return false; }
	bool Update(float) override
	{
		if (m_start.GetValue() == 0)
			m_start = gEnv->pTimer->GetAsyncTime();
		int         members = 0;
		const float spread = CMmdModelComponent::GroupSpread(m_group.c_str(), &members);
		m_max = std::max(m_max, spread);
		m_sum += spread;
		++m_frames;
		if ((gEnv->pTimer->GetAsyncTime() - m_start).GetSeconds() < m_sec)
			return false;
		CryLogAlways("[CryMMD] group '%s' watch: %d models, %d frames, drawn-frame spread max %.5f mean %.5f frames", m_group.c_str(), members, m_frames, m_max,
		             m_frames ? m_sum / m_frames : 0.0);
		return true;
	}

private:
	std::string m_group;
	float       m_sec;
	CTimeValue  m_start;
	float       m_max = 0.0f;
	double      m_sum = 0.0;
	int         m_frames = 0;
};

void LogGroup(const char* group)
{
	int         members = 0;
	const float spread = CMmdModelComponent::GroupSpread(group, &members);
	CryLogAlways("[CryMMD] group '%s': %d models, drawn-frame spread %.5f frames", group, members, spread);
	for (CMmdModelComponent* p : CMmdModelComponent::GroupMembers(group))
		CryLogAlways("[CryMMD]   %s: %s, drawn %.3f (clock %.3f) / %d, offset %.2f -> motion frame %.3f, %s%s", p->GetEntity()->GetName(),
		             p->CdfPath(), p->ShownFrame(), p->CurrentFrame(), p->EndFrame(), p->GroupOffset(), p->LocalFrame(p->ShownFrame()),
		             p->IsRunning() ? (p->IsPlaying() ? "playing" : "paused") : "loading", p->IsResetting() ? " (reset)" : "");
}

//! mmd_group <group> <verb> ...: see the command's help (RegisterMmdModelCommands).
void CmdGroup(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 3)
	{
		// the groups in the level
		std::vector<std::string> seen;
		for (CMmdModelComponent* p : CMmdModelComponent::Instances())
			if (p->GroupName()[0] && std::find_if(seen.begin(), seen.end(), [p](const std::string& s) { return !stricmp(s.c_str(), p->GroupName()); }) == seen.end())
				seen.push_back(p->GroupName());
		if (seen.empty())
			CryLogAlways("[CryMMD] mmd_group: no group in the level. mmd_group <group> join <entity ...|*> makes one.");
		for (const std::string& g : seen)
			LogGroup(g.c_str());
		return;
	}
	const string group = a->GetArg(1), verb = a->GetArg(2);
	const auto   arg = [a](int i) { return a->GetArgCount() > i ? a->GetArg(i) : ""; };
	const std::vector<CMmdModelComponent*> members = CMmdModelComponent::GroupMembers(group.c_str());
	if (verb == "join" || verb == "leave")
	{
		// join <entity ...> | join *  (every MMD Model); leave <entity ...> | leave * (every member)
		const bool join = verb == "join";
		int        n = 0;
		CSavedEdit edit(join ? "Join MMD group" : "Leave MMD group");
		for (CMmdModelComponent* p : CMmdModelComponent::Instances())
		{
			bool named = false;
			for (int i = 3; i < a->GetArgCount(); ++i)
				named |= !strcmp(a->GetArg(i), "*") || !stricmp(a->GetArg(i), p->GetEntity()->GetName());
			if (!named || (!join && stricmp(p->GroupName(), group.c_str())))
				continue;
			edit.Touch(p);
			p->SetGroup(join ? group.c_str() : "");
			++n;
		}
		CryLogAlways("[CryMMD] mmd_group %s: %d model(s) %s", group.c_str(), n, join ? "joined" : "left");
		return;
	}
	if (verb == "watch")
	{
		// queued in order with the other jobs (the members may not exist yet when a script queues it)
		CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CGroupWatchJob(group.c_str(), (float)atof(arg(3)))));
		return;
	}
	if (members.empty())
	{
		CryLogAlways("[CryMMD] mmd_group: no model in group '%s' (mmd_group %s join <entity ...|*>)", group.c_str(), group.c_str());
		return;
	}
	CMmdModelComponent* pLead = members.front();
	if (verb == "status")
		LogGroup(group.c_str());
	else if (verb == "play")
		pLead->GroupCommand(EMmdModelCommand::Play, 0.0f);
	else if (verb == "pause")
		pLead->GroupCommand(EMmdModelCommand::Pause, 0.0f);
	else if (verb == "stop")
		pLead->GroupCommand(EMmdModelCommand::Stop, 0.0f);
	else if (verb == "reset")
		pLead->GroupCommand(EMmdModelCommand::ResetPhysics, 0.0f);
	else if (verb == "seek")
		pLead->GroupCommand(EMmdModelCommand::Seek, (float)atof(arg(3)));
	else if (verb == "speed" || verb == "loop" || verb == "start")
	{
		// saved properties of every member (Speed / Loop / Start Frame), one undo step
		CSavedEdit edit(verb == "speed" ? "MMD group speed" : verb == "loop" ? "MMD group loop" : "MMD group start frame");
		for (CMmdModelComponent* p : members)
			edit.Touch(p);
		if (verb == "speed")
			pLead->GroupCommand(EMmdModelCommand::SetSpeed, (float)atof(arg(3)));
		else if (verb == "loop")
			pLead->GroupCommand(EMmdModelCommand::SetLoop, (float)atoi(arg(3)));
		else
			pLead->GroupCommand(EMmdModelCommand::SetStartFrame, (float)atof(arg(3)));
	}
	else if (verb == "offset")
	{
		// offset <frames> <entity>
		CSavedEdit edit("MMD group offset");
		for (CMmdModelComponent* p : members)
			if (!stricmp(p->GetEntity()->GetName(), arg(4)))
			{
				edit.Touch(p);
				p->SetGroupOffset((float)atof(arg(3)));
			}
	}
	else if (verb == "stagger")
	{
		// stagger <frames>: offsets 0, f, 2f, ... in the order of the members (a canon)
		CSavedEdit edit("MMD group offsets");
		const float step = (float)atof(arg(3));
		for (size_t i = 0; i < members.size(); ++i)
		{
			edit.Touch(members[i]);
			members[i]->SetGroupOffset(step * float(i));
		}
	}
	else if (verb == "dance")
	{
		// dance <name>: every member plays anim/<name>.caf of its own model (each model has its own bake of a dance; the MMD Tool's
		// Group button bakes a missing one, the launcher cannot)
		int set = 0;
		CSavedEdit edit("MMD group dance");
		for (CMmdModelComponent* p : members)
		{
			const string caf = PathUtil::GetPathWithoutFilename(string(p->ModelProperty())) + "anim/" + arg(3) + ".caf";
			if (!gEnv->pCryPak->IsFileExist(caf.c_str()))
			{
				CryLogAlways("[CryMMD] mmd_group dance: %s has no %s (bake the dance for its model: MMD Tool > Group, or import the VMD onto it)",
				             p->GetEntity()->GetName(), caf.c_str());
				continue;
			}
			edit.Touch(p);
			p->SetMotion(caf.c_str(), false);
			++set;
		}
		CryLogAlways("[CryMMD] mmd_group %s dance %s: %d of %d models", group.c_str(), arg(3), set, int(members.size()));
	}
	else
		CryLogAlways("[CryMMD] mmd_group: unknown verb '%s'", verb.c_str());
}

//! An engine screenshot. In the launcher the default display context is the window; in Sandbox the viewports have their
//! own swap-chain contexts keyed by their window handle (EditorCommon RenderViewport.cpp:1656) and the default one has
//! no presented back buffer: there the visible native windows of the process are tried, largest first.
bool MmdScreenShot(const char* file)
{
	if (gEnv->pRenderer->ScreenShot(file))
		return true;
	if (!gEnv->IsEditor())
		return false;
	struct SCand { HWND h; long area; };
	std::vector<SCand> cands;
	const DWORD pid = GetCurrentProcessId();
	auto collect = [](HWND h, LPARAM lp) -> BOOL
	{
		std::vector<SCand>& v = *reinterpret_cast<std::vector<SCand>*>(lp);
		RECT r;
		if (IsWindowVisible(h) && GetClientRect(h, &r) && r.right > 64 && r.bottom > 64)
			v.push_back({ h, long(r.right) * long(r.bottom) });
		return TRUE;
	};
	struct SCtx { DWORD pid; std::vector<SCand>* v; BOOL (*fn)(HWND, LPARAM); };
	SCtx ctx = { pid, &cands, collect };
	EnumWindows([](HWND h, LPARAM lp) -> BOOL
	{
		SCtx& c = *reinterpret_cast<SCtx*>(lp);
		DWORD wp = 0;
		GetWindowThreadProcessId(h, &wp);
		if (wp == c.pid && IsWindowVisible(h))
			EnumChildWindows(h, c.fn, reinterpret_cast<LPARAM>(c.v));
		return TRUE;
	}, reinterpret_cast<LPARAM>(&ctx));
	std::sort(cands.begin(), cands.end(), [](const SCand& a, const SCand& b) { return a.area > b.area; });
	for (const SCand& c : cands)
	{
		SDisplayContextKey key;
		key.key = static_cast<CRY_HWND>(c.h);
		if (gEnv->pRenderer->ScreenShot(file, key))
			return true;
	}
	return false;
}

//! mmd_shot <file.png> - an engine screenshot of the next frame (also of the editor viewport).
void CmdShot(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_shot <file.png>");
		return;
	}
	const bool ok = MmdScreenShot(a->GetArg(1));
	CryLogAlways("[CryMMD] shot %s -> %s", a->GetArg(1), ok ? "saved" : "FAILED");
}

// ---------------------------------------------------------------------------------------------
// mmd_record: samples of a playing MMD Model in the mmd_phys dump format (for the offline checks)

struct SRecordParams
{
	std::string              out;
	std::string              entity;
	int                      first = 0;
	int                      last = -1;         //!< -1 = end of the motion
	int                      clothStep = 0;     //!< VCloth particles every n-th sampled frame (0 = none)
	std::vector<std::string> joints;
	std::vector<int>         shots;
	std::string              shotDir, shotPrefix = "comp";
	std::string              cam;               //!< "" = leave the camera alone; front / back / q34 = follow the model; px,py,pz@tx,ty,tz = fixed
	float                    camDist = 0.0f;    //!< 0 = from the bounding box
	float                    camFov = 40.0f;    //!< vertical field of view of the camera (degrees)
	int                      rewindAt = -1, rewindTo = 0;
	float                    timeoutSec = 900.0f;
	//! exec:F@cmd - run a console command once frame F has been sampled (commas in cmd become spaces), e.g. exec:100@mmd_drape,0
	std::vector<std::pair<int, std::string>> execs;
};

class CRecordJob : public CJob, public IMmdModelObserver
{
public:
	explicit CRecordJob(const SRecordParams& p) : m_p(p) {}
	~CRecordJob() override
	{
		if (CMmdModelComponent* pModel = Model())
			if (pModel->Observer() == this)
				pModel->SetObserver(nullptr);
	}
	const char* Name() const override          { return "mmd_record"; }
	bool        ManagesVClothMode() const override { return false; }

	bool Update(float) override
	{
		if (m_start.GetValue() == 0)
			m_start = gEnv->pTimer->GetAsyncTime();
		if ((gEnv->pTimer->GetAsyncTime() - m_start).GetSeconds() > m_p.timeoutSec && !m_done)
		{
			m_error = "timeout";
			m_done = true;
		}
		if (m_done)
			return Write();
		CMmdModelComponent* pModel = Model();
		if (!pModel)
		{
			pModel = FindModel(m_p.entity.c_str());
			if (pModel && pModel->IsRunning())
			{
				m_modelId = pModel->GetEntityId();
				pModel->SetObserver(this);
				m_last = m_p.last >= 0 ? m_p.last : pModel->FrameCount();
				Prepare(*pModel);
				CryLogAlways("[CryMMD] record: %s frames %d..%d -> %s", pModel->GetEntity()->GetName(), m_p.first, m_last, m_p.out.c_str());
			}
		}
		return false;
	}

	void UpdateCamera() override
	{
		CMmdModelComponent* pModel = Model();
		ICharacterInstance* pChar = pModel ? pModel->Character() : nullptr;
		if (m_p.cam.empty() || !pChar)
			return;
		// a fixed world camera (engine screenshots of lighting variants at a fixed view while the display is off)
		Vec3 fixPos, fixTarget;
		if (sscanf(m_p.cam.c_str(), "%f,%f,%f@%f,%f,%f", &fixPos.x, &fixPos.y, &fixPos.z, &fixTarget.x, &fixTarget.y, &fixTarget.z) == 6)
		{
			CCamera cam = gEnv->pSystem->GetViewCamera();
			cam.SetMatrix(Matrix34(Matrix33::CreateRotationVDir((fixTarget - fixPos).GetNormalizedSafe(Vec3(0, 1, 0))), fixPos));
			cam.SetFrustum(cam.GetViewSurfaceX(), cam.GetViewSurfaceZ(), DEG2RAD(m_p.camFov), 0.03f, 1000.0f, cam.GetPixelAspectRatio());
			gEnv->pSystem->SetViewCamera(cam);
			return;
		}
		const ISkeletonPose*    pPose = pChar->GetISkeletonPose();
		const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
		const int32             center = skel.GetJointIDByName("Center");
		Vec3                    follow(ZERO);
		if (center >= 0)
		{
			follow = pPose->GetAbsJointByID(center).t - skel.GetDefaultAbsJointByID(uint32(center)).t;
			follow.z = 0.0f;
		}
		const Matrix34& tm = pModel->GetEntity()->GetWorldTM();
		const Vec3      target = tm * (Vec3(0.0f, 0.0f, 0.95f) + follow);
		Vec3            dir(0, 1, 0.12f);
		if (m_p.cam == "back") dir = Vec3(0, -1, 0.12f);
		else if (m_p.cam == "q34") dir = Vec3(-0.7f, 0.7f, 0.15f);
		dir = Matrix33(tm).TransformVector(dir).GetNormalized();
		const float dist = m_p.camDist > 0.0f ? m_p.camDist : 3.0f;
		const Vec3  pos = target + dir * dist;
		CCamera     cam = gEnv->pSystem->GetViewCamera();
		cam.SetMatrix(Matrix34(Matrix33::CreateRotationVDir((target - pos).GetNormalized()), pos));
		cam.SetFrustum(cam.GetViewSurfaceX(), cam.GetViewSurfaceZ(), DEG2RAD(m_p.camFov), 0.03f, 1000.0f, cam.GetPixelAspectRatio());
		gEnv->pSystem->SetViewCamera(cam);
	}

	// IMmdModelObserver
	void OnPose(CMmdModelComponent& model, float shownFrame) override
	{
		if (m_done)
			return;
		ICharacterInstance* pChar = model.Character();
		if (!pChar)
			return;
		if (m_clothPending != INT_MIN)
			ReadCloth(model);
		if (model.IsResetting())
			return;   // the held reset updates show the same frame
		const int f = int(std::floor(shownFrame + 1e-4f));
		if (m_sampled != INT_MIN && f < m_sampled)
		{
			if (m_rewindDone && !m_rewound)
				m_rewound = true;     // the requested seek back (rewind:a,b): later samples carry "rw": 1
			else
			{
				m_finishing = true;   // a loop or another seek back: the recording ends here
				if (m_clothPending == INT_MIN)
					m_done = true;
				return;
			}
		}
		const bool newFrame = m_sampled == INT_MIN || f != m_sampled;
		if (!newFrame || f < m_p.first)
			return;
		m_sampled = f;
		m_updatesPerFrame = std::max(m_updatesPerFrame, model.UpdatesPerFrame());
		// int64 ticks: a float of the absolute time rounds to 1/4 ms after a few minutes of uptime
		const int64 t = gEnv->pTimer->GetAsyncTime().GetValue();
		if (m_lastPoseTime != 0)
			m_frameSeconds += double(t - m_lastPoseTime) / double(CTimeValue::TIMEVALUE_PRECISION), ++m_frameCount;
		m_lastPoseTime = t;
		SMmdSample s;
		model.Sim().Sample(f, m_jointIds, model.GetEntity()->GetWorldPos(), s);
		s.rewound = m_rewound;
		m_samples.push_back(std::move(s));
		if (m_p.clothStep > 0 && !model.Sim().Cloths().empty() && ((f - m_p.first) % m_p.clothStep == 0 || f >= m_last))
		{
			m_clothPending = f;
			// two updates per frame: this pose comes from the next frame's BeforeSystem step, the render that stepped the cloth
			// for it is the one the render thread finishes now (ReadCloth flushes); one update per frame: read at the next pose
			if (model.UpdatesPerFrame() == 2)
				ReadCloth(model);
		}
		if (!m_shotsTaken.count(f) && std::find(m_p.shots.begin(), m_p.shots.end(), f) != m_p.shots.end())
		{
			m_shotsTaken.insert(f);
			const string file = PathUtil::Make(m_p.shotDir.c_str(), (m_p.shotPrefix + "_f" + std::to_string(f) + ".png").c_str());
			gEnv->pCryPak->MakeDir(m_p.shotDir.c_str());
			const bool ok = MmdScreenShot(file.c_str());
			m_shotFiles.emplace_back(file.c_str(), ok);
			CryLogAlways("[CryMMD] record: shot %s -> %s", file.c_str(), ok ? "saved" : "FAILED");
		}
		for (auto& e : m_p.execs)
			if (!e.second.empty() && f >= e.first)
			{
				CryLogAlways("[CryMMD] record: frame %d: %s", f, e.second.c_str());
				gEnv->pConsole->ExecuteString(e.second.c_str());
				e.second.clear();
			}
		if (m_p.rewindAt >= 0 && !m_rewindDone && f >= m_p.rewindAt)
		{
			m_rewindDone = true;
			model.SeekTo(float(m_p.rewindTo));
			CryLogAlways("[CryMMD] record: rewind %d -> %d", f, m_p.rewindTo);
			return;
		}
		if (f >= m_last && (m_p.rewindAt < 0 || m_rewindDone))
			m_finishing = true;
		if (m_finishing && m_clothPending == INT_MIN)
			m_done = true;
	}

	void OnModelGone() override
	{
		m_error = "the MMD Model was removed while recording";
		m_done = true;
		m_modelId = INVALID_ENTITYID;
	}

private:
	CMmdModelComponent* Model() const
	{
		IEntity* pEnt = m_modelId != INVALID_ENTITYID ? gEnv->pEntitySystem->GetEntity(m_modelId) : nullptr;
		return pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
	}

	void Prepare(CMmdModelComponent& model)
	{
		ICharacterInstance* pChar = model.Character();
		const IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
		if (m_p.joints.empty())
			for (uint32 i = 0; i < skel.GetJointCount(); ++i)
				m_jointIds.push_back(int32(i));
		else
			for (const std::string& n : m_p.joints)
			{
				const int32 id = skel.GetJointIDByName(n.c_str());
				if (id >= 0)
					m_jointIds.push_back(id);
			}
		model.Sim().DescribePhysics(m_desc, model.GetEntity()->GetWorldPos());
	}

	void ReadCloth(CMmdCharSim& sim, int frame)
	{
		// the skinning jobs that step the cloth run with the render thread: finish them before reading
		gEnv->pRenderer->FlushRTCommands(true, true, true);
		ICharacterInstance* pChar = sim.Character();
		for (SMmdSample& s : m_samples)
			if (s.frame == frame && s.cloth.empty())
				for (const std::string& n : sim.Cloths())
				{
					std::vector<Vec3> pts;
					if (IAttachment* pAtt = pChar ? pChar->GetIAttachmentManager()->GetInterfaceByName(n.c_str()) : nullptr)
						ReadVClothParticles(pAtt, pts);
					s.cloth.push_back(std::move(pts));
				}
	}

	void ReadCloth(CMmdModelComponent& model)
	{
		ReadCloth(model.Sim(), m_clothPending);
		m_clothPending = INT_MIN;
		if (m_finishing)
			m_done = true;
	}

	bool Write()
	{
		CMmdModelComponent* pModel = Model();
		if (pModel && pModel->Observer() == this)
			pModel->SetObserver(nullptr);
		CJsonWriter w;
		w.BeginObject();
		w.String("schema", "mmd-engine-phys");
		w.Int("version", 1);
		w.String("source", "mmd_record (MMD Model component)");
		w.String("cdf", pModel ? pModel->CdfPath() : "");
		w.String("error", m_error.c_str());
		w.Bool("physics", true);
		w.Bool("selfStep", pModel ? pModel->SelfStepping() : false);
		w.Bool("editor", gEnv->IsEditor());
		w.Bool("editorGameMode", gEnv->IsEditorGameMode());
		w.Float("frameDt", 1.0 / 30.0);
		w.Float("fixedStep", gEnv->pConsole->GetCVar("t_FixedStep") ? gEnv->pConsole->GetCVar("t_FixedStep")->GetFVal() : 0.0f);
		w.Int("firstFrame", m_p.first);
		w.Int("lastFrame", m_last);
		w.Int("auxCount", pModel ? pModel->Sim().AuxCount() : 0);
		w.Int("extrasColliders", pModel ? pModel->Sim().ExtrasColliders() : 0);
		w.Int("extrasRopes", pModel ? pModel->Sim().ExtrasRopes() : 0);
		w.Int("extrasFailed", pModel ? pModel->Sim().ExtrasFailed() : 0);
		w.Float("stepSecondsTotal", 0.0);
		w.Int("stepCount", 0);
		w.Float("frameSecondsTotal", m_frameSeconds);
		w.Int("updatesPerFrame", m_updatesPerFrame);   // character updates per display frame (mmd_ModelUpdates)
		w.Float("secondUpdateMs", pModel ? pModel->SecondUpdateMs() : 0.0);
		w.Int("frameCount", m_frameCount);
		w.Int("postRopes", pModel ? pModel->Sim().RopeCount() : 0);
		w.Int("postLimitClamps", pModel ? int(pModel->Sim().PostLimitClamps()) : 0);
		w.Int("postCollisionRotations", pModel ? int(pModel->Sim().PostCollisions()) : 0);
		w.Int("pendulums", pModel ? int(pModel->Sim().Pendulums().size()) : 0);
		w.BeginArray("rows");
		if (pModel)
			for (const std::string& n : pModel->Sim().Rows())
				w.String(nullptr, n.c_str());
		w.EndArray();
		w.BeginArray("cloths");
		if (pModel)
			for (const std::string& n : pModel->Sim().Cloths())
				w.String(nullptr, n.c_str());
		w.EndArray();
		{
			char crc[16];
			cry_sprintf(crc, "%08x", pModel ? pModel->Sim().CdfCrc() : 0u);
			w.String("cdfCrc32", crc);
		}
		w.BeginArray("loadMessages");
		w.EndArray();
		w.BeginArray("laterMessages");
		w.EndArray();
		ICharacterInstance* pChar = pModel ? pModel->Character() : nullptr;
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
		w.Null("physicsDescriptionFollows");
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
		std::string out = w.Str();
		const std::string marker = "\"physicsDescriptionFollows\":null";
		const size_t at = out.find(marker);
		if (at != std::string::npos)
			out.replace(at, marker.size(), "\"physicsDescription\":" + (m_desc.Str().empty() ? std::string("null") : m_desc.Str()));
		FILE* f = nullptr;
		bool ok = false;
		if (fopen_s(&f, m_p.out.c_str(), "wb") == 0 && f)
		{
			ok = fwrite(out.data(), 1, out.size(), f) == out.size();
			fclose(f);
		}
		CryLogAlways("[CryMMD] record: wrote %s (%s), %d samples, %.3f ms per sampled frame%s%s", m_p.out.c_str(), ok ? "ok" : "FAILED",
		             int(m_samples.size()), m_frameCount ? 1000.0 * m_frameSeconds / m_frameCount : 0.0, m_error.empty() ? "" : ", error: ", m_error.c_str());
		return true;
	}

	SRecordParams                m_p;
	EntityId                     m_modelId = INVALID_ENTITYID;
	CTimeValue                   m_start;
	std::vector<int32>           m_jointIds;
	std::vector<SMmdSample>      m_samples;
	CJsonWriter                  m_desc;
	int                          m_last = -1;
	int                          m_sampled = INT_MIN;
	int                          m_clothPending = INT_MIN;
	bool                         m_rewound = false, m_rewindDone = false, m_finishing = false, m_done = false;
	std::string                  m_error;
	std::set<int>                m_shotsTaken;
	std::vector<std::pair<std::string, bool>> m_shotFiles;
	double                       m_frameSeconds = 0.0;
	int                          m_updatesPerFrame = 0;
	int64                        m_lastPoseTime = 0;
	int                          m_frameCount = 0;
};

std::vector<int> IntList(const char* value)
{
	std::vector<int> out;
	for (const std::string& s : ListArg(value))
		out.push_back(atoi(s.c_str()));
	return out;
}

//! mmd_record <out.json> [entity:name] [first:N] [last:N] [cloth:N] [joints:a,b|@file] [shots:f,f|@file] [shotdir:dir]
//!            [prefix:p] [cam:front|back|q34|px,py,pz@tx,ty,tz] [dist:m] [fov:deg] [rewind:a,b] [timeout:s]
void CmdRecord(IConsoleCmdArgs* a)
{
	// mmd_record <video file> ... records to a video (MmdRecorder.h); an .json output is the sampler below
	const char* first = a->GetArgCount() > 1 ? a->GetArg(1) : "";
	const size_t len = strlen(first);
	if (len < 5 || stricmp(first + len - 5, ".json") != 0)
	{
		CmdRecordVideo(a);
		return;
	}
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_record <out.json> [entity:name] [first:N] [last:N] [cloth:N] [joints:a,b|@file] [shots:f,f|@file] [shotdir:dir] [prefix:p] [cam:front|back|q34] [dist:m] [rewind:a,b] [exec:F@cmd,args] [timeout:s]");
		return;
	}
	SRecordParams p;
	p.out = a->GetArg(1);
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* s = a->GetArg(i);
		const char* colon = strchr(s, ':');
		if (!colon)
			continue;
		const std::string key(s, colon - s);
		const char* v = colon + 1;
		if (key == "entity")       p.entity = v;
		else if (key == "first")   p.first = atoi(v);
		else if (key == "last")    p.last = atoi(v);
		else if (key == "cloth")   p.clothStep = atoi(v);
		else if (key == "joints")  p.joints = ListArg(v);
		else if (key == "shots")   p.shots = IntList(v);
		else if (key == "shotdir") p.shotDir = v;
		else if (key == "prefix")  p.shotPrefix = v;
		else if (key == "cam")     p.cam = v;
		else if (key == "dist")    p.camDist = (float)atof(v);
		else if (key == "fov")     p.camFov = clamp_tpl((float)atof(v), 5.0f, 120.0f);
		else if (key == "timeout") p.timeoutSec = (float)atof(v);
		else if (key == "rewind")
		{
			const std::vector<std::string> r = SplitList(v);
			if (r.size() == 2)
				p.rewindAt = atoi(r[0].c_str()), p.rewindTo = atoi(r[1].c_str());
		}
		else if (key == "exec")
		{
			const char* at = strchr(v, '@');
			if (at)
			{
				std::string cmd(at + 1);
				std::replace(cmd.begin(), cmd.end(), ',', ' ');
				p.execs.emplace_back(atoi(v), cmd);
			}
		}
	}
	CryLogAlways("[CryMMD] queued mmd_record -> %s", p.out.c_str());
	CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CRecordJob(p)));
}

// ---------------------------------------------------------------------------------------------
// Camera motion: mmd_camera switch, mmd_camrecord dump

//! mmd_camera [0|1|toggle] [entity] - look through the MMD Model's camera motion (editor: EditorMMD moves the viewport onto the
//! entity's MMD Camera; game mode / launcher: the view). Without an argument: prints the state.
void CmdCamera(IConsoleCmdArgs* a)
{
	const char* arg = a->GetArgCount() > 1 ? a->GetArg(1) : "";
	const bool  isSwitch = !strcmp(arg, "0") || !strcmp(arg, "1") || !stricmp(arg, "toggle");
	CMmdModelComponent* p = FindModel(NameArg(a, isSwitch ? 2 : 1));
	if (!p)
		return;
	if (isSwitch)
		p->SetCameraView(!stricmp(arg, "toggle") ? !p->CameraView() : arg[0] == '1');
	else
		CryLogAlways("[CryMMD] %s: camera %s, view %s%s", p->GetEntity()->GetName(), p->HasCamera() ? "loaded" : "none", p->CameraView() ? "MMD camera" : "normal",
		             p->CameraOwner().empty() ? "" : (" (waiting - " + p->CameraOwner() + " has the game view, first by name)").c_str());
}

//! mmd_light [<.mmdlight>|none|on|off] [entity] - the light motion: assign / remove it, enable / disable it; no argument: the state.
void CmdLight(IConsoleCmdArgs* a)
{
	const char* arg = a->GetArgCount() > 1 ? a->GetArg(1) : "";
	// one argument that is no keyword and no file (no '.' or '/'): an entity name - "mmd_light W" prints W's state
	const bool keyword = !stricmp(arg, "on") || !stricmp(arg, "off") || !strcmp(arg, "1") || !strcmp(arg, "0") || !stricmp(arg, "none");
	const bool isFile = strchr(arg, '.') || strchr(arg, '/') || strchr(arg, '\\');
	const bool hasArg = arg[0] != 0 && (keyword || isFile || a->GetArgCount() > 2);
	CMmdModelComponent* p = FindModel(NameArg(a, hasArg ? 2 : 1));
	if (!p)
		return;
	if (hasArg)
	{
		CSavedEdit edit("MMD light");   // Light Motion / Enabled, saved
		edit.Touch(p);
		if (!stricmp(arg, "on") || !stricmp(arg, "off") || !strcmp(arg, "1") || !strcmp(arg, "0"))
			p->SetLightEnabled(!stricmp(arg, "on") || !strcmp(arg, "1"));
		else if (!stricmp(arg, "none"))
			p->SetLightMotion("");
		else
			p->SetLightMotion(arg);
	}
	CryLogAlways("[CryMMD] %s: %s", p->GetEntity()->GetName(), p->LightStatus().c_str());
}

struct SCamRecordParams
{
	std::string out, entity;
	float       first = 0.0f, last = -1.0f;   //!< -1: the camera's last frame
	float       timeoutSec = 900.0f;
	std::string shotDir;                      //!< "": no screenshots; else one per sampled update (video frames)
	std::string shotExt = "jpg";
};

//! Every update of a playing MMD Model with a camera motion: the shown frame, the MMD Camera component's world transform and FOV
//! (what the editor viewport reads), the component's unclamped FOV, and the system view camera of the previous render (what was
//! drawn: in Sandbox edit mode the viewport leaves its camera there; in game the view this plugin set) - all in the entity's
//! space. JSON lines for Tests/py/camref.py compare.
class CCamRecordJob : public CJob
{
public:
	explicit CCamRecordJob(const SCamRecordParams& p) : m_p(p) {}
	const char* Name() const override              { return "mmd_camrecord"; }
	bool        ManagesVClothMode() const override { return false; }

	//! Right before the camera is finalised (after the MMD Model's own BeforeFinalizeCamera step): the view of this frame in game
	//! mode / the launcher, written with the next sample ("gv*", frame "gvF").
	void UpdateCamera() override
	{
		m_gameView = gEnv->pSystem->GetViewCamera().GetMatrix();
		m_gameFov = gEnv->pSystem->GetViewCamera().GetFov();
		m_haveGameView = true;
	}

	bool Update(float) override
	{
		if (m_start.GetValue() == 0)
			m_start = gEnv->pTimer->GetAsyncTime();
		const bool timeout = (gEnv->pTimer->GetAsyncTime() - m_start).GetSeconds() > m_p.timeoutSec;
		CMmdModelComponent* pModel = m_id != INVALID_ENTITYID ? ResolveModel() : nullptr;
		if (!pModel && m_id == INVALID_ENTITYID)
		{
			pModel = FindModel(m_p.entity.c_str());
			if (pModel && pModel->HasCamera())
			{
				m_id = pModel->GetEntityId();
				CryLogAlways("[CryMMD] camrecord: %s -> %s", pModel->GetEntity()->GetName(), m_p.out.c_str());
			}
			else
				pModel = nullptr;
		}
		if (pModel && !timeout && !m_done)
			Sample(*pModel);
		if (timeout || m_done || (m_id != INVALID_ENTITYID && !pModel))
		{
			FILE* f = fopen(m_p.out.c_str(), "wb");
			if (f)
			{
				fwrite(m_text.data(), 1, m_text.size(), f);
				fclose(f);
			}
			CryLogAlways("[CryMMD] camrecord: %d samples -> %s%s%s; %d screenshots failed", m_rows, m_p.out.c_str(), f ? "" : " (cannot write)",
			             timeout ? " (timeout)" : "", m_shotFails);
			return true;
		}
		return false;
	}

private:
	CMmdModelComponent* ResolveModel() const
	{
		IEntity* pEnt = gEnv->pEntitySystem->GetEntity(m_id);
		return pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
	}

	void Sample(CMmdModelComponent& model)
	{
		const float f = model.CameraFrame();
		const float last = m_p.last >= 0.0f ? m_p.last : float(std::max(model.FrameCount(), 0));
		if (f < 0.0f || model.IsResetting())
			return;
		if (m_rows > 0 && f + 1e-4f < m_prevFrame)
		{
			m_done = true;   // looped or sought back: the recording ends
			return;
		}
		const Matrix34 inv = model.GetEntity()->GetWorldTM().GetInverted();
		IEntityComponent* pCam = nullptr;
		{
			DynArray<IEntityComponent*> cams;
			model.GetEntity()->GetComponentsByTypeId("{A4CB0508-5F07-46B4-B6D4-AB76BFD550F4}"_cry_guid, cams);
			for (IEntityComponent* c : cams)
				if (!strcmp(c->GetName(), "MMD Camera"))
					pCam = c;
		}
		const CCamera& view = gEnv->pSystem->GetViewCamera();
		if (f >= m_p.first - 1e-4f && f <= last + 1e-4f)
		{
			char line[2200];
			auto axes = [&inv](const Matrix34& w, Vec3& p, Vec3& x, Vec3& y, Vec3& z) {
				const Matrix34 l = inv * w;
				p = l.GetTranslation();
				x = l.GetColumn0().GetNormalized();
				y = l.GetColumn1().GetNormalized();
				z = l.GetColumn2().GetNormalized();
			};
			Vec3 p, x, y, z, vp, vx, vy, vz, gp, gx, gy, gz;
			axes(pCam ? pCam->GetWorldTransformMatrix() : model.CameraWorld(), p, x, y, z);
			axes(view.GetMatrix(), vp, vx, vy, vz);
			axes(m_gameView, gp, gx, gy, gz);
			const float compFov = pCam ? static_cast<Cry::DefaultComponents::CCameraComponent*>(pCam)->GetFieldOfView().ToRadians() : -1.0f;
			cry_sprintf(line,
				"{\"f\": %.6f, \"p\": [%.7g, %.7g, %.7g], \"x\": [%.7g, %.7g, %.7g], \"y\": [%.7g, %.7g, %.7g], \"z\": [%.7g, %.7g, %.7g], "
				"\"fov\": %.9g, \"compFov\": %.9g, \"comp\": %d, \"playing\": %d, "
				"\"vpF\": %.6f, \"vp\": [%.7g, %.7g, %.7g], \"vx\": [%.7g, %.7g, %.7g], \"vy\": [%.7g, %.7g, %.7g], \"vz\": [%.7g, %.7g, %.7g], \"vfov\": %.9g, "
				"\"gvF\": %.6f, \"gv\": [%.7g, %.7g, %.7g], \"gx\": [%.7g, %.7g, %.7g], \"gy\": [%.7g, %.7g, %.7g], \"gz\": [%.7g, %.7g, %.7g], \"gfov\": %.9g, "
				"\"frameId\": %d}\n",
				f, p.x, p.y, p.z, x.x, x.y, x.z, y.x, y.y, y.z, z.x, z.y, z.z, model.CameraFov(), compFov, pCam ? 1 : 0, model.IsPlaying() ? 1 : 0,
				m_rows > 0 ? m_prevFrame : -1.0f, vp.x, vp.y, vp.z, vx.x, vx.y, vx.z, vy.x, vy.y, vy.z, vz.x, vz.y, vz.z, view.GetFov(),
				m_rows > 0 && m_haveGameView ? m_prevFrame : -1.0f, gp.x, gp.y, gp.z, gx.x, gx.y, gx.z, gy.x, gy.y, gy.z, gz.x, gz.y, gz.z, m_gameFov,
				gEnv->nMainFrameID);
			m_text += line;
			++m_rows;
			if (!m_p.shotDir.empty())
			{
				// the presented back buffer: the render of the previous update - a constant offset of
				// one update, camera and pose of that render belong together
				char name[64];
				cry_sprintf(name, "cam_%06d.%s", m_rows, m_p.shotExt.c_str());
				gEnv->pCryPak->MakeDir(m_p.shotDir.c_str());
				if (!MmdScreenShot(PathUtil::Make(m_p.shotDir.c_str(), name).c_str()))
					++m_shotFails;
			}
		}
		m_prevFrame = f;
		if (f >= last - 1e-4f)
			m_done = true;
	}

	SCamRecordParams m_p;
	EntityId         m_id = INVALID_ENTITYID;
	CTimeValue       m_start;
	std::string      m_text;
	int              m_rows = 0;
	float            m_prevFrame = -1.0f;
	bool             m_done = false;
	int              m_shotFails = 0;
	Matrix34         m_gameView = Matrix34(IDENTITY);
	float            m_gameFov = 0.0f;
	bool             m_haveGameView = false;
};

//! mmd_camrecord <out.jsonl> [entity:name] [first:F] [last:F] [timeout:s]
void CmdCamRecord(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_camrecord <out.jsonl> [entity:name] [first:F] [last:F] [timeout:s] [shotdir:dir] [shotext:jpg|png]");
		return;
	}
	SCamRecordParams p;
	p.out = a->GetArg(1);
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* s = a->GetArg(i);
		if (!strncmp(s, "entity:", 7)) p.entity = s + 7;
		else if (!strncmp(s, "first:", 6)) p.first = (float)atof(s + 6);
		else if (!strncmp(s, "last:", 5)) p.last = (float)atof(s + 5);
		else if (!strncmp(s, "timeout:", 8)) p.timeoutSec = (float)atof(s + 8);
		else if (!strncmp(s, "shotdir:", 8)) p.shotDir = s + 8;
		else if (!strncmp(s, "shotext:", 8)) p.shotExt = s + 8;
	}
	CryLogAlways("[CryMMD] queued mmd_camrecord -> %s", p.out.c_str());
	CCryMMDPlugin::Get()->Enqueue(std::unique_ptr<CJob>(new CCamRecordJob(p)));
}

// ---------------------------------------------------------------------------------------------
// Music: mmd_music*, mmd_musicrecord, mmd_music_decode

//! mmd_music [<file|none>] [entity] - set the Music (a .mmdmusic takes its suggested offset); no argument: the state
void CmdMusic(IConsoleCmdArgs* a)
{
	CMmdModelComponent* p = FindModel(NameArg(a, 2));
	if (!p)
		return;
	if (a->GetArgCount() > 1)
	{
		const char* f = a->GetArg(1);
		CSavedEdit edit("MMD music");
		edit.Touch(p);
		p->SetMusic(!stricmp(f, "none") ? "" : f, true);
	}
	CryLogAlways("[CryMMD] %s: %s", p->GetEntity()->GetName(), p->MusicPlayer().Describe().c_str());
}

void CmdMusicOffset(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_music_offset <frames> [entity]   (positive = the music starts later)");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		CSavedEdit edit("MMD music offset");
		edit.Touch(p);
		p->SetMusicOffset((float)atof(a->GetArg(1)));
		CryLogAlways("[CryMMD] %s: music offset %.2f frames", p->GetEntity()->GetName(), (float)p->MusicParams().offsetFrames);
	}
}

void CmdMusicVolume(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_music_volume <0..1> [entity]");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		CSavedEdit edit("MMD music volume");
		edit.Touch(p);
		p->SetMusicVolume((float)atof(a->GetArg(1)), p->MusicParams().bMute);
	}
}

void CmdMusicMute(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_music_mute <0|1> [entity]");
		return;
	}
	if (auto* p = FindModel(NameArg(a, 2)))
	{
		CSavedEdit edit("MMD music mute");
		edit.Touch(p);
		p->SetMusicVolume((float)p->MusicParams().volume, atoi(a->GetArg(1)) != 0);
	}
}

//! mmd_music_decode <in (game or absolute path)> <out.wav (absolute)> - the Media Foundation decode as the player gets it
void CmdMusicDecode(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 3)
	{
		CryLogAlways("mmd_music_decode <audio file> <out.wav>");
		return;
	}
	std::string audio, err;
	double      off = 0.0;
	if (!MmdResolveMusic(a->GetArg(1), audio, off, err))
	{
		CryLogAlways("[CryMMD] music_decode: %s", err.c_str());
		return;
	}
	SMmdPcm pcm;
	if (!MmdDecodeAudio(audio.c_str(), pcm, err))
	{
		CryLogAlways("[CryMMD] music_decode %s FAILED: %s", audio.c_str(), err.c_str());
		return;
	}
	const bool ok = MmdWriteWav(a->GetArg(2), pcm);
	CryLogAlways("[CryMMD] music_decode %s: %s %d Hz %d ch, %lld frames (%.4f s), first sample stamped %.4f s -> %s%s", audio.c_str(), pcm.format.c_str(),
	             pcm.sampleRate, pcm.channels, (long long)PcmFrames(pcm), PcmSeconds(pcm), pcm.firstTimestamp, a->GetArg(2), ok ? "" : " (cannot write)");
}

struct SMusicRecordParams
{
	std::string out, entity;
	float       timeoutSec = 300.0f;
	float       untilFrame = -1.0f;                     //!< stop once the shown frame reaches it (-1: never)
	std::vector<std::pair<float, std::string>> execs;   //!< seconds after the start -> console command
};

class CMusicRecordJob;
CMusicRecordJob* g_pMusicRecord = nullptr;

//! Every update of the model's music sync: shown frame, target, position, error, action (MmdMusic.cpp writes the line).
class CMusicRecordJob : public CJob, public IMmdMusicRecorder
{
public:
	explicit CMusicRecordJob(const SMusicRecordParams& p) : m_p(p) {}
	~CMusicRecordJob() override
	{
		Detach();
		if (g_pMusicRecord == this)
			g_pMusicRecord = nullptr;
	}
	const char* Name() const override              { return "mmd_musicrecord"; }
	bool        ManagesVClothMode() const override { return false; }
	void        RequestStop()                      { m_stop = true; }

	void OnMusicSample(const char* line) override
	{
		m_text += line;
		++m_rows;
		if (m_p.untilFrame >= 0.0f)
			if (const char* f = strstr(line, "\"f\": "))
				if (atof(f + 5) >= m_p.untilFrame)
					m_stop = true;
	}

	bool Update(float) override
	{
		if (m_start.GetValue() == 0)
			m_start = gEnv->pTimer->GetAsyncTime();
		const float elapsed = (gEnv->pTimer->GetAsyncTime() - m_start).GetSeconds();
		if (m_id == INVALID_ENTITYID)
		{
			if (CMmdModelComponent* p = FindModel(m_p.entity.c_str()))
			{
				m_id = p->GetEntityId();
				p->MusicPlayer().SetRecorder(this);
				CryLogAlways("[CryMMD] musicrecord: %s -> %s", p->GetEntity()->GetName(), m_p.out.c_str());
			}
		}
		while (m_next < m_p.execs.size() && elapsed >= m_p.execs[m_next].first)
		{
			CryLogAlways("[CryMMD] musicrecord: %.2f s: %s", elapsed, m_p.execs[m_next].second.c_str());
			gEnv->pConsole->ExecuteString(m_p.execs[m_next].second.c_str());
			++m_next;
		}
		const bool gone = m_id != INVALID_ENTITYID && !Model();
		if (m_stop || gone || elapsed > m_p.timeoutSec)
		{
			Detach();
			FILE* f = fopen(m_p.out.c_str(), "wb");
			if (f)
			{
				fwrite(m_text.data(), 1, m_text.size(), f);
				fclose(f);
			}
			CryLogAlways("[CryMMD] musicrecord: %d samples -> %s%s%s", m_rows, m_p.out.c_str(), f ? "" : " (cannot write)", elapsed > m_p.timeoutSec ? " (timeout)" : "");
			return true;
		}
		return false;
	}

private:
	CMmdModelComponent* Model() const
	{
		IEntity* pEnt = gEnv->pEntitySystem->GetEntity(m_id);
		return pEnt ? pEnt->GetComponent<CMmdModelComponent>() : nullptr;
	}
	void Detach()
	{
		if (m_id == INVALID_ENTITYID)
			return;
		if (CMmdModelComponent* p = Model())
			if (p->MusicPlayer().Recorder() == this)
				p->MusicPlayer().SetRecorder(nullptr);
	}

	SMusicRecordParams m_p;
	EntityId           m_id = INVALID_ENTITYID;
	CTimeValue         m_start;
	std::string        m_text;
	int                m_rows = 0;
	size_t             m_next = 0;
	bool               m_stop = false;
};

//! mmd_musicrecord <out.jsonl> [entity:name] [until:frame] [timeout:s] [at:S@cmd,args ...] | mmd_musicrecord stop
void CmdMusicRecord(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("mmd_musicrecord <out.jsonl> [entity:name] [until:frame] [timeout:s] [at:seconds@cmd,arg,...] | mmd_musicrecord stop");
		return;
	}
	if (!stricmp(a->GetArg(1), "stop"))
	{
		if (g_pMusicRecord)
			g_pMusicRecord->RequestStop();
		return;
	}
	SMusicRecordParams p;
	p.out = a->GetArg(1);
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* s = a->GetArg(i);
		if (!strncmp(s, "entity:", 7)) p.entity = s + 7;
		else if (!strncmp(s, "until:", 6)) p.untilFrame = (float)atof(s + 6);
		else if (!strncmp(s, "timeout:", 8)) p.timeoutSec = (float)atof(s + 8);
		else if (!strncmp(s, "at:", 3))
		{
			const char* v = s + 3;
			if (const char* at = strchr(v, '@'))
			{
				std::string cmd(at + 1);
				std::replace(cmd.begin(), cmd.end(), ',', ' ');
				p.execs.emplace_back((float)atof(v), cmd);
			}
		}
	}
	std::stable_sort(p.execs.begin(), p.execs.end(), [](const std::pair<float, std::string>& x, const std::pair<float, std::string>& y) { return x.first < y.first; });
	CryLogAlways("[CryMMD] queued mmd_musicrecord -> %s", p.out.c_str());
	std::unique_ptr<CMusicRecordJob> job(new CMusicRecordJob(p));
	g_pMusicRecord = job.get();
	CCryMMDPlugin::Get()->Enqueue(std::move(job));
}

} // namespace

void CmdDrapeBake(IConsoleCmdArgs* a)
{
	// drape preview / bake of the model's VCloth parts (MMD Tool > Drape...)
	static const char* kUsage = "mmd_drapebake start|restart|bake|cancel|remove|status|dump <file> [settle:<s>] [gravity:<x>] [hold:<x>] [margin:<cm>] [arms:<deg>] [entity]";
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("%s", kUsage);
		return;
	}
	const char*       what = a->GetArg(1);
	const char*       name = nullptr;
	const char*       file = nullptr;   // dump <file>
	SMmdDrapeSettings s;
	bool              haveSettings = false;
	for (int i = 2; i < a->GetArgCount(); ++i)
	{
		const char* arg = a->GetArg(i);
		float*      dst = !strnicmp(arg, "settle:", 7) ? &s.settleSeconds : !strnicmp(arg, "gravity:", 8) ? &s.gravityScale
		                  : !strnicmp(arg, "hold:", 5) ? &s.collarHold : !strnicmp(arg, "margin:", 7) ? &s.marginCm
		                  : !strnicmp(arg, "arms:", 5) ? &s.armsDownDeg : nullptr;
		if (i == 2 && !stricmp(what, "dump"))
			file = arg;
		else if (dst)
		{
			*dst = float(atof(strchr(arg, ':') + 1));
			haveSettings = true;
		}
		else
			name = arg;
	}
	auto* p = FindModel(name);
	if (!p)
		return;
	if (haveSettings && p->DrapeActive())
	{
		// settings given only partly: the others keep their current values
		SMmdDrapeState st;
		p->FillDrapeState(st);
		s = st.settings;
		for (int i = 2; i < a->GetArgCount(); ++i)
		{
			const char* arg = a->GetArg(i);
			const float v = strchr(arg, ':') ? float(atof(strchr(arg, ':') + 1)) : 0.0f;
			if (!strnicmp(arg, "settle:", 7)) s.settleSeconds = v;
			else if (!strnicmp(arg, "gravity:", 8)) s.gravityScale = v;
			else if (!strnicmp(arg, "hold:", 5)) s.collarHold = v;
			else if (!strnicmp(arg, "margin:", 7)) s.marginCm = v;
			else if (!strnicmp(arg, "arms:", 5)) s.armsDownDeg = v;
		}
	}
	const char* ent = p->GetEntity()->GetName();
	if (!stricmp(what, "status"))
	{
		SMmdDrapeState st;
		p->FillDrapeState(st);
		static const char* phases[] = { "off", "settling", "settled", "baking" };
		CryLogAlways("[CryMMD] %s: drape %s, %.2f s, speed %.2f cm/s, %d particles, settle %.1f s gravity x%.2f hold x%.2f margin %.2f cm, drape file %s; %s", ent,
		             phases[clamp_tpl(st.phase, 0, 3)], st.elapsed, st.speedCmPerS, st.particles, st.settings.settleSeconds, st.settings.gravityScale,
		             st.settings.collarHold, st.settings.marginCm, st.hasDrapeFile ? "yes" : "no", st.message);
		return;
	}
	if (!stricmp(what, "dump"))
	{
		// measurements: the capture file Bake would write (the snapshot, else the particles now), nothing baked
		std::string msg;
		const bool ok = file && p->DumpDrapeCapture(file, msg);
		CryLogAlways("[CryMMD] %s: mmd_drapebake dump %s", ent, ok ? file : (file ? msg.c_str() : "needs a file"));
		return;
	}
	EMmdDrapeCommand cmd;
	if (!stricmp(what, "start")) cmd = EMmdDrapeCommand::Start;
	else if (!stricmp(what, "restart")) cmd = EMmdDrapeCommand::Restart;
	else if (!stricmp(what, "bake")) cmd = EMmdDrapeCommand::Bake;
	else if (!stricmp(what, "cancel")) cmd = EMmdDrapeCommand::Cancel;
	else if (!stricmp(what, "remove")) cmd = EMmdDrapeCommand::Remove;
	else
	{
		CryLogAlways("%s", kUsage);
		return;
	}
	const bool ok = p->DrapeCommand(cmd, haveSettings ? &s : nullptr);
	CryLogAlways("[CryMMD] %s: mmd_drapebake %s %s: %s", ent, what, ok ? "ok" : "refused", p->DrapeMessage().c_str());
}

void RegisterMmdModelCommands()
{
	REGISTER_COMMAND("mmd_music", CmdMusic, VF_NULL, "mmd_music [<.mmdmusic|audio file|none>] [entity] - the dance's music (a .mmdmusic sets its suggested offset); no argument: the state");
	REGISTER_COMMAND("mmd_music_offset", CmdMusicOffset, VF_NULL, "mmd_music_offset <frames> [entity] - dance frame at which the music starts (positive = later)");
	REGISTER_COMMAND("mmd_music_volume", CmdMusicVolume, VF_NULL, "mmd_music_volume <0..1> [entity]");
	REGISTER_COMMAND("mmd_music_mute", CmdMusicMute, VF_NULL, "mmd_music_mute <0|1> [entity]");
	REGISTER_COMMAND("mmd_music_decode", CmdMusicDecode, VF_NULL, "mmd_music_decode <audio file> <out.wav> - decode as the player does (decoder check)");
	REGISTER_COMMAND("mmd_musicrecord", CmdMusicRecord, VF_NULL,
		"mmd_musicrecord <out.jsonl> [entity:name] [until:frame] [timeout:s] [at:seconds@cmd,arg,...] | stop - every update: shown frame, music target, audio position, error, action");
	REGISTER_COMMAND("mmd_play", CmdPlay, VF_NULL, "mmd_play [entity] - play the MMD Model (the selected one, or the first) from its current frame (a frame sought in the same frame wins), with a reset; nothing while it is already playing");
	REGISTER_COMMAND("mmd_pause", CmdPause, VF_NULL, "mmd_pause [entity] - stop the clock; the secondary motion keeps settling");
	REGISTER_COMMAND("mmd_stop", CmdStop, VF_NULL, "mmd_stop [entity] - pause and go back to Start Frame");
	REGISTER_COMMAND("mmd_seek", CmdSeek, VF_NULL, "mmd_seek <frame> [entity] - go to an MMD frame (30 per second) and reset the secondary motion");
	REGISTER_COMMAND("mmd_speed", CmdSpeed, VF_NULL, "mmd_speed <x> [entity] - playback speed (the secondary motion follows)");
	REGISTER_COMMAND("mmd_loop", CmdLoop, VF_NULL, "mmd_loop <0|1> [entity]");
	REGISTER_COMMAND("mmd_shadow", CmdShadow, VF_NULL, "mmd_shadow <none|low|medium|high|veryhigh> [entity] - the Cast Shadows property (minimum graphics setting; none = no shadow)");
	REGISTER_COMMAND("mmd_outline", CmdOutline, VF_NULL, "mmd_outline <off|inside|outside> [entity] - the Outline property: edge lines drawn by the model's MmdFlat materials, Inside = screen-space line inside the silhouette, Outside = MMD edge outside it (Illum materials are not affected)");
	REGISTER_COMMAND("mmd_outlinewidth", CmdOutlineWidth, VF_NULL, "mmd_outlinewidth <scale> [entity] - the Outline Width property: scale of the edge line width of both modes (1 = default)");
	REGISTER_COMMAND("mmd_morph", CmdMorph, VF_NULL, "mmd_morph list|clear [entity] | mmd_morph <morph> <weight|off> [entity] - runtime weight override of a PMX material / group morph, or of a vertex / UV morph by id (not saved)");
	REGISTER_COMMAND("mmd_part", CmdPart, VF_NULL, "mmd_part list [entity] | mmd_part <part> on|off [entity] | mmd_part all on [entity] - part switches (cloth parts, morphs that hide materials, materials), saved with the entity");
	REGISTER_COMMAND("mmd_drapebake", CmdDrapeBake, VF_NULL, "mmd_drapebake start|restart|bake|cancel|remove|status|dump <file> [settle:<s>] [gravity:<x>] [hold:<x>] [margin:<cm>] [arms:<deg>] [entity] - drape preview of the model's VCloth parts in the bind pose; bake writes the settled shape as <model>.drape.json and rebuilds");
	REGISTER_COMMAND("mmd_attach", CmdAttach, VF_NULL, "mmd_attach <model> <target|none> [bone] [x y z [rx ry rz]] [keep] - outside parent: the model follows a bone of the target MMD Model (default bone: the right hand), saved with the entity; mmd_attach <model>: the state");
	REGISTER_COMMAND("mmd_reset", CmdReset, VF_NULL, "mmd_reset [entity] - reset the secondary motion at the current frame");
	REGISTER_COMMAND("mmd_rebuild", CmdRebuild, VF_NULL, "mmd_rebuild [entity] - run the converter again with <model>.physics.json and reload");
	REGISTER_COMMAND("mmd_source", CmdSource, VF_NULL, "mmd_source <pmx> [entity] - the PMX the model was converted from (for mmd_rebuild)");
	REGISTER_COMMAND("mmd_physics", CmdPhysics, VF_NULL, "mmd_physics <all|hair|sheets|jiggle|ropes> <0|1> [entity]");
	REGISTER_COMMAND("mmd_ropes", CmdRopes, VF_NULL, "mmd_ropes [entity] - every MMD rope: physics points and drawn bones (segment angles from straight down), awake state, post-stabiliser counters; "
	                 "mmd_ropes stick [entity] - test aid: lay the ropes out sideways and hold them until the next reset (where the component steps them)");
	REGISTER_COMMAND("mmd_status", CmdStatus, VF_NULL, "mmd_status [entity] - state of every (or one) MMD Model");
	REGISTER_COMMAND("mmd_spawn", CmdSpawn, VF_NULL, "mmd_spawn <cdf> [motion|none] [name] [play:0|1] [physics:0|1] [at:x,y,z] [yaw:deg] [pmx:path] [camera:<.mmdcam>] [light:<.mmdlight>] [group:<name>] [offset:<frames>] - an entity with an MMD Model (not saved)");
	REGISTER_COMMAND("mmd_group", CmdGroup, VF_NULL,
		"Group dance: MMD Models with one group name play one timeline, clocks locked, each with an offset.\n"
		"mmd_group - list the groups\n"
		"mmd_group <group> join <entity ...|*> | leave <entity ...|*>\n"
		"mmd_group <group> play | pause | stop | reset | seek <frame> | speed <x> | loop 0|1 | start <frame>\n"
		"mmd_group <group> offset <frames> <entity> | stagger <frames> (offsets 0, f, 2f, ... in member order)\n"
		"mmd_group <group> dance <name> - every member plays anim/<name>.caf of its own model\n"
		"mmd_group <group> status | watch <seconds> (queued: largest spread of the drawn frames over the time)");
	REGISTER_COMMAND("mmd_shot", CmdShot, VF_NULL, "mmd_shot <file.png> - engine screenshot");
	REGISTER_COMMAND("mmd_record", CmdRecord, VF_NULL,
		"mmd_record <file.mp4 | prefix.png | folder> [fps] [w h] [start end] [entity:name] [preroll:s] | cancel | status\n"
		"records the dance (the model's timeline, or its group's) to a video at a fixed frame rate, independent of the render speed:\n"
		"the clock advances 1/fps per frame (t_FixedStep), MP4 = H.264 + the music as AAC (Media Foundation), else PNG files + WAV.\n"
		"Defaults: 60 fps, 1920 1080, the whole dance; entity: the first model with a dance (one looking through its MMD camera first).\n"
		"mmd_record <out.json> [entity:name] [first:N] [last:N] [cloth:N] [joints:..] [shots:..] [shotdir:dir] [cam:front|back|q34|px,py,pz@tx,ty,tz] [fov:deg] [rewind:a,b] [exec:F@cmd,args]\n"
		"  samples a playing MMD Model every MMD frame in the mmd_phys dump format (offline checks), optional screenshots.");
	REGISTER_COMMAND("mmd_recordcheck", CmdRecordCheck, VF_NULL,
		"mmd_recordcheck <file.mp4> [frames:a,b,...] [out:prefix] [music:<audio file> base:<music s at video 0>] - the streams, "
		"duration and frame count of a recording, frames as PNG, the music's lag against the timeline");
	REGISTER_COMMAND("mmd_light", CmdLight, VF_NULL,
	                 "mmd_light [<.mmdlight>|none|on|off] [entity] - the MMD light motion: it drives the level's sun on the dance's clock "
	                 "(edit mode: from Play until Stop); no argument: the state");
	REGISTER_COMMAND("mmd_camera", CmdCamera, VF_NULL,
		"mmd_camera [0|1|toggle] [entity] - look through the MMD Model's camera motion (Camera > Camera Motion); no argument: the state");
	REGISTER_COMMAND("mmd_camrecord", CmdCamRecord, VF_NULL,
		"mmd_camrecord <out.jsonl> [entity:name] [first:F] [last:F] [timeout:s] [shotdir:dir] [shotext:jpg] - every update: MMD camera pose / FOV and the view drawn (camera check)");
}

void UnregisterMmdModelCommands()
{
	if (!gEnv || !gEnv->pConsole)
		return;
	for (const char* c : { "mmd_play", "mmd_pause", "mmd_stop", "mmd_seek", "mmd_speed", "mmd_loop", "mmd_shadow", "mmd_outline", "mmd_outlinewidth", "mmd_morph", "mmd_part", "mmd_drapebake", "mmd_reset", "mmd_rebuild", "mmd_source",
	                       "mmd_physics", "mmd_ropes", "mmd_status", "mmd_spawn", "mmd_group", "mmd_shot", "mmd_record", "mmd_recordcheck", "mmd_camera", "mmd_camrecord", "mmd_light",
	                       "mmd_music", "mmd_music_offset", "mmd_music_volume", "mmd_music_mute", "mmd_music_decode", "mmd_musicrecord" })
		gEnv->pConsole->RemoveCommand(c);
}

} // namespace CryMMD
