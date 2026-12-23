// CrythonNative - binding registration entry points and handle types.
//
// Python never holds raw engine/editor pointers. Every wrapper stores a stable
// identifier and resolves it on each call; stale handles raise
// CrythonNative.InvalidHandleError instead of crashing Sandbox.
#pragma once

#include <CryEntitySystem/IEntityBasicTypes.h>
#include <CryExtension/CryGUID.h>
#include <CryMath/Cry_Math.h>
#include <CryMath/Cry_Geo.h>
#include <CryMath/Cry_Color.h>
#include <CrySystem/ISystem.h>

#include <string>
#include <vector>

struct IEntity;
struct IEntityComponent;
struct IObjectLayer;
class CBaseObject;

namespace CrythonNative
{

//! Runtime entity (IEntitySystem), resolved by EntityId.
struct HEntity
{
	EntityId id = INVALID_ENTITYID;

	HEntity() = default;
	explicit HEntity(EntityId entityId) : id(entityId) {}

	IEntity* TryResolve() const;
	IEntity* Resolve() const; //!< throws InvalidHandleError
};

//! Entity component instance, resolved by owning entity + instance GUID.
struct HComponent
{
	EntityId entityId = INVALID_ENTITYID;
	CryGUID  instanceGuid;

	IEntityComponent* TryResolve() const;
	IEntityComponent* Resolve() const;
};

//! Editor object (CBaseObject), resolved by object GUID.
struct HObject
{
	CryGUID guid;

	HObject() = default;
	explicit HObject(const CryGUID& objectGuid) : guid(objectGuid) {}

	CBaseObject* TryResolve() const;
	CBaseObject* Resolve() const;
};

//! Editor layer (IObjectLayer), resolved by layer GUID.
struct HLayer
{
	CryGUID guid;

	HLayer() = default;
	explicit HLayer(const CryGUID& layerGuid) : guid(layerGuid) {}

	IObjectLayer* TryResolve() const;
	IObjectLayer* Resolve() const;
};

// GUID helpers ("{xxxxxxxx-xxxx-...}" strings on the Python side).
std::string GuidToString(const CryGUID& guid);
CryGUID     GuidFromString(const std::string& text); //!< throws ValueError

// Python <-> JSON text through the stock `json` module.
py::object  JsonToPython(const char* szJson, size_t length);
std::string PythonToJson(const py::handle& value);

// Registration (called by Module.cpp in this order).
void RegisterMath(py::module_& m);
void RegisterSystem(py::module_& m);
void RegisterEntity(py::module_& m);
void RegisterWorld(py::module_& m);
void RegisterMaterial(py::module_& m);
void RegisterEditor(py::module_& m);
void RegisterLevel(py::module_& m);
void RegisterAsset(py::module_& m);
void RegisterEvents(py::module_& m);

} // namespace CrythonNative
