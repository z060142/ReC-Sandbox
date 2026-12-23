// CrythonNative - editor objects, selection, layers, groups and undo.
//
// Every mutating call records Sandbox undo. Calls made inside
// `with CrythonNative.editor.undo_scope("..."):` collapse into one step.
#include "StdAfx.h"
#include "Bindings.h"
#include "EditorHelpers.h"

#include <IObjectManager.h>
#include <IUndoManager.h>
#include <IUndoObject.h>
#include <Objects/BaseObject.h>
#include <Objects/ClassDesc.h>
#include <Objects/EntityObject.h>
#include <Objects/Group.h>
#include <Objects/IObjectLayer.h>
#include <Objects/IObjectLayerManager.h>
#include <Objects/ObjectLayer.h>
#include <Objects/ObjectLayerManager.h>
#include <Objects/SelectionGroup.h>
#include <Util/Variable.h>
#include <PathUtils.h>
#include <CryString/StringUtils.h>
#include <CryEntitySystem/IEntity.h>
#include <CryEntitySystem/IEntityClass.h>

#include <algorithm>
#include <memory>

namespace CrythonNative
{
//////////////////////////////////////////////////////////////////////////
// Handle resolution

CBaseObject* HObject::TryResolve() const
{
	IObjectManager* pObjects = GetIEditor() ? GetIEditor()->GetObjectManager() : nullptr;
	if (!pObjects || guid.IsNull())
		return nullptr;
	CBaseObject* pObject = pObjects->FindObject(guid);
	if (!pObject || pObject->CheckFlags(OBJFLAG_DELETED))
		return nullptr;
	return pObject;
}

CBaseObject* HObject::Resolve() const
{
	CN_MAIN_THREAD();
	CBaseObject* pObject = TryResolve();
	if (!pObject)
		throw InvalidHandleError("editor object " + GuidToString(guid) + " no longer exists");
	return pObject;
}

IObjectLayer* HLayer::TryResolve() const
{
	IObjectManager* pObjects = GetIEditor() ? GetIEditor()->GetObjectManager() : nullptr;
	IObjectLayerManager* pLayers = pObjects ? pObjects->GetIObjectLayerManager() : nullptr;
	return (pLayers && !guid.IsNull()) ? pLayers->FindLayer(guid) : nullptr;
}

IObjectLayer* HLayer::Resolve() const
{
	CN_MAIN_THREAD();
	IObjectLayer* pLayer = TryResolve();
	if (!pLayer)
		throw InvalidHandleError("layer " + GuidToString(guid) + " no longer exists");
	return pLayer;
}

//////////////////////////////////////////////////////////////////////////
// EditorHelpers.h

IObjectManager& ObjectManager()
{
	CN_MAIN_THREAD();
	IObjectManager* pObjects = GetIEditor() ? GetIEditor()->GetObjectManager() : nullptr;
	if (!pObjects)
		throw NotReadyError("editor object manager is not available");
	return *pObjects;
}

CObjectLayerManager& LayerManager()
{
	CObjectLayerManager* pLayers = ObjectManager().GetLayersManager();
	if (!pLayers)
		throw NotReadyError("layer manager is not available (no level loaded?)");
	return *pLayers;
}

CBaseObject* ObjectFromPy(const py::handle& value)
{
	CN_MAIN_THREAD();
	if (py::isinstance<HObject>(value))
		return value.cast<HObject&>().Resolve();
	if (py::isinstance<py::str>(value))
	{
		const std::string text = value.cast<std::string>();
		CBaseObject* pObject = nullptr;
		if (!text.empty() && text.front() == '{')
			pObject = HObject(GuidFromString(text)).TryResolve();
		else
			pObject = ObjectManager().FindObject(text.c_str());
		if (!pObject)
			throw InvalidHandleError("no editor object named/with GUID '" + text + "'");
		return pObject;
	}
	throw py::type_error("expected CrythonNative.editor.Object, an object name or a GUID string");
}

std::vector<CBaseObject*> ObjectsFromPy(const py::handle& value)
{
	std::vector<CBaseObject*> objects;
	if (py::isinstance<HObject>(value) || py::isinstance<py::str>(value))
	{
		objects.push_back(ObjectFromPy(value));
		return objects;
	}
	for (py::handle item : value)
		objects.push_back(ObjectFromPy(item));
	return objects;
}

py::list ObjectsToPy(const std::vector<CBaseObject*>& objects)
{
	py::list result;
	for (CBaseObject* pObject : objects)
	{
		if (pObject && !pObject->CheckFlags(OBJFLAG_DELETED))
			result.append(HObject(pObject->GetId()));
	}
	return result;
}

IObjectLayer* LayerFromPy(const py::handle& value)
{
	CN_MAIN_THREAD();
	if (py::isinstance<HLayer>(value))
		return value.cast<HLayer&>().Resolve();
	if (py::isinstance<py::str>(value))
	{
		const std::string text = value.cast<std::string>();
		IObjectLayerManager* pLayers = ObjectManager().GetIObjectLayerManager();
		IObjectLayer* pLayer = nullptr;
		if (pLayers)
		{
			if (!text.empty() && text.front() == '{')
				pLayer = pLayers->FindLayer(GuidFromString(text));
			if (!pLayer)
				pLayer = pLayers->FindLayerByFullName(text.c_str());
			if (!pLayer)
				pLayer = pLayers->FindLayerByName(text.c_str());
		}
		if (!pLayer)
			throw InvalidHandleError("no layer named '" + text + "'");
		return pLayer;
	}
	throw py::type_error("expected CrythonNative.editor.Layer, a layer name/full name or a GUID string");
}

CBaseObject* FindEditorObjectForEntity(IEntity* pEntity)
{
	if (!pEntity || !GetIEditor() || !GetIEditor()->GetObjectManager())
		return nullptr;
	IObjectManager* pObjects = GetIEditor()->GetObjectManager();
	// Editor entity objects normally share their GUID with the runtime entity.
	if (CBaseObject* pObject = pObjects->FindObject(pEntity->GetGuid()))
	{
		if (pObject->GetIEntity() == pEntity)
			return pObject;
	}
	CBaseObjectsArray objects;
	pObjects->GetObjects(objects);
	for (CBaseObject* pObject : objects)
	{
		if (pObject->GetIEntity() == pEntity)
			return pObject;
	}
	return nullptr;
}

//////////////////////////////////////////////////////////////////////////
// Variable blocks (legacy object / Lua entity properties)

py::object VariableToPy(IVariable* pVar)
{
	if (!pVar)
		return py::none();
	if (pVar->GetType() == IVariable::ARRAY)
	{
		py::dict children;
		for (int i = 0; i < pVar->GetNumVariables(); ++i)
		{
			IVariable* pChild = pVar->GetVariable(i);
			if (pChild)
				children[ToPyStr(pChild->GetName())] = VariableToPy(pChild);
		}
		return std::move(children);
	}
	switch (pVar->GetType())
	{
	case IVariable::INT:
		{
			int value = 0;
			pVar->Get(value);
			return py::int_(value);
		}
	case IVariable::BOOL:
		{
			bool value = false;
			pVar->Get(value);
			return py::bool_(value);
		}
	case IVariable::FLOAT:
		{
			float value = 0.0f;
			pVar->Get(value);
			return py::float_(value);
		}
	case IVariable::VECTOR:
		{
			Vec3 value(0.0f, 0.0f, 0.0f);
			pVar->Get(value);
			return py::cast(value);
		}
	case IVariable::STRING:
		{
			string value;
			pVar->Get(value);
			return py::cast(value);
		}
	default:
		return py::cast(pVar->GetDisplayValue());
	}
}

py::dict VariableContainerToPy(const IVariableContainer* pContainer)
{
	py::dict result;
	if (!pContainer)
		return result;
	for (int i = 0; i < pContainer->GetNumVariables(); ++i)
	{
		IVariable* pVar = pContainer->GetVariable(i);
		if (pVar)
			result[ToPyStr(pVar->GetName())] = VariableToPy(pVar);
	}
	return result;
}

void SetVariableFromPy(IVariable* pVar, const py::handle& value)
{
	switch (pVar->GetType())
	{
	case IVariable::INT:
		pVar->Set(value.cast<int>());
		return;
	case IVariable::BOOL:
		pVar->Set(value.cast<bool>());
		return;
	case IVariable::FLOAT:
		pVar->Set(value.cast<float>());
		return;
	case IVariable::VECTOR:
		pVar->Set(value.cast<Vec3>());
		return;
	case IVariable::STRING:
		pVar->Set(value.cast<string>());
		return;
	case IVariable::ARRAY:
		{
			if (!py::isinstance<py::dict>(value))
				throw py::type_error(std::string("variable '") + pVar->GetName() + "' is a group; pass a dict");
			for (auto item : value.cast<py::dict>())
			{
				const std::string childName = py::str(item.first);
				IVariable* pChild = nullptr;
				for (int i = 0; i < pVar->GetNumVariables() && !pChild; ++i)
				{
					IVariable* pCandidate = pVar->GetVariable(i);
					if (pCandidate && childName == pCandidate->GetName())
						pChild = pCandidate;
				}
				if (!pChild)
					throw py::key_error("no variable '" + childName + "' in group '" + pVar->GetName() + "'");
				SetVariableFromPy(pChild, item.second);
			}
			return;
		}
	default:
		pVar->SetDisplayValue(py::str(value).cast<string>());
		return;
	}
}

IVariable* FindVariable(IVariableContainer* pContainer, const std::string& name)
{
	if (!pContainer)
		return nullptr;
	// Accept "Group/Child" paths as well as plain recursive names.
	const size_t slash = name.find('/');
	if (slash == std::string::npos)
		return pContainer->FindVariable(name.c_str(), true, false);

	IVariable* pGroup = pContainer->FindVariable(name.substr(0, slash).c_str(), true, false);
	if (!pGroup)
		return nullptr;
	return FindVariable(pGroup, name.substr(slash + 1));
}

namespace
{
//////////////////////////////////////////////////////////////////////////
// Object helpers

CVarBlock* EntityPropertyBlock(CBaseObject* pObject, int which)
{
	if (!pObject->IsKindOf(RUNTIME_CLASS(CEntityObject)))
		return nullptr;
	CEntityObject* pEntityObject = static_cast<CEntityObject*>(pObject);
	return which == 2 ? pEntityObject->GetProperties2() : pEntityObject->GetProperties();
}

IVariableContainer* PropertyContainer(CBaseObject* pObject, const std::string& source)
{
	if (source == "object")
		return pObject->GetVarObject();
	if (source == "entity")
		return EntityPropertyBlock(pObject, 1);
	if (source == "entity2")
		return EntityPropertyBlock(pObject, 2);
	throw py::value_error("source must be 'entity', 'entity2' or 'object'");
}

std::string ObjectClassName(CBaseObject* pObject)
{
	CObjectClassDesc* pDesc = pObject->GetClassDesc();
	return pDesc ? std::string(pDesc->ClassName()) : std::string();
}

void ApplyTransform(CBaseObject* pObject, const py::object& position, const py::object& rotation, const py::object& scale)
{
	if (!position.is_none())
		pObject->SetPos(position.cast<Vec3>());
	if (!rotation.is_none())
		pObject->SetRotation(rotation.cast<Quat>());
	if (!scale.is_none())
	{
		if (py::isinstance<py::float_>(scale) || py::isinstance<py::int_>(scale))
		{
			const float uniform = scale.cast<float>();
			pObject->SetScale(Vec3(uniform, uniform, uniform));
		}
		else
			pObject->SetScale(scale.cast<Vec3>());
	}
}

void ApplyName(CBaseObject* pObject, const std::string& name, bool unique)
{
	if (name.empty())
		throw py::value_error("object name must not be empty");
	if (!ObjectManager().ChangeObjectName(pObject, name.c_str(), unique))
		throw py::value_error("cannot rename object to '" + name + "' (duplicate or invalid name; pass unique=True to auto-suffix)");
}

bool MatchesType(CBaseObject* pObject, const std::string& typeFilter)
{
	if (typeFilter.empty())
		return true;
	return stricmp(pObject->GetTypeName().c_str(), typeFilter.c_str()) == 0 ||
	       stricmp(ObjectClassName(pObject).c_str(), typeFilter.c_str()) == 0;
}

CBaseObject* CreateObjectImpl(const std::string& typeName, const std::string& file, const py::object& name,
                              const py::object& position, const py::object& rotation, const py::object& scale,
                              const py::object& layer, bool select)
{
	IObjectManager& objects = ObjectManager();
	if (!objects.CanCreateObject())
		throw NotReadyError("objects cannot be created right now (no level loaded?)");

	CUndo undo("CrythonNative: create object");
	CBaseObject* pObject = objects.NewObject(string(typeName.c_str()), nullptr, string(file.c_str()));
	if (!pObject)
	{
		undo.Cancel();
		throw Error("NewObject('" + typeName + "', '" + file + "') failed; see editor.get_object_classes() for valid type names");
	}

	if (!layer.is_none())
		pObject->SetLayer(LayerFromPy(layer));
	if (!name.is_none())
		ApplyName(pObject, name.cast<std::string>(), true);
	ApplyTransform(pObject, position, rotation, scale);

	if (select)
		objects.SelectObject(pObject);
	return pObject;
}

//////////////////////////////////////////////////////////////////////////
// Undo scopes (context managers)

struct SUndoScope
{
	std::string            description;
	std::unique_ptr<CUndo> undo;

