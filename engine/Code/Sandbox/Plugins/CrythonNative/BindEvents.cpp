// CrythonNative - event subscriptions.
//
// Sources: editor notifications (Plugin.cpp), object manager signals,
// selection signal, asset manager signals, and events emitted from Python.
// Callbacks receive (event_name, payload_dict) on the main thread. Signals are
// only converted to Python objects when someone subscribed to that event.
#include "StdAfx.h"
#include "Bindings.h"
#include "EditorHelpers.h"
#include "Runtime.h"

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetManager.h>
#include <IObjectManager.h>
#include <ObjectEvent.h>
#include <Objects/BaseObject.h>

namespace CrythonNative
{
namespace
{
// Unique address used as the connection id for every signal we connect.
const int  g_signalOwnerTag = 0;
const uintptr_t kSignalId = reinterpret_cast<uintptr_t>(&g_signalOwnerTag);

bool g_objectSignalsConnected = false;
bool g_assetSignalsConnected = false;

const char* ObjectEventName(EObjectListenerEvent type)
{
	switch (type)
	{
	case OBJECT_ON_ADD:           return "object_added";
	case OBJECT_ON_PREDELETE:     return "object_deleting";
	case OBJECT_ON_DELETE:        return "object_deleted";
	case OBJECT_ON_RENAME:        return "object_renamed";
	case OBJECT_ON_TRANSFORM:     return "object_transformed";
	case OBJECT_ON_VISIBILITY:    return "object_visibility_changed";
	case OBJECT_ON_FREEZE:        return "object_freeze_changed";
	case OBJECT_ON_LAYERCHANGE:   return "object_layer_changed";
	case OBJECT_ON_LINKED:        return "object_linked";
	case OBJECT_ON_UNLINKED:      return "object_unlinked";
	case OBJECT_ON_ATTACHED:      return "object_attached";
	case OBJECT_ON_DETACHED:      return "object_detached";
	case OBJECT_ON_UI_PROPERTY_CHANGED: return "object_property_changed";
	case OBJECT_ON_COLOR_CHANGED: return "object_color_changed";
	default:                      return nullptr;
	}
}

void Dispatch(const char* szEvent, const std::function<void(py::dict&)>& fill)
{
	// Python is only entered on the main thread (Sandbox keeps the GIL there).
	if (!Py_IsInitialized() || CRuntime::Get().IsShutDown() || !IsMainThread())
		return;
	const PyGILState_STATE gil = PyGILState_Ensure();
	if (CRuntime::Get().HasEventCallbacks(szEvent))
	{
		try
		{
			py::dict payload;
			fill(payload);
			CRuntime::Get().DispatchEvent(szEvent, payload);
		}
		catch (py::error_already_set& error)
		{
			PrintPythonException(error, szEvent);
		}
		catch (const std::exception& error)
		{
			CryLogAlways("[CrythonNative] building '%s' payload failed: %s", szEvent, error.what());
		}
	}
	PyGILState_Release(gil);
}

py::list GuidList(const std::vector<CBaseObject*>& objects)
{
	py::list guids;
	for (CBaseObject* pObject : objects)
	{
		if (pObject)
			guids.append(GuidToString(pObject->GetId()));
	}
	return guids;
}

void OnObjectsChanged(const std::vector<CBaseObject*>& objects, const CObjectEvent& event)
{
	const char* szName = ObjectEventName(event.m_type);
	if (!szName)
		return;
	const bool deleting = event.m_type == OBJECT_ON_DELETE || event.m_type == OBJECT_ON_PREDELETE;
	Dispatch(szName, [&](py::dict& payload)
	{
		payload["guids"] = GuidList(objects);
		if (!deleting)
			payload["objects"] = ObjectsToPy(objects);
	});
}

void OnSelectionChanged(const std::vector<CBaseObject*>& selected, const std::vector<CBaseObject*>& deselected)
{
	Dispatch("selection_delta", [&](py::dict& payload)
	{
		payload["selected"] = ObjectsToPy(selected);
		payload["deselected"] = ObjectsToPy(deselected);
	});
}

// Asset signals may fire on the asset scanning thread. Never touch Python
// there: copy (guid, metadata_file) into C++ and dispatch on the main thread.
typedef std::vector<std::pair<std::string, std::string>> TAssetRows;

TAssetRows AssetRows(const std::vector<CAsset*>& assets)
{
	TAssetRows rows;
	for (CAsset* pAsset : assets)
	{
		if (pAsset)
			rows.emplace_back(GuidToString(pAsset->GetGUID()), pAsset->GetMetadataFile().c_str());
	}
	return rows;
}

void DispatchAssetRows(const char* szEvent, const TAssetRows& rows)
{
	// (guid, metadata_file) tuples; asset.get_by_guid(guid) gives the Asset handle.
	Dispatch(szEvent, [&](py::dict& payload)
	{
		py::list result;
		for (const auto& row : rows)
			result.append(py::make_tuple(row.first, row.second));
		payload["assets"] = result;
	});
}

void QueueAssetEvent(const char* szEvent, const std::vector<CAsset*>& assets)
{
	TAssetRows rows = AssetRows(assets);
	if (IsMainThread())
		DispatchAssetRows(szEvent, rows);
	else
		CRuntime::Get().PostNative([szEvent, rows]() { DispatchAssetRows(szEvent, rows); });
}

void OnAssetsInserted(const std::vector<CAsset*>& assets) { QueueAssetEvent("assets_added", assets); }
void OnAssetsUpdated(const std::vector<CAsset*>& assets)  { QueueAssetEvent("assets_updated", assets); }
void OnAssetsRemoving(const std::vector<CAsset*>& assets) { QueueAssetEvent("assets_removing", assets); }

void OnAssetScanCompleted()
{
	if (IsMainThread())
		Dispatch("asset_scan_completed", [](py::dict&) {});
	else
		CRuntime::Get().PostNative([]() { Dispatch("asset_scan_completed", [](py::dict&) {}); });
}

const char* const g_signalEventNames[] =
{
	"object_added", "object_deleting", "object_deleted", "object_renamed", "object_transformed",
	"object_visibility_changed", "object_freeze_changed", "object_layer_changed", "object_linked",
	"object_unlinked", "object_attached", "object_detached", "object_property_changed",
	"object_color_changed", "selection_delta", "assets_added", "assets_updated", "assets_removing",
	"asset_scan_completed",
};
} // namespace

void ConnectEditorSignals()
{
	IObjectManager* pObjects = GetIEditor() ? GetIEditor()->GetObjectManager() : nullptr;
	if (pObjects && !g_objectSignalsConnected)
	{
		pObjects->signalObjectsChanged.Connect(&OnObjectsChanged, kSignalId);
		pObjects->signalSelectionChanged.Connect(&OnSelectionChanged, kSignalId);
		g_objectSignalsConnected = true;
	}

	CAssetManager* pAssets = CAssetManager::GetInstance();
	if (pAssets && !g_assetSignalsConnected)
	{
		pAssets->signalAfterAssetsInserted.Connect(&OnAssetsInserted, kSignalId);
		pAssets->signalAssetsUpdated.Connect(&OnAssetsUpdated, kSignalId);
		pAssets->signalBeforeAssetsRemoved.Connect(&OnAssetsRemoving, kSignalId);
		pAssets->signalScanningCompleted.Connect(&OnAssetScanCompleted, kSignalId);
		g_assetSignalsConnected = true;
	}
}

void DisconnectEditorSignals()
{
	IObjectManager* pObjects = GetIEditor() ? GetIEditor()->GetObjectManager() : nullptr;
	if (pObjects && g_objectSignalsConnected)
	{
		pObjects->signalObjectsChanged.DisconnectById(kSignalId);
		pObjects->signalSelectionChanged.DisconnectById(kSignalId);
	}
	g_objectSignalsConnected = false;

	CAssetManager* pAssets = CAssetManager::GetInstance();
	if (pAssets && g_assetSignalsConnected)
	{
		pAssets->signalAfterAssetsInserted.DisconnectById(kSignalId);
		pAssets->signalAssetsUpdated.DisconnectById(kSignalId);
		pAssets->signalBeforeAssetsRemoved.DisconnectById(kSignalId);
		pAssets->signalScanningCompleted.DisconnectById(kSignalId);
	}
	g_assetSignalsConnected = false;
}

void RegisterEvents(py::module_& m)
{
	std::vector<std::string> signalNames(std::begin(g_signalEventNames), std::end(g_signalEventNames));
	m.attr("SIGNAL_EVENT_NAMES") = signalNames;

	m.def("on", [](const std::string& eventName, py::object fn)
	{
		return CRuntime::Get().AddEventCallback(eventName, std::move(fn));
	}, py::arg("event"), py::arg("fn"),
	"Subscribe fn(event_name, payload) to an event. Returns a subscription id for off().\n"
	"'*' receives every event except 'idle'. See EVENT_NAMES and SIGNAL_EVENT_NAMES;\n"
	"any other name works with emit() for plugin-to-plugin messages.");

	m.def("off", [](uint64_t id) { return CRuntime::Get().RemoveEventCallback(id); }, py::arg("subscription_id"));

	m.def("emit", [](const std::string& eventName, py::object payload)
	{
		CN_MAIN_THREAD();
		py::dict data = payload.is_none() ? py::dict() : payload.cast<py::dict>();
		CRuntime::Get().DispatchEvent(eventName.c_str(), data);
	}, py::arg("event"), py::arg("payload") = py::none(), "Dispatch a custom event to subscribers (main thread).");

	m.def("get_subscribed_events", []() { return CRuntime::Get().GetSubscribedEvents(); });
}

} // namespace CrythonNative
