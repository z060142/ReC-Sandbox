// EditorMMD - the import itself, shared by the asset importers, "Re-import from PMX" and the console commands.
//
// Model:
//   1. `mmdconv info <pmx>` -> the asset name the converter derives (the folder and file names);
//   2. the model's existing <name>.physics.json and <name>.chrparams are copied into the scratch folder
//      %USER%/mmd_import/<name>/ (user physics edits and the AnimationList survive: the converter only adds what is missing);
//   3. `mmdconv model <pmx> --out <scratch> --name --asset-dir <game folder> --scale [--flip-v] --ndjson`;
//   4. (install) every file of the scratch folder is copied into <game folder>, each .cryasset before its data file,
//      byte-identical files untouched; the import record <name>.mmdmodel (+ .cryasset, type MmdModel) is written;
//      the motions recorded there are baked again against the new model; MMD Model entities showing it reload.
// Motion: `mmdconv motion <vmd> --model <scratch copy of the model's sidecar + chrparams> --out <scratch>/anim --name
// [--loop] --ndjson`, then anim/<name>.* and the updated .chrparams are copied next to the model, the record lists it.
// Nothing in the project changes when a conversion fails. Failures: one notification + the converter's diagnostics in the log.
#pragma once

#include <CryString/CryString.h>

#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <vector>

class CAsset;

