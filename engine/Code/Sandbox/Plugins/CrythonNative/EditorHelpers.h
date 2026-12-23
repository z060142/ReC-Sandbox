// CrythonNative - helpers shared by the editor-side binding files.
#pragma once

#include "Bindings.h"

#include <string>
#include <vector>

struct IObjectManager;
struct IVariable;
struct IVariableContainer;
class CObjectLayerManager;

namespace CrythonNative
{
//! Throw NotReadyError if unavailable. Main thread only.
IObjectManager&      ObjectManager();
CObjectLayerManager& LayerManager();

//! Accept editor.Object, an object name or a "{GUID}" string.
CBaseObject*              ObjectFromPy(const py::handle& value);
//! Accept a single object (see ObjectFromPy) or an iterable of them.
std::vector<CBaseObject*> ObjectsFromPy(const py::handle& value);
py::list                  ObjectsToPy(const std::vector<CBaseObject*>& objects);

//! Accept editor.Layer, a layer (full) name or a "{GUID}" string.
IObjectLayer* LayerFromPy(const py::handle& value);

//! Editor object that owns a runtime entity (nullptr for runtime-only entities).
CBaseObject* FindEditorObjectForEntity(IEntity* pEntity);

// Variable blocks (legacy object/entity properties).
py::object VariableToPy(IVariable* pVar);
py::dict   VariableContainerToPy(const IVariableContainer* pContainer);
void       SetVariableFromPy(IVariable* pVar, const py::handle& value);
IVariable* FindVariable(IVariableContainer* pContainer, const std::string& name);

//! Unregister commands registered from Python (GIL held). Called at shutdown.
void ShutdownEditorEnvironment();

} // namespace CrythonNative
