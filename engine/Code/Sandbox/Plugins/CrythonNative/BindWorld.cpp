// CrythonNative - world: terrain, time of day, physics raycasts, render nodes,
// 3D engine global parameters.
#include "StdAfx.h"
#include "Bindings.h"

#include <Cry3DEngine/I3DEngine.h>
#include <Cry3DEngine/IRenderNode.h>
#include <Cry3DEngine/IStatObj.h>
#include <Cry3DEngine/ITimeOfDay.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryEntitySystem/IEntity.h>
#include <CryEntitySystem/IEntitySystem.h>
#include <CryPhysics/physinterface.h>
#include <CryPhysics/IPhysics.h>
#include <CrySerialization/IArchiveHost.h>

namespace CrythonNative
{
namespace
{
I3DEngine& Engine3D()
{
	CN_MAIN_THREAD();
	if (!gEnv || !gEnv->p3DEngine)
		throw NotReadyError("3D engine is not available");
	return *gEnv->p3DEngine;
}

ITimeOfDay& TimeOfDay()
{
	ITimeOfDay* pTod = Engine3D().GetTimeOfDay();
	if (!pTod)
		throw NotReadyError("time of day is not available (no level loaded?)");
	return *pTod;
}

int FindTodVariable(ITimeOfDay::IVariables& variables, const std::string& name)
{
	for (int i = 0; i < variables.GetVariableCount(); ++i)
	{
		ITimeOfDay::SVariableInfo info;
		if (variables.GetVariableInfo(i, info))
		{
			if ((info.szName && stricmp(info.szName, name.c_str()) == 0) || (info.szDisplayName && stricmp(info.szDisplayName, name.c_str()) == 0))
				return i;
		}
	}
	throw py::key_error("no time-of-day variable '" + name + "' (see world.get_tod_variables())");
}

py::object TodValue(const ITimeOfDay::SVariableInfo& info)
{
	if (info.type == ITimeOfDay::TYPE_COLOR)
		return py::cast(Vec3(info.fValue[0], info.fValue[1], info.fValue[2]));
	return py::float_(info.fValue[0]);
}

void NotifyTodChanged()
{
	if (GetIEditor())
		GetIEditor()->Notify(eNotify_OnTimeOfDayChange);
}

const char* RenderNodeTypeName(EERType type)
{
	switch (type)
	{
	case eERType_Brush:             return "brush";
	case eERType_Vegetation:        return "vegetation";
	case eERType_Light:             return "light";
	case eERType_FogVolume:         return "fog_volume";
	case eERType_Decal:             return "decal";
	case eERType_ParticleEmitter:   return "particle_emitter";
	case eERType_WaterVolume:       return "water_volume";
	case eERType_Road:              return "road";
	case eERType_DistanceCloud:     return "distance_cloud";
	case eERType_Rope:              return "rope";
	case eERType_MovableBrush:      return "movable_brush";
	case eERType_GeomCache:         return "geom_cache";
	case eERType_Character:         return "character";
	case eERType_MergedMesh:        return "merged_mesh";
	case eERType_TerrainSector:     return "terrain_sector";
	default:                        return "other";
	}
}

py::dict RenderNodeInfo(IRenderNode* pNode)
{
	py::dict info;
	info["name"] = ToPyStr(pNode->GetName());
	info["type"] = RenderNodeTypeName(pNode->GetRenderNodeType());
	info["entity_class"] = ToPyStr(pNode->GetEntityClassName());
	info["position"] = pNode->GetPos(true);
	info["bounds"] = pNode->GetBBox();
	info["hidden"] = pNode->IsHidden();
	IStatObj* pStatObj = pNode->GetEntityStatObj();
	info["geometry"] = pStatObj ? ToPyStr(pStatObj->GetFilePath()) : py::str("");
	IMaterial* pMaterial = pNode->GetMaterial();
	info["material"] = pMaterial ? ToPyStr(pMaterial->GetName()) : py::str("");
	IEntity* pOwner = pNode->GetOwnerEntity();
	info["entity"] = pOwner ? py::cast(HEntity(pOwner->GetId())) : py::none();
	return info;
}

EERType RenderNodeTypeFromName(const std::string& name)
{
	static const std::pair<const char*, EERType> s_types[] =
	{
		{ "brush", eERType_Brush }, { "vegetation", eERType_Vegetation }, { "light", eERType_Light },
		{ "fog_volume", eERType_FogVolume }, { "decal", eERType_Decal },
		{ "particle_emitter", eERType_ParticleEmitter }, { "water_volume", eERType_WaterVolume },
		{ "road", eERType_Road }, { "distance_cloud", eERType_DistanceCloud }, { "rope", eERType_Rope },
		{ "movable_brush", eERType_MovableBrush }, { "geom_cache", eERType_GeomCache },
		{ "character", eERType_Character }, { "merged_mesh", eERType_MergedMesh },
	};
	for (const auto& entry : s_types)
	{
		if (name == entry.first)
			return entry.second;
	}
	throw py::value_error("unknown render node type '" + name + "'");
}

py::dict HitToPy(const ray_hit& hit)
{
	py::dict result;
	result["position"] = hit.pt;
	result["normal"] = hit.n;
	result["distance"] = hit.dist;
	result["surface_id"] = static_cast<int>(hit.surface_idx);
	result["part_id"] = hit.partid;
	result["is_terrain"] = hit.bTerrain != 0;
	IEntity* pEntity = (hit.pCollider && gEnv->pEntitySystem) ? gEnv->pEntitySystem->GetEntityFromPhysics(hit.pCollider) : nullptr;
	result["entity"] = pEntity ? py::cast(HEntity(pEntity->GetId())) : py::none();
	return result;
}

int QueryFlags(const std::string& what)
{
	if (what == "all")
		return ent_all;
	if (what == "static")
		return ent_static | ent_terrain;
	if (what == "terrain")
		return ent_terrain;
	if (what == "dynamic")
		return ent_rigid | ent_sleeping_rigid | ent_living | ent_independent;
	if (what == "no_terrain")
		return ent_all & ~ent_terrain;
	throw py::value_error("objects must be 'all', 'static', 'terrain', 'dynamic' or 'no_terrain'");
}

const std::pair<const char*, E3DEngineParameter> g_globalParams[] =
{
	{ "sun_color",                 E3DPARAM_SUN_COLOR },
	{ "sky_color",                 E3DPARAM_SKY_COLOR },
	{ "sun_specular_multiplier",   E3DPARAM_SUN_SPECULAR_MULTIPLIER },
	{ "ambient_ground_color",      E3DPARAM_AMBIENT_GROUND_COLOR },
	{ "fog_color",                 E3DPARAM_FOG_COLOR },
	{ "fog_color2",                E3DPARAM_FOG_COLOR2 },
	{ "corona_size",               E3DPARAM_CORONA_SIZE },
};

E3DEngineParameter GlobalParam(const std::string& name)
{
	for (const auto& entry : g_globalParams)
	{
		if (name == entry.first)
			return entry.second;
	}
	throw py::key_error("unknown 3D engine parameter '" + name + "'");
}
} // namespace

void RegisterWorld(py::module_& m)
{
	//////////////////////////////////////////////////////////////////////////
	// Terrain

	m.def("get_terrain_height", [](float x, float y) { return Engine3D().GetTerrainElevation(x, y); }, py::arg("x"), py::arg("y"),
	      "Interpolated terrain height at (x, y).");
	m.def("get_terrain_normal", [](float x, float y) { return Engine3D().GetTerrainSurfaceNormal(Vec3(x, y, 0.0f)); },
	      py::arg("x"), py::arg("y"));
	m.def("is_terrain_hole", [](float x, float y) { return Engine3D().GetTerrainHole(x, y); }, py::arg("x"), py::arg("y"));
	m.def("get_terrain_size", []() { return Engine3D().GetTerrainSize(); }, "Terrain size in metres.");
	m.def("get_heightmap_unit_size", []() { return Engine3D().GetHeightMapUnitSize(); });
	m.def("get_water_level", []() { return Engine3D().GetWaterLevel(); });
	m.def("snap_to_terrain", [](const Vec3& point, float offset)
	{
		return Vec3(point.x, point.y, Engine3D().GetTerrainElevation(point.x, point.y) + offset);
	}, py::arg("point"), py::arg("offset") = 0.0f, "Point moved onto the terrain surface (+ offset).");

	//////////////////////////////////////////////////////////////////////////
	// Physics

	m.def("raycast", [](const Vec3& origin, const Vec3& direction, float distance, const std::string& objects, py::object ignore) -> py::object
	{
		CN_MAIN_THREAD();
		if (!gEnv || !gEnv->pPhysicalWorld)
			throw NotReadyError("physics is not available");

		std::vector<IPhysicalEntity*> skip;
		if (!ignore.is_none())
		{
			auto add = [&](const py::handle& item)
			{
				IEntity* pEntity = item.cast<HEntity&>().TryResolve();
				if (pEntity && pEntity->GetPhysics())
					skip.push_back(pEntity->GetPhysics());
			};
			if (py::isinstance<HEntity>(ignore))
				add(ignore);
			else
				for (py::handle item : ignore)
					add(item);
		}

		ray_hit hit;
		const Vec3 ray = direction.GetNormalizedSafe(Vec3(0.0f, 0.0f, -1.0f)) * distance;
		const int hits = gEnv->pPhysicalWorld->RayWorldIntersection(origin, ray, QueryFlags(objects), rwi_stop_at_pierceable | rwi_colltype_any,
		                                                           &hit, 1, skip.empty() ? nullptr : skip.data(), static_cast<int>(skip.size()));
		if (hits <= 0 || !hit.pCollider)
			return py::none();
		return HitToPy(hit);
	}, py::arg("origin"), py::arg("direction"), py::arg("distance") = 1000.0f, py::arg("objects") = "all", py::arg("ignore") = py::none(),
	"Physics raycast. Returns None or a dict: position, normal, distance, entity, surface_id,\n"
	"part_id, is_terrain. objects: 'all', 'static', 'terrain', 'dynamic', 'no_terrain'.\n"
	"ignore: an Entity or list of Entities to skip.");

	m.def("raycast_down", [](float x, float y, float fromHeight, float distance) -> py::object
	{
		CN_MAIN_THREAD();
		if (!gEnv || !gEnv->pPhysicalWorld)
			throw NotReadyError("physics is not available");
		ray_hit hit;
		const int hits = gEnv->pPhysicalWorld->RayWorldIntersection(Vec3(x, y, fromHeight), Vec3(0.0f, 0.0f, -distance), ent_all,
		                                                           rwi_stop_at_pierceable | rwi_colltype_any, &hit, 1);
		if (hits <= 0 || !hit.pCollider)
			return py::none();
		return HitToPy(hit);
	}, py::arg("x"), py::arg("y"), py::arg("from_height") = 4000.0f, py::arg("distance") = 8000.0f,
	"Vertical raycast (ground placement that also hits objects).");

	//////////////////////////////////////////////////////////////////////////
	// Render nodes

	m.def("get_render_nodes_in_box", [](const AABB& box, const std::string& type)
	{
		I3DEngine& engine = Engine3D();
		std::vector<IRenderNode*> nodes;
		if (type.empty())
		{
			const uint32 count = engine.GetObjectsInBox(box, nullptr);
			nodes.resize(count);
			if (count)
				nodes.resize(engine.GetObjectsInBox(box, nodes.data()));
		}
		else
		{
			const EERType renderType = RenderNodeTypeFromName(type);
			const uint32 count = engine.GetObjectsByTypeInBox(renderType, box, nullptr);
			nodes.resize(count);
			if (count)
				nodes.resize(engine.GetObjectsByTypeInBox(renderType, box, nodes.data()));
		}
		py::list result;
		for (IRenderNode* pNode : nodes)
		{
			if (pNode)
				result.append(RenderNodeInfo(pNode));
		}
		return result;
	}, py::arg("box"), py::arg("type") = "",
	"Render nodes (brushes, vegetation, lights, decals, ...) inside a box, as info dicts.\n"
	"type: '', 'brush', 'vegetation', 'light', 'decal', 'road', ...");

	//////////////////////////////////////////////////////////////////////////
	// Sun / global parameters

	m.def("get_sun_direction", []() { return Engine3D().GetSunDirNormalized(); });
	m.def("get_sun_color", []() { return Engine3D().GetSunColor(); });
	m.def("get_global_parameter", [](const std::string& name)
	{
		Vec3 value(0.0f, 0.0f, 0.0f);
		Engine3D().GetGlobalParameter(GlobalParam(name), value);
		return value;
	}, py::arg("name"), "3D engine global parameter as Vec3 (sun_color, sky_color, fog_color, ...).");
	m.def("set_global_parameter", [](const std::string& name, const Vec3& value)
	{
		Engine3D().SetGlobalParameter(GlobalParam(name), value);
	}, py::arg("name"), py::arg("value"), "Runtime override; time of day updates may overwrite it.");

	//////////////////////////////////////////////////////////////////////////
	// Time of day

	m.def("get_time_of_day", []() { return TimeOfDay().GetTime(); }, "Current time of day in hours (0..24).");

	m.def("set_time_of_day", [](float hours)
	{
		ITimeOfDay& tod = TimeOfDay();
		tod.SetTime(hours, true);
		tod.Update(false, true);
		if (GetIEditor())
			GetIEditor()->SetCurrentMissionTime(hours);
		NotifyTodChanged();
	}, py::arg("hours"));

	m.def("get_tod_presets", []()
	{
		ITimeOfDay& tod = TimeOfDay();
		const int count = tod.GetPresetCount();
		std::vector<ITimeOfDay::SPresetInfo> infos(std::max(count, 0));
		py::list result;
		if (count > 0 && tod.GetPresetsInfos(infos.data(), static_cast<unsigned int>(infos.size())))
		{
			for (const ITimeOfDay::SPresetInfo& info : infos)
			{
				py::dict entry;
				entry["name"] = ToPyStr(info.szName);
				entry["current"] = info.isCurrent;
				entry["default"] = info.isDefault;
				result.append(entry);
			}
		}
		return result;
	});

	m.def("get_current_tod_preset", []() { return std::string(TimeOfDay().GetCurrentPresetName() ? TimeOfDay().GetCurrentPresetName() : ""); });
	m.def("set_current_tod_preset", [](const std::string& name)
	{
		const bool ok = TimeOfDay().SetCurrentPreset(name.c_str());
		NotifyTodChanged();
		return ok;
	}, py::arg("name"));

	m.def("get_tod_variables", []()
	{
		ITimeOfDay::IVariables& variables = TimeOfDay().GetCurrentPreset().GetVariables();
		py::list result;
		for (int i = 0; i < variables.GetVariableCount(); ++i)
		{
			ITimeOfDay::SVariableInfo info;
			if (!variables.GetVariableInfo(i, info))
				continue;
			py::dict entry;
			entry["index"] = i;
			entry["name"] = ToPyStr(info.szName);
			entry["display_name"] = ToPyStr(info.szDisplayName);
			entry["group"] = ToPyStr(info.szGroup);
			entry["type"] = info.type == ITimeOfDay::TYPE_COLOR ? "color" : "float";
			entry["value"] = TodValue(info);
			if (info.type == ITimeOfDay::TYPE_FLOAT)
			{
				entry["min"] = info.fValue[1];
				entry["max"] = info.fValue[2];
			}
			result.append(entry);
		}
		return result;
	}, "Variables of the current preset at the current time (name, group, type, value, min/max).");

	m.def("get_tod_variable", [](const std::string& name)
	{
		ITimeOfDay::IVariables& variables = TimeOfDay().GetCurrentPreset().GetVariables();
		ITimeOfDay::SVariableInfo info;
		variables.GetVariableInfo(FindTodVariable(variables, name), info);
		return TodValue(info);
	}, py::arg("name"));

	m.def("set_tod_variable", [](const std::string& name, py::object value, bool keyframe)
	{
		ITimeOfDay& tod = TimeOfDay();
		ITimeOfDay::IVariables& variables = tod.GetCurrentPreset().GetVariables();
		const int index = FindTodVariable(variables, name);
		ITimeOfDay::SVariableInfo info;
		variables.GetVariableInfo(index, info);

		float values[3] = { info.fValue[0], info.fValue[1], info.fValue[2] };
		if (info.type == ITimeOfDay::TYPE_COLOR)
		{
			const Vec3 color = value.cast<Vec3>();
			values[0] = color.x;
			values[1] = color.y;
			values[2] = color.z;
		}
		else
			values[0] = value.cast<float>();

		if (keyframe)
		{
			// Persistent: write a spline key at the current time (one spline per component).
			const float time = tod.GetTime() / 24.0f;
			const int splines = info.type == ITimeOfDay::TYPE_COLOR ? 3 : 1;
			for (int spline = 0; spline < splines; ++spline)
				variables.UpdateSplineKeyForVar(index, spline, time, values[spline]);
			tod.Update(true, true);
		}
		else
		{
			variables.SetVariableValue(index, values);
			tod.Update(false, true);
		}
		NotifyTodChanged();
	}, py::arg("name"), py::arg("value"), py::arg("keyframe") = false,
	"Set a TOD variable. keyframe=False changes only the current evaluated value (lost on the\n"
	"next time change); keyframe=True writes a spline key at the current time (saved with the preset).");

	m.def("get_tod_constants", []()
	{
		DynArray<char> buffer;
		ITimeOfDay::IConstants& constants = TimeOfDay().GetCurrentPreset().GetConstants();
		if (!gEnv->pSystem->GetArchiveHost()->SaveJsonBuffer(buffer, Serialization::SStruct(constants)))
			throw Error("time-of-day constants serialization failed");
		return JsonToPython(buffer.data(), buffer.size());
	}, "Preset constants (sun, moon, sky, wind, cloud shadows, color grading, GI) as a dict.");

	m.def("set_tod_constants", [](py::dict values)
	{
		ITimeOfDay& tod = TimeOfDay();
		ITimeOfDay::IConstants& constants = tod.GetCurrentPreset().GetConstants();
		const std::string json = PythonToJson(values);
		if (!gEnv->pSystem->GetArchiveHost()->LoadJsonBuffer(Serialization::SStruct(constants), json.data(), json.size()))
			throw py::value_error("time-of-day constants rejected the data");
		tod.ConstantsChanged();
		NotifyTodChanged();
	}, py::arg("values"), "Write (partial) preset constants in the get_tod_constants() layout.");
}

} // namespace CrythonNative