	SUndoScope& Enter()
	{
		CN_MAIN_THREAD();
		undo.reset(new CUndo(description.c_str()));
		return *this;
	}

	bool Exit(const py::object& excType, const py::object&, const py::object&)
	{
		if (undo)
		{
			if (!excType.is_none())
				undo->Cancel();
			undo.reset();
		}
		return false; // never swallow the exception
	}

	void Cancel()
	{
		if (undo)
			undo->Cancel();
	}
};

struct SSuspendUndoScope
{
	std::unique_ptr<CScopedSuspendUndo> suspend;

	SSuspendUndoScope& Enter()
	{
		CN_MAIN_THREAD();
		suspend.reset(new CScopedSuspendUndo());
		return *this;
	}

	bool Exit(const py::object&, const py::object&, const py::object&)
	{
		suspend.reset();
		return false;
	}
};

IUndoManager& UndoManager()
{
	CN_MAIN_THREAD();
	IUndoManager* pUndo = GetIEditor() ? GetIEditor()->GetIUndoManager() : nullptr;
	if (!pUndo)
		throw NotReadyError("undo manager is not available");
	return *pUndo;
}

py::list LayerList(const std::vector<IObjectLayer*>& layers)
{
	py::list result;
	for (IObjectLayer* pLayer : layers)
	{
		if (pLayer)
			result.append(HLayer(pLayer->GetGUID()));
	}
	return result;
}

CObjectLayer* AsObjectLayer(IObjectLayer* pLayer)
{
	return static_cast<CObjectLayer*>(pLayer);
}

} // namespace

void RegisterEditorEnvironment(py::module_& m); // BindEditorEnv.cpp

void RegisterEditor(py::module_& m)
{
	//////////////////////////////////////////////////////////////////////////
	// Object types (ObjectType bit flags)
	py::module_ types = m.def_submodule("object_types", "ObjectType bit flags (Object.type).");
	types.attr("GROUP") = int(OBJTYPE_GROUP);
	types.attr("TAGPOINT") = int(OBJTYPE_TAGPOINT);
	types.attr("AIPOINT") = int(OBJTYPE_AIPOINT);
	types.attr("ENTITY") = int(OBJTYPE_ENTITY);
	types.attr("SHAPE") = int(OBJTYPE_SHAPE);
	types.attr("VOLUME") = int(OBJTYPE_VOLUME);
	types.attr("BRUSH") = int(OBJTYPE_BRUSH);
	types.attr("PREFAB") = int(OBJTYPE_PREFAB);
	types.attr("SOLID") = int(OBJTYPE_SOLID);
	types.attr("ROAD") = int(OBJTYPE_ROAD);
	types.attr("DECAL") = int(OBJTYPE_DECAL);
	types.attr("GEOMCACHE") = int(OBJTYPE_GEOMCACHE);
	types.attr("OTHER") = int(OBJTYPE_OTHER);
	types.attr("ANY") = py::int_(static_cast<uint32>(OBJTYPE_ANY));

	//////////////////////////////////////////////////////////////////////////
	py::class_<HLayer>(m, "Layer", "Editor layer or layer folder (resolved by GUID).")
		.def_property_readonly("guid", [](const HLayer& h) { return GuidToString(h.guid); })
		.def_property_readonly("is_valid", [](const HLayer& h) { CN_MAIN_THREAD(); return h.TryResolve() != nullptr; })
		.def_property("name", [](const HLayer& h) { return h.Resolve()->GetName(); },
		              [](const HLayer& h, const std::string& name)
		{
			CUndo undo("CrythonNative: rename layer");
			AsObjectLayer(h.Resolve())->SetName(string(name.c_str()), true);
		})
		.def_property_readonly("full_name", [](const HLayer& h) { return h.Resolve()->GetFullName(); })
		.def_property_readonly("file_path", [](const HLayer& h) { return h.Resolve()->GetLayerFilepath(); })
		.def_property_readonly("is_folder", [](const HLayer& h) { return h.Resolve()->IsFolder(); })
		.def_property_readonly("is_modified", [](const HLayer& h) { return AsObjectLayer(h.Resolve())->IsModified(); })
		.def_property_readonly("layer_type", [](const HLayer& h)
		{
			switch (AsObjectLayer(h.Resolve())->GetLayerType())
			{
			case eObjectLayerType_Folder:  return "folder";
			case eObjectLayerType_Terrain: return "terrain";
			default:                       return "layer";
			}
		})
		.def_property("visible", [](const HLayer& h) { return h.Resolve()->IsVisible(false); },
		              [](const HLayer& h, bool visible)
		{
			CUndo undo("CrythonNative: layer visibility");
			h.Resolve()->SetVisible(visible, false);
		})
		.def_property("frozen", [](const HLayer& h) { return h.Resolve()->IsFrozen(false); },
		              [](const HLayer& h, bool frozen)
		{
			CUndo undo("CrythonNative: layer freeze");
			h.Resolve()->SetFrozen(frozen, false);
		})
		.def("set_visible", [](const HLayer& h, bool visible, bool recursive)
		{
			CUndo undo("CrythonNative: layer visibility");
			h.Resolve()->SetVisible(visible, recursive);
		}, py::arg("visible"), py::arg("recursive") = true)
		.def("set_frozen", [](const HLayer& h, bool frozen, bool recursive)
		{
			CUndo undo("CrythonNative: layer freeze");
			h.Resolve()->SetFrozen(frozen, recursive);
		}, py::arg("frozen"), py::arg("recursive") = true)
		.def_property("color", [](const HLayer& h)
		{
			const ColorB c = AsObjectLayer(h.Resolve())->GetColor();
			return py::make_tuple(c.r, c.g, c.b);
		}, [](const HLayer& h, py::sequence rgb)
		{
			AsObjectLayer(h.Resolve())->SetColor(ColorB(rgb[0].cast<uint8>(), rgb[1].cast<uint8>(), rgb[2].cast<uint8>()), true);
		})
		.def_property_readonly("parent", [](const HLayer& h) -> py::object
		{
			IObjectLayer* pParent = h.Resolve()->GetParentIObjectLayer();
			return pParent ? py::cast(HLayer(pParent->GetGUID())) : py::none();
		})
		.def_property_readonly("children", [](const HLayer& h)
		{
			IObjectLayer* pLayer = h.Resolve();
			std::vector<IObjectLayer*> children;
			for (int i = 0; i < pLayer->GetChildCount(); ++i)
				children.push_back(pLayer->GetChildIObjectLayer(i));
			return LayerList(children);
		})
		.def("get_objects", [](const HLayer& h)
		{
			CObjectLayer* pLayer = AsObjectLayer(h.Resolve());
			CBaseObjectsArray objects;
			ObjectManager().GetObjects(objects, pLayer);
			return ObjectsToPy(objects);
		}, "Objects that live directly on this layer.")
		.def("make_current", [](const HLayer& h) { LayerManager().SetCurrentLayer(AsObjectLayer(h.Resolve())); })
		.def("delete", [](const HLayer& h)
		{
			CObjectLayer* pLayer = AsObjectLayer(h.Resolve());
			if (!LayerManager().CanDeleteLayer(pLayer))
				throw Error("layer '" + std::string(pLayer->GetName().c_str()) + "' cannot be deleted");
			return LayerManager().DeleteLayer(pLayer, true, true);
		})
		.def("__eq__", [](const HLayer& a, const HLayer& b) { return a.guid == b.guid; })
		.def("__hash__", [](const HLayer& h) { return std::hash<uint64>()(h.guid.hipart ^ (h.guid.lopart * 31)); })
		.def("__repr__", [](const HLayer& h)
		{
			IObjectLayer* pLayer = h.TryResolve();
			return pLayer ? "<Layer '" + std::string(pLayer->GetFullName().c_str()) + "'>" : "<Layer " + GuidToString(h.guid) + " (deleted)>";
		});

	//////////////////////////////////////////////////////////////////////////
	py::class_<HObject>(m, "Object", "Editor object (CBaseObject), resolved by GUID on every call.")
		.def(py::init([](const std::string& guid) { return HObject(GuidFromString(guid)); }), py::arg("guid"))
		.def_property_readonly("guid", [](const HObject& h) { return GuidToString(h.guid); })
		.def_property_readonly("is_valid", [](const HObject& h) { CN_MAIN_THREAD(); return h.TryResolve() != nullptr; })
		.def_property("name", [](const HObject& h) { return h.Resolve()->GetName(); },
		              [](const HObject& h, const std::string& name)
		{
			CUndo undo("CrythonNative: rename object");
			ApplyName(h.Resolve(), name, false);
		})
		.def("rename", [](const HObject& h, const std::string& name, bool unique)
		{
			CBaseObject* pObject = h.Resolve();
			CUndo undo("CrythonNative: rename object");
			ApplyName(pObject, name, unique);
			return pObject->GetName();
		}, py::arg("name"), py::arg("unique") = false, "Rename; unique=True appends a number if the name is taken. Returns the final name.")
		.def_property_readonly("type_name", [](const HObject& h) { return h.Resolve()->GetTypeName(); },
		                       "Object type, e.g. 'Brush', 'Entity', 'Group', 'Prefab', 'TagPoint'.")
		.def_property_readonly("class_name", [](const HObject& h) { return ObjectClassName(h.Resolve()); },
		                       "Object class descriptor name, e.g. 'StdEntity', 'EntityWithComponent', 'Brush'.")
		.def_property_readonly("type_description", [](const HObject& h) { return h.Resolve()->GetTypeDescription(); })
		.def_property_readonly("type", [](const HObject& h) { return static_cast<uint32>(h.Resolve()->GetType()); },
		                       "ObjectType bit flag, see editor.object_types.")
		.def_property("position", [](const HObject& h) { return h.Resolve()->GetPos(); },
		              [](const HObject& h, const Vec3& pos) { CUndo undo("CrythonNative: move"); h.Resolve()->SetPos(pos); },
		              "Local position (relative to the parent/link).")
		.def_property("rotation", [](const HObject& h) { return h.Resolve()->GetRotation(); },
		              [](const HObject& h, const Quat& rot) { CUndo undo("CrythonNative: rotate"); h.Resolve()->SetRotation(rot); })
		.def_property("scale", [](const HObject& h) { return h.Resolve()->GetScale(); },
		              [](const HObject& h, const Vec3& scale) { CUndo undo("CrythonNative: scale"); h.Resolve()->SetScale(scale); })
		.def_property("world_position", [](const HObject& h) { return h.Resolve()->GetWorldPos(); },
		              [](const HObject& h, const Vec3& pos) { CUndo undo("CrythonNative: move"); h.Resolve()->SetWorldPos(pos); })
		.def_property("world_tm", [](const HObject& h) { return h.Resolve()->GetWorldTM(); },
		              [](const HObject& h, const Matrix34& tm) { CUndo undo("CrythonNative: transform"); h.Resolve()->SetWorldTM(tm); })
		.def_property("local_tm", [](const HObject& h) { return h.Resolve()->GetLocalTM(); },
		              [](const HObject& h, const Matrix34& tm) { CUndo undo("CrythonNative: transform"); h.Resolve()->SetLocalTM(tm); })
		.def("set_transform", [](const HObject& h, py::object position, py::object rotation, py::object scale)
		{
			CBaseObject* pObject = h.Resolve();
			CUndo undo("CrythonNative: transform");
			ApplyTransform(pObject, position, rotation, scale);
		}, py::arg("position") = py::none(), py::arg("rotation") = py::none(), py::arg("scale") = py::none(),
		   "Set any of local position/rotation/scale in one undo step. scale may be a float.")
		.def_property_readonly("bounds", [](const HObject& h) { AABB box; box.Reset(); h.Resolve()->GetBoundBox(box); return box; },
		                       "World-space bounding box.")
		.def_property_readonly("local_bounds", [](const HObject& h) { AABB box; box.Reset(); h.Resolve()->GetLocalBounds(box); return box; })
		.def_property("hidden", [](const HObject& h) { return h.Resolve()->IsHidden(); },
		              [](const HObject& h, bool hidden) { CUndo undo("CrythonNative: hide"); ObjectManager().HideObject(h.Resolve(), hidden); })
		.def_property("frozen", [](const HObject& h) { return h.Resolve()->IsFrozen(); },
		              [](const HObject& h, bool frozen) { CUndo undo("CrythonNative: freeze"); ObjectManager().FreezeObject(h.Resolve(), frozen); })
		.def_property("selected", [](const HObject& h) { return h.Resolve()->IsSelected(); },
		              [](const HObject& h, bool selected)
		{
			CUndo undo("CrythonNative: select");
			if (selected)
				ObjectManager().AddObjectToSelection(h.Resolve());
			else
				ObjectManager().UnselectObject(h.Resolve());
		})
		.def_property_readonly("flags", [](const HObject& h) { return h.Resolve()->GetFlags(); })
		.def_property("color", [](const HObject& h)
		{
			const ColorB c = h.Resolve()->GetColor();
			return py::make_tuple(c.r, c.g, c.b);
		}, [](const HObject& h, py::sequence rgb)
		{
			CUndo undo("CrythonNative: color");
			h.Resolve()->ChangeColor(ColorB(rgb[0].cast<uint8>(), rgb[1].cast<uint8>(), rgb[2].cast<uint8>()));
		})
		.def_property("layer", [](const HObject& h) -> py::object
		{
			IObjectLayer* pLayer = h.Resolve()->GetLayer();
			return pLayer ? py::cast(HLayer(pLayer->GetGUID())) : py::none();
		}, [](const HObject& h, py::object layer)
		{
			CBaseObject* pObject = h.Resolve();
			IObjectLayer* pLayer = LayerFromPy(layer);
			CUndo undo("CrythonNative: set layer");
			pObject->SetLayer(pLayer);
		}, "Layer of the object. Assign a Layer, a layer name/full name or a GUID.")
		.def_property("material", [](const HObject& h) { return h.Resolve()->GetMaterialName(); },
		              [](const HObject& h, py::object material)
		{
			CBaseObject* pObject = h.Resolve();
			CUndo undo("CrythonNative: set material");
			if (material.is_none() || material.cast<std::string>().empty())
				pObject->SetMaterial(static_cast<IEditorMaterial*>(nullptr));
			else
				pObject->SetMaterial(material.cast<string>());
		}, "Custom material path (e.g. 'materials/rock'); assign '' or None to clear.")
		.def_property_readonly("asset_path", [](const HObject& h) { return h.Resolve()->GetAssetPath(); },
		                       "Main asset of the object: geometry for brushes, class/geometry for entities.")
		.def_property_readonly("entity", [](const HObject& h) -> py::object
		{
			IEntity* pEntity = h.Resolve()->GetIEntity();
			return pEntity ? py::cast(HEntity(pEntity->GetId())) : py::none();
		}, "Runtime entity (CrythonNative.entity.Entity) or None for non-entity objects.")
		.def_property_readonly("entity_class", [](const HObject& h) -> py::object
		{
			IEntity* pEntity = h.Resolve()->GetIEntity();
			return (pEntity && pEntity->GetClass()) ? py::cast(string(pEntity->GetClass()->GetName())) : py::none();
		})
		.def_property_readonly("is_entity", [](const HObject& h) { return h.Resolve()->GetIEntity() != nullptr; })
		.def_property_readonly("parent", [](const HObject& h) -> py::object
		{
			CBaseObject* pParent = h.Resolve()->GetParent();
			return pParent ? py::cast(HObject(pParent->GetId())) : py::none();
		}, "Group/prefab that contains this object, or None.")
		.def_property_readonly("linked_to", [](const HObject& h) -> py::object
		{
			CBaseObject* pParent = h.Resolve()->GetLinkedTo();
			return pParent ? py::cast(HObject(pParent->GetId())) : py::none();
		}, "Object this one is linked to, or None.")
		.def_property_readonly("children", [](const HObject& h)
		{
			CBaseObject* pObject = h.Resolve();
			std::vector<CBaseObject*> children;
			for (size_t i = 0; i < pObject->GetChildCount(); ++i)
				children.push_back(pObject->GetChild(i));
			return ObjectsToPy(children);
		}, "Direct members (groups/prefabs).")
		.def_property_readonly("linked_objects", [](const HObject& h)
		{
			CBaseObject* pObject = h.Resolve();
			std::vector<CBaseObject*> linked;
			for (size_t i = 0; i < pObject->GetLinkedObjectCount(); ++i)
				linked.push_back(pObject->GetLinkedObject(i));
			return ObjectsToPy(linked);
		})
		.def("get_all_children", [](const HObject& h)
		{
			std::vector<CBaseObject*> children;
			h.Resolve()->GetAllChildren(children);
			return ObjectsToPy(children);
		})
		.def("link_to", [](const HObject& h, py::object parent, bool keepPosition)
		{
			CBaseObject* pObject = h.Resolve();
			CBaseObject* pParent = ObjectFromPy(parent);
			if (!pObject->CanLinkTo(pParent))
				throw Error("object cannot be linked to that parent (cycle or unsupported type)");
			CUndo undo("CrythonNative: link");
			pObject->LinkTo(pParent, keepPosition);
		}, py::arg("parent"), py::arg("keep_position") = true)
		.def("unlink", [](const HObject& h, bool placeOnRoot)
		{
			CUndo undo("CrythonNative: unlink");
			h.Resolve()->UnLink(placeOnRoot);
		}, py::arg("place_on_root") = false)
		.def("get_properties", [](const HObject& h, const std::string& source)
		{
			return VariableContainerToPy(PropertyContainer(h.Resolve(), source));
		}, py::arg("source") = "entity",
		"Variable-block properties as a nested dict. source: 'entity' (Lua entity Properties),\n"
		"'entity2' (Lua PropertiesInstance) or 'object' (object variables). Component properties\n"
		"live on Object.entity.components instead.")
		.def("get_property", [](const HObject& h, const std::string& name, const std::string& source)
		{
			IVariable* pVar = FindVariable(PropertyContainer(h.Resolve(), source), name);
			if (!pVar)
				throw py::key_error("no property '" + name + "'");
			return VariableToPy(pVar);
		}, py::arg("name"), py::arg("source") = "entity", "Property by name or 'Group/Child' path.")
		.def("set_property", [](const HObject& h, const std::string& name, py::object value, const std::string& source)
		{
			CBaseObject* pObject = h.Resolve();
			IVariable* pVar = FindVariable(PropertyContainer(pObject, source), name);
			if (!pVar)
				throw py::key_error("no property '" + name + "'");
			CUndo undo("CrythonNative: set property");
			pObject->StoreUndo("CrythonNative: set property");
			SetVariableFromPy(pVar, value);
			pObject->SetLayerModified();
		}, py::arg("name"), py::arg("value"), py::arg("source") = "entity")
		.def("set_properties", [](const HObject& h, py::dict values, const std::string& source)
		{
			CBaseObject* pObject = h.Resolve();
			IVariableContainer* pContainer = PropertyContainer(pObject, source);
			CUndo undo("CrythonNative: set properties");
			pObject->StoreUndo("CrythonNative: set properties");
			for (auto item : values)
			{
				const std::string name = py::str(item.first);
				IVariable* pVar = FindVariable(pContainer, name);
				if (!pVar)
					throw py::key_error("no property '" + name + "'");
				SetVariableFromPy(pVar, item.second);
			}
			pObject->SetLayerModified();
		}, py::arg("values"), py::arg("source") = "entity")
		.def("select", [](const HObject& h, bool add)
		{
			CUndo undo("CrythonNative: select");
			if (add)
				ObjectManager().AddObjectToSelection(h.Resolve());
			else
				ObjectManager().SelectObject(h.Resolve());
		}, py::arg("add") = false, "Select this object (add=False replaces the selection).")
		.def("clone", [](const HObject& h)
		{
			CBaseObject* pObject = h.Resolve();
			CUndo undo("CrythonNative: clone");
			CBaseObject* pClone = ObjectManager().CloneObject(pObject);
			if (!pClone)
				throw Error("CloneObject failed");
			return HObject(pClone->GetId());
		})
		.def("delete", [](const HObject& h)
		{
			CBaseObject* pObject = h.Resolve();
			CUndo undo("CrythonNative: delete");
			ObjectManager().DeleteObject(pObject);
		})
		.def("__eq__", [](const HObject& a, const HObject& b) { return a.guid == b.guid; })
		.def("__hash__", [](const HObject& h) { return std::hash<uint64>()(h.guid.hipart ^ (h.guid.lopart * 31)); })
		.def("__repr__", [](const HObject& h)
		{
			CN_MAIN_THREAD();
			CBaseObject* pObject = h.TryResolve();
			if (!pObject)
				return "<Object " + GuidToString(h.guid) + " (deleted)>";
			return "<Object '" + std::string(pObject->GetName().c_str()) + "' " + std::string(pObject->GetTypeName().c_str()) + ">";
		});

	//////////////////////////////////////////////////////////////////////////
	// Object queries / creation

	m.def("get_objects", [](const std::string& typeFilter, py::object layer, const std::string& nameContains)
	{
		IObjectManager& objects = ObjectManager();
		CBaseObjectsArray all;
		if (layer.is_none())
			objects.GetObjects(all);
		else
			objects.GetObjects(all, AsObjectLayer(LayerFromPy(layer)));

		std::vector<CBaseObject*> result;
		for (CBaseObject* pObject : all)
		{
			if (!MatchesType(pObject, typeFilter))
				continue;
			if (!nameContains.empty() && CryStringUtils::stristr(pObject->GetName().c_str(), nameContains.c_str()) == nullptr)
				continue;
			result.push_back(pObject);
		}
		return ObjectsToPy(result);
	}, py::arg("type") = "", py::arg("layer") = py::none(), py::arg("name_contains") = "",
	"All editor objects, optionally filtered by type name or class name (case-insensitive),\n"
	"layer and a case-insensitive name substring.");

	m.def("get_object_count", []() { return ObjectManager().GetObjectCount(); });

	m.def("find_object", [](const std::string& name) -> py::object
	{
		CBaseObject* pObject = ObjectManager().FindObject(name.c_str());
		return pObject ? py::cast(HObject(pObject->GetId())) : py::none();
	}, py::arg("name"), "Object by exact name, or None.");

	m.def("find_objects", [](const std::string& name)
	{
		CBaseObjectsArray all;
		ObjectManager().GetObjects(all);
		std::vector<CBaseObject*> result;
		for (CBaseObject* pObject : all)
		{
			if (pObject->GetName() == name.c_str())
				result.push_back(pObject);
		}
		return ObjectsToPy(result);
	}, py::arg("name"), "All objects with exactly this name (names are not guaranteed unique).");

	m.def("get_object", [](const std::string& guid) -> py::object
	{
		CN_MAIN_THREAD();
		HObject handle(GuidFromString(guid));
		return handle.TryResolve() ? py::cast(handle) : py::none();
	}, py::arg("guid"), "Object by GUID string, or None.");

	m.def("get_objects_in_box", [](const AABB& box)
	{
		std::vector<CBaseObject*> result;
		ObjectManager().FindObjectsInAABB(box, result);
		return ObjectsToPy(result);
	}, py::arg("box"));

	m.def("get_objects_of_type", [](uint32 objectType)
	{
		std::vector<CBaseObject*> result;
		ObjectManager().FindObjectsOfType(static_cast<ObjectType>(objectType), result);
		return ObjectsToPy(result);
	}, py::arg("object_type"), "Objects matching an editor.object_types flag.");

	m.def("get_object_classes", []()
	{
		std::vector<std::string> names;
		for (const string& name : ObjectManager().GetAllClasses())
			names.emplace_back(name.c_str());
		return names;
	}, "Every object class name accepted by create_object().");

	m.def("is_name_available", [](const std::string& name)
	{
		IObjectManager& objects = ObjectManager();
		return !objects.IsDuplicateObjectName(name.c_str()) && !objects.IsInvalidObjectName(name.c_str());
	}, py::arg("name"));

	m.def("make_unique_name", [](const std::string& base) { return ObjectManager().GenUniqObjectName(string(base.c_str())); },
	      py::arg("base"));

	m.def("create_object", [](const std::string& typeName, const std::string& file, py::object name, py::object position,
	                          py::object rotation, py::object scale, py::object layer, bool select)
	{
		return HObject(CreateObjectImpl(typeName, file, name, position, rotation, scale, layer, select)->GetId());
	}, py::arg("type_name"), py::arg("file") = "", py::arg("name") = py::none(), py::arg("position") = py::none(),
	   py::arg("rotation") = py::none(), py::arg("scale") = py::none(), py::arg("layer") = py::none(), py::arg("select") = false,
	"Create an editor object (one undo step). Returns the Object handle (stable GUID).\n"
	"type_name: 'Brush', 'StdEntity' (file = entity class), 'EntityWithComponent', 'TagPoint', ...\n"
	"name: requested name, auto-suffixed if taken. position/rotation/scale are local.");

	m.def("create_brush", [](const std::string& geometry, py::object name, py::object position, py::object rotation,
	                         py::object scale, py::object layer, bool select)
	{
		return HObject(CreateObjectImpl("Brush", geometry, name, position, rotation, scale, layer, select)->GetId());
	}, py::arg("geometry"), py::arg("name") = py::none(), py::arg("position") = py::none(), py::arg("rotation") = py::none(),
	   py::arg("scale") = py::none(), py::arg("layer") = py::none(), py::arg("select") = false,
	"Create a brush from a .cgf path.");

	m.def("create_entity", [](const std::string& entityClass, py::object name, py::object position, py::object rotation,
	                          py::object scale, py::object layer, bool select)
	{
		return HObject(CreateObjectImpl("StdEntity", entityClass, name, position, rotation, scale, layer, select)->GetId());
	}, py::arg("entity_class"), py::arg("name") = py::none(), py::arg("position") = py::none(), py::arg("rotation") = py::none(),
	   py::arg("scale") = py::none(), py::arg("layer") = py::none(), py::arg("select") = false,
	"Create an entity of a registered entity class (legacy Lua or Schematyc/C++ entity class).");

	m.def("create_empty_entity", [](py::object name, py::object position, py::object rotation, py::object scale,
	                                py::object layer, bool select)
	{
		return HObject(CreateObjectImpl("EntityWithComponent", "", name, position, rotation, scale, layer, select)->GetId());
	}, py::arg("name") = py::none(), py::arg("position") = py::none(), py::arg("rotation") = py::none(),
	   py::arg("scale") = py::none(), py::arg("layer") = py::none(), py::arg("select") = false,
	"Create an empty component entity; add components via obj.entity.add_component().");

	m.def("delete_objects", [](py::object objects)
	{
		std::vector<CBaseObject*> list = ObjectsFromPy(objects);
		if (list.empty())
			return;
		CUndo undo("CrythonNative: delete objects");
		ObjectManager().DeleteObjects(list);
	}, py::arg("objects"));

	m.def("clone_objects", [](py::object objects)
	{
		std::vector<CBaseObject*> list = ObjectsFromPy(objects);
		std::vector<CBaseObject*> clones;
		CUndo undo("CrythonNative: clone objects");
		ObjectManager().CloneObjects(list, clones);
		return ObjectsToPy(clones);
	}, py::arg("objects"));

	//////////////////////////////////////////////////////////////////////////
	// Groups

	m.def("create_group", [](py::object members, py::object name)
	{
		std::vector<CBaseObject*> list = ObjectsFromPy(members);
		if (list.empty())
			throw py::value_error("create_group needs at least one member");

		AABB bounds;
		bounds.Reset();
		for (CBaseObject* pMember : list)
		{
			AABB box;
			box.Reset();
			pMember->GetBoundBox(box);
			if (!box.IsReset())
				bounds.Add(box);
		}
		if (!CGroup::CanCreateFrom(list))
			throw Error("these objects cannot be grouped (members must not already be grouped/linked)");

		CUndo undo("CrythonNative: create group");
		CGroup* pGroup = CGroup::CreateFrom(list, bounds.IsReset() ? list.front()->GetWorldPos() : bounds.GetCenter());
		if (!pGroup)
		{
			undo.Cancel();
			throw Error("CGroup::CreateFrom failed");
		}
		if (!name.is_none())
			ApplyName(pGroup, name.cast<std::string>(), true);
		return HObject(pGroup->GetId());
	}, py::arg("members"), py::arg("name") = py::none(), "Group objects; returns the group Object.");

	m.def("add_to_group", [](py::object group, py::object members)
	{
		CBaseObject* pGroupObject = ObjectFromPy(group);
		if (!GetIEditor()->IsCGroup(pGroupObject))
			throw py::type_error("not a group");
		CGroup* pGroup = static_cast<CGroup*>(pGroupObject);
		std::vector<CBaseObject*> list = ObjectsFromPy(members);
		if (!pGroup->CanAddMembers(list))
			throw Error("these objects cannot be added to the group");
		CUndo undo("CrythonNative: add to group");
		pGroup->AddMembers(list, true);
	}, py::arg("group"), py::arg("members"));

	m.def("remove_from_group", [](py::object members, bool placeOnRoot)
	{
		std::vector<CBaseObject*> list = ObjectsFromPy(members);
		CUndo undo("CrythonNative: remove from group");
		for (CBaseObject* pMember : list)
		{
			CBaseObject* pParent = pMember->GetParent();
			if (pParent)
			{
				std::vector<CBaseObject*> one { pMember };
				pParent->RemoveMembers(one, true, placeOnRoot);
			}
		}
	}, py::arg("members"), py::arg("place_on_root") = true);

	m.def("ungroup", [](py::object group)
	{
		CBaseObject* pGroupObject = ObjectFromPy(group);
		if (!GetIEditor()->IsCGroup(pGroupObject))
			throw py::type_error("not a group");
		CUndo undo("CrythonNative: ungroup");
		static_cast<CGroup*>(pGroupObject)->Ungroup();
	}, py::arg("group"));

	//////////////////////////////////////////////////////////////////////////
	// Selection

	m.def("get_selection", []()
	{
		const CSelectionGroup* pSelection = ObjectManager().GetSelection();
		std::vector<CBaseObject*> objects;
		if (pSelection)
			pSelection->GetObjects(objects);
		return ObjectsToPy(objects);
	}, "Selected objects.");

	m.def("get_selection_bounds", []()
	{
		const CSelectionGroup* pSelection = ObjectManager().GetSelection();
		return pSelection ? pSelection->GetBounds() : AABB(Vec3(0.0f, 0.0f, 0.0f), Vec3(0.0f, 0.0f, 0.0f));
	});

	m.def("select", [](py::object objects, bool add)
	{
		std::vector<CBaseObject*> list = ObjectsFromPy(objects);
		CUndo undo("CrythonNative: select");
		if (add)
			ObjectManager().AddObjectsToSelection(list);
		else
			ObjectManager().SelectObjects(list);
	}, py::arg("objects"), py::arg("add") = false, "Select objects; add=False replaces the current selection.");

	m.def("deselect", [](py::object objects)
	{
		std::vector<CBaseObject*> list = ObjectsFromPy(objects);
		CUndo undo("CrythonNative: deselect");
		ObjectManager().UnselectObjects(list);
	}, py::arg("objects"));

	m.def("clear_selection", []()
	{
		CUndo undo("CrythonNative: clear selection");
		ObjectManager().ClearSelection();
	});

	//////////////////////////////////////////////////////////////////////////
	// Layers

	m.def("get_layers", []()
	{
		IObjectLayerManager* pLayers = ObjectManager().GetIObjectLayerManager();
		if (!pLayers)
			throw NotReadyError("layer manager is not available");
		return LayerList(pLayers->GetLayers());
	}, "Every layer and layer folder.");

	m.def("find_layer", [](const std::string& name) -> py::object
	{
		IObjectLayerManager* pLayers = ObjectManager().GetIObjectLayerManager();
		if (!pLayers)
			return py::none();
		IObjectLayer* pLayer = pLayers->FindLayerByFullName(name.c_str());
		if (!pLayer)
			pLayer = pLayers->FindLayerByName(name.c_str());
		return pLayer ? py::cast(HLayer(pLayer->GetGUID())) : py::none();
	}, py::arg("name"), "Layer by full name ('Folder/Layer') or name, or None.");

	m.def("get_current_layer", []() -> py::object
	{
		IObjectLayer* pLayer = LayerManager().GetCurrentLayer();
		return pLayer ? py::cast(HLayer(pLayer->GetGUID())) : py::none();
	});

	m.def("set_current_layer", [](py::object layer) { LayerManager().SetCurrentLayer(AsObjectLayer(LayerFromPy(layer))); },
	      py::arg("layer"));

	m.def("create_layer", [](const std::string& name, py::object parent, bool folder)
	{
		CObjectLayer* pParent = parent.is_none() ? nullptr : AsObjectLayer(LayerFromPy(parent));
		CObjectLayer* pLayer = LayerManager().CreateLayer(name.c_str(), folder ? eObjectLayerType_Folder : eObjectLayerType_Layer, pParent);
		if (!pLayer)
			throw Error("CreateLayer('" + name + "') failed");
		return HLayer(pLayer->GetGUID());
	}, py::arg("name"), py::arg("parent") = py::none(), py::arg("folder") = false,
	"Create a layer (or folder with folder=True), optionally under a parent folder.");

	m.def("find_or_create_layer_folders", [](const std::string& chain)
	{
		// CObjectLayerManager::FindOrCreateFolderChain is private; reproduce it via the public API.
		CObjectLayer* pLayer = nullptr;
		CObjectLayer* pPrev = nullptr;
		for (const string& segment : PathUtil::SplitIntoSegments(chain.c_str()))
		{
			pLayer = LayerManager().FindLayerByNameAndType(segment, eObjectLayerType_Folder);
			if (!pLayer)
				pLayer = LayerManager().CreateLayer(segment.c_str(), eObjectLayerType_Folder, pPrev);
			if (!pLayer)
				throw Error("find_or_create_layer_folders('" + chain + "') failed at '" + segment.c_str() + "'");
			pPrev = pLayer;
		}
		if (!pLayer)
			throw Error("find_or_create_layer_folders: empty folder chain");
		return HLayer(pLayer->GetGUID());
	}, py::arg("folder_chain"), "Ensure a 'A/B/C' folder chain exists; returns the last folder.");

	//////////////////////////////////////////////////////////////////////////
	// Undo

	py::class_<SUndoScope>(m, "UndoScope", "Context manager grouping edits into one undo step.")
		.def("__enter__", &SUndoScope::Enter, py::return_value_policy::reference_internal)
		.def("__exit__", &SUndoScope::Exit)
		.def("cancel", &SUndoScope::Cancel, "Discard the recorded changes' undo step on exit (changes are reverted).");

	m.def("undo_scope", [](const std::string& description)
	{
		SUndoScope scope;
		scope.description = description;
		return scope;
	}, py::arg("description") = "CrythonNative",
	"with editor.undo_scope('Scatter rocks'): ...  - one undo step for everything inside;\n"
	"an exception cancels (reverts) the step.");

	py::class_<SSuspendUndoScope>(m, "SuspendUndoScope", "Context manager suspending undo recording.")
		.def("__enter__", &SSuspendUndoScope::Enter, py::return_value_policy::reference_internal)
		.def("__exit__", &SSuspendUndoScope::Exit);

	m.def("suspend_undo", []() { return SSuspendUndoScope(); },
	      "with editor.suspend_undo(): ...  - changes inside are not recorded (cannot be undone).");

	m.def("undo", [](int steps) { UndoManager().Undo(steps); }, py::arg("steps") = 1);
	m.def("redo", [](int steps) { UndoManager().Redo(steps); }, py::arg("steps") = 1);
	m.def("is_undo_recording", []() { return UndoManager().IsUndoRecording(); });
	m.def("get_undo_count", []() { return UndoManager().GetUndoStackLen(); });
	m.def("get_redo_count", []() { return UndoManager().GetRedoStackLen(); });

	RegisterEditorEnvironment(m);
}

} // namespace CrythonNative
