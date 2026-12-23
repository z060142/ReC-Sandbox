// CrythonNative - Sandbox plugin entry point.
#include "StdAfx.h"
#include "Plugin.h"
#include "Runtime.h"

#include <CryCore/Platform/platform_impl.inl>
#include <CrySystem/IConsole.h>
#include <CrySystem/ConsoleRegistration.h>

#include <QTimer>

REGISTER_PLUGIN(CCrythonNativePlugin);

namespace CrythonNative
{
// Module.cpp
bool CreateModule();
void DestroyModule();
void RunBootstrapFunction(const char* szName);
// BindEvents.cpp
void ConnectEditorSignals();
void DisconnectEditorSignals();
}

using namespace CrythonNative;

CCrythonNativePlugin* CCrythonNativePlugin::s_pInstance = nullptr;

namespace
{
int g_pumpIntervalMs = 10;

struct SEventName
{
	EEditorNotifyEvent event;
	const char*        szName;
};

// Editor notifications forwarded to CrythonNative.events subscribers.
const SEventName g_eventNames[] =
{
	{ eNotify_OnInit,                 "editor_initialized"     },
	{ eNotify_OnQuit,                 "editor_quit"            },
	{ eNotify_OnIdleUpdate,           "idle"                   },
	{ eNotify_OnMainFrameInitialized, "main_frame_initialized" },
	{ eNotify_OnBeginNewScene,        "new_scene_begin"        },
	{ eNotify_OnEndNewScene,          "new_scene_end"          },
	{ eNotify_OnBeginSceneOpen,       "scene_open_begin"       },
	{ eNotify_OnEndSceneOpen,         "scene_open_end"         },
	{ eNotify_OnBeginSceneClose,      "scene_close_begin"      },
	{ eNotify_OnEndSceneClose,        "scene_close_end"        },
	{ eNotify_OnBeginSceneSave,       "scene_save_begin"       },
	{ eNotify_OnEndSceneSave,         "scene_save_end"         },
	{ eNotify_OnBeginLayerExport,     "layer_export_begin"     },
	{ eNotify_OnEndLayerExport,       "layer_export_end"       },
	{ eNotify_OnClearLevelContents,   "level_cleared"          },
	{ eNotify_OnBeginLoad,            "level_load_begin"       },
	{ eNotify_OnEndLoad,              "level_load_end"         },
	{ eNotify_OnBeginExportToGame,    "export_to_game_begin"   },
	{ eNotify_OnExportToGame,         "export_to_game_end"     },
	{ eNotify_OnExportToGameFailed,   "export_to_game_failed"  },
	{ eNotify_OnBeginGameMode,        "game_mode_begin"        },
	{ eNotify_OnEndGameMode,          "game_mode_end"          },
	{ eNotify_OnBeginSimulationMode,  "simulation_mode_begin"  },
	{ eNotify_OnEndSimulationMode,    "simulation_mode_end"    },
	{ eNotify_OnSelectionChange,      "selection_changed"      },
	{ eNotify_OnBeginUndoRedo,        "undo_redo_begin"        },
	{ eNotify_OnEndUndoRedo,          "undo_redo_end"          },
	{ eNotify_CameraChanged,          "camera_changed"         },
	{ eNotify_OnTimeOfDayChange,      "time_of_day_changed"    },
	{ eNotify_OnBeginTerrainRebuild,  "terrain_rebuild_begin"  },
	{ eNotify_OnEndTerrainRebuild,    "terrain_rebuild_end"    },
	{ eNotify_OnObjectHideMaskChange, "object_hide_mask_changed" },
	{ eNotify_OnPlaySequence,         "sequence_play"          },
	{ eNotify_OnStopSequence,         "sequence_stop"          },
	{ eNotify_EditorConfigSpecChanged,"config_spec_changed"    },
};

const char* EventName(EEditorNotifyEvent event)
{
	for (const SEventName& entry : g_eventNames)
	{
		if (entry.event == event)
			return entry.szName;
	}
	return nullptr;
}

void OnPumpIntervalChanged(ICVar* pVar)
{
	g_pumpIntervalMs = std::max(1, pVar->GetIVal());
}
} // namespace

namespace CrythonNative
{
std::vector<std::string> GetEditorEventNames()
{
	std::vector<std::string> names;
	for (const SEventName& entry : g_eventNames)
		names.emplace_back(entry.szName);
	return names;
}
}

