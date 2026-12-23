// CrythonNative - runtime entities (IEntitySystem) and entity components.
//
// Component properties are exchanged as plain Python dicts through the
// engine's own yasli JSON archive (IArchiveHost::SaveJsonBuffer/LoadJsonBuffer
// on IEntityComponent::SPropertySerializer), so every component - including
// project/C++ components - is readable and writable without per-type code.
//
// When an entity belongs to an editor object and the editor is in edit mode,
// writes go through the editor (transforms) or record Sandbox undo
// (component add/remove/properties) and mark the layer modified.
#include "StdAfx.h"
#include "Bindings.h"
#include "EditorHelpers.h"

#include <CryEntitySystem/IEntity.h>
#include <CryEntitySystem/IEntityClass.h>
#include <CryEntitySystem/IEntityComponent.h>
#include <CryEntitySystem/IEntitySystem.h>
#include <CrySchematyc/ICore.h>
#include <CrySchematyc/Env/IEnvRegistry.h>
#include <CrySchematyc/Env/Elements/IEnvComponent.h>
#include <CrySerialization/IArchiveHost.h>
#include <CryString/StringUtils.h>
#include <Cry3DEngine/I3DEngine.h>
#include <Cry3DEngine/IMaterial.h>
#include <IObjectManager.h>
#include <IUndoObject.h>
#include <Objects/BaseObject.h>

