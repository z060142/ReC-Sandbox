// CryMMD runtime plugin.
//
// content: console commands that let a script check converted MMD characters inside the
// running engine without a person looking at the screen.
//
//   mmd_selftest <cdf> [anim] [out.json] [frames]   load through ICharacterManager, dump to JSON
//   mmd_shots <cdf> <outdir> [key:value ...]         spawn, fixed cameras, engine screenshots
//   mmd_quit                                         quit once every queued job has finished
//
// The commands only queue jobs; the jobs run one after another, one step per frame, from the
// plugin's main update. That way `+mmd_selftest … +mmd_shots … +mmd_quit` on the launcher
// command line runs unattended and in order.
#pragma once

#include <CrySystem/ICryPlugin.h>

#include "../Interface/ICryMMDPlugin.h"

#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace CryMMD
{

//! One log line seen while a job was listening.
struct SLogLine
{
	std::string text;
	int         severity = 0;   //!< 0 info, 1 warning, 2 error
};

//! Collects log lines between Start() and Stop(). Lines can come from any thread.
class CLogCapture : public ILogCallback
{
public:
	~CLogCapture() override { Stop(); }
	void Start();
	void Stop();
	std::vector<SLogLine> Take();

	// ILogCallback
	void OnWriteToConsole(const char* sText, bool bNewLine) override {}
	void OnWriteToFile(const char* sText, bool bNewLine) override;

private:
	std::mutex            m_lock;
	std::vector<SLogLine> m_lines;
	bool                  m_active = false;
};

//! A queued piece of self-test work. Update() is called once per frame from the plugin's main
//! update until it returns true. UpdateCamera() is called right before the camera is finalised.
class CJob
{
public:
	virtual ~CJob() {}
	virtual const char* Name() const = 0;
	virtual bool Update(float frameTime) = 0;
	virtual void UpdateCamera() {}
	//! false: the job leaves ca_VClothMode to the plugin's guard for MMD Model components (mmd_record)
	virtual bool ManagesVClothMode() const { return true; }
};

//! Splits "a,b,c" into its parts (empty parts dropped).
std::vector<std::string> SplitList(const char* s, char sep = ',');
//! A list argument: "a,b,c", or "@<file>" with the items separated by commas, spaces or new lines.
std::vector<std::string> ListArg(const char* value);

//! True once a level has reached gameplay start (launcher) or finished loading (editor).
bool IsLevelReady();

class CCryMMDPlugin
	: public ICryMMDPlugin
	, public ISystemEventListener
{
public:
	CRYINTERFACE_BEGIN()
		CRYINTERFACE_ADD(ICryMMDPlugin)
		CRYINTERFACE_ADD(Cry::IEnginePlugin)
	CRYINTERFACE_END()
	CRYGENERATE_SINGLETONCLASS_GUID(CCryMMDPlugin, "CryMMD", "58E3B3C7-9272-4F62-91F9-31A516BC65C0"_cry_guid)

	virtual ~CCryMMDPlugin();

	// Cry::IEnginePlugin
	virtual const char* GetName() const override     { return "CryMMD"; }
	virtual const char* GetCategory() const override { return "CryPlugins"; }
	virtual bool        Initialize(SSystemGlobalEnvironment& env, const SSystemInitParams& initParams) override;
	virtual void        UpdateBeforeSystem() override;
	virtual void        MainUpdate(float frameTime) override;
	virtual void        UpdateBeforeFinalizeCamera() override;
	virtual void        UpdateBeforeRender() override;
	// ~Cry::IEnginePlugin

	// ICryMMDPlugin (EditorMMD, stages 5b / 5c)
	virtual IEntityComponent* AddModelComponent(IEntity& entity, const char* cdf, const char* motion, bool playing) override;
	virtual bool              SetModelMotion(IEntity& entity, const char* motion, bool play) override;
	virtual const char*       GetModelFile(IEntity& entity) override;
	virtual int               ReloadModel(const char* cdf) override;
	virtual bool              GetModelState(IEntity& entity, SMmdModelState& out) override;
	virtual bool              ModelCommand(IEntity& entity, EMmdModelCommand command, float value, unsigned groups) override;
	virtual int               ListModelEntities(EntityId* out, int maxCount) override;
	virtual bool              SetModelCamera(IEntity& entity, const char* mmdcam) override;
	virtual bool              SetModelLight(IEntity& entity, const char* mmdlight) override;
	virtual bool              SetModelMusic(IEntity& entity, const char* music, bool useSuggestedOffset) override;
	virtual bool              ProbeMusic(const char* absPath, SMmdMusicProbe& out) override;
	virtual bool              SetModelGroup(IEntity& entity, const char* group) override;
	virtual int               GetModelParts(IEntity& entity, SMmdPart* out, int maxCount) override;
	virtual bool              SetModelPart(IEntity& entity, const char* key, bool off) override;
	virtual bool              DrapeCommand(IEntity& entity, EMmdDrapeCommand command, const SMmdDrapeSettings* settings) override;
	virtual bool              GetDrapeState(IEntity& entity, SMmdDrapeState& out) override;
	virtual bool              SetModelAttach(IEntity& entity, const char* target, const char* bone, const float* offset6, bool keepPlacement, char* message, int messageSize) override;
	virtual bool              GetModelAttach(IEntity& entity, SMmdAttachState& out) override;
	virtual bool              StartRecord(const SMmdRecordSettings& settings, char* message, int messageSize) override;
	virtual void              CancelRecord() override;
	virtual void              GetRecordState(SMmdRecordState& out) override;
	virtual void              SetRecordHost(IMmdRecordHost* pHost) override;
	virtual void              SetEditHost(IMmdEditHost* pHost) override { m_pEditHost = pHost; }
	virtual int               SetMaterialParams(const char* mtl, const SMmdMaterialParam* params, int count) override;
	virtual void              GetToonKeyOverrides(char* out, int outSize) override;
	// ~ICryMMDPlugin

	// ISystemEventListener
	virtual void OnSystemEvent(ESystemEvent event, UINT_PTR wparam, UINT_PTR lparam) override;
	// ~ISystemEventListener

	static CCryMMDPlugin* Get();
	void Enqueue(std::unique_ptr<CJob> job);
	void RequestQuit()  { m_quitRequested = true; }
	bool IsLevelReady() const { return m_levelReady; }
	//! the editor's undo / modified part of console changes to saved properties (null in the launcher).
	IMmdEditHost* EditHost() const { return m_pEditHost; }

private:
	void UpdateVClothGuard();
	void RestoreVClothMode();

	std::deque<std::unique_ptr<CJob>> m_jobs;
	int   m_vclothSaved = -1;     //!< ca_VClothMode before the MMD Model guard changed it
	bool  m_quitRequested = false;
	bool  m_quitIssued = false;
	bool  m_levelReady = false;
	int   m_quitDelayFrames = 0;
	IMmdEditHost* m_pEditHost = nullptr;
};

} // namespace CryMMD
