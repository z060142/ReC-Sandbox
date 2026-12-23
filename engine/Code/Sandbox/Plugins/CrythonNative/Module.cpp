// CrythonNative - module creation and core (thread/timer) functions.
#include "StdAfx.h"
#include "Bindings.h"
#include "Runtime.h"
#include "EditorHelpers.h"

#define CRYTHON_NATIVE_VERSION "0.1.0"

namespace CrythonNative
{
std::vector<std::string> GetEditorEventNames(); // Plugin.cpp

namespace
{
PyModuleDef  g_moduleDef;
py::module_* g_pModule = nullptr;

const char* const g_szBootstrap =
#include "Bootstrap.inl"
;

const char* const g_szModuleDoc =
	"CrythonNative - native CRYENGINE engine and editor API for Sandbox Python.\n"
	"\n"
	"Submodules:\n"
	"  system    console, cvars, log, project/engine paths, CryPak files, time\n"
	"  entity    runtime entities (IEntitySystem), components, component properties\n"
	"  world     terrain, time of day, physics raycasts, render nodes\n"
	"  material  editor materials (shader, textures, sub-materials, parameters)\n"
	"  editor    editor objects, selection, layers, undo, viewport camera, commands\n"
	"  level     level open/save/create/export, game and simulation mode\n"
	"  asset     asset browser database\n"
	"  events    editor event subscriptions\n"
	"\n"
	"Engine/editor calls must run on the editor main thread; from other threads\n"
	"use call_on_main_thread() / run_on_main_thread().";

void RegisterCore(py::module_& m)
{
	m.def("is_main_thread", &IsMainThread, "True when called on the editor main thread.");

	m.def("_post", [](py::object fn, py::tuple args, py::dict kwargs, py::object future)
	{
		CRuntime::Get().Post(std::move(fn), std::move(args), std::move(kwargs), std::move(future));
	});

	m.def("call_later", [](double delay, py::object fn)
	{
		return CRuntime::Get().AddTimer(delay, 0.0, std::move(fn));
	}, py::arg("delay"), py::arg("fn"),
	"Run fn() on the main thread after `delay` seconds. Returns a timer id.");

	m.def("call_every", [](double interval, py::object fn, py::object delay)
	{
		const double firstDelay = delay.is_none() ? interval : delay.cast<double>();
		return CRuntime::Get().AddTimer(firstDelay, std::max(0.001, interval), std::move(fn));
	}, py::arg("interval"), py::arg("fn"), py::arg("delay") = py::none(),
	"Run fn() on the main thread every `interval` seconds until it returns False\n"
	"or cancel_timer() is called. Works while Sandbox is in the background.");

	m.def("cancel_timer", [](uint64_t id) { return CRuntime::Get().RemoveTimer(id); }, py::arg("timer_id"),
	      "Cancel a call_later/call_every timer. Returns False if it no longer exists.");

	m.def("set_gil_yield", [](int microseconds, bool onlyWithThreads)
	{
		CRuntime::Get().m_gilYieldMicroseconds = microseconds;
		CRuntime::Get().m_gilYieldOnlyWithThreads = onlyWithThreads ? 1 : 0;
	}, py::arg("microseconds"), py::arg("only_with_threads") = true,
	"How long the main thread releases the GIL on every pump so Python worker threads\n"
	"run (stock Sandbox never releases it). -1 disables. Same as CVar crython_gil_yield_us.");

	m.def("get_runtime_stats", []()
	{
		py::dict stats;
		CRuntime& runtime = CRuntime::Get();
		stats["pump_count"] = runtime.GetPumpCount();
		stats["gil_yield_count"] = runtime.GetYieldCount();
		stats["gil_yield_us"] = runtime.m_gilYieldMicroseconds;
		stats["gil_yield_only_with_threads"] = runtime.m_gilYieldOnlyWithThreads != 0;
		stats["subscribed_events"] = runtime.GetSubscribedEvents();
		return stats;
	}, "Diagnostics of the main-thread pump.");
}
} // namespace

bool CreateModule()
{
	try
	{
		py::module_ m = py::module_::create_extension_module("CrythonNative", g_szModuleDoc, &g_moduleDef);
		py::module_::import("sys").attr("modules")["CrythonNative"] = m;

		static py::exception<Error>& s_error = py::register_exception<Error>(m, "CrythonError", PyExc_RuntimeError);
		py::register_exception<InvalidHandleError>(m, "InvalidHandleError", s_error.ptr());
		py::register_exception<WrongThreadError>(m, "WrongThreadError", s_error.ptr());
		py::register_exception<NotReadyError>(m, "NotReadyError", s_error.ptr());

		m.attr("__version__") = CRYTHON_NATIVE_VERSION;

		RegisterCore(m);
		RegisterMath(m);

		py::module_ system = m.def_submodule("system", "Console, cvars, logging, paths, CryPak files and time.");
		RegisterSystem(system);
		py::module_ entity = m.def_submodule("entity", "Runtime entities (IEntitySystem) and entity components.");
		RegisterEntity(entity);
		py::module_ world = m.def_submodule("world", "Terrain, time of day, physics raycasts and render nodes.");
		RegisterWorld(world);
		py::module_ material = m.def_submodule("material", "Editor materials (CMaterialManager).");
		RegisterMaterial(material);
		py::module_ editor = m.def_submodule("editor", "Editor objects, selection, layers, undo, viewport and commands.");
		RegisterEditor(editor);
		py::module_ level = m.def_submodule("level", "Level lifecycle and game/simulation mode.");
		RegisterLevel(level);
		py::module_ asset = m.def_submodule("asset", "Asset browser database (CAssetManager).");
		RegisterAsset(asset);
		py::module_ events = m.def_submodule("events", "Editor event subscriptions.");
		events.attr("EVENT_NAMES") = GetEditorEventNames();
		RegisterEvents(events);

		py::exec(g_szBootstrap, m.attr("__dict__"));

		g_pModule = new py::module_(m);
		return true;
	}
	catch (py::error_already_set& error)
	{
		PrintPythonException(error, "CrythonNative module initialization");
	}
	catch (const std::exception& error)
	{
		CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_ERROR, "[CrythonNative] module initialization failed: %s", error.what());
	}
	return false;
}