namespace CrythonNative
{
//////////////////////////////////////////////////////////////////////////
// Handles

IEntity* HEntity::TryResolve() const
{
	if (!gEnv || !gEnv->pEntitySystem || id == INVALID_ENTITYID)
		return nullptr;
	IEntity* pEntity = gEnv->pEntitySystem->GetEntity(id);
	return (pEntity && !pEntity->IsGarbage()) ? pEntity : nullptr;
}

IEntity* HEntity::Resolve() const
{
	CN_MAIN_THREAD();
	IEntity* pEntity = TryResolve();
	if (!pEntity)
		throw InvalidHandleError(Format("entity %u no longer exists", id));
	return pEntity;
}

IEntityComponent* HComponent::TryResolve() const
{
	IEntity* pEntity = HEntity(entityId).TryResolve();
	return pEntity ? pEntity->GetComponentByGUID(instanceGuid) : nullptr;
}

IEntityComponent* HComponent::Resolve() const
{
	CN_MAIN_THREAD();
	IEntityComponent* pComponent = TryResolve();
	if (!pComponent)
		throw InvalidHandleError("component " + GuidToString(instanceGuid) + " no longer exists");
	return pComponent;
}

namespace
{
IEntitySystem& EntitySystem()
{
	CN_MAIN_THREAD();
	if (!gEnv || !gEnv->pEntitySystem)
		throw NotReadyError("entity system is not available");
	return *gEnv->pEntitySystem;
}

Serialization::IArchiveHost& ArchiveHost()
{
	Serialization::IArchiveHost* pHost = gEnv && gEnv->pSystem ? gEnv->pSystem->GetArchiveHost() : nullptr;
	if (!pHost)
		throw NotReadyError("serialization archive host is not available");
	return *pHost;
}

//! Editor object owning the entity while editing (not in game/simulation mode).
CBaseObject* EditingObjectFor(IEntity* pEntity)
{
	if (!gEnv || !gEnv->IsEditing())
		return nullptr;
	return FindEditorObjectForEntity(pEntity);
}

//////////////////////////////////////////////////////////////////////////
// Component property buffers

bool SaveBinary(IEntityComponent& component, DynArray<char>& buffer)
{
	IEntityComponent::SPropertySerializer serializer;
	serializer.pComponent = &component;
	return ArchiveHost().SaveBinaryBuffer(buffer, Serialization::SStruct(serializer));
}

bool LoadBinary(IEntityComponent& component, const DynArray<char>& buffer)
{
	if (buffer.empty())
		return false;
	IEntityComponent::SPropertySerializer serializer;
	serializer.pComponent = &component;
	const bool loaded = ArchiveHost().LoadBinaryBuffer(Serialization::SStruct(serializer), buffer.data(), buffer.size());
	if (loaded)
	{
		SEntityEvent event(ENTITY_EVENT_COMPONENT_PROPERTY_CHANGED);
		component.SendEvent(event);
	}
	return loaded;
}

std::string SaveJson(IEntityComponent& component)
{
	IEntityComponent::SPropertySerializer serializer;
	serializer.pComponent = &component;
	DynArray<char> buffer;
	if (!ArchiveHost().SaveJsonBuffer(buffer, Serialization::SStruct(serializer)))
		throw Error("component property serialization failed");
	return std::string(buffer.data(), buffer.size()); // not NUL-terminated
}

void LoadJson(IEntityComponent& component, const std::string& json)
{
	IEntityComponent::SPropertySerializer serializer;
	serializer.pComponent = &component;
	if (!ArchiveHost().LoadJsonBuffer(Serialization::SStruct(serializer), json.data(), json.size()))
		throw py::value_error("component rejected the property data (unknown enum name or wrong value type?)");
	SEntityEvent event(ENTITY_EVENT_COMPONENT_PROPERTY_CHANGED);
	component.SendEvent(event);
}

//////////////////////////////////////////////////////////////////////////
// Component type registry (Schematyc environment)

const CEntityComponentClassDesc* FindComponentDesc(const CryGUID& typeGuid)
{
	if (!gEnv || !gEnv->pSchematyc)
		return nullptr;
	const Schematyc::IEnvComponent* pEnvComponent = gEnv->pSchematyc->GetEnvRegistry().GetComponent(typeGuid);
	return pEnvComponent ? &pEnvComponent->GetDesc() : nullptr;
}

const char* DescLabel(const CEntityComponentClassDesc& desc)
{
	const char* szLabel = desc.GetLabel();
	return (szLabel && szLabel[0]) ? szLabel : desc.GetName().c_str();
}

bool DescMatches(const CEntityComponentClassDesc& desc, const std::string& spec)
{
	if (spec.empty())
		return false;
	if (spec.front() == '{')
		return desc.GetGUID() == GuidFromString(spec);
	return stricmp(desc.GetName().c_str(), spec.c_str()) == 0 || stricmp(DescLabel(desc), spec.c_str()) == 0;
}

const CEntityComponentClassDesc& ResolveComponentType(const std::string& spec)
{
	if (!gEnv || !gEnv->pSchematyc)
		throw NotReadyError("Schematyc environment is not available");
	const CEntityComponentClassDesc* pFound = nullptr;
	gEnv->pSchematyc->GetEnvRegistry().VisitComponents([&](const Schematyc::IEnvComponent& envComponent)
	{
		if (DescMatches(envComponent.GetDesc(), spec))
		{
			pFound = &envComponent.GetDesc();
			return Schematyc::EVisitStatus::Stop;
		}
		return Schematyc::EVisitStatus::Continue;
	});
	if (!pFound)
		throw py::key_error("unknown component type '" + spec + "' (see entity.get_component_types())");
	return *pFound;
}

py::dict ComponentTypeInfo(const CEntityComponentClassDesc& desc)
{
	py::dict info;
	info["guid"] = GuidToString(desc.GetGUID());
	info["name"] = ToPyStr(desc.GetName().c_str());
	info["label"] = ToPyStr(DescLabel(desc));
	info["description"] = ToPyStr(desc.GetDescription());
	info["category"] = ToPyStr(desc.GetEditorCategory());
	const EntityComponentFlags flags = desc.GetComponentFlags();
	info["singleton"] = flags.Check(EEntityComponentFlags::Singleton);
	info["hidden"] = flags.Check(EEntityComponentFlags::HideFromInspector) || flags.Check(EEntityComponentFlags::HiddenFromUser);
	info["legacy"] = flags.Check(EEntityComponentFlags::Legacy);
	return info;
}

void CheckCanAdd(IEntity& entity, const CEntityComponentClassDesc& desc)
{
	const EntityComponentFlags flags = desc.GetComponentFlags();
	if (flags.Check(EEntityComponentFlags::Singleton) && entity.GetComponentByTypeId(desc.GetGUID()))
		throw Error(std::string("component '") + desc.GetName().c_str() + "' is a singleton and already exists on this entity");

	DynArray<IEntityComponent*> existing;
	entity.GetComponents(existing);
	for (IEntityComponent* pExisting : existing)
	{
		const CEntityComponentClassDesc& existingDesc = pExisting->GetClassDesc();
		if (existingDesc.GetGUID().IsNull())
			continue;
		if (!existingDesc.IsCompatibleWith(desc.GetGUID()) || !desc.IsCompatibleWith(existingDesc.GetGUID()))
			throw Error(std::string("component '") + desc.GetName().c_str() + "' is incompatible with existing '" + existingDesc.GetName().c_str() + "'");
	}
}

IEntityComponent* CreateComponent(IEntity& entity, const CEntityComponentClassDesc& desc, const CryGUID& instanceGuid)
{
	EntityComponentFlags flags = desc.GetComponentFlags();
	flags.Add(EEntityComponentFlags::UserAdded);
	IEntityComponent::SInitParams initParams(&entity, instanceGuid, "", &desc, flags, nullptr, nullptr);
	return entity.CreateComponentByInterfaceID(desc.GetGUID(), &initParams);
}

//////////////////////////////////////////////////////////////////////////
// Sandbox undo records for component edits on editor-owned entities.
// They re-resolve the entity through the editor object GUID because the
// editor may recreate the runtime entity (new EntityId) at any time.

IEntity* EntityOfObject(const CryGUID& objectGuid)
{
	CBaseObject* pObject = HObject(objectGuid).TryResolve();
	return pObject ? pObject->GetIEntity() : nullptr;
}

class CUndoComponentProperties final : public IUndoObject
{
public:
	CUndoComponentProperties(const CryGUID& objectGuid, const CryGUID& componentGuid, DynArray<char> before, DynArray<char> after)
		: m_objectGuid(objectGuid), m_componentGuid(componentGuid), m_before(std::move(before)), m_after(std::move(after))
	{}

