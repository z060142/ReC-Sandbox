// CrythonNative - main-thread runtime.
#include "StdAfx.h"
#include "Runtime.h"

#include <CrySystem/ISystem.h>

#include <algorithm>
#include <cstdarg>

namespace CrythonNative
{
//////////////////////////////////////////////////////////////////////////
// Shared helpers declared in PyCommon.h

namespace
{
std::thread::id g_mainThreadId;
}

void SetMainThreadId(std::thread::id id)
{
	g_mainThreadId = id;
}

bool IsMainThread()
{
	return std::this_thread::get_id() == g_mainThreadId;
}

void RequireMainThread(const char* szWhat)
{
	if (!IsMainThread())
	{
		throw WrongThreadError(Format(
			"%s: CrythonNative engine/editor APIs must run on the editor main thread. "
			"From a worker thread use CrythonNative.call_on_main_thread(fn, ...).", szWhat ? szWhat : "call"));
	}
}

std::string Format(const char* szFormat, ...)
{
	char buffer[2048];
	va_list args;
	va_start(args, szFormat);
	const int written = vsnprintf(buffer, sizeof(buffer), szFormat, args);
	va_end(args);
	if (written < 0)
		return std::string(szFormat);
	if (static_cast<size_t>(written) < sizeof(buffer))
		return std::string(buffer, static_cast<size_t>(written));

	std::string big(static_cast<size_t>(written) + 1, '\0');
	va_start(args, szFormat);
	vsnprintf(&big[0], big.size(), szFormat, args);
	va_end(args);
	big.resize(static_cast<size_t>(written));
	return big;
}

void PrintPythonException(py::error_already_set& error, const char* szContext)
{
	try
	{
		py::module_ sys = py::module_::import("sys");
		py::module_ traceback = py::module_::import("traceback");
		py::object text = py::str("").attr("join")(traceback.attr("format_exception")(error.type(), error.value(), error.trace()));
		sys.attr("stderr").attr("write")(py::str(Format("[CrythonNative] %s raised:\n", szContext ? szContext : "callback")) + py::str(text));
	}
	catch (...)
	{
		PyErr_Clear();
		CryLogAlways("[CrythonNative] %s raised: %s", szContext ? szContext : "callback", error.what());
	}
	// error_already_set owns the fetched exception; it is released on destruction.
}

//////////////////////////////////////////////////////////////////////////
// CRuntime

CRuntime& CRuntime::Get()
{
	static CRuntime s_runtime;
	return s_runtime;
}

void CRuntime::Initialize()
{
	m_shutDown = false;
}

void CRuntime::Shutdown()
{
	m_shutDown = true;
	std::deque<SPendingCall> pending;
	{
		std::lock_guard<std::mutex> lock(m_pendingMutex);
		pending.swap(m_pending);
	}
	pending.clear();
	{
		std::lock_guard<std::mutex> lock(m_nativeMutex);
		m_nativeTasks.clear();
	}
	m_timers.clear();
	m_callbacks.clear();
}

void CRuntime::Post(py::object fn, py::tuple args, py::dict kwargs, py::object future)
{
	if (m_shutDown)
		throw NotReadyError("CrythonNative runtime is shutting down");
	if (!PyCallable_Check(fn.ptr()))
		throw py::type_error("call_on_main_thread: fn is not callable");

	SPendingCall call;
	call.fn = std::move(fn);
	call.args = std::move(args);
	call.kwargs = std::move(kwargs);
	call.future = std::move(future);

	std::lock_guard<std::mutex> lock(m_pendingMutex);
	m_pending.push_back(std::move(call));
}

void CRuntime::PostNative(std::function<void()> task)
{
	if (m_shutDown || !task)
		return;
	std::lock_guard<std::mutex> lock(m_nativeMutex);
	m_nativeTasks.push_back(std::move(task));
}

void CRuntime::RunNativeTasks()
{
	std::deque<std::function<void()>> tasks;
	{
		std::lock_guard<std::mutex> lock(m_nativeMutex);
		tasks.swap(m_nativeTasks);
	}
	for (auto& task : tasks)
	{
		try
		{
			task();
		}
		catch (py::error_already_set& error)
		{
			PrintPythonException(error, "deferred event");
		}
		catch (const std::exception& error)
		{
			CryLogAlways("[CrythonNative] deferred event failed: %s", error.what());
		}
	}
}

uint64_t CRuntime::AddTimer(double delaySeconds, double intervalSeconds, py::object fn)
{
	CN_MAIN_THREAD();
	if (!PyCallable_Check(fn.ptr()))
		throw py::type_error("timer callback is not callable");

	STimer timer;
	timer.id = m_nextId++;
	timer.interval = std::max(0.0, intervalSeconds);
	timer.due = std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<int64_t>(std::max(0.0, delaySeconds) * 1e6));
	timer.fn = std::move(fn);
	m_timers.push_back(std::move(timer));
	return m_timers.back().id;
}