void DestroyModule()
{
	ShutdownEditorEnvironment();
	try
	{
		py::dict modules = py::module_::import("sys").attr("modules");
		std::vector<std::string> names;
		for (auto item : modules)
		{
			const std::string name = py::str(item.first);
			if (name == "CrythonNative" || name.rfind("CrythonNative.", 0) == 0)
				names.push_back(name);
		}
		for (const std::string& name : names)
			PyDict_DelItemString(modules.ptr(), name.c_str());
	}
	catch (py::error_already_set& error)
	{
		PrintPythonException(error, "CrythonNative module shutdown");
	}
	delete g_pModule;
	g_pModule = nullptr;
}

void RunBootstrapFunction(const char* szName)
{
	if (!g_pModule)
		return;
	const PyGILState_STATE gil = PyGILState_Ensure();
	try
	{
		g_pModule->attr(szName)();
	}
	catch (py::error_already_set& error)
	{
		PrintPythonException(error, szName);
	}
	catch (const std::exception& error)
	{
		CryLogAlways("[CrythonNative] %s failed: %s", szName, error.what());
	}
	PyGILState_Release(gil);
}

//////////////////////////////////////////////////////////////////////////
// Shared helpers declared in Bindings.h

std::string GuidToString(const CryGUID& guid)
{
	char buffer[64];
	guid.ToString(buffer);
	return std::string("{") + buffer + "}";
}

CryGUID GuidFromString(const std::string& text)
{
	std::string trimmed = text;
	if (!trimmed.empty() && trimmed.front() == '{')
		trimmed.erase(trimmed.begin());
	if (!trimmed.empty() && trimmed.back() == '}')
		trimmed.pop_back();
	if (trimmed.size() != 36)
		throw py::value_error("invalid GUID '" + text + "' (expected {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx})");
	return CryGUID::FromString(trimmed.c_str());
}

py::object JsonToPython(const char* szJson, size_t length)
{
	// Leaked on purpose: no Python object may be destroyed at DLL unload without the GIL.
	static py::object* s_pLoads = new py::object(py::module_::import("json").attr("loads"));
	return (*s_pLoads)(py::str(szJson, length));
}

std::string PythonToJson(const py::handle& value)
{
	static py::object* s_pDumps = new py::object(py::module_::import("json").attr("dumps"));
	return (*s_pDumps)(value).cast<std::string>();
}

} // namespace CrythonNative
