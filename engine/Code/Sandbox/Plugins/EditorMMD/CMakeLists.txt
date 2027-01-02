# EditorMMD - Sandbox plugin: native import of MikuMikuDance models (.pmx) and dances (.vmd) and the MMD Tool
# pane.
# The conversion runs out of process (mmdconv.exe,
# Code/CryPlugins/CryMMD); the runtime side (MMD Model component) is the engine plugin CryMMD, reached through
# Code/CryPlugins/CryMMD/Interface/ICryMMDPlugin.h (header only).
start_sources()

sources_platform(ALL)
add_sources("NoUberFile"
	SOURCE_GROUP "Root"
		"EditorMMDPlugin.h"
		"EditorMMDPlugin.cpp"
		"MmdImport.h"
		"MmdImport.cpp"
		"MmdAssetType.h"
		"MmdAssetType.cpp"
		"MmdImporters.cpp"
		"MmdEntityObject.h"
		"MmdEntityObject.cpp"
		"MmdCommands.cpp"
		"MmdParamDoc.h"
		"MmdParamDoc.cpp"
		"MmdToolPane.h"
		"MmdToolPane.cpp"
		"MmdLook.h"
		"MmdLook.cpp"
		"MmdMaterialPane.h"
		"MmdMaterialPane.cpp"
		"MmdCameraSync.h"
		"MmdCameraSync.cpp"
		"MmdRecordDialog.h"
		"MmdRecordDialog.cpp"
		"StdAfx.h"
		"StdAfx.cpp"
)

end_sources()

CryEditorPlugin(EditorMMD PCH "StdAfx.cpp" SOLUTION_FOLDER "Sandbox/Plugins")

# CEntityObject (the object class the MMD Model asset creates in the level) lives in EditorQt; linked the same way as
# EditorParticle / PrefabAssetType.
target_include_directories(${THIS_PROJECT} PRIVATE ../../EditorQt)
target_include_directories(${THIS_PROJECT} PRIVATE ../../EditorQt/Include)
target_include_directories(${THIS_PROJECT} PRIVATE "${CRYENGINE_DIR}/Code/CryPlugins/CryMMD/Interface")
# MmdCore/ImportRules.h only (header only, no dependencies): VMD classification and the stale-file rule, unit-tested there
target_include_directories(${THIS_PROJECT} PRIVATE "${CRYENGINE_DIR}/Code/CryPlugins/CryMMD/Core")
target_link_libraries(${THIS_PROJECT} PRIVATE Sandbox)