bool CRuntime::RemoveTimer(uint64_t id)
{
	CN_MAIN_THREAD();
	auto it = std::find_if(m_timers.begin(), m_timers.end(), [id](const STimer& t) { return t.id == id; });
	if (it == m_timers.end())
		return false;
	m_timers.erase(it);
	return true;
}

uint64_t CRuntime::AddEventCallback(const std::string& eventName, py::object fn)
{
	CN_MAIN_THREAD();
	if (!PyCallable_Check(fn.ptr()))
		throw py::type_error("event callback is not callable");

	SCallback callback;
	callback.id = m_nextId++;
	callback.eventName = eventName;
	callback.fn = std::move(fn);
	m_callbacks.push_back(std::move(callback));
	return m_callbacks.back().id;
}

bool CRuntime::RemoveEventCallback(uint64_t id)
{
	CN_MAIN_THREAD();
	auto it = std::find_if(m_callbacks.begin(), m_callbacks.end(), [id](const SCallback& c) { return c.id == id; });
	if (it == m_callbacks.end())
		return false;
	m_callbacks.erase(it);
	return true;
}

bool CRuntime::HasEventCallbacks(const char* szEventName) const
{
	const bool isIdle = strcmp(szEventName, "idle") == 0;
	for (const SCallback& callback : m_callbacks)
	{
		if (callback.eventName == szEventName || (!isIdle && callback.eventName == "*"))
			return true;
	}
	return false;
}

std::vector<std::string> CRuntime::GetSubscribedEvents() const
{
	std::vector<std::string> names;
	for (const SCallback& callback : m_callbacks)
	{
		if (std::find(names.begin(), names.end(), callback.eventName) == names.end())
			names.push_back(callback.eventName);
	}
	return names;
}

void CRuntime::DispatchEvent(const char* szEventName, const py::dict& payload)
{
	if (m_shutDown || !Py_IsInitialized() || !HasEventCallbacks(szEventName))
		return;

	const bool isIdle = strcmp(szEventName, "idle") == 0;

	// Snapshot: callbacks may subscribe/unsubscribe while running.
	std::vector<std::pair<uint64_t, py::object>> targets;
	for (const SCallback& callback : m_callbacks)
	{
		if (callback.eventName == szEventName || (!isIdle && callback.eventName == "*"))
			targets.emplace_back(callback.id, callback.fn);
	}

	py::str name(szEventName);
	for (auto& target : targets)
	{
		const bool stillSubscribed = std::any_of(m_callbacks.begin(), m_callbacks.end(), [&](const SCallback& c) { return c.id == target.first; });
		if (!stillSubscribed)
			continue;
		try
		{
			target.second(name, payload);
		}
		catch (py::error_already_set& error)
		{
			PrintPythonException(error, Format("event '%s' callback", szEventName).c_str());
		}
		catch (const std::exception& error)
		{
			CryLogAlways("[CrythonNative] event '%s' callback raised: %s", szEventName, error.what());
		}
	}
}