	const char* GetDescription() override { return "CrythonNative: component properties"; }
	void Undo(bool) override { Apply(m_before); }
	void Redo() override     { Apply(m_after); }

private:
	void Apply(const DynArray<char>& buffer)
	{
		IEntity* pEntity = EntityOfObject(m_objectGuid);
		IEntityComponent* pComponent = pEntity ? pEntity->GetComponentByGUID(m_componentGuid) : nullptr;
		if (pComponent)
			LoadBinary(*pComponent, buffer);
	}

	CryGUID        m_objectGuid;
	CryGUID        m_componentGuid;
	DynArray<char> m_before;
	DynArray<char> m_after;
};

class CUndoComponentPresence final : public IUndoObject
{
public:
	CUndoComponentPresence(const CryGUID& objectGuid, const CryGUID& typeGuid, const CryGUID& instanceGuid, DynArray<char> properties, bool added)
		: m_objectGuid(objectGuid), m_typeGuid(typeGuid), m_instanceGuid(instanceGuid), m_properties(std::move(properties)), m_added(added)
	{}

	const char* GetDescription() override { return m_added ? "CrythonNative: add component" : "CrythonNative: remove component"; }
	void Undo(bool) override { m_added ? Remove() : Restore(); }
	void Redo() override     { m_added ? Restore() : Remove(); }

private:
	void Remove()
	{
		IEntity* pEntity = EntityOfObject(m_objectGuid);
		IEntityComponent* pComponent = pEntity ? pEntity->GetComponentByGUID(m_instanceGuid) : nullptr;
		if (!pComponent)
			return;
		SaveBinary(*pComponent, m_properties);
		pEntity->RemoveComponent(pComponent);
		Touch();
	}

	void Restore()
	{
		IEntity* pEntity = EntityOfObject(m_objectGuid);
		const CEntityComponentClassDesc* pDesc = FindComponentDesc(m_typeGuid);
		if (!pEntity || !pDesc || pEntity->GetComponentByGUID(m_instanceGuid))
			return;
		if (IEntityComponent* pComponent = CreateComponent(*pEntity, *pDesc, m_instanceGuid))
			LoadBinary(*pComponent, m_properties);
		Touch();
	}

	void Touch()
	{
		if (CBaseObject* pObject = HObject(m_objectGuid).TryResolve())
			pObject->SetLayerModified();
		if (GetIEditor() && GetIEditor()->GetObjectManager())
			GetIEditor()->GetObjectManager()->EmitPopulateInspectorEvent();
	}