CCrythonNativePlugin::CCrythonNativePlugin()
{
	s_pInstance = this;
	SetMainThreadId(std::this_thread::get_id());

	RegisterCVars();

	if (!Py_IsInitialized())
	{
		CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_ERROR, "[CrythonNative] Python is not initialized; the CrythonNative module is unavailable.");
		return;
	}

	{
		const PyGILState_STATE gil = PyGILState_Ensure();
		CRuntime::Get().Initialize();
		m_moduleReady = CreateModule();
		PyGILState_Release(gil);
	}

	if (!m_moduleReady)
		return;

	GetIEditor()->RegisterNotifyListener(this);
	m_listenerRegistered = true;
	ConnectEditorSignals();

	m_pPumpTimer = new QTimer();
	m_pPumpTimer->setTimerType(Qt::PreciseTimer);
	QObject::connect(m_pPumpTimer, &QTimer::timeout, [this]()
	{
		// The first tick happens once the Qt event loop runs, i.e. after
		// CCryEditApp::InitInstance() loaded the stock Editor/Python/plugins.
		if (!m_pythonPluginsLoaded)
			LoadCrythonPythonPlugins();
		CRuntime::Get().Pump("qt_timer");
		if (m_pPumpTimer->interval() != g_pumpIntervalMs)
			m_pPumpTimer->setInterval(g_pumpIntervalMs);
	});
	m_pPumpTimer->start(g_pumpIntervalMs);

	CryLogAlways("[CrythonNative] ready: 'import CrythonNative' (pybind11 %d.%d.%d)", PYBIND11_VERSION_MAJOR, PYBIND11_VERSION_MINOR, PYBIND11_VERSION_PATCH);
}

CCrythonNativePlugin::~CCrythonNativePlugin()
{
	if (m_pPumpTimer)
	{
		m_pPumpTimer->stop();
		delete m_pPumpTimer;
		m_pPumpTimer = nullptr;
	}

	if (m_listenerRegistered)
	{
		DisconnectEditorSignals();
		GetIEditor()->UnregisterNotifyListener(this);
		m_listenerRegistered = false;
	}

	if (m_moduleReady && Py_IsInitialized())
	{
		const PyGILState_STATE gil = PyGILState_Ensure();
		CRuntime::Get().Shutdown();
		DestroyModule();
		PyGILState_Release(gil);
	}

	UnregisterCVars();
	s_pInstance = nullptr;
}

void CCrythonNativePlugin::RegisterCVars()
{
	if (!gEnv || !gEnv->pConsole)
		return;
	CRuntime& runtime = CRuntime::Get();
	REGISTER_CVAR2("crython_gil_yield_us", &runtime.m_gilYieldMicroseconds, runtime.m_gilYieldMicroseconds, VF_NULL,
	               "CrythonNative: microseconds the editor main thread releases the Python GIL on every pump so background\n"
	               "Python threads can run. 0 = only yield the time slice, -1 = never release (stock Sandbox behaviour).");
	REGISTER_CVAR2("crython_gil_yield_only_with_threads", &runtime.m_gilYieldOnlyWithThreads, runtime.m_gilYieldOnlyWithThreads, VF_NULL,
	               "CrythonNative: 1 = release the GIL only while other Python threads exist, 0 = always.");
	REGISTER_CVAR2_CB("crython_pump_interval_ms", &g_pumpIntervalMs, g_pumpIntervalMs, VF_NULL,
	                  "CrythonNative: interval of the main-thread pump (call_on_main_thread queue, timers, GIL yield).",
	                  OnPumpIntervalChanged);
}

void CCrythonNativePlugin::UnregisterCVars()
{
	if (!gEnv || !gEnv->pConsole)
		return;
	gEnv->pConsole->UnregisterVariable("crython_gil_yield_us", true);
	gEnv->pConsole->UnregisterVariable("crython_gil_yield_only_with_threads", true);
	gEnv->pConsole->UnregisterVariable("crython_pump_interval_ms", true);
}

void CCrythonNativePlugin::LoadCrythonPythonPlugins()
{
	if (m_pythonPluginsLoaded || !m_moduleReady)
		return;
	m_pythonPluginsLoaded = true;
	RunBootstrapFunction("_load_startup_plugins");
}

void CCrythonNativePlugin::OnEditorNotifyEvent(EEditorNotifyEvent event)
{
	if (!m_moduleReady || !Py_IsInitialized() || CRuntime::Get().IsShutDown())
		return;

	const char* szName = EventName(event);
	if (!szName)
		return;

	const PyGILState_STATE gil = PyGILState_Ensure();
	if (CRuntime::Get().HasEventCallbacks(szName))
	{
		py::dict payload;
		CRuntime::Get().DispatchEvent(szName, payload);
	}
	PyGILState_Release(gil);

	if (event == eNotify_OnQuit)
	{
		const PyGILState_STATE quitGil = PyGILState_Ensure();
		CRuntime::Get().Shutdown();
		PyGILState_Release(quitGil);
	}
}