void CRuntime::Pump(const char* /*szSource*/)
{
	if (m_shutDown || m_inPump || !Py_IsInitialized())
		return;

	m_inPump = true;
	const PyGILState_STATE gil = PyGILState_Ensure();
	++m_pumpCount;

	RunNativeTasks();
	RunPendingCalls();
	RunDueTimers();
	YieldGil();

	PyGILState_Release(gil);
	m_inPump = false;
}

void CRuntime::RunPendingCalls()
{
	std::deque<SPendingCall> calls;
	{
		std::lock_guard<std::mutex> lock(m_pendingMutex);
		calls.swap(m_pending);
	}

	for (SPendingCall& call : calls)
	{
		const bool hasFuture = call.future && !call.future.is_none();
		try
		{
			if (hasFuture && !call.future.attr("set_running_or_notify_cancel")().cast<bool>())
				continue; // cancelled by the caller

			py::object result = call.fn(*call.args, **call.kwargs);
			if (hasFuture)
				call.future.attr("set_result")(result);
		}
		catch (py::error_already_set& error)
		{
			if (hasFuture)
			{
				try
				{
					call.future.attr("set_exception")(error.value());
					continue;
				}
				catch (py::error_already_set& inner)
				{
					PrintPythonException(inner, "call_on_main_thread future");
				}
			}
			PrintPythonException(error, "call_on_main_thread callable");
		}
		catch (const std::exception& error)
		{
			CryLogAlways("[CrythonNative] call_on_main_thread callable raised: %s", error.what());
		}
	}
}

void CRuntime::RunDueTimers()
{
	if (m_timers.empty())
		return;

	const auto now = std::chrono::steady_clock::now();
	std::vector<uint64_t> due;
	for (const STimer& timer : m_timers)
	{
		if (timer.due <= now)
			due.push_back(timer.id);
	}

	for (uint64_t id : due)
	{
		auto it = std::find_if(m_timers.begin(), m_timers.end(), [id](const STimer& t) { return t.id == id; });
		if (it == m_timers.end())
			continue; // removed by an earlier callback

		py::object fn = it->fn;
		const double interval = it->interval;
		if (interval > 0.0)
			it->due = now + std::chrono::microseconds(static_cast<int64_t>(interval * 1e6));
		else
			m_timers.erase(it);

		try
		{
			py::object result = fn();
			// A repeating timer stops when its callback returns False.
			if (interval > 0.0 && result.ptr() == Py_False)
				RemoveTimer(id);
		}
		catch (py::error_already_set& error)
		{
			PrintPythonException(error, "timer callback");
		}
		catch (const std::exception& error)
		{
			CryLogAlways("[CrythonNative] timer callback raised: %s", error.what());
		}
	}
}

bool CRuntime::OtherPythonThreadsExist() const
{
	PyThreadState* pCurrent = PyThreadState_Get();
	for (PyInterpreterState* pInterp = PyInterpreterState_Head(); pInterp; pInterp = PyInterpreterState_Next(pInterp))
	{
		for (PyThreadState* pState = PyInterpreterState_ThreadHead(pInterp); pState; pState = PyThreadState_Next(pState))
		{
			if (pState != pCurrent)
				return true;
		}
	}
	return false;
}

// Stock Sandbox never releases the GIL on the main thread, so Python worker
// threads (sockets, file watchers, importers) only progress while the main
// thread happens to execute Python bytecode. Releasing it for a moment on every
// pump lets them run while the editor is idle.
void CRuntime::YieldGil()
{
	if (m_gilYieldMicroseconds < 0)
		return;
	if (m_gilYieldOnlyWithThreads && !OtherPythonThreadsExist())
		return;

	++m_yieldCount;
	PyThreadState* pState = PyEval_SaveThread();
	if (m_gilYieldMicroseconds > 0)
		std::this_thread::sleep_for(std::chrono::microseconds(m_gilYieldMicroseconds));
	else
		std::this_thread::yield();
	PyEval_RestoreThread(pState);
}

} // namespace CrythonNative
