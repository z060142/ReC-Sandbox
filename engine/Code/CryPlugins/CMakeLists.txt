# Mandatory plugin, contains entities required by the engine
if (OPTION_ENGINE)
	add_subdirectory(CryDefaultEntities/Module)
	
	add_subdirectory(CryScaleformSchematyc/Module)
	add_subdirectory(CrySensorSystem/Module)
endif()

# VR plugins
if (PLUGIN_VR_OCULUS)
	add_subdirectory(VR/CryOculusVR/Module)
endif()
if (PLUGIN_VR_OPENVR)	
	add_subdirectory(VR/CryOpenVR/Module)
endif()	
if (PLUGIN_VR_OSVR)	
	add_subdirectory(VR/CryOSVR/Module)
endif()
if (PLUGIN_VR_EMULATOR)
	add_subdirectory(VR/CryEmulatorVR/Module)
endif()

# GamePlatform: Optional plugin; option PLUGIN_GAMEPLATFORM to enable/disable it resides in its own sub directory
add_subdirectory(CryGamePlatform)

# Order matters. Node plugin requires knowledge of PLUGIN_GAMEPLATFORM option defined above
add_subdirectory(CryGamePlatformNodes/Module)

# UQS: Optional plugin; option PLUGIN_CRYUQS to enable/disable it resides in its own sub directory
add_subdirectory(CryUQS)

add_subdirectory(CryHTTP/Module)

# CinematicCamera: physically-based camera plugin (focal length, aperture, DOF, exposure)
add_subdirectory(CinematicCamera/Module)

# CryPhoneTracker: Android ARCore 6DoF pose + lens control receiver
add_subdirectory(CryPhoneTracker/Module)

# CryMMD: MikuMikuDance import - runtime plugin, converter (mmdconv) and its tests; option PLUGIN_CRYMMD (BuildEngine.cmake)
if (PLUGIN_CRYMMD)
	add_subdirectory(CryMMD/Module)
	add_subdirectory(CryMMD)
endif()
