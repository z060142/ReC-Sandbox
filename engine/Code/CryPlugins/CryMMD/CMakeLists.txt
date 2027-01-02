# CryMMD - MmdCore (static library), the converter mmdconv.exe and, when the Tests folder is present, the test suite.
#
# Two ways to build it:
# - Inside the engine solution (option PLUGIN_CRYMMD, Code/CryPlugins/CMakeLists.txt): mmdconv.exe lands next to the engine
#   binaries, where the editor and the runtime look for it.
# - Standalone, without the engine solution, e.g. with the engine-bundled CMake:
#     Tools\CMake\Win32\bin\cmake.exe -S Code\CryPlugins\CryMMD -B <build> -G "Visual Studio 17 2022" -A x64
#     Tools\CMake\Win32\bin\cmake.exe --build <build> --config Release
# Both compile with the same flags (below), so both converters write the same files.
#
# MmdCore has no engine dependency except engine/SDK sources compiled in place:
#   Code/CryEngine/Cry3DEngine/MeshCompiler/TangentSpaceCalculation.cpp (engine tangent space)
#   Code/SDKs/TangentBasisComputation/mikkelsen/mikktspace.cpp          (engine's MikkTSpace)
#   Code/SDKs/squish-ccr (squish.inl, through Core/SquishCcr.cpp)       (RC's / the renderer's BC encoder, MIT)
cmake_minimum_required(VERSION 3.20)
project(CryMMD LANGUAGES C CXX)

if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
	# Inside the engine solution: drop the engine's global compile settings (CRYENGINE-MSVC.cmake: /fp:fast, /W3 /WX, its
	# include folders and defines) in this folder, so the converter is compiled exactly as the standalone build compiles it
	# (CMake's MSVC defaults) and its output does not depend on where it was built. Profile builds as Release. The runtime
	# library is named in the flags because the engine's top-level project runs with policy CMP0091 unset (OLD).
	set(CRYMMD_IN_ENGINE ON)
	set_directory_properties(PROPERTIES INCLUDE_DIRECTORIES "" COMPILE_DEFINITIONS "" COMPILE_OPTIONS "" LINK_OPTIONS "")
	set(CMAKE_C_FLAGS "/DWIN32 /D_WINDOWS")
	set(CMAKE_CXX_FLAGS "/DWIN32 /D_WINDOWS /EHsc")
	foreach(config RELEASE PROFILE)
		set(CMAKE_C_FLAGS_${config} "/MD /O2 /Ob2 /DNDEBUG")
		set(CMAKE_CXX_FLAGS_${config} "/MD /O2 /Ob2 /DNDEBUG")
		set(CMAKE_EXE_LINKER_FLAGS_${config} "/INCREMENTAL:NO")
	endforeach()
	set(CMAKE_C_FLAGS_DEBUG "/MDd /Zi /Ob0 /Od /RTC1")
	set(CMAKE_CXX_FLAGS_DEBUG "/MDd /Zi /Ob0 /Od /RTC1")
	set(CMAKE_EXE_LINKER_FLAGS_DEBUG "/debug /INCREMENTAL")
	set(CMAKE_EXE_LINKER_FLAGS "/machine:x64")
	set(CMAKE_STATIC_LINKER_FLAGS "/machine:x64")
else()
	set(CRYMMD_IN_ENGINE OFF)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(CRYMMD_CODE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CRYMMD_MESHCOMPILER_DIR "${CRYMMD_CODE_ROOT}/CryEngine/Cry3DEngine/MeshCompiler")
set(CRYMMD_MIKK_DIR "${CRYMMD_CODE_ROOT}/SDKs/TangentBasisComputation")
set(CRYMMD_SQUISH_DIR "${CRYMMD_CODE_ROOT}/SDKs/squish-ccr")

if(NOT EXISTS "${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.cpp")
	message(FATAL_ERROR "engine source not found: ${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.cpp")
endif()
if(NOT EXISTS "${CRYMMD_MIKK_DIR}/mikkelsen/mikktspace.cpp")
	message(FATAL_ERROR "SDK source not found: ${CRYMMD_MIKK_DIR}/mikkelsen/mikktspace.cpp (Code/SDKs missing?)")
endif()
if(NOT EXISTS "${CRYMMD_SQUISH_DIR}/squish.inl")
	message(FATAL_ERROR "SDK source not found: ${CRYMMD_SQUISH_DIR}/squish.inl (Code/SDKs missing?)")
endif()

set(CRYMMD_WARNINGS /W4 /WX /permissive- /utf-8)

