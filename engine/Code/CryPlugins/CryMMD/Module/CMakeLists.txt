# CryMMD runtime plugin: self-test and screenshot console commands for converted MMD characters.
# Built as part of the engine solution (Code/CryPlugins/CMakeLists.txt). The converter (Core, Conv)
# builds standalone from ../CMakeLists.txt and is not part of this target.
start_sources()

sources_platform(ALL)
add_sources("CryMMD_uber_0.cpp"
	SOURCE_GROUP "Root"
		"resource.h"
		"StdAfx.cpp"
		"StdAfx.h"
		"CryMMDPlugin.h"
		"CryMMDPlugin.cpp"
	SOURCE_GROUP "SelfTest"
		"MmdJson.h"
		"MmdSelfTest.h"
		"MmdSelfTest.cpp"
		"MmdShots.h"
		"MmdShots.cpp"
		"MmdPhysics.h"
		"MmdPhysics.cpp"
	SOURCE_GROUP "Runtime"
		"MmdCharSim.h"
		"MmdCharSim.cpp"
		"MmdEditModeGate.h"
		"MmdEditModeGate.cpp"
		"MmdRopeLength.h"
		"MmdRopeLength.cpp"
		"MmdModelComponent.h"
		"MmdModelComponent.cpp"
		"MmdModelCommands.h"
		"MmdModelCommands.cpp"
		"MmdRebuild.h"
		"MmdRebuild.cpp"
		"MmdMusic.h"
		"MmdMusic.cpp"
		"MmdMaterialMorph.h"
		"MmdMaterialMorph.cpp"
		"MmdParts.h"
		"MmdDrapePreview.h"
		"MmdParts.cpp"
		"MmdDrapePreview.cpp"
		"MmdRecorder.h"
		"MmdRecorder.cpp"
		"MmdLight.cpp"
		"MmdToonLight.h"
		"MmdToonLight.cpp"
)
add_sources("NoUberFile"
	SOURCE_GROUP "SelfTest"
		"MmdClothProbe.h"
		"MmdClothProbe.cpp"
	SOURCE_GROUP "Runtime"
		"MmdAudioWin.h"
		"MmdAudioWin.cpp"
		"MmdVideoWin.h"
		"MmdVideoWin.cpp"
)

end_sources()

CryEngineModule(CryMMD PCH "StdAfx.cpp" SOLUTION_FOLDER "CryPlugins")

target_include_directories(${THIS_PROJECT}
	PRIVATE
		"${CRYENGINE_DIR}/Code/CryEngine/CryCommon"
		# the stock Camera component (DefaultComponents/Cameras/CameraComponent.h) the MMD camera drives, as CinematicCamera
		"${CRYENGINE_DIR}/Code/CryPlugins/CryDefaultEntities/Module"
)
# MmdClothProbe.cpp reads VCloth particles through CryAnimation's own class definitions (measurement only)
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/MmdClothProbe.cpp" PROPERTIES INCLUDE_DIRECTORIES "${CRYENGINE_DIR}/Code/CryEngine/CryAnimation")
# MmdAudioWin.cpp (XAudio2 + Media Foundation) includes no engine header: the engine pins _WIN32_WINNT to 0x0600
# (CryCore/Platform/WindowsSpecific.h) and xaudio2.h needs Windows 8 or later, so the file is compiled without the precompiled header.
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/MmdAudioWin.cpp" APPEND_STRING PROPERTY COMPILE_FLAGS " /Y- ")
# MmdVideoWin.cpp (Media Foundation Sink Writer + WIC) likewise
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/MmdVideoWin.cpp" APPEND_STRING PROPERTY COMPILE_FLAGS " /Y- ")
