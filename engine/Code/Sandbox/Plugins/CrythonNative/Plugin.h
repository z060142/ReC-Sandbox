// CrythonNative - Sandbox plugin entry point.
#pragma once

#include <IPlugin.h>
#include <IEditor.h>

class QTimer;

class CCrythonNativePlugin final : public IPlugin, public IEditorNotifyListener
{
public:
	CCrythonNativePlugin();
	~CCrythonNativePlugin();

	int32       GetPluginVersion() override { return 1; }
	const char* GetPluginName() override { return "CrythonNative"; }
	const char* GetPluginDescription() override { return "Native CRYENGINE engine/editor API for Sandbox Python (import CrythonNative)."; }

	void OnEditorNotifyEvent(EEditorNotifyEvent event) override;

	static CCrythonNativePlugin* GetInstance() { return s_pInstance; }

	bool IsModuleReady() const { return m_moduleReady; }
	bool ArePluginsLoaded() const { return m_pythonPluginsLoaded; }

private:
	void RegisterCVars();
	void UnregisterCVars();
	void LoadCrythonPythonPlugins();

	static CCrythonNativePlugin* s_pInstance;

	QTimer* m_pPumpTimer = nullptr;
	bool    m_moduleReady = false;
	bool    m_pythonPluginsLoaded = false;
	bool    m_listenerRegistered = false;
};