# ---------------------------------------------------------------- MmdCore
add_library(MmdCore STATIC
	Core/MmdCore/Animation.h
	Core/MmdCore/CameraMotion.h
	Core/MmdCore/LightMotion.h
	Core/MmdCore/MusicSync.h
	Core/MmdCore/GroupClock.h
	Core/MmdCore/HideParts.h
	Core/MmdCore/AssetMeta.h
	Core/MmdCore/CafWriter.h
	Core/MmdCore/CgfFormat.h
	Core/MmdCore/CgfWriter.h
	Core/MmdCore/Character.h
	Core/MmdCore/ClothBake.h
	Core/MmdCore/Converter.h
	Core/MmdCore/CoordSpace.h
	Core/MmdCore/Diagnostics.h
	Core/MmdCore/Drape.h
	Core/MmdCore/FileIo.h
	Core/MmdCore/ImportRules.h
	Core/MmdCore/ModelKind.h
	Core/MmdCore/Json.h
	Core/MmdCore/JsonReader.h
	Core/MmdCore/Math.h
	Core/MmdCore/MeshQuality.h
	Core/MmdCore/MotionConverter.h
	Core/MmdCore/Naming.h
	Core/MmdCore/Physics.h
	Core/MmdCore/Pmx.h
	Core/MmdCore/PoseMath.h
	Core/MmdCore/Rig.h
	Core/MmdCore/Sjis.h
	Core/MmdCore/Solver.h
	Core/MmdCore/Texture.h
	Core/MmdCore/Vmd.h
	Core/MmdCore/Vpd.h
	Core/MmdCore/FaceShape.h
	Core/MmdCore/MaterialLook.h
	Core/Animation.cpp
	Core/AssetMeta.cpp
	Core/CafWriter.cpp
	Core/CgfWriter.cpp
	Core/ClothBake.cpp
	Core/Converter.cpp
	Core/Drape.cpp
	Core/FaceShape.cpp
	Core/FileIo.cpp
	Core/Json.cpp
	Core/JsonReader.cpp
	Core/MeshQuality.cpp
	Core/MotionConverter.cpp
	Core/Naming.cpp
	Core/PmdReader.cpp
	Core/PmxReader.cpp
	Core/Rig.cpp
	Core/Physics.cpp
	Core/Skeleton.cpp
	Core/Sjis.cpp
	Core/SkinBuild.cpp
	Core/Solver.cpp
	Core/Tangents.cpp
	Core/Texture.cpp
	Core/TextureBc7.cpp
	Core/Bc7Tables.inc
	Core/SquishCcr.h
	Core/SquishCcr.cpp
	Core/VmdReader.cpp
	Core/VpdReader.cpp
	Core/EngineShim/StdAfx.h
	"${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.cpp"
	"${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.h"
	"${CRYMMD_MIKK_DIR}/mikkelsen/mikktspace.cpp"
)
target_include_directories(MmdCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Core")
# Order matters for the engine sources: the shim StdAfx.h must be found before anything else.
target_include_directories(MmdCore PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/Core/EngineShim"
	"${CRYMMD_MESHCOMPILER_DIR}"
	"${CRYMMD_MIKK_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/stb")
target_compile_definitions(MmdCore PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
target_compile_options(MmdCore PRIVATE ${CRYMMD_WARNINGS} /MP)
# Code/SDKs is outside the 0-warning rule (project rules); compile the vendored MikkTSpace at the
# engine's own level without /WX.
set_source_files_properties("${CRYMMD_MIKK_DIR}/mikkelsen/mikktspace.cpp" PROPERTIES COMPILE_OPTIONS "/W3;/WX-")
# squish-ccr (SDK code, compiled through one translation unit as the renderer does): no warning level, no strict conformance
# (its templates use non-standard friend declarations). /utf-8 from CRYMMD_WARNINGS stays: the sources are Latin-1, and in code
# page 950 MSVC would swallow a line inside a comment (C1070 in inlineables.cpp).
set_source_files_properties(Core/SquishCcr.cpp PROPERTIES COMPILE_OPTIONS "/W0;/WX-;/permissive"
	INCLUDE_DIRECTORIES "${CRYMMD_CODE_ROOT}/SDKs;${CRYMMD_SQUISH_DIR}")
# The engine's tangent source compiles with the engine's own warning set (CRYENGINE-MSVC.cmake: /W3 /WX,
# plus C4267 which CryCommon's WindowsSpecific.h disables for every engine translation unit). The file
# is used unmodified, so it is not held to our /W4.
set_source_files_properties("${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.cpp" PROPERTIES COMPILE_OPTIONS "/W3;/wd4267")
source_group("Engine (in place)" FILES
	Core/SquishCcr.cpp
	"${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.cpp"
	"${CRYMMD_MESHCOMPILER_DIR}/TangentSpaceCalculation.h"
	"${CRYMMD_MIKK_DIR}/mikkelsen/mikktspace.cpp")

# ---------------------------------------------------------------- mmdconv
add_executable(mmdconv Conv/main.cpp)
target_link_libraries(mmdconv PRIVATE MmdCore)
target_compile_options(mmdconv PRIVATE ${CRYMMD_WARNINGS})

if(CRYMMD_IN_ENGINE)
	set_target_properties(MmdCore mmdconv PROPERTIES FOLDER "CryPlugins/CryMMD Converter")
	# next to the engine binaries (per configuration, as the engine's own targets): the editor and the runtime find it there
	set_output_directory(mmdconv)
endif()

# ---------------------------------------------------------------- tests (not part of every distribution)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Tests/UnitTests.cpp")
	enable_testing()
	add_executable(MmdCoreTests Tests/UnitTests.cpp Tests/MotionTests.cpp Tests/HierarchyTests.cpp Tests/DrapeTests.cpp Tests/ClothBakeTests.cpp Tests/CameraTests.cpp Tests/MusicTests.cpp Tests/ImportRulesTests.cpp Tests/VpdTests.cpp Tests/GroupTests.cpp Tests/SkinSplitTests.cpp Tests/PhysicsDefaultsTests.cpp Tests/TextureTests.cpp Tests/ModelKindTests.cpp Tests/LightTests.cpp Tests/PmdTests.cpp Tests/FaceShapeTests.cpp Tests/MaterialLookTests.cpp Tests/TestFramework.h)
	target_link_libraries(MmdCoreTests PRIVATE MmdCore)
	target_compile_definitions(MmdCoreTests PRIVATE _CRT_SECURE_NO_WARNINGS)
	target_compile_options(MmdCoreTests PRIVATE ${CRYMMD_WARNINGS})
	add_test(NAME MmdCoreTests COMMAND MmdCoreTests)
	if(CRYMMD_IN_ENGINE)
		# keep the test executable out of the engine's bin folder
		set_target_properties(MmdCoreTests PROPERTIES FOLDER "CryPlugins/CryMMD Converter" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
	endif()
endif()
