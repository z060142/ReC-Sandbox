// CryMMD runtime plugin - "Rebuild Physics": re-run the converter for a deployed model out of process and copy back
// what changed.
//
//   1. the asset's <name>.physics.json and <name>.chrparams (keeps the AnimationList) are copied into a scratch folder
//      (%USER%/mmd_rebuild/<name>/, top-level files of an earlier run removed first);
//   2. `mmdconv model <pmx> --out <scratch> --name <name> --asset-dir <dir> --scale <s> [--flip-v] --no-textures`
//      runs as a separate process (the editor keeps running; Poll() checks it once per frame);
//   3. if the new sidecar differs from the deployed one only in the texture "output" fields (the --no-textures run
//      leaves them empty), the physics files that differ byte for byte are copied back (.cdf, .chr, .chrparams, .skin,
//      their .cryasset, the .physics.json when the converter added default entries); otherwise a full conversion
//      (with textures) runs into the same folder and every file that differs is copied back.
// Nothing in the asset folder is touched when nothing changed. The caller reloads the character.
//
// One rebuild per model: every MMD Model component showing a .cdf shares one CMmdRebuild
// (ForModel); a request while it runs joins the run; each finished run bumps Generation() and every component consumes it
// once (so all entities of the model reload). The scratch is per model path (%USER%/mmd_rebuild/<name>_<crc32 of the cdf
// path>). A physics.json saved while the converter runs restarts the run with the new file instead of syncing stale output.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace CryMMD
{

struct SMmdRebuildRequest
{
	std::string cdf;      //!< game path of the deployed .cdf (objects/mmd/X/X.cdf)
	std::string pmx;      //!< source PMX (absolute path)
	std::string mmdconv;  //!< mmdconv.exe (absolute path)
	std::string drapeCapture; //!< a drape capture (absolute path): a first converter pass turns it into <name>.drape.json in the
	                          //!< scratch, the normal pass then applies it, and the file is synced into the asset folder with the rest
};

struct SMmdRebuildResult
{
	bool                     ok = false;
	std::string              message;          //!< one line for the log / status
	std::vector<std::string> copied;           //!< file names copied into the asset folder
	bool                     cdfChanged = false;
	bool                     modelChanged = false; //!< .chr / .skin / .chrparams changed: the model must be reloaded too
	bool                     fullRun = false;  //!< the sidecar changed beyond the textures: every output was synced
	float                    seconds = 0.0f;
	std::vector<std::string> diags;            //!< warnings / errors of the converter run(s), "level CODE: message"
};

class CMmdRebuild
{
public:
	enum class EState { Idle, Running };

	~CMmdRebuild();
	//! The rebuild shared by every component showing `cdf` (game path; case and slashes folded). Main thread.
	static std::shared_ptr<CMmdRebuild> ForModel(const std::string& cdf);

	//! Starts the rebuild; false (and a result with the reason) when it cannot start.
	bool                     Start(const SMmdRebuildRequest& request);
	//! Call once per frame from every owner (cheap; any number of calls per frame). When the process finished and the files
	//! were synced, the state returns to Idle and Generation() goes up by one.
	EState                   Poll();
	bool                     IsRunning() const  { return m_state == EState::Running; }
	//! Number of finished runs (successful or failed); Result() belongs to the last one.
	int                      Generation() const { return m_generation; }
	const SMmdRebuildResult& Result() const     { return m_result; }
	const std::string&       Scratch() const    { return m_scratch; }

	//! The mmdconv.exe to use, first that exists: the cvar mmd_Mmdconv (when set), the environment variable MMDCONV,
	//! mmdconv.exe next to the running executable, <engine root>/../mmd-build/Release/mmdconv.exe (README build folder).
	//! Empty when none exists (logged once, with the paths tried); the path found is logged when it changes.
	static std::string FindConverter();
	//! Absolute path of a game path for writing (the project's asset folder), forward slashes.
	static std::string AbsoluteForWriting(const char* gamePath);
	//! Modification time + size of a file as one number (0 when missing).
	static unsigned long long FileStamp(const std::string& absPath);

private:
	//! Fresh scratch, inputs copied, the converter run started; false + m_result.message when not.
	bool Begin();
	bool LaunchConverter();
	//! the drape capture pass (mmdconv model ... --drape-capture), log drape.log.
	bool LaunchDrapeCapture();
	bool LaunchProcess(const std::string& cmd, const char* logName);
	void Finish(bool ok, const std::string& message);
	//! The converter's NDJSON "diag" lines of level warning / error in a log of this run, appended to m_result.diags.
	void CollectDiags(const std::string& logPath);
	bool SyncFiles(bool fullRun);

	EState              m_state = EState::Idle;
	SMmdRebuildRequest  m_req;
	SMmdRebuildResult   m_result;
	std::string         m_name, m_assetDir, m_assetAbs, m_scratch, m_sidecarAssetDir, m_scale;
	bool                m_flipV = false;
	bool                m_mmdFlat = false;    //!< the deployed .mtl uses MmdFlat (imported with mmd_MaterialShader mmdflat) or MmdShade
	bool                m_mmdShade = false;   //!< ... and it is MmdShade
	std::string         m_deployedFormat;     //!< "bc7" / "bgra8" as the deployed textures were written ("" = unknown)
	bool                m_fullRun = false;
	int                 m_generation = 0;
	int                 m_restarts = 0;
	unsigned long long  m_inputStamp = 0;     //!< FileStamp of the asset's physics.json copied into this run
	void*               m_process = nullptr;  //!< HANDLE
	bool                m_capturePass = false; //!< the running process is the drape capture pass
	long long           m_startTicks = 0;
};

} // namespace CryMMD
