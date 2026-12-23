// CrythonNative - main-thread runtime: call queue, timers, event callbacks and
// the GIL yield that lets background Python threads run.
#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace CrythonNative
{

class CRuntime
{
public:
	static CRuntime& Get();

	//! Main thread. Called once the module exists.
	void Initialize();
	//! Main thread, GIL held. Drops every stored Python object.
	void Shutdown();
	bool IsShutDown() const { return m_shutDown; }

	//! Any thread holding the GIL. Queues fn(*args, **kwargs) for the main thread;
	//! `future` (concurrent.futures.Future or None) receives the result.
	void Post(py::object fn, py::tuple args, py::dict kwargs, py::object future);

	//! Any thread, GIL not required. Queues a C++ task (must not hold Python
	//! objects) that runs on the main thread during the next pump.
	void PostNative(std::function<void()> task);

	//! Main thread. Runs fn after `delaySeconds`; repeats every `intervalSeconds`
	//! when intervalSeconds > 0. Returns a timer id.
	uint64_t AddTimer(double delaySeconds, double intervalSeconds, py::object fn);
	bool     RemoveTimer(uint64_t id);

	//! Main thread. Subscribes fn(event_name, payload_dict) to an event name
	//! ("*" receives everything except "idle"). Returns a callback id.
	uint64_t AddEventCallback(const std::string& eventName, py::object fn);
	bool     RemoveEventCallback(uint64_t id);
	bool     HasEventCallbacks(const char* szEventName) const;
	std::vector<std::string> GetSubscribedEvents() const;

	//! Main thread. Invokes subscribers; exceptions are printed, never propagated.
	void DispatchEvent(const char* szEventName, const py::dict& payload);

	//! Main thread. Drives the queue, timers and GIL yield (QTimer + idle).
	void Pump(const char* szSource);

	// Background-thread scheduling knobs (also exposed as CVars).
	int  m_gilYieldMicroseconds = 1000;
	int  m_gilYieldOnlyWithThreads = 1;

	uint64_t GetPumpCount() const { return m_pumpCount; }
	uint64_t GetYieldCount() const { return m_yieldCount; }

private:
	struct SPendingCall
	{
		py::object fn;
		py::tuple  args;
		py::dict   kwargs;
		py::object future;
	};

	struct STimer
	{
		uint64_t                              id = 0;
		std::chrono::steady_clock::time_point due;
		double                                interval = 0.0;
		py::object                            fn;
	};

	struct SCallback
	{
		uint64_t    id = 0;
		std::string eventName;
		py::object  fn;
	};

	void RunNativeTasks();
	void RunPendingCalls();
	void RunDueTimers();
	void YieldGil();
	bool OtherPythonThreadsExist() const;

	std::mutex               m_pendingMutex;
	std::deque<SPendingCall> m_pending;

	std::mutex                        m_nativeMutex;
	std::deque<std::function<void()>> m_nativeTasks;

	std::vector<STimer>    m_timers;
	std::vector<SCallback> m_callbacks;
	uint64_t               m_nextId = 1;
	bool                   m_inPump = false;
	bool                   m_shutDown = false;
	uint64_t               m_pumpCount = 0;
	uint64_t               m_yieldCount = 0;
};

} // namespace CrythonNative
