# CrythonNative - native CRYENGINE engine/editor API for Sandbox Python.
#
# Exposes C++ engine and editor interfaces directly to the Sandbox embedded
# Python (3.7) as the `CrythonNative` module, bound with pybind11 (vendored,
# header-only, see ThirdParty/pybind11). No console-command round trips.

start_sources()
sources_platform(ALL)
add_sources("NoUberFile"
	SOURCE_GROUP "Root"
		"StdAfx.h"
		"StdAfx.cpp"
		"PyCommon.h"
		"Plugin.h"
		"Plugin.cpp"
		"Runtime.h"
		"Runtime.cpp"
		"Module.cpp"
		"Bootstrap.inl"
	SOURCE_GROUP "Bindings"
		"Bindings.h"
		"EditorHelpers.h"
		"BindMath.cpp"
		"BindSystem.cpp"
		"BindEntity.cpp"
		"BindWorld.cpp"
		"BindEditor.cpp"
		"BindEditorEnv.cpp"
		"BindLevel.cpp"
		"BindMaterial.cpp"
		"BindAsset.cpp"
		"BindEvents.cpp"
)
end_sources()

CryEditorPlugin(CrythonNative PCH "StdAfx.cpp" SOLUTION_FOLDER "Sandbox/Plugins")

target_include_directories(${THIS_PROJECT} PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/pybind11/include"
	"${CRYENGINE_DIR}/Code/Sandbox/EditorQt"
	"${CRYENGINE_DIR}/Code/Sandbox/EditorQt/Include"
)

# Sandbox.exe exports the EditorQt classes (CObjectManager, CEntityObject,
# CMaterialManager, CGameEngine, ...). EditorCommon + Python are already
# linked by CryEditorPlugin().
target_link_libraries(${THIS_PROJECT} PRIVATE Sandbox)