namespace MmdImport
{

//! Asset type name / extension of the import record (MmdAssetType.h).
extern const char* const kModelType;
extern const char* const kModelExt;

struct SDiag
{
	QString level;  //!< info, warning, error
	QString code;
	QString msg;
};

struct SConvertRun
{
	bool               started = false;
	int                exitCode = -1;
	bool               timedOut = false;
	bool               resultOk = false;    //!< the converter's result line says ok
	QString            processError;        //!< could not start, crashed, timeout
	std::vector<SDiag> diags;
	QString            stdErr;
	QByteArray         stdOut;              //!< non-NDJSON output (mmdconv info)
	int                Errors() const;
	int                Warnings() const;
	//! The first error (diagnostic, else stderr, else the process failure), for the notification.
	QString            FirstError() const;
};

//! The converter's defaults (mmdconv model): a default import passes exactly these (output identical to a plain `mmdconv model` run).
const float kDefaultScale = 0.08f;

struct SModelOptions
{
	float   scale = kDefaultScale;   //!< metres per MMD unit (mmdconv --scale)
	bool    flipV = false;           //!< mmdconv --flip-v
	QString forcedName;          //!< the asset name (mmdconv --name; re-import: the recorded name even if the PMX file was renamed); empty = the converter's
	bool    folderIsModelFolder = false; //!< re-import: the folder given is the model's own folder
	bool    previewDrape = false;    //!< after the import, place the model and open the drape preview (not recorded)
	QString kind;                //!< "character", "prop" or "stage" (recorded); empty = what `mmdconv info` suggests (a re-import: the
	                             //!< recorded kind). A stage converts to one static mesh (.cgf, mmdconv --kind stage); a prop like a character.
};

//! `mmdconv info` of a PMX: what the "Import MMD Model" dialog shows.
struct SModelInfo
{
	bool    ok = false;
	QString error;
	QString pmx;                 //!< absolute, forward slashes
	QString assetName;           //!< the name the converter derives
	QString displayName;         //!< the PMX's own model name (Japanese / English)
	int     vertices = 0, materials = 0, bones = 0, rigidBodies = 0;
	bool    hasBox = false;
	float   boxMin[3] = { 0, 0, 0 }, boxMax[3] = { 0, 0, 0 };   //!< rest pose, PMX units
	QString kind;                //!< the converter's suggestion at the default scale (character / prop / stage; "" = older converter)
	QString kindReason;
	int     humanoidBones = 0;   //!< standard MMD humanoid bones found (4 or more: a character)
};
//! the kind for an import at `scale` - a character when the converter saw a humanoid skeleton, else a stage from 4 m wide
//! (MmdCore/ModelKind.h, the same rule as `mmdconv info` at its default scale), else a prop.
QString SuggestKind(const SModelInfo& info, float scale);
SModelInfo InspectModel(const QString& pmxAbs);

//! The model folder an import of `name` into `chosenFolder` writes (the folder itself when its last part is the name, else
//! <chosen>/<name>; empty chosen = objects/mmd_import).
string ModelFolderFor(const string& chosenFolder, const QString& name, bool folderIsModelFolder = false);

//! Options of an earlier import a new import into `chosenFolder` would replace (re-import by drop): the record of the model in
//! that folder (the folder is a model folder) or of <chosen>/<assetName>. False when there is none.
bool PreviousImportFor(const string& chosenFolder, const QString& assetName, SModelOptions& out, string* pRecord = nullptr);

struct SModelPlan
{
	bool        ok = false;
	QString     error;           //!< why it failed (one line)
	QString     pmx;             //!< absolute, forward slashes
	QString     name;
	string      gameFolder;      //!< objects/.../<name>
	QString     scratch;         //!< absolute scratch folder
	QStringList files;           //!< relative to scratch, every file the converter wrote (and the copied-in user files)
	SModelOptions options;
	SConvertRun run;
};

struct SMotionPlan
{
	bool        ok = false;
	QString     error;
	QString     vmd;
	QString     name;            //!< animation name
	bool        loop = false;
	bool        camera = false;  //!< a camera VMD: anim/<name>.mmdcam (mmdconv camera) instead of a .caf
	bool        light = false;   //!< a light-only VMD: anim/<name>.mmdlight (mmdconv light) instead of a .caf
	bool        alsoLight = false; //!< a camera / dance VMD with light keys: anim/<name>.mmdlight is baked too
	string      record;          //!< game path of the target model's .mmdmodel
	string      modelFolder;     //!< its folder
	QString     modelName;
	QString     scratch;         //!< scratch model folder (holds the sidecar copy and anim/)
	QStringList files;           //!< relative to scratch
	SConvertRun run;
};

//! The converter, first that exists: cvar mmd_Mmdconv (CryMMD, when set), env MMDCONV, mmdconv.exe next to Sandbox.exe,
//! <engine root>/../mmd-build/Release/mmdconv.exe (as the runtime rebuild). Empty: `tried` lists the places looked at.
QString FindConverter(QStringList* tried = nullptr);

//! Runs mmdconv with `args` and waits (any thread; the MMD Tool pane runs it on the IO queue for the converter defaults).
SConvertRun Convert(const QStringList& args);
//! %USER%/mmd_tool/<name>, absolute (the project's user folder, never inside the assets): the MMD Tool pane's scratch.
QString ToolScratch(const QString& name);
//! Absolute path of a game path in the project's asset folder (forward slashes).
QString GameToAbsolute(const string& gamePath);
//! The asset importer for `file` (.pmx / .vmd) on the editor's IO queue, as a drop on the Asset Browser does: folder = the
//! game folder for a model (empty: objects/mmd_import), record = the target model's .mmdmodel for a dance (empty: the
//! dialog asks). `done(assets)` runs on the main thread afterwards (0 = failed or cancelled).
void ImportFileAsync(const QString& file, const string& folder, const string& record, std::function<void(int)> done);

//! Steps 1-3 of a model import (any thread; no change in the project). `pInfo`: step 1 already done (the dialog ran it).
SModelPlan PrepareModel(const QString& pmxAbs, const string& chosenFolder, const SModelOptions& options, const SModelInfo* pInfo = nullptr);
//! Step 4. Returns the assets written (the drop handler / caller merges them). `warnings` collects what the user should
//! see after a successful import (motions that could not be re-baked, stale files left in place, converter warnings);
//! `pNotes` (optional) what went fine but is worth a line in the success message (files of the previous import removed).
//! Files of the previous import that this one did not write are removed by the rule of MmdCore/ImportRules.h:
//! only when the previous record has a manifest ("files"), only files it lists, never protected ones.
std::vector<CAsset*> InstallModel(const SModelPlan& plan, QStringList& warnings, QStringList* pNotes = nullptr);

//! A motion import onto the model whose import record is `recordGamePath` (any thread; no change in the project). `camera`: the
//! VMD is a camera motion (CheckVmd) - baked to anim/<name>.mmdcam for the model's scale, listed under "cameras" in the record.
//! `light`: the VMD is a light-only motion - anim/<name>.mmdlight, listed under "lights". A camera / dance VMD that also has
//! light keys gets anim/<name>.mmdlight too (alsoLight).
SMotionPlan PrepareMotion(const QString& vmdAbs, const string& recordGamePath, const QString& name, bool loop, bool camera = false, bool light = false);
std::vector<CAsset*> InstallMotion(const SMotionPlan& plan, QStringList& warnings);

//! Re-import a model from the PMX its record names (and re-bake its recorded motions). Any thread.
std::vector<CAsset*> ReimportModel(const string& recordGamePath, QString& error, QStringList& warnings);

//! Bakes every motion and camera motion the record lists again from its source VMD against the model as it is now (re-import;
//! a simulator switch in the MMD Tool pane). Any thread; problems go into `warnings`.
std::vector<CAsset*> RebakeMotions(const string& recordGamePath, QStringList& warnings);

//! Look at a VMD before asking anything (mmd::ClassifyVmd, MmdCore/ImportRules.h - the converter's own section checks):
//! "" when it carries bone or morph keys, else the reason it cannot be imported onto a model (camera / light file, empty, not a
//! VMD, truncated). With `isCamera`: a camera-only VMD is accepted ("" and *isCamera = true). `pSummary`: what was
//! found, for the dialog ("2 541 bone keys, 310 morph keys" / "70 camera keys").
//! `isLight`: a light-only VMD is accepted ("" and *isLight = true). `pLights`: the number of light keys (any kind of VMD).
QString CheckVmd(const QString& vmdAbs, bool* isCamera = nullptr, QString* pSummary = nullptr, bool* isLight = nullptr, int* pLights = nullptr);

//! True for a VPD pose file (by extension). A pose is imported like a dance (CheckVmd / PrepareMotion take it).
bool IsPoseFile(const QString& file);

//! ASCII [A-Za-z0-9_] animation name from a file stem (the converter's rule); "motion" when nothing is left.
QString SanitizeName(const QString& stem);

struct SModelEntry
{
	string  record;      //!< game path of the .mmdmodel
	QString name;
	string  folder;
	QString importedAt;  //!< ISO time of the last import
};
//! Asset type name / extension of a camera motion (MmdAssetType.h).
extern const char* const kCameraType;
extern const char* const kCameraExt;
//! Asset type name / extension of a light motion (MmdAssetType.h).
extern const char* const kLightType;
extern const char* const kLightExt;

//! Asset type name / extension of a music (MmdAssetType.h): the descriptor <model>/audio/<name>.mmdmusic next to the
//! copied audio file.
extern const char* const kMusicType;
extern const char* const kMusicExt;
//! Audio file extensions the music importer takes (Windows' Media Foundation decides at import whether it can decode the file).
const std::vector<string>& MusicExtensions();
//! True for an audio file the music importer takes (by extension).
bool IsMusicFile(const QString& file);

struct SMusicPlan
{
	bool        ok = false;
	QString     error;
	QString     audio;           //!< the user's file, absolute
	QString     name;            //!< asset name
	float       offsetFrames = 0.0f;
	string      record;          //!< the model's .mmdmodel
	string      modelFolder;
	QString     modelName;
	QString     format;          //!< what Windows decoded (MP3, PCM, ...)
	int         sampleRate = 0, channels = 0;
	float       seconds = 0.0f;
};
//! Checks that Windows can decode the file (the engine plugin's decoder) and plans <model>/audio/<name>.* (any thread).
SMusicPlan PrepareMusic(const QString& audioAbs, const string& recordGamePath, const QString& name, float offsetFrames);
//! Copies the audio file in, writes the descriptor and its sidecar (type MmdMusic, files descriptor + audio), lists it in the
//! record ("musics"). Returns the asset.
std::vector<CAsset*> InstallMusic(const SMusicPlan& plan, QStringList& warnings);

//! Every MMD Model asset the asset manager knows, newest import first. Main thread.
std::vector<SModelEntry> ListModels();

//! Fields of an import record (game path); false when it cannot be read.
struct SRecord
{
	QString source, name, cdf, folder, importedAt;
	float   scale = 0.08f;
	bool    flipV = false;
	QString kind;                //!< "character", "prop" or "stage"; "" for records written by an older version
};
bool ReadRecord(const string& recordGamePath, SRecord& out);

//! The .cdf of an import record ("" when unreadable).
string CdfOfRecord(const string& recordGamePath);

//! One visible failure: a notification (`title`) + an error in the log. Any thread.
void ReportFailure(const QString& file, const QString& message, const char* title = "MMD import failed");
//! A visible warning after a successful import. Any thread.
void ReportWarnings(const QString& file, const QStringList& warnings);
//! Logs and notifies success. Any thread.
void ReportSuccess(const QString& what);

//! "Preview drape after import": places the imported model in front of the viewport camera (as a drop does), opens the MMD Tool
//! and starts the drape preview once the model runs. A model without a cloth part, or no open level: a log line, nothing else.
void PreviewDrapeAfterImport(const string& recordGame);

//! Asks the engine plugin to reload every MMD Model showing this .cdf (main thread, posted).
void ReloadModelEntities(const string& cdf);

void RegisterCommands();
void UnregisterCommands();

} // namespace MmdImport