	CryGUID        m_objectGuid;
	CryGUID        m_typeGuid;
	CryGUID        m_instanceGuid;
	DynArray<char> m_properties;
	bool           m_added;
};

//////////////////////////////////////////////////////////////////////////
// Property dict helpers

//! {"schematyc": {...}, "legacy": {...}} -> the friendly view: schematyc members
//! at top level, legacy property group (if any) under "legacy".
py::object FriendlyProperties(py::object raw)
{
	if (!py::isinstance<py::dict>(raw))
		return raw;
	py::dict rawDict = raw.cast<py::dict>();
	py::dict result;
	if (rawDict.contains("schematyc") && py::isinstance<py::dict>(rawDict["schematyc"]))
	{
		for (auto item : rawDict["schematyc"].cast<py::dict>())
			result[item.first] = item.second;
	}
	if (rawDict.contains("legacy"))
		result["legacy"] = rawDict["legacy"];
	return std::move(result);
}

py::dict RawFromFriendly(const py::dict& values)
{
	if (values.contains("schematyc"))
		return values;
	py::dict schematyc;
	py::dict raw;
	for (auto item : values)
	{
		if (py::str(item.first).cast<std::string>() == "legacy")
			raw["legacy"] = item.second;
		else
			schematyc[item.first] = item.second;
	}
	if (py::len(schematyc) > 0)
		raw["schematyc"] = schematyc;
	return raw;
}

void SetNested(py::dict root, const std::string& path, const py::object& value)
{
	py::dict current = root;
	size_t start = 0;
	while (true)
	{
		const size_t slash = path.find('/', start);
		const std::string key = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
		if (slash == std::string::npos)
		{
			if (!current.contains(key.c_str()))
				throw py::key_error("no property '" + path + "'");
			current[key.c_str()] = value;
			return;
		}
		if (!current.contains(key.c_str()) || !py::isinstance<py::dict>(current[key.c_str()]))
			throw py::key_error("no property group '" + key + "' in '" + path + "'");
		current = current[key.c_str()].cast<py::dict>();
		start = slash + 1;
	}
}

py::object GetNested(py::object root, const std::string& path)
{
	py::object current = root;
	size_t start = 0;
	while (true)
	{
		const size_t slash = path.find('/', start);
		const std::string key = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
		if (!py::isinstance<py::dict>(current) || !current.cast<py::dict>().contains(key.c_str()))
			throw py::key_error("no property '" + path + "'");
		current = current.cast<py::dict>()[key.c_str()];
		if (slash == std::string::npos)
			return current;
		start = slash + 1;
	}
}

//! Writes properties with undo when the entity is editor-owned.
void WriteComponentProperties(IEntityComponent& component, const py::dict& rawValues)
{
	IEntity* pEntity = component.GetEntity();
	CBaseObject* pObject = pEntity ? EditingObjectFor(pEntity) : nullptr;
	const std::string json = PythonToJson(rawValues);

	if (!pObject)
	{
		LoadJson(component, json);
		return;
	}

	DynArray<char> before;
	SaveBinary(component, before);
	try
	{
		LoadJson(component, json);
	}
	catch (...)
	{
		LoadBinary(component, before);
		throw;
	}
	DynArray<char> after;
	SaveBinary(component, after);

	CUndo undo("CrythonNative: component properties");
	if (CUndo::IsRecording())
		CUndo::Record(new CUndoComponentProperties(pObject->GetId(), component.GetGUID(), std::move(before), std::move(after)));
	pObject->SetLayerModified();
}

py::list ComponentsToPy(IEntity& entity, const std::function<bool(IEntityComponent&)>& filter)
{
	DynArray<IEntityComponent*> components;
	entity.GetComponents(components);
	py::list result;
	for (IEntityComponent* pComponent : components)
	{
		if (!pComponent || (filter && !filter(*pComponent)))
			continue;
		HComponent handle;
		handle.entityId = entity.GetId();
		handle.instanceGuid = pComponent->GetGUID();
		result.append(handle);
	}
	return result;
}

py::object EntityOrNone(IEntity* pEntity)
{
	return pEntity ? py::cast(HEntity(pEntity->GetId())) : py::none();
}

void SetEntityTransform(IEntity* pEntity, const py::object& position, const py::object& rotation, const py::object& scale, bool world)
{
	auto scaleValue = [&]() -> Vec3
	{
		if (py::isinstance<py::float_>(scale) || py::isinstance<py::int_>(scale))
		{
			const float s = scale.cast<float>();
			return Vec3(s, s, s);
		}
		return scale.cast<Vec3>();
	};

	if (CBaseObject* pObject = EditingObjectFor(pEntity))
	{
		// The editor object owns the transform in edit mode; writing the runtime
		// entity would be overwritten on the next editor update.
		CUndo undo("CrythonNative: entity transform");
		if (!position.is_none())
		{
			if (world)
				pObject->SetWorldPos(position.cast<Vec3>());
			else
				pObject->SetPos(position.cast<Vec3>());
		}
		if (!rotation.is_none())
			pObject->SetRotation(rotation.cast<Quat>());
		if (!scale.is_none())
			pObject->SetScale(scaleValue());
		return;
	}

	if (world && !position.is_none())
	{
		Matrix34 tm = pEntity->GetWorldTM();
		tm.SetTranslation(position.cast<Vec3>());
		pEntity->SetWorldTM(tm, ENTITY_XFORM_EDITOR);
	}
	else if (!position.is_none())
		pEntity->SetPos(position.cast<Vec3>(), ENTITY_XFORM_EDITOR);
	if (!rotation.is_none())
		pEntity->SetRotation(rotation.cast<Quat>(), ENTITY_XFORM_EDITOR);
	if (!scale.is_none())
		pEntity->SetScale(scaleValue(), ENTITY_XFORM_EDITOR);
}

} // namespace

void RegisterEntity(py::module_& m)
{
	//////////////////////////////////////////////////////////////////////////
	py::module_ flags = m.def_submodule("flags", "EEntityFlags values for Entity.flags.");
	flags.attr("CASTSHADOW") = static_cast<uint32>(ENTITY_FLAG_CASTSHADOW);
	flags.attr("UNREMOVABLE") = static_cast<uint32>(ENTITY_FLAG_UNREMOVABLE);
	flags.attr("GOOD_OCCLUDER") = static_cast<uint32>(ENTITY_FLAG_GOOD_OCCLUDER);
	flags.attr("CALC_PHYSICS") = static_cast<uint32>(ENTITY_FLAG_CALC_PHYSICS);
	flags.attr("CLIENT_ONLY") = static_cast<uint32>(ENTITY_FLAG_CLIENT_ONLY);
	flags.attr("SERVER_ONLY") = static_cast<uint32>(ENTITY_FLAG_SERVER_ONLY);
	flags.attr("TRIGGER_AREAS") = static_cast<uint32>(ENTITY_FLAG_TRIGGER_AREAS);
	flags.attr("NO_SAVE") = static_cast<uint32>(ENTITY_FLAG_NO_SAVE);
	flags.attr("CAMERA_SOURCE") = static_cast<uint32>(ENTITY_FLAG_CAMERA_SOURCE);
	flags.attr("UPDATE_HIDDEN") = static_cast<uint32>(ENTITY_FLAG_UPDATE_HIDDEN);
	flags.attr("SPAWNED") = static_cast<uint32>(ENTITY_FLAG_SPAWNED);
	flags.attr("OUTDOORONLY") = static_cast<uint32>(ENTITY_FLAG_OUTDOORONLY);
	flags.attr("RECVWIND") = static_cast<uint32>(ENTITY_FLAG_RECVWIND);
	flags.attr("PROCEDURAL") = static_cast<uint32>(ENTITY_FLAG_PROCEDURAL);

	//////////////////////////////////////////////////////////////////////////
	py::class_<HComponent>(m, "Component", "Entity component instance (resolved by entity + instance GUID).")
		.def_property_readonly("guid", [](const HComponent& h) { return GuidToString(h.instanceGuid); }, "Instance GUID.")
		.def_property_readonly("is_valid", [](const HComponent& h) { CN_MAIN_THREAD(); return h.TryResolve() != nullptr; })
		.def_property_readonly("entity", [](const HComponent& h) { return HEntity(h.entityId); })
		.def_property_readonly("type_guid", [](const HComponent& h) { return GuidToString(h.Resolve()->GetClassDesc().GetGUID()); })
		.def_property_readonly("type_name", [](const HComponent& h) { return std::string(h.Resolve()->GetClassDesc().GetName().c_str()); })
		.def_property_readonly("label", [](const HComponent& h) { return std::string(DescLabel(h.Resolve()->GetClassDesc())); })
		.def_property("name", [](const HComponent& h) { return string(h.Resolve()->GetName()); },
		              [](const HComponent& h, const std::string& name) { h.Resolve()->SetName(name.c_str()); })
		.def_property_readonly("type_info", [](const HComponent& h) { return ComponentTypeInfo(h.Resolve()->GetClassDesc()); })
		.def_property_readonly("is_user_added", [](const HComponent& h)
		{
			return h.Resolve()->GetComponentFlags().Check(EEntityComponentFlags::UserAdded);
		})
		.def("get_properties", [](const HComponent& h, bool raw)
		{
			const std::string json = SaveJson(*h.Resolve());
			py::object parsed = JsonToPython(json.data(), json.size());
			return raw ? parsed : FriendlyProperties(parsed);
		}, py::arg("raw") = false,
		"All serialized properties as a dict (Schematyc members at top level, legacy property\n"
		"group under 'legacy'). raw=True returns the archive layout {'schematyc': ..., 'legacy': ...}.\n"
		"Vec3 values are {'x','y','z'} dicts, enums are their names.")
		.def("get_property", [](const HComponent& h, const std::string& path)
		{
			const std::string json = SaveJson(*h.Resolve());
			return GetNested(FriendlyProperties(JsonToPython(json.data(), json.size())), path);
		}, py::arg("path"), "Property by name or 'group/member' path.")
		.def("set_properties", [](const HComponent& h, py::dict values)
		{
			WriteComponentProperties(*h.Resolve(), RawFromFriendly(values));
		}, py::arg("values"),
		"Write properties from a (partial) dict in the get_properties() layout. Keys that are\n"
		"absent keep their value. Undoable for editor-owned entities.")
		.def("set_property", [](const HComponent& h, const std::string& path, py::object value)
		{
			IEntityComponent* pComponent = h.Resolve();
			const std::string json = SaveJson(*pComponent);
			py::dict friendly = FriendlyProperties(JsonToPython(json.data(), json.size())).cast<py::dict>();
			SetNested(friendly, path, value);
			WriteComponentProperties(*pComponent, RawFromFriendly(friendly));
		}, py::arg("path"), py::arg("value"))
		.def("get_properties_json", [](const HComponent& h) { return SaveJson(*h.Resolve()); },
		     "Raw yasli JSON text of the component properties.")
		.def("set_properties_json", [](const HComponent& h, const std::string& json)
		{
			WriteComponentProperties(*h.Resolve(), JsonToPython(json.data(), json.size()).cast<py::dict>());
		}, py::arg("json"))
		.def("remove", [](const HComponent& h)
		{
			IEntityComponent* pComponent = h.Resolve();
			IEntity* pEntity = pComponent->GetEntity();
			CBaseObject* pObject = EditingObjectFor(pEntity);
			if (pObject)
			{
				DynArray<char> properties;
				SaveBinary(*pComponent, properties);
				CUndo undo("CrythonNative: remove component");
				if (CUndo::IsRecording())
					CUndo::Record(new CUndoComponentPresence(pObject->GetId(), pComponent->GetClassDesc().GetGUID(), pComponent->GetGUID(), std::move(properties), false));
				pEntity->RemoveComponent(pComponent);
				pObject->SetLayerModified();
				ObjectManager().EmitPopulateInspectorEvent();
			}
			else
				pEntity->RemoveComponent(pComponent);
		}, "Remove this component from its entity (undoable for editor-owned entities).")
		.def("__eq__", [](const HComponent& a, const HComponent& b) { return a.entityId == b.entityId && a.instanceGuid == b.instanceGuid; })
		.def("__hash__", [](const HComponent& h) { return std::hash<uint64>()(h.instanceGuid.hipart ^ h.instanceGuid.lopart); })
		.def("__repr__", [](const HComponent& h)
		{
			CN_MAIN_THREAD();
			IEntityComponent* pComponent = h.TryResolve();
			return pComponent ? "<Component " + std::string(pComponent->GetClassDesc().GetName().c_str()) + " on entity " + std::to_string(h.entityId) + ">"
			                  : "<Component " + GuidToString(h.instanceGuid) + " (removed)>";
		});

	//////////////////////////////////////////////////////////////////////////
	py::class_<HEntity>(m, "Entity", "Runtime entity (IEntity), resolved by EntityId on every call.")
		.def(py::init([](EntityId id) { return HEntity(id); }), py::arg("entity_id"))
		.def_property_readonly("id", [](const HEntity& h) { return h.id; })
		.def_property_readonly("guid", [](const HEntity& h) { return GuidToString(h.Resolve()->GetGuid()); })
		.def_property_readonly("is_valid", [](const HEntity& h) { CN_MAIN_THREAD(); return h.TryResolve() != nullptr; })
		.def_property("name", [](const HEntity& h) { return string(h.Resolve()->GetName()); },
		              [](const HEntity& h, const std::string& name)
		{
			IEntity* pEntity = h.Resolve();
			if (CBaseObject* pObject = EditingObjectFor(pEntity))
			{
				CUndo undo("CrythonNative: rename");
				if (!ObjectManager().ChangeObjectName(pObject, name.c_str(), true))
					throw py::value_error("cannot rename to '" + name + "'");
			}
			else
				pEntity->SetName(name.c_str());
		})
		.def_property_readonly("class_name", [](const HEntity& h)
		{
			IEntityClass* pClass = h.Resolve()->GetClass();
			return pClass ? string(pClass->GetName()) : string();
		})
		.def_property("position", [](const HEntity& h) { return h.Resolve()->GetPos(); },
		              [](const HEntity& h, py::object pos) { SetEntityTransform(h.Resolve(), pos, py::none(), py::none(), false); },
		              "Local position. Editor-owned entities are moved through their editor object (undoable).")
		.def_property("rotation", [](const HEntity& h) { return h.Resolve()->GetRotation(); },
		              [](const HEntity& h, py::object rot) { SetEntityTransform(h.Resolve(), py::none(), rot, py::none(), false); })
		.def_property("scale", [](const HEntity& h) { return h.Resolve()->GetScale(); },
		              [](const HEntity& h, py::object scale) { SetEntityTransform(h.Resolve(), py::none(), py::none(), scale, false); })
		.def_property("world_position", [](const HEntity& h) { return h.Resolve()->GetWorldPos(); },
		              [](const HEntity& h, py::object pos) { SetEntityTransform(h.Resolve(), pos, py::none(), py::none(), true); })
		.def_property_readonly("world_rotation", [](const HEntity& h) { return h.Resolve()->GetWorldRotation(); })
		.def_property_readonly("world_scale", [](const HEntity& h) { return h.Resolve()->GetWorldScale(); })
		.def_property("world_tm", [](const HEntity& h) { return Matrix34(h.Resolve()->GetWorldTM()); },
		              [](const HEntity& h, const Matrix34& tm)
		{
			IEntity* pEntity = h.Resolve();
			if (CBaseObject* pObject = EditingObjectFor(pEntity))
			{
				CUndo undo("CrythonNative: entity transform");
				pObject->SetWorldTM(tm);
			}
			else
				pEntity->SetWorldTM(tm, ENTITY_XFORM_EDITOR);
		})
		.def_property_readonly("local_tm", [](const HEntity& h) { return Matrix34(h.Resolve()->GetLocalTM()); })
		.def("set_transform", [](const HEntity& h, py::object position, py::object rotation, py::object scale)
		{
			SetEntityTransform(h.Resolve(), position, rotation, scale, false);
		}, py::arg("position") = py::none(), py::arg("rotation") = py::none(), py::arg("scale") = py::none())
		.def_property_readonly("bounds", [](const HEntity& h) { AABB box; box.Reset(); h.Resolve()->GetWorldBounds(box); return box; })
		.def_property_readonly("local_bounds", [](const HEntity& h) { AABB box; box.Reset(); h.Resolve()->GetLocalBounds(box); return box; })
		.def_property("flags", [](const HEntity& h) { return h.Resolve()->GetFlags(); },
		              [](const HEntity& h, uint32 value) { h.Resolve()->SetFlags(value); })
		.def("add_flags", [](const HEntity& h, uint32 value) { h.Resolve()->AddFlags(value); }, py::arg("flags"))
		.def("clear_flags", [](const HEntity& h, uint32 value) { h.Resolve()->ClearFlags(value); }, py::arg("flags"))
		.def("check_flags", [](const HEntity& h, uint32 value) { return h.Resolve()->CheckFlags(value); }, py::arg("flags"))
		.def_property("hidden", [](const HEntity& h) { return h.Resolve()->IsHidden(); },
		              [](const HEntity& h, bool hidden) { h.Resolve()->Hide(hidden); })
		.def_property("invisible", [](const HEntity& h) { return h.Resolve()->IsInvisible(); },
		              [](const HEntity& h, bool invisible) { h.Resolve()->Invisible(invisible); })
		.def_property_readonly("is_updating", [](const HEntity& h) { return h.Resolve()->IsActivatedForUpdates(); })
		.def_property_readonly("parent", [](const HEntity& h) { return EntityOrNone(h.Resolve()->GetParent()); })
		.def_property_readonly("children", [](const HEntity& h)
		{
			IEntity* pEntity = h.Resolve();
			py::list children;
			for (int i = 0; i < pEntity->GetChildCount(); ++i)
			{
				if (IEntity* pChild = pEntity->GetChild(i))
					children.append(HEntity(pChild->GetId()));
			}
			return children;
		})
		.def("attach_child", [](const HEntity& h, const HEntity& child, bool keepTransform)
		{
			h.Resolve()->AttachChild(child.Resolve(), SChildAttachParams(keepTransform ? IEntity::ATTACHMENT_KEEP_TRANSFORMATION : 0));
		}, py::arg("child"), py::arg("keep_transform") = true, "Runtime attachment (use editor Object.link_to for level content).")
		.def("detach", [](const HEntity& h, bool keepTransform)
		{
			h.Resolve()->DetachThis(keepTransform ? IEntity::ATTACHMENT_KEEP_TRANSFORMATION : 0);
		}, py::arg("keep_transform") = true)
		.def_property("material", [](const HEntity& h) -> py::object
		{
			IMaterial* pMaterial = h.Resolve()->GetMaterial();
			return pMaterial ? py::cast(string(pMaterial->GetName())) : py::none();
		}, [](const HEntity& h, py::object material)
		{
			IEntity* pEntity = h.Resolve();
			if (material.is_none())
			{
				pEntity->SetMaterial(nullptr);
				return;
			}
			IMaterialManager* pMaterials = gEnv->p3DEngine ? gEnv->p3DEngine->GetMaterialManager() : nullptr;
			IMaterial* pMaterial = pMaterials ? pMaterials->LoadMaterial(material.cast<std::string>().c_str()) : nullptr;
			if (!pMaterial)
				throw py::value_error("cannot load material '" + material.cast<std::string>() + "'");
			pEntity->SetMaterial(pMaterial);
		}, "Runtime material override (engine IMaterial). For saved level edits use editor Object.material.")
		.def("load_geometry", [](const HEntity& h, int slot, const std::string& path)
		{
			return h.Resolve()->LoadGeometry(slot, path.c_str());
		}, py::arg("slot"), py::arg("path"), "IEntity::LoadGeometry; returns the slot used.")
		.def_property_readonly("slot_count", [](const HEntity& h) { return h.Resolve()->GetSlotCount(); })
		.def_property_readonly("editor_object", [](const HEntity& h) -> py::object
		{
			CBaseObject* pObject = FindEditorObjectForEntity(h.Resolve());
			return pObject ? py::cast(HObject(pObject->GetId())) : py::none();
		}, "The editor Object owning this entity, or None for runtime-only entities.")

		// Components
		.def_property_readonly("components", [](const HEntity& h) { return ComponentsToPy(*h.Resolve(), nullptr); })
		.def("get_components", [](const HEntity& h, const std::string& type)
		{
			return ComponentsToPy(*h.Resolve(), [&](IEntityComponent& c) { return DescMatches(c.GetClassDesc(), type); });
		}, py::arg("type"), "Components whose type name, label or '{type GUID}' matches.")
		.def("get_component", [](const HEntity& h, const std::string& type) -> py::object
		{
			py::list matches = ComponentsToPy(*h.Resolve(), [&](IEntityComponent& c) { return DescMatches(c.GetClassDesc(), type); });
			return py::len(matches) ? py::object(matches[0]) : py::none();
		}, py::arg("type"), "First component matching a type name, label or '{type GUID}', or None.")
		.def("add_component", [](const HEntity& h, const std::string& type, py::object properties)
		{
			IEntity* pEntity = h.Resolve();
			const CEntityComponentClassDesc& desc = ResolveComponentType(type);
			CheckCanAdd(*pEntity, desc);

			CBaseObject* pObject = EditingObjectFor(pEntity);
			std::unique_ptr<CUndo> undo;
			if (pObject)
				undo.reset(new CUndo("CrythonNative: add component"));

			IEntityComponent* pComponent = CreateComponent(*pEntity, desc, CryGUID::Create());
			if (!pComponent)
			{
				if (undo)
					undo->Cancel();
				throw Error(std::string("failed to create component '") + desc.GetName().c_str() + "'");
			}
			if (!properties.is_none())
				LoadJson(*pComponent, PythonToJson(RawFromFriendly(properties.cast<py::dict>())));

			if (pObject)
			{
				DynArray<char> snapshot;
				SaveBinary(*pComponent, snapshot);
				if (CUndo::IsRecording())
					CUndo::Record(new CUndoComponentPresence(pObject->GetId(), desc.GetGUID(), pComponent->GetGUID(), std::move(snapshot), true));
				pObject->SetLayerModified();
				ObjectManager().EmitPopulateInspectorEvent();
			}

			HComponent handle;
			handle.entityId = pEntity->GetId();
			handle.instanceGuid = pComponent->GetGUID();
			return handle;
		}, py::arg("type"), py::arg("properties") = py::none(),
		"Add a component by type name, label or '{type GUID}', optionally with initial properties.\n"
		"Undoable and saved with the level for editor-owned entities.")
		.def("__eq__", [](const HEntity& a, const HEntity& b) { return a.id == b.id; })
		.def("__hash__", [](const HEntity& h) { return std::hash<uint32>()(h.id); })
		.def("__repr__", [](const HEntity& h)
		{
			CN_MAIN_THREAD();
			IEntity* pEntity = h.TryResolve();
			if (!pEntity)
				return "<Entity " + std::to_string(h.id) + " (removed)>";
			return "<Entity " + std::to_string(h.id) + " '" + pEntity->GetName() + "' " + (pEntity->GetClass() ? pEntity->GetClass()->GetName() : "?") + ">";
		});

	//////////////////////////////////////////////////////////////////////////
	// Queries

	m.def("get", [](EntityId id) -> py::object { EntitySystem(); return EntityOrNone(HEntity(id).TryResolve()); }, py::arg("entity_id"));

	m.def("find", [](const std::string& name) { return EntityOrNone(EntitySystem().FindEntityByName(name.c_str())); }, py::arg("name"),
	      "First entity with this exact name, or None.");

	m.def("find_by_guid", [](const std::string& guid) -> py::object
	{
		const EntityId id = EntitySystem().FindEntityByGuid(GuidFromString(guid));
		return EntityOrNone(HEntity(id).TryResolve());
	}, py::arg("guid"));

	m.def("get_entities", [](const std::string& className, const std::string& nameContains)
	{
		IEntityItPtr it = EntitySystem().GetEntityIterator();
		py::list result;
		it->MoveFirst();
		while (IEntity* pEntity = it->Next())
		{
			if (pEntity->IsGarbage())
				continue;
			if (!className.empty() && (!pEntity->GetClass() || stricmp(pEntity->GetClass()->GetName(), className.c_str()) != 0))
				continue;
			if (!nameContains.empty() && !CryStringUtils::stristr(pEntity->GetName(), nameContains.c_str()))
				continue;
			result.append(HEntity(pEntity->GetId()));
		}
		return result;
	}, py::arg("class_name") = "", py::arg("name_contains") = "",
	"All live entities, optionally filtered by class name and a case-insensitive name substring.");

	m.def("get_entity_count", []() { return EntitySystem().GetNumEntities(); });

	m.def("get_entity_classes", []()
	{
		IEntityClassRegistry* pRegistry = EntitySystem().GetClassRegistry();
		std::vector<std::string> names;
		pRegistry->IteratorMoveFirst();
		while (IEntityClass* pClass = pRegistry->IteratorNext())
			names.emplace_back(pClass->GetName());
		return names;
	}, "Every registered entity class name (usable with editor.create_entity / entity.spawn).");

	m.def("get_component_types", [](bool includeHidden)
	{
		if (!gEnv || !gEnv->pSchematyc)
			throw NotReadyError("Schematyc environment is not available");
		py::list result;
		gEnv->pSchematyc->GetEnvRegistry().VisitComponents([&](const Schematyc::IEnvComponent& envComponent)
		{
			py::dict info = ComponentTypeInfo(envComponent.GetDesc());
			if (includeHidden || !info["hidden"].cast<bool>())
				result.append(info);
			return Schematyc::EVisitStatus::Continue;
		});
		return result;
	}, py::arg("include_hidden") = false, "Registered entity component types (guid, name, label, category, ...).");

	m.def("get_component_type", [](const std::string& type) { return ComponentTypeInfo(ResolveComponentType(type)); }, py::arg("type"));

	//////////////////////////////////////////////////////////////////////////
	// Runtime spawn / remove

	m.def("spawn", [](const std::string& className, const std::string& name, py::object position, py::object rotation,
	                  py::object scale, uint32 entityFlags, py::object parent)
	{
		IEntitySystem& entities = EntitySystem();
		SEntitySpawnParams params;
		IEntityClass* pClass = nullptr;
		if (!className.empty())
		{
			pClass = entities.GetClassRegistry()->FindClass(className.c_str());
			if (!pClass)
				throw py::key_error("unknown entity class '" + className + "'");
		}
		params.pClass = pClass ? pClass : entities.GetClassRegistry()->GetDefaultClass();
		params.sName = name.c_str();
		params.nFlags = entityFlags;
		if (!position.is_none())
			params.vPosition = position.cast<Vec3>();
		if (!rotation.is_none())
			params.qRotation = rotation.cast<Quat>();
		if (!scale.is_none())
			params.vScale = scale.cast<Vec3>();
		if (!parent.is_none())
			params.pParent = parent.cast<HEntity&>().Resolve();
		IEntity* pEntity = entities.SpawnEntity(params);
		if (!pEntity)
			throw Error("SpawnEntity failed");
		return HEntity(pEntity->GetId());
	}, py::arg("class_name") = "", py::arg("name") = "", py::arg("position") = py::none(), py::arg("rotation") = py::none(),
	   py::arg("scale") = py::none(), py::arg("flags") = 0u, py::arg("parent") = py::none(),
	"Spawn a runtime-only entity (not an editor object, not saved with the level).\n"
	"For level content use editor.create_entity()/create_empty_entity().");

	m.def("remove", [](const HEntity& entity, bool immediately)
	{
		IEntity* pEntity = entity.Resolve();
		if (FindEditorObjectForEntity(pEntity))
			throw Error("entity belongs to an editor object; delete the editor Object instead (entity.editor_object.delete())");
		EntitySystem().RemoveEntity(pEntity->GetId(), immediately);
	}, py::arg("entity"), py::arg("immediately") = false, "Remove a runtime entity.");
}

} // namespace CrythonNative
