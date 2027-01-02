#include "StdAfx.h"
#include "MmdImport.h"
#include <IEditor.h>
#include <functional>
#include <QTimer>
#include <Cry3DEngine/I3DEngine.h>
#include <Objects/EntityObject.h>
#include <IUndoManager.h>
#include <IObjectManager.h>
#include "MmdToolPane.h"

#include <ICryMMDPlugin.h>
#include <MmdCore/Vpd.h>           // header only: VPD pose parsing
#include <MmdCore/ImportRules.h>   // header only (Code/CryPlugins/CryMMD/Core): VMD classification, stale-file rule

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetImportContext.h>
#include <AssetSystem/AssetManager.h>
#include <AssetSystem/AssetType.h>
#include <AssetSystem/EditableAsset.h>
#include <AssetSystem/Loader/AssetLoaderHelpers.h>
#include <Notifications/NotificationCenter.h>
#include <PathUtils.h>
#include <QtUtil.h>
#include <ThreadingUtils.h>

#include <CryEntitySystem/IEntitySystem.h>
#include <CrySystem/ConsoleRegistration.h>
#include <CrySystem/ICryPluginManager.h>
#include <CrySystem/IProjectManager.h>
#include <CrySystem/File/ICryPak.h>
#include <CryString/CryPath.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThread>
#include <QSaveFile>

#include <algorithm>

namespace MmdImport
{

const char* const kModelType = "MmdModel";
const char* const kModelExt = "mmdmodel";
const char* const kCameraType = "MmdCamera";
const char* const kCameraExt = "mmdcam";
const char* const kLightType = "MmdLight";
const char* const kLightExt = "mmdlight";
const char* const kMusicType = "MmdMusic";
const char* const kMusicExt = "mmdmusic";

namespace
{

const int kTimeoutMs = 10 * 60 * 1000;   // a typical conversion takes seconds; a hang must not hold the queue forever

QString Unix(const QString& p)
{
	QString s = QDir::fromNativeSeparators(p);
	while (s.endsWith('/') && s.size() > 3)
		s.chop(1);
	return s;
}

string GameNormalize(const string& path)
{
	string s = PathUtil::ToUnixPath(path);
	while (!s.empty() && s[0] == '/')
		s.erase(0, 1);
	while (!s.empty() && s[s.size() - 1] == '/')
		s.erase(s.size() - 1, 1);
	return s;
}

QString AssetsAbs()
{
	return Unix(QtUtil::ToQString(PathUtil::GetGameProjectAssetsPath()));
}

QString GameToAbs(const string& game)
{
	return AssetsAbs() + "/" + QtUtil::ToQString(GameNormalize(game));
}

string Leaf(const string& game)
{
	const string s = GameNormalize(game);
	const size_t p = s.rfind('/');
	return p == string::npos ? s : s.substr(p + 1);
}

string ParentOf(const string& game)
{
	const string s = GameNormalize(game);
	const size_t p = s.rfind('/');
	return p == string::npos ? string() : s.substr(0, p);
}

//! %USER%/mmd_import, absolute: the scratch lives in the project's user folder (the project's drive), not on %TEMP%.
//! CryPak resolves the alias only with a path after it ("%USER%" alone comes back unresolved).
QString ScratchRoot()
{
	CryPathString abs;
	gEnv->pCryPak->AdjustFileName("%USER%/mmd_import/x", abs, ICryPak::FLAGS_FOR_WRITING | ICryPak::FLAGS_NO_LOWCASE);
	QString s = Unix(QString::fromUtf8(abs.c_str()));
	s.chop(2);   // "/x"
	if (!QDir::isAbsolutePath(s) && gEnv->pSystem->GetIProjectManager())
		s = Unix(QString::fromUtf8(gEnv->pSystem->GetIProjectManager()->GetCurrentProjectDirectoryAbsolute()) + "/" + s);
	if (s.contains('%') || s.startsWith(AssetsAbs() + "/", Qt::CaseInsensitive))
	{
		// never inside the asset folder (the Asset Browser would list the scratch): the project folder's user/ instead
		s = Unix(QString::fromUtf8(gEnv->pSystem->GetIProjectManager()->GetCurrentProjectDirectoryAbsolute())) + "/user/mmd_import";
	}
	return s;
}

void Log(const char* fmt, const QString& a)
{
	CryLogAlways(fmt, a.toUtf8().constData());
}

//! True when both paths name the same file (hard links of one file: the converter links unchanged textures).
bool SameFileObject(const QString& a, const QString& b)
{
	auto info = [](const QString& p, BY_HANDLE_FILE_INFORMATION& i) {
		HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(p).utf16()), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE)
			return false;
		const bool ok = GetFileInformationByHandle(h, &i) != 0;
		CloseHandle(h);
		return ok;
	};
	BY_HANDLE_FILE_INFORMATION ia, ib;
	return info(a, ia) && info(b, ib) && ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh &&
	       ia.nFileIndexLow == ib.nFileIndexLow;
}

bool SameFile(const QString& a, const QString& b)
{
	if (SameFileObject(a, b))
		return true;
	QFile fa(a), fb(b);
	if (fa.size() != fb.size() || !fa.open(QIODevice::ReadOnly) || !fb.open(QIODevice::ReadOnly))
		return false;
	while (!fa.atEnd())
		if (fa.read(1 << 20) != fb.read(1 << 20))
			return false;
	return true;
}

//! Copies src over dst (folders created); false + reason on failure. `changed` false when dst was already identical.
bool CopyOver(const QString& src, const QString& dst, bool& changed, QString& error)
{
	changed = false;
	if (QFileInfo::exists(dst))
	{
		if (SameFile(src, dst))
			return true;
		QFile::setPermissions(dst, QFile::permissions(dst) | QFileDevice::WriteOwner);
		if (!QFile::remove(dst))
		{
			error = QString("cannot replace %1 (read-only or in use)").arg(dst);
			return false;
		}
	}
	QDir().mkpath(QFileInfo(dst).absolutePath());
	// moved, not copied - the source is a file of our scratch folder (removed after the install), and a fresh import's
	// textures are hundreds of MB; a copy only when the move fails (another volume)
	if (!QFile::rename(src, dst) && !QFile::copy(src, dst))
	{
		error = QString("cannot copy %1 to %2").arg(src, dst);
		return false;
	}
	changed = true;
	return true;
}

//! the converter's shared texture cache (cvar mmd_TextureCache; "%USER%/..." resolved like the scratch), empty = off.
QString TextureCacheAbs()
{
	ICVar* pVar = gEnv->pConsole->GetCVar("mmd_TextureCache");
	QString v = pVar ? QString::fromUtf8(pVar->GetString() ? pVar->GetString() : "").trimmed() : QString("%USER%/mmd_texcache");
	while (v.endsWith('/') || v.endsWith('\\'))
		v.chop(1);
	if (v.isEmpty() || v == "0")
		return QString();
	if (v.startsWith('%'))
	{
		CryPathString abs;
		gEnv->pCryPak->AdjustFileName(QtUtil::ToString(v + "/x").c_str(), abs, ICryPak::FLAGS_FOR_WRITING | ICryPak::FLAGS_NO_LOWCASE);
		v = Unix(QString::fromUtf8(abs.c_str()));
		v.chop(2);   // "/x"
		if (!QDir::isAbsolutePath(v) && gEnv->pSystem->GetIProjectManager())
			v = Unix(QString::fromUtf8(gEnv->pSystem->GetIProjectManager()->GetCurrentProjectDirectoryAbsolute()) + "/" + v);
	}
	return v;
}

//! Removes an earlier scratch folder of ours (only below %USER%/mmd_import).
void ClearScratch(const QString& dir)
{
	const QString root = ScratchRoot() + "/";
	if (!Unix(dir).startsWith(root, Qt::CaseInsensitive) || Unix(dir).size() <= root.size())
		return;
	QDir(dir).removeRecursively();
}

QStringList ListFiles(const QString& root)
{
	QStringList out;
	QDirIterator it(root, QDir::Files, QDirIterator::Subdirectories);
	while (it.hasNext())
		out << QDir(root).relativeFilePath(it.next());
	out.sort();
	return out;
}

//! Sidecars first (the editor's metadata generator must never see a data file without its .cryasset).
void SidecarsFirst(QStringList& files)
{
	std::stable_sort(files.begin(), files.end(), [](const QString& a, const QString& b) {
		return a.endsWith(".cryasset", Qt::CaseInsensitive) && !b.endsWith(".cryasset", Qt::CaseInsensitive);
	});
}

//! Runs mmdconv with the arguments; NDJSON lines on stdout are parsed into diagnostics (progress lines update the
//! notification through `onProgress`), anything else is kept in stdOut.
SConvertRun RunConverter(const QStringList& args, const std::function<void(const QString&, int, int)>& onProgress)
{
	SConvertRun r;
	QStringList tried;
	const QString exe = FindConverter(&tried);
	if (exe.isEmpty())
	{
		r.processError = "mmdconv.exe not found (looked at: " + tried.join("; ") + "). Build it (Code/CryPlugins/CryMMD/README.md, Build) "
		                 "or set the cvar mmd_Mmdconv / the environment variable MMDCONV.";
		return r;
	}
	CryLogAlways("[EditorMMD] %s %s", exe.toUtf8().constData(), args.join(' ').toUtf8().constData());
	QProcess p;
	p.setProcessChannelMode(QProcess::SeparateChannels);
	p.start(exe, args);
	if (!p.waitForStarted(30000))
	{
		r.processError = "cannot start " + exe + ": " + p.errorString();
		return r;
	}
	r.started = true;
	// the converter is a window-less child: Windows' power throttling (EcoQoS) may run it on the efficiency cores at low clock,
	// which made the BC7 encoding of a large model ~3x slower inside Sandbox (437 s vs 130 s; 414 s when throttling is
	// forced on a console run). Opt this child out (documented: ControlMask EXECUTION_SPEED, StateMask 0 = never throttled).
	// (looked up at run time: the engine builds for _WIN32_WINNT 0x0601, where the SDK hides the Windows 8 declaration)
	typedef BOOL (WINAPI * TSetProcessInformation)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
	static const auto pSetProcessInformation = reinterpret_cast<TSetProcessInformation>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation"));
	if (HANDLE h = pSetProcessInformation ? OpenProcess(PROCESS_SET_INFORMATION, FALSE, DWORD(p.processId())) : nullptr)
	{
		PROCESS_POWER_THROTTLING_STATE state = {};
		state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
		state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
		state.StateMask = 0;
		if (!pSetProcessInformation(h, ProcessPowerThrottling, &state, sizeof(state)))
			CryLogAlways("[EditorMMD] could not opt mmdconv out of power throttling (error %lu)", GetLastError());
		CloseHandle(h);
	}
	QByteArray pending;
	QElapsedTimer timer;
	timer.start();
	auto drain = [&]() {
		pending += p.readAllStandardOutput();
		int nl;
		while ((nl = pending.indexOf('\n')) >= 0)
		{
			const QByteArray line = pending.left(nl).trimmed();
			pending.remove(0, nl + 1);
			const QJsonDocument doc = QJsonDocument::fromJson(line);
			if (!line.startsWith('{') || !doc.isObject() || !doc.object().contains("t"))
			{
				r.stdOut += line + "\n";
				continue;
			}
			const QJsonObject o = doc.object();
			const QString     t = o.value("t").toString();
			if (t == "progress")
			{
				if (onProgress)
					onProgress(o.value("stage").toString(), o.value("done").toInt(), o.value("of").toInt());
			}
			else if (t == "diag")
			{
				SDiag d{ o.value("level").toString(), o.value("code").toString(), o.value("msg").toString() };
				if (o.contains("where"))
					d.msg += " [" + o.value("where").toString() + "]";
				if (d.level != "info")
					CryLogAlways("[EditorMMD]   %s %s: %s", d.level.toUtf8().constData(), d.code.toUtf8().constData(), d.msg.toUtf8().constData());
				r.diags.push_back(d);
			}
			else if (t == "result")
				r.resultOk = o.value("ok").toBool();
		}
	};
	while (!p.waitForFinished(200))
	{
		drain();
		if (p.state() == QProcess::NotRunning)
			break;
		if (timer.elapsed() > kTimeoutMs)
		{
			p.kill();   // our own child only
			p.waitForFinished(5000);
			r.timedOut = true;
			r.processError = QString("mmdconv did not finish within %1 minutes and was stopped").arg(kTimeoutMs / 60000);
			return r;
		}
	}
	drain();
	if (!pending.trimmed().isEmpty())
		r.stdOut += pending;
	r.stdErr = QString::fromUtf8(p.readAllStandardError()).trimmed();
	if (p.exitStatus() == QProcess::CrashExit)
	{
		r.processError = "mmdconv crashed";
		return r;
	}
	r.exitCode = p.exitCode();
	return r;
}

std::shared_ptr<CProgressNotification> MakeProgress(const QString& title, const QString& message)
{
	return ThreadingUtils::PostOnMainThread([title, message]() {
		return std::make_shared<CProgressNotification>(title, message, true);
	}).get();
}

void SetProgress(const std::shared_ptr<CProgressNotification>& p, float value, const QString& message)
{
	ThreadingUtils::PostOnMainThread([p, value, message]() {
		if (!message.isEmpty())
			p->SetMessage(message);
		p->SetProgress(value);
	});
}

//! Done: the notification must be destroyed on the main thread.
void EndProgress(std::shared_ptr<CProgressNotification>& p)
{
	if (!p)
		return;
	std::shared_ptr<CProgressNotification> keep;
	keep.swap(p);
	ThreadingUtils::PostOnMainThread([keep]() mutable {
		keep->SetProgress(1.0f);
		keep.reset();
	});
}

CAsset* LoadSidecar(const string& gamePath)
{
	return AssetLoader::CAssetFactory::LoadAssetFromXmlFile(gamePath.c_str());
}

QJsonObject ReadRecordJson(const string& recordGamePath, bool& ok)
{
	QFile f(GameToAbs(recordGamePath));
	ok = false;
	if (!f.open(QIODevice::ReadOnly))
		return QJsonObject();
	const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
	ok = d.isObject() && d.object().value("schema").toString() == "mmd-model-import";
	return d.object();
}

bool WriteJson(const QString& abs, const QJsonObject& o)
{
	// a re-import rewrites the record once per re-baked motion / camera in quick succession; the replace at commit() failed
	// now and then while another reader (the editor's file monitor) still had the previous file open - one motion's entry kept the
	// old date. A few short retries.
	const QByteArray data = QJsonDocument(o).toJson(QJsonDocument::Indented);
	for (int attempt = 0; attempt < 10; ++attempt)
	{
		if (attempt > 0)
			QThread::msleep(50);
		QSaveFile f(abs);
		if (!f.open(QIODevice::WriteOnly))
			continue;
		f.write(data);
		if (f.commit())
			return true;
	}
	return false;
}

//! The .cryasset of the import record (type MmdModel). Keeps the GUID of an earlier import.
CAsset* WriteRecordSidecar(const string& recordGamePath, const string& cdfGamePath)
{
	const string metadata = recordGamePath + ".cryasset";
	CAsset*      pAsset = QFileInfo::exists(GameToAbs(metadata)) ? LoadSidecar(metadata) : nullptr;
	if (!pAsset)
	{
		if (!CAssetManager::GetInstance()->FindAssetType(kModelType))
			return nullptr;
		pAsset = new CAsset(kModelType, CryGUID::Create(), PathUtil::GetFileName(recordGamePath).c_str());
	}
	// CAsset::WriteToFile goes through CryPak, which lower-cases a new file's name (mymodel.mmdmodel.cryasset for MyModel); an
	// existing file keeps its case when it is overwritten, so the file is created with the right case first
	{
		QFile f(GameToAbs(metadata));
		if (!f.exists() && f.open(QIODevice::WriteOnly))
			f.close();
	}
	CAssetImportContext ctx;
	CEditableAsset      editable = ctx.CreateEditableAsset(*pAsset);
	editable.SetMetadataFile(metadata.c_str());
	editable.SetFiles({ recordGamePath });
	editable.SetDependencies({ SAssetDependencyInfo(cdfGamePath, 1) });
	if (!editable.WriteToFile())
	{
		delete pAsset;
		return nullptr;
	}
	return pAsset;
}

CryMMD::ICryMMDPlugin* EnginePlugin()
{
	return gEnv && gEnv->pSystem && gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Results

int SConvertRun::Errors() const
{
	return int(std::count_if(diags.begin(), diags.end(), [](const SDiag& d) { return d.level == "error"; }));
}

int SConvertRun::Warnings() const
{
	return int(std::count_if(diags.begin(), diags.end(), [](const SDiag& d) { return d.level == "warning"; }));
}

QString SConvertRun::FirstError() const
{
	if (!processError.isEmpty())
		return processError;
	for (const SDiag& d : diags)
		if (d.level == "error")
			return d.code + ": " + d.msg;
	if (!stdErr.isEmpty())
		return stdErr.section('\n', 0, 0);
	return QString("mmdconv exited with code %1").arg(exitCode);
}

// ---------------------------------------------------------------------------------------------------------------------
// Converter lookup

QString FindConverter(QStringList* tried)
{
	QStringList candidates;
	if (ICVar* pVar = gEnv->pConsole->GetCVar("mmd_Mmdconv"))
		if (pVar->GetString() && pVar->GetString()[0])
			candidates << QString::fromUtf8(pVar->GetString());
	const QString env = QProcessEnvironment::systemEnvironment().value("MMDCONV");
	if (!env.isEmpty())
		candidates << env;
	const QString exeDir = Unix(QCoreApplication::applicationDirPath());
	candidates << exeDir + "/mmdconv.exe";
	QDir up(exeDir);   // bin/win_x64 -> engine root -> its parent (the README's out-of-tree build)
	up.cdUp();
	up.cdUp();
	up.cdUp();
	candidates << Unix(up.absolutePath()) + "/mmd-build/Release/mmdconv.exe";
	for (const QString& c : candidates)
	{
		if (tried)
			*tried << c;
		if (QFileInfo(c).isFile())
			return Unix(c);
	}
	return QString();
}

// ---------------------------------------------------------------------------------------------------------------------
// Model

SConvertRun Convert(const QStringList& args)
{
	return RunConverter(args, nullptr);
}

QString ToolScratch(const QString& name)
{
	const QString root = ScratchRoot();   // .../mmd_import
	return root.left(root.lastIndexOf('/')) + "/mmd_tool/" + name;
}

QString GameToAbsolute(const string& gamePath)
{
	return GameToAbs(gamePath);
}

SModelInfo InspectModel(const QString& pmxAbsIn)
{
	SModelInfo info;
	info.pmx = Unix(pmxAbsIn);
	if (!QFileInfo(info.pmx).isFile())
	{
		info.error = "file not found: " + info.pmx;
		return info;
	}
	const SConvertRun run = RunConverter({ "info", info.pmx }, nullptr);
	if (!run.processError.isEmpty() || run.exitCode != 0)
	{
		info.error = run.processError.isEmpty() ? "not a readable PMX / PMD model: " + run.FirstError() : run.processError;
		return info;
	}
	const QJsonObject o = QJsonDocument::fromJson(run.stdOut).object();
	info.assetName = o.value("assetName").toString();
	if (info.assetName.isEmpty())
	{
		info.error = "mmdconv info gave no asset name (converter older than this plugin? rebuild it)";
		return info;
	}
	const QString jp = o.value("name").toString(), en = o.value("nameEn").toString();
	info.displayName = jp.isEmpty() ? en : (en.isEmpty() || en == "New MMD Model" ? jp : jp + " / " + en);
	info.vertices = o.value("vertices").toInt();
	info.materials = o.value("materials").toInt();
	info.bones = o.value("bones").toInt();
	info.rigidBodies = o.value("rigidBodies").toInt();
	const QJsonArray lo = o.value("bboxMin").toArray(), hi = o.value("bboxMax").toArray();
	info.hasBox = lo.size() == 3 && hi.size() == 3;   // an older converter has no box: the dialog shows no height
	for (int a = 0; a < 3 && info.hasBox; ++a)
	{
		info.boxMin[a] = float(lo[a].toDouble());
		info.boxMax[a] = float(hi[a].toDouble());
	}
	info.kind = o.value("kind").toString();
	info.kindReason = o.value("kindReason").toString();
	info.humanoidBones = o.value("humanoidBones").toInt();
	info.ok = true;
	return info;
}

QString SuggestKind(const SModelInfo& info, float scale)
{
	if (info.kind.isEmpty() || info.humanoidBones >= 4 || info.kind == "character")
		return "character";
	float widest = 0.0f;
	for (int a = 0; a < 3 && info.hasBox; ++a)
		widest = std::max(widest, (info.boxMax[a] - info.boxMin[a]) * scale);
	return widest >= 4.0f ? "stage" : "prop";
}

string ModelFolderFor(const string& chosenFolder, const QString& nameIn, bool folderIsModelFolder)
{
	// <chosen>/<name>, or the chosen folder itself when it is the model's folder already; a drop on the asset root goes to
	// objects/mmd_import
	const string chosen = GameNormalize(chosenFolder);
	const string name = QtUtil::ToString(nameIn);
	if (folderIsModelFolder || (!chosen.empty() && !stricmp(Leaf(chosen).c_str(), name.c_str())))
		return chosen;
	return (chosen.empty() ? string("objects/mmd_import") : chosen) + "/" + name;
}

bool PreviousImportFor(const string& chosenFolder, const QString& assetName, SModelOptions& out, string* pRecord)
{
	const string chosen = GameNormalize(chosenFolder);
	std::vector<string> candidates;
	// the drop folder is a model folder (holds an import record): its model, whatever the PMX is called
	if (!chosen.empty())
		for (const QString& f : QDir(GameToAbs(chosen)).entryList({ QString("*.") + kModelExt }, QDir::Files, QDir::Name))
			candidates.push_back(chosen + "/" + QtUtil::ToString(f));
	// else the model of this name below the drop folder
	const string folder = ModelFolderFor(chosen, assetName);
	candidates.push_back(folder + "/" + QtUtil::ToString(assetName) + "." + kModelExt);
	for (const string& rec : candidates)
	{
		SRecord r;
		if (!QFileInfo::exists(GameToAbs(rec)) || !ReadRecord(rec, r))
			continue;
		out.scale = r.scale;
		out.flipV = r.flipV;
		out.forcedName = r.name;
		out.kind = r.kind;
		if (pRecord)
			*pRecord = rec;
		return true;
	}
	return false;
}

SModelPlan PrepareModel(const QString& pmxAbsIn, const string& chosenFolderIn, const SModelOptions& options, const SModelInfo* pInfo)
{
	SModelPlan plan;
	plan.options = options;
	plan.pmx = Unix(pmxAbsIn);
	if (!QFileInfo(plan.pmx).isFile())
	{
		plan.error = "file not found: " + plan.pmx;
		return plan;
	}
	auto progress = MakeProgress("MMD import", QFileInfo(plan.pmx).fileName() + ": reading the model");

	// 1. the name (and that the file is a PMX at all); done already when the options dialog ran
	const SModelInfo info = pInfo ? *pInfo : InspectModel(plan.pmx);
	if (!info.ok)
	{
		plan.error = info.error;
		EndProgress(progress);
		return plan;
	}
	plan.name = !options.forcedName.isEmpty() ? options.forcedName : info.assetName;
	if (plan.options.kind.isEmpty())
		plan.options.kind = SuggestKind(info, options.scale);
	const bool stage = plan.options.kind == "stage";

	// 2. folders
	plan.gameFolder = ModelFolderFor(chosenFolderIn, plan.name, options.folderIsModelFolder);
	const QString targetAbs = GameToAbs(plan.gameFolder);
	const QString record = targetAbs + "/" + plan.name + "." + kModelExt;
	if (QFileInfo::exists(targetAbs + "/" + plan.name + ".cdf") && !QFileInfo::exists(record))
	{
		plan.error = QString("%1 already holds a model %2 that was not imported in Sandbox (no %2.%3) - it is left alone; "
		                     "drop the PMX on another folder").arg(QtUtil::ToQString(plan.gameFolder), plan.name, kModelExt);
		EndProgress(progress);
		return plan;
	}
	plan.scratch = ScratchRoot() + "/" + plan.name;
	ClearScratch(plan.scratch);
	QDir().mkpath(plan.scratch);
	// a baked drape (<name>.drape.json) is a user file like the parameter file: the conversion applies it, the re-import keeps it
	// <name>.mmdlook.json (the MMD Material tool's tuning): the converter applies it to the new .mtl
	for (const char* ext : { "physics.json", "chrparams", "drape.json", "mmdlook.json" })
	{
		const QString src = targetAbs + "/" + plan.name + "." + ext;
		if (QFileInfo::exists(src))
		{
			QFile::copy(src, plan.scratch + "/" + plan.name + "." + ext);
			Log("[EditorMMD] keeping %s (copied into the conversion)", src);
		}
	}

	// 3. the conversion
	SetProgress(progress, 0.05f, QFileInfo(plan.pmx).fileName() + ": converting");
	QStringList args = { "model", plan.pmx, "--out", plan.scratch, "--name", plan.name, "--asset-dir", QtUtil::ToQString(plan.gameFolder),
		                   "--scale", QString::number(options.scale, 'g', 9), "--ndjson" };
	if (options.flipV)
		args << "--flip-v";
	// a stage is one static mesh (.cgf); a prop converts like a character (it is an MMD Model the editor attaches to a bone)
	if (stage)
		args << "--kind" << "stage";
	// texture format: the cvar, else the converter's default (BC7); not part of the import record
	if (ICVar* pFormat = gEnv->pConsole->GetCVar("mmd_TextureFormat"))
	{
		const QString format = QString::fromUtf8(pFormat->GetString() ? pFormat->GetString() : "").trimmed().toLower();
		if (format == "bc7" || format == "bgra8")
		{
			args << "--textures" << format;
			Log("[EditorMMD] textures written as %s (mmd_TextureFormat)", format);
		}
		else if (!format.isEmpty())
			Log("[EditorMMD] mmd_TextureFormat '%s' is neither bc7 nor bgra8 - the converter default (bc7) is used", format);
	}
	// material shader: mmdflat = MmdFlat materials with the PMX edge as outline parameters.
	// with the cvar empty, a re-import keeps the shader of the deployed .mtl (as a Rebuild does) - a model switched
	// to MmdFlat in the MMD Tool pane stays MmdFlat; an explicit illum / mmdflat still wins
	{
		ICVar* pShader = gEnv->pConsole->GetCVar("mmd_MaterialShader");
		const QString shader = pShader ? QString::fromUtf8(pShader->GetString() ? pShader->GetString() : "").trimmed().toLower() : QString();
		if (stage)
			Log("[EditorMMD] stage: %s materials (level geometry: lit, shadowed and shadow-casting through the sun cascades)", QString("Illum"));
		else if (shader == "mmdflat" || shader == "mmdshade")
		{
			args << "--shader" << shader;
			Log("[EditorMMD] materials written with the %s shader (mmd_MaterialShader)", QString(shader == "mmdshade" ? "MmdShade" : "MmdFlat"));
		}
		else if (shader.isEmpty())
		{
			QFile mtl(targetAbs + "/" + plan.name + ".mtl");
			const QString text = mtl.open(QIODevice::ReadOnly) ? QString::fromUtf8(mtl.readAll()) : QString();
			if (text.contains("Shader=\"MmdShade\"", Qt::CaseInsensitive))
			{
				args << "--shader" << "mmdshade";
				Log("[EditorMMD] re-import: materials kept on the %s shader of the deployed .mtl", QString("MmdShade"));
			}
			else if (text.contains("Shader=\"MmdFlat\"", Qt::CaseInsensitive))
			{
				args << "--shader" << "mmdflat";
				Log("[EditorMMD] re-import: materials kept on the %s shader of the deployed .mtl", QString("MmdFlat"));
			}
		}
		else if (shader != "illum")
			Log("[EditorMMD] mmd_MaterialShader '%s' is not illum, mmdflat or mmdshade - Illum is used", shader);
	}
	// re-import: the folder holds an earlier conversion with its texture record - a texture whose source bytes and
	// settings match that record is copied from the folder instead of encoded again; a first import has no record and encodes all
	// texture streaming (mmd_TextureStreaming, default 1 = the converter's default)
	if (ICVar* pStream = gEnv->pConsole->GetCVar("mmd_TextureStreaming"))
		if (pStream->GetIVal() == 0)
			args << "--texture-streaming" << "off";
	// the shared texture cache (mmd_TextureCache): a texture encoded once for any folder is linked from there
	{
		const QString cache = TextureCacheAbs();
		if (!cache.isEmpty())
			args << "--texture-cache" << cache;
	}
	const bool reuse = QFileInfo::exists(targetAbs + "/textures/" + plan.name + ".textures.json");
	if (reuse)
	{
		args << "--reuse-textures" << targetAbs;
		Log("[EditorMMD] re-import: unchanged textures are taken from %s (--reuse-textures)", targetAbs);
	}
	const QString file = QFileInfo(plan.pmx).fileName();
	const QDateTime convStart = QDateTime::currentDateTime();
	plan.run = RunConverter(args, [&](const QString& stage, int done, int of) {
		static const char* stages[] = { "parse", "skeleton", "skin", "physics", "textures", "write" };
		int idx = 0;
		for (int i = 0; i < 6; ++i)
			if (stage == stages[i])
				idx = i;
		const float f = 0.05f + 0.9f * (idx + (of > 0 ? float(done) / of : 0.0f)) / 6.0f;
		SetProgress(progress, std::min(0.95f, f), file + ": " + stage);
	});
	EndProgress(progress);
	{
		QString reused;
		for (const SDiag& d : plan.run.diags)
			if (d.code == "MMD-TEX-REUSED" || d.code == "MMD-TEX-CACHED")   // the texture cache
				reused = " - " + d.msg;
		CryLogAlways("[EditorMMD] model %s: converter %.2f s%s", plan.name.toUtf8().constData(), convStart.msecsTo(QDateTime::currentDateTime()) / 1000.0,
		             reused.toUtf8().constData());
	}
	// exit 4 = written but with error diagnostics (e.g. a missing texture): imported, the errors are shown as warnings
	if (!plan.run.processError.isEmpty() || (plan.run.exitCode != 0 && plan.run.exitCode != 4))
	{
		plan.error = plan.run.FirstError();
		return plan;
	}
	plan.files = ListFiles(plan.scratch);
	const QString modelFile = plan.name + (stage ? ".cgf" : ".cdf");   // a stage's model is its static mesh
	if (!plan.files.contains(modelFile))
	{
		plan.error = "the converter wrote no " + modelFile;
		return plan;
	}
	plan.ok = true;
	return plan;
}

std::vector<CAsset*> RebakeMotions(const string& recordGame, QStringList& warnings)
{
	std::vector<CAsset*> assets;
	bool ok = false;
	const QJsonObject rec = ReadRecordJson(recordGame, ok);
	if (!ok)
	{
		warnings << "cannot read the MMD Model record " + QtUtil::ToQString(recordGame);
		return assets;
	}
	const QJsonArray motions = rec.value("motions").toArray();
	for (const QJsonValue& v : motions)
	{
		const QJsonObject m = v.toObject();
		const QString     vmd = m.value("source").toString();
		const QString     mname = m.value("name").toString();
		if (!QFileInfo(vmd).isFile())
		{
			warnings << "motion " + mname + ": its VMD " + vmd + " is gone - the old .caf was kept, it may no longer fit the model";
			continue;
		}
		SMotionPlan mp = PrepareMotion(vmd, recordGame, mname, m.value("loop").toBool());
		if (!mp.ok)
		{
			warnings << "motion " + mname + " could not be baked again: " + mp.error;
			continue;
		}
		const std::vector<CAsset*> ma = InstallMotion(mp, warnings);
		assets.insert(assets.end(), ma.begin(), ma.end());
	}
	// camera motions carry the model's scale: baked again too
	for (const QJsonValue& v : rec.value("cameras").toArray())
	{
		const QJsonObject m = v.toObject();
		const QString     vmd = m.value("source").toString();
		const QString     cname = m.value("name").toString();
		if (!QFileInfo(vmd).isFile())
		{
			warnings << "camera " + cname + ": its VMD " + vmd + " is gone - the old .mmdcam was kept";
			continue;
		}
		SMotionPlan cp = PrepareMotion(vmd, recordGame, cname, false, true);
		if (!cp.ok)
		{
			warnings << "camera " + cname + " could not be baked again: " + cp.error;
			continue;
		}
		const std::vector<CAsset*> ca = InstallMotion(cp, warnings);
		assets.insert(assets.end(), ca.begin(), ca.end());
	}
	return assets;
}

std::vector<CAsset*> InstallModel(const SModelPlan& plan, QStringList& warnings, QStringList* pNotes)
{
	std::vector<CAsset*> assets;
	if (!plan.ok)
		return assets;
	const QString targetAbs = GameToAbs(plan.gameFolder);
	const string  recordGame = plan.gameFolder + "/" + QtUtil::ToString(plan.name) + "." + kModelExt;
	const bool    stage = plan.options.kind == "stage";
	// a stage's model file is its static mesh (the MMD Model component loads it as level geometry)
	const string  cdfGame = plan.gameFolder + "/" + QtUtil::ToString(plan.name) + (stage ? ".cgf" : ".cdf");
	// the previous import's record (re-import): its manifest decides which of its files may be removed below
	bool              had = false;
	QJsonObject       rec = ReadRecordJson(recordGame, had);
	const bool        hadManifest = had && rec.value("files").isArray();
	std::vector<std::string> previous;
	for (const QJsonValue& v : rec.value("files").toArray())
		previous.push_back(v.toString().toUtf8().constData());

	QStringList   files = plan.files;
	SidecarsFirst(files);
	int changed = 0, same = 0;
	for (const QString& rel : files)
	{
		bool    c = false;
		QString err;
		if (!CopyOver(plan.scratch + "/" + rel, targetAbs + "/" + rel, c, err))
		{
			ReportFailure(QFileInfo(plan.pmx).fileName(), err + " - the import stopped half way; close what holds the file and import again");
			return assets;
		}
		c ? ++changed : ++same;
	}

	// files of the previous import that this one did not write (another PMX, a sheet switched off): removed when the previous
	// record lists them (MmdCore/ImportRules.h); without a manifest nothing is removed
	std::vector<std::string> written;
	for (const QString& rel : files)
		written.push_back(rel.toUtf8().constData());
	const mmd::StalePlan stale = mmd::StaleImportFiles(hadManifest, previous, written);
	QStringList keep;      // could not be removed: stays in the manifest, the next re-import tries again
	QStringList removed;
	for (const std::string& relUtf8 : stale.remove)
	{
		const QString rel = QString::fromUtf8(relUtf8.c_str());
		const QString abs = targetAbs + "/" + rel;
		if (!QFileInfo(abs).isFile())
			continue;   // already gone
		QFile::setPermissions(abs, QFile::permissions(abs) | QFileDevice::WriteOwner);
		if (QFile::remove(abs))
		{
			removed << rel;
			CryLogAlways("[EditorMMD] stale file of the previous import removed: %s/%s", plan.gameFolder.c_str(), relUtf8.c_str());
			// an emptied sub folder (textures/) goes too; the model folder itself never
			QDir dir = QFileInfo(abs).absoluteDir();
			while (Unix(dir.absolutePath()).size() > targetAbs.size() && Unix(dir.absolutePath()).startsWith(targetAbs + "/", Qt::CaseInsensitive) &&
			       dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty())
			{
				const QString name = dir.dirName();
				if (!dir.cdUp() || !dir.rmdir(name))
					break;
			}
		}
		else
		{
			keep << rel;
			warnings << "a file of the previous import could not be removed (in use or read-only): " + QtUtil::ToQString(plan.gameFolder) + "/" + rel;
		}
	}
	for (const std::string& u : stale.unsafe)
		CryLogAlways("[EditorMMD] previous record lists '%s' - not a plain path inside the model folder, ignored", u.c_str());
	{
		// what stays: files this import did not write that the rule does not remove (no manifest, the user's own files)
		int other = 0;
		for (const QString& rel : ListFiles(targetAbs))
			if (!files.contains(rel, Qt::CaseInsensitive) && !mmd::IsProtectedImportFile(rel.toUtf8().constData()))
				++other;
		other -= keep.size();
		if (had && !hadManifest && other > 0)
			warnings << QString("%1 file(s) in %2 were not written by this import and were left in place - the previous import has no file list "
			                    "(made by an older version), so they cannot be told from your own files; delete the ones that are not yours by hand "
			                    "(from now on the record lists what each import writes)")
			            .arg(other).arg(QtUtil::ToQString(plan.gameFolder));
		else if (other > 0)
			CryLogAlways("[EditorMMD] %d other file(s) in %s are not from %s import and were not touched", other, plan.gameFolder.c_str(),
			             had ? "the previous" : "an earlier");
		if (!hadManifest && had)
			CryLogAlways("[EditorMMD] the previous record of %s has no file manifest: nothing removed", plan.gameFolder.c_str());
	}
	if (!removed.isEmpty())
	{
		CryLogAlways("[EditorMMD] %d file(s) of the previous import removed (not written by this import)", removed.size());
		if (pNotes)
			*pNotes << QString("%1 file(s) of the previous import that this one no longer writes were removed (%2%3)")
			           .arg(removed.size()).arg(QStringList(removed.mid(0, 3)).join(", ")).arg(removed.size() > 3 ? ", ..." : "");
	}
	for (const SDiag& d : plan.run.diags)
		if (d.level == "error" || d.level == "warning")
			warnings << d.code + ": " + d.msg;

	// the import record (version 2 = version 1 + "files", the manifest of this import)
	rec["schema"] = "mmd-model-import";
	rec["version"] = 2;
	{
		QStringList manifest = files + keep;
		manifest.sort(Qt::CaseInsensitive);
		manifest.removeDuplicates();
		rec["files"] = QJsonArray::fromStringList(manifest);
	}
	rec["name"] = plan.name;
	rec["source"] = plan.pmx;
	rec["folder"] = QtUtil::ToQString(plan.gameFolder);
	rec["cdf"] = QtUtil::ToQString(cdfGame);
	rec["scale"] = double(plan.options.scale);
	rec["flipV"] = plan.options.flipV;
	rec["kind"] = plan.options.kind.isEmpty() ? QString("character") : plan.options.kind;
	rec["importedAt"] = QDateTime::currentDateTime().toString(Qt::ISODate);
	rec["converterWarnings"] = plan.run.Warnings();
	rec["converterErrors"] = plan.run.Errors();
	if (!rec.contains("motions"))
		rec["motions"] = QJsonArray();
	if (!WriteJson(GameToAbs(recordGame), rec))
	{
		ReportFailure(QFileInfo(plan.pmx).fileName(), "cannot write " + GameToAbs(recordGame));
		return assets;
	}
	CAsset* pRecord = WriteRecordSidecar(recordGame, cdfGame);
	if (!pRecord)
		warnings << "the MMD Model asset (" + QtUtil::ToQString(recordGame) + ".cryasset) could not be written - the model cannot be dragged into the level";

	for (const QString& rel : files)
		if (rel.endsWith(".cryasset", Qt::CaseInsensitive))
			if (CAsset* p = LoadSidecar(plan.gameFolder + "/" + QtUtil::ToString(rel)))
				assets.push_back(p);
	if (pRecord)
		assets.push_back(pRecord);
	CryLogAlways("[EditorMMD] model %s -> %s: %d file(s) written, %d unchanged", plan.name.toUtf8().constData(), plan.gameFolder.c_str(), changed, same);

	// the motions baked for the earlier version are baked again against this one (the joint list may have changed)
	const std::vector<CAsset*> motionAssets = RebakeMotions(recordGame, warnings);
	assets.insert(assets.end(), motionAssets.begin(), motionAssets.end());
	if (changed)
		ReloadModelEntities(cdfGame);
	ClearScratch(plan.scratch);
	return assets;
}

// ---------------------------------------------------------------------------------------------------------------------
// Motion

QString SanitizeName(const QString& stem)
{
	QString out;
	bool    pending = false;
	for (const QChar c : stem)
	{
		const ushort u = c.unicode();
		const bool   alnum = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9');
		if (alnum)
		{
			if (pending && !out.isEmpty())
				out += '_';
			pending = false;
			out += c;
		}
		else
			pending = true;
	}
	return out.isEmpty() ? QString("motion") : out.left(64);
}

bool IsPoseFile(const QString& file)
{
	return QFileInfo(file).suffix().compare("vpd", Qt::CaseInsensitive) == 0;
}

QString CheckVmd(const QString& vmdAbs, bool* isCamera, QString* pSummary, bool* isLight, int* pLights)
{
	if (isCamera)
		*isCamera = false;
	if (isLight)
		*isLight = false;
	if (pLights)
		*pLights = 0;
	QFile f(vmdAbs);
	if (!f.open(QIODevice::ReadOnly))
		return "cannot open " + vmdAbs;
	if (IsPoseFile(vmdAbs))
	{
		// a VPD pose: the same parser as the converter's, so a file accepted here bakes
		if (f.size() > (qint64(16) << 20))
			return QString("not a VPD file (%1 MB; a pose file is a few KB)").arg(f.size() >> 20);
		const QByteArray   bytes = f.readAll();
		const mmd::VpdPose p = mmd::ParseVpd(reinterpret_cast<const std::uint8_t*>(bytes.constData()), std::size_t(bytes.size()));
		if (!p.ok)
			return QString::fromUtf8(p.error.c_str());
		if (pSummary)
			*pSummary = QString("pose: %1 bones, %2 morphs").arg(p.bones.size()).arg(p.morphs.size());
		return QString();
	}
	if (f.size() > (qint64(512) << 20))
		return QString("not a VMD file (%1 MB; a VMD is a few MB at most)").arg(f.size() >> 20);
	// the whole file (a long dance is ~2 MB): every section's count is checked against the size, as the converter does
	const QByteArray     bytes = f.readAll();
	const mmd::VmdClass  c = mmd::ClassifyVmd(reinterpret_cast<const std::uint8_t*>(bytes.constData()), std::size_t(bytes.size()));
	if (pLights)
		*pLights = int(c.lights);
	if (pSummary)
	{
		if (c.kind == mmd::VmdKind::Camera)
			*pSummary = QString("%1 camera keys").arg(c.cameras);
		else if (c.kind == mmd::VmdKind::Light)
			*pSummary = QString("%1 light keys").arg(c.lights);
		else
			*pSummary = QString("%1 bone keys, %2 morph keys").arg(c.bones).arg(c.morphs);
		if (c.lights && c.kind != mmd::VmdKind::Light)
			*pSummary += QString(", %1 light keys").arg(c.lights);
	}
	switch (c.kind)
	{
	case mmd::VmdKind::Motion:
		return QString();
	case mmd::VmdKind::Camera:
		if (isCamera)
		{
			*isCamera = true;
			return QString();
		}
		return QString("this is a camera motion (%1 camera keys, no bone or morph keys) - import it as a camera motion").arg(c.cameras);
	case mmd::VmdKind::Light:
		if (isLight)
		{
			*isLight = true;
			return QString();
		}
		return QString("this is a light motion (%1 light keys, no bone, morph or camera keys) - import it as a light motion").arg(c.lights);
	default:
		return QString::fromUtf8(c.reason.c_str());
	}
}

SMotionPlan PrepareMotion(const QString& vmdAbs, const string& recordGamePath, const QString& name, bool loop, bool camera, bool light)
{
	SMotionPlan plan;
	plan.vmd = Unix(vmdAbs);
	plan.loop = loop && !camera && !light;
	plan.camera = camera && !light;
	plan.light = light;
	plan.record = GameNormalize(recordGamePath);
	plan.name = SanitizeName(name.isEmpty() ? QFileInfo(plan.vmd).completeBaseName() : name);
	bool          isCamera = false, isLight = false;
	int           lights = 0;
	const QString why = CheckVmd(plan.vmd, plan.camera ? &isCamera : nullptr, nullptr, light ? &isLight : nullptr, &lights);
	if (!why.isEmpty())
	{
		plan.error = why;
		return plan;
	}
	if (plan.camera && !isCamera)
	{
		plan.error = "this VMD has bone or morph keys - import it as a dance";
		return plan;
	}
	if (light && !isLight)
	{
		plan.error = "this VMD has bone, morph or camera keys - import it as a dance or a camera motion (its light keys come along)";
		return plan;
	}
	plan.alsoLight = !light && lights > 0 && !IsPoseFile(plan.vmd);
	SRecord rec;
	if (!ReadRecord(plan.record, rec))
	{
		plan.error = "cannot read the MMD Model record " + QtUtil::ToQString(plan.record);
		return plan;
	}
	plan.modelFolder = ParentOf(plan.record);
	plan.modelName = rec.name;
	const QString modelAbs = GameToAbs(plan.modelFolder);
	const QString sidecar = modelAbs + "/" + rec.name + ".mmd.json";
	if (!QFileInfo::exists(sidecar))
	{
		plan.error = "the model has no " + rec.name + ".mmd.json - re-import the model first";
		return plan;
	}
	plan.scratch = ScratchRoot() + "/motion_" + rec.name + "/" + rec.name;
	ClearScratch(QFileInfo(plan.scratch).absolutePath());
	QDir().mkpath(plan.scratch);
	QFile::copy(sidecar, plan.scratch + "/" + rec.name + ".mmd.json");
	QFile::copy(modelAbs + "/" + rec.name + ".chrparams", plan.scratch + "/" + rec.name + ".chrparams");
	auto progress = MakeProgress("MMD import", QFileInfo(plan.vmd).fileName() + " -> " + rec.name + ": baking");
	QStringList args = { light ? "light" : plan.camera ? "camera" : "motion", plan.vmd, "--model", plan.scratch + "/" + rec.name + ".mmd.json", "--out", plan.scratch + "/anim",
		                   "--name", plan.name, "--ndjson" };
	if (plan.loop)
		args << "--loop";
	plan.run = RunConverter(args, [&](const QString& stage, int done, int of) {
		SetProgress(progress, of > 0 ? std::min(0.95f, float(done) / of) : 0.1f, QFileInfo(plan.vmd).fileName() + ": " + stage);
	});
	if (plan.run.processError.isEmpty() && (plan.run.exitCode == 0 || plan.run.exitCode == 4) && plan.alsoLight)
	{
		// the light keys of a camera / dance VMD: the light motion next to it, same name
		const SConvertRun lr = RunConverter({ "light", plan.vmd, "--model", plan.scratch + "/" + rec.name + ".mmd.json", "--out", plan.scratch + "/anim",
		                                      "--name", plan.name, "--ndjson" }, [](const QString&, int, int) {});
		if (!lr.processError.isEmpty() || (lr.exitCode != 0 && lr.exitCode != 4))
			plan.alsoLight = false;   // the camera / dance still imports; the reason is in the converter warnings
		for (const SDiag& d : lr.diags)
			plan.run.diags.push_back(d);
	}
	EndProgress(progress);
	if (!plan.run.processError.isEmpty() || (plan.run.exitCode != 0 && plan.run.exitCode != 4))
	{
		plan.error = plan.run.FirstError();
		return plan;
	}
	plan.files = ListFiles(plan.scratch);
	plan.files.removeAll(rec.name + ".mmd.json");   // the copy we brought
	const QString primary = "anim/" + plan.name + (light ? QString(".") + kLightExt : plan.camera ? QString(".") + kCameraExt : QString(".caf"));
	if (!plan.files.contains(primary))
	{
		plan.error = "the converter wrote no " + primary;
		return plan;
	}
	plan.ok = true;
	return plan;
}

std::vector<CAsset*> InstallMotion(const SMotionPlan& plan, QStringList& warnings)
{
	std::vector<CAsset*> assets;
	if (!plan.ok)
		return assets;
	const QString modelAbs = GameToAbs(plan.modelFolder);
	QStringList   files = plan.files;
	SidecarsFirst(files);
	for (const QString& rel : files)
	{
		bool    c = false;
		QString err;
		if (!CopyOver(plan.scratch + "/" + rel, modelAbs + "/" + rel, c, err))
		{
			ReportFailure(QFileInfo(plan.vmd).fileName(), err);
			return assets;
		}
	}
	for (const SDiag& d : plan.run.diags)
		if (d.level == "error" || d.level == "warning")
			warnings << d.code + ": " + d.msg;
	// the record lists the motion (re-import bakes it again)
	bool        ok = false;
	QJsonObject rec = ReadRecordJson(plan.record, ok);
	if (ok && (plan.light || plan.alsoLight))
	{
		// "lights" (the light motion does not depend on the model; it lives in its anim/ folder like a camera)
		QJsonArray lightList = rec.value("lights").toArray();
		for (int i = lightList.size() - 1; i >= 0; --i)
			if (lightList[i].toObject().value("name").toString() == plan.name)
				lightList.removeAt(i);
		QJsonObject l;
		l["name"] = plan.name;
		l["source"] = plan.vmd;
		l["mmdlight"] = QtUtil::ToQString(plan.modelFolder) + "/anim/" + plan.name + "." + kLightExt;
		l["importedAt"] = QDateTime::currentDateTime().toString(Qt::ISODate);
		lightList.append(l);
		rec["lights"] = lightList;
	}
	if (ok && plan.light)
	{
		if (!WriteJson(GameToAbs(plan.record), rec))
			warnings << "the MMD Model record could not be updated (" + QtUtil::ToQString(plan.record) + ")";
	}
	else if (ok)
	{
		const char* szList = plan.camera ? "cameras" : "motions";
		QJsonArray  motions = rec.value(szList).toArray();
		for (int i = motions.size() - 1; i >= 0; --i)
			if (motions[i].toObject().value("name").toString() == plan.name)
				motions.removeAt(i);
		QJsonObject m;
		m["name"] = plan.name;
		m["source"] = plan.vmd;
		if (plan.camera)
			m["mmdcam"] = QtUtil::ToQString(plan.modelFolder) + "/anim/" + plan.name + "." + kCameraExt;
		else
		{
			m["caf"] = QtUtil::ToQString(plan.modelFolder) + "/anim/" + plan.name + ".caf";
			m["loop"] = plan.loop;
			m["kind"] = IsPoseFile(plan.vmd) ? "pose" : "motion";
		}
		m["importedAt"] = QDateTime::currentDateTime().toString(Qt::ISODate);
		m["converterWarnings"] = plan.run.Warnings();
		motions.append(m);
		rec[szList] = motions;
		if (!WriteJson(GameToAbs(plan.record), rec))
			warnings << "the MMD Model record could not be updated (" + QtUtil::ToQString(plan.record) + ")";
	}
	for (const QString& rel : files)
		if (rel.endsWith(".cryasset", Qt::CaseInsensitive))
			if (CAsset* p = LoadSidecar(plan.modelFolder + "/" + QtUtil::ToString(rel)))
				assets.push_back(p);
	CryLogAlways("[EditorMMD] %s %s -> %s/anim/%s.%s%s", plan.light ? "light" : plan.camera ? "camera" : "motion", plan.name.toUtf8().constData(), plan.modelFolder.c_str(),
	             plan.name.toUtf8().constData(), plan.light ? kLightExt : plan.camera ? kCameraExt : "caf", plan.alsoLight ? " (+ .mmdlight)" : "");
	ClearScratch(QFileInfo(plan.scratch).absolutePath());
	return assets;
}

// ---------------------------------------------------------------------------------------------------------------------
// Music

const std::vector<string>& MusicExtensions()
{
	// what Media Foundation decodes in-box (ogg / opus only with optional Windows extensions: the probe tells)
	static const std::vector<string> s = { "mp3", "wav", "m4a", "aac", "flac", "wma", "ogg" };
	return s;
}

bool IsMusicFile(const QString& file)
{
	const string ext = QtUtil::ToString(QFileInfo(file).suffix().toLower());
	return std::find(MusicExtensions().begin(), MusicExtensions().end(), ext) != MusicExtensions().end();
}

SMusicPlan PrepareMusic(const QString& audioAbs, const string& recordGamePath, const QString& name, float offsetFrames)
{
	SMusicPlan plan;
	plan.audio = Unix(audioAbs);
	plan.record = GameNormalize(recordGamePath);
	plan.name = SanitizeName(name.isEmpty() ? QFileInfo(plan.audio).completeBaseName() : name);
	plan.offsetFrames = offsetFrames;
	if (!QFileInfo(plan.audio).isFile())
	{
		plan.error = "cannot open " + plan.audio;
		return plan;
	}
	SRecord rec;
	if (!ReadRecord(plan.record, rec))
	{
		plan.error = "cannot read the MMD Model record " + QtUtil::ToQString(plan.record);
		return plan;
	}
	plan.modelFolder = ParentOf(plan.record);
	plan.modelName = rec.name;
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!pPlugin)
	{
		plan.error = "the project does not load the CryMMD plugin (its decoder checks the file)";
		return plan;
	}
	CryMMD::SMmdMusicProbe probe;
	if (!pPlugin->ProbeMusic(plan.audio.toUtf8().constData(), probe))
	{
		plan.error = QString("Windows cannot decode this file (%1) - convert it to mp3, wav, m4a or flac").arg(QString::fromUtf8(probe.error));
		return plan;
	}
	plan.format = QString::fromUtf8(probe.format);
	plan.sampleRate = probe.sampleRate;
	plan.channels = probe.channels;
	plan.seconds = probe.seconds;
	plan.ok = true;
	return plan;
}

std::vector<CAsset*> InstallMusic(const SMusicPlan& plan, QStringList& warnings)
{
	std::vector<CAsset*> assets;
	if (!plan.ok)
		return assets;
	const string  folder = plan.modelFolder + "/audio";
	// a .wav is stored as .wave: the editor's metadata generator gives every .wav a stock "Sound" sidecar of its own, and two assets
	// would claim one file (deleting either deletes the music); the decoder takes .wave as WAV
	QString       ext = QFileInfo(plan.audio).suffix().toLower();
	if (ext == "wav")
		ext = "wave";
	const string  descGame = folder + "/" + QtUtil::ToString(plan.name) + "." + kMusicExt;
	const string  audioGame = folder + "/" + QtUtil::ToString(plan.name) + "." + QtUtil::ToString(ext);
	QDir().mkpath(GameToAbs(folder));

	// the sidecar first, then the descriptor, then the audio file
	const string metadata = descGame + ".cryasset";
	CAsset*      pAsset = QFileInfo::exists(GameToAbs(metadata)) ? LoadSidecar(metadata) : nullptr;
	if (!pAsset)
	{
		if (!CAssetManager::GetInstance()->FindAssetType(kMusicType))
		{
			ReportFailure(QFileInfo(plan.audio).fileName(), "the MMD Music asset type is not registered");
			return assets;
		}
		pAsset = new CAsset(kMusicType, CryGUID::Create(), QtUtil::ToString(plan.name).c_str());
	}
	{
		QFile f(GameToAbs(metadata));   // created with the right case (CryPak lower-cases new files, see WriteRecordSidecar)
		if (!f.exists() && f.open(QIODevice::WriteOnly))
			f.close();
	}
	{
		CAssetImportContext ctx;
		CEditableAsset      editable = ctx.CreateEditableAsset(*pAsset);
		editable.SetMetadataFile(metadata.c_str());
		editable.SetFiles({ descGame, audioGame });
		editable.SetDetails({ { "format", QtUtil::ToString(plan.format) }, { "sampleRate", QtUtil::ToString(QString::number(plan.sampleRate)) },
		                      { "channels", QtUtil::ToString(QString::number(plan.channels)) },
		                      { "seconds", QtUtil::ToString(QString::number(double(plan.seconds), 'f', 3)) } });
		if (!editable.WriteToFile())
		{
			ReportFailure(QFileInfo(plan.audio).fileName(), "cannot write " + GameToAbs(metadata));
			delete pAsset;
			return assets;
		}
	}
	QJsonObject d;
	d["schema"] = "mmd-music";
	d["version"] = 1;
	d["name"] = plan.name;
	d["audio"] = QFileInfo(QtUtil::ToQString(audioGame)).fileName();
	d["offsetFrames"] = double(plan.offsetFrames);
	d["source"] = plan.audio;
	d["format"] = plan.format;
	d["sampleRate"] = plan.sampleRate;
	d["channels"] = plan.channels;
	d["seconds"] = double(plan.seconds);
	d["importedAt"] = QDateTime::currentDateTime().toString(Qt::ISODate);
	if (!WriteJson(GameToAbs(descGame), d))
	{
		ReportFailure(QFileInfo(plan.audio).fileName(), "cannot write " + GameToAbs(descGame));
		delete pAsset;
		return assets;
	}
	bool    changed = false;
	QString err;
	if (!CopyOver(plan.audio, GameToAbs(audioGame), changed, err))
	{
		ReportFailure(QFileInfo(plan.audio).fileName(), err);
		delete pAsset;
		return assets;
	}
	// the record lists it (the MMD Tool pane's Music list)
	bool        ok = false;
	QJsonObject rec = ReadRecordJson(plan.record, ok);
	if (ok)
	{
		QJsonArray list = rec.value("musics").toArray();
		for (int i = list.size() - 1; i >= 0; --i)
			if (list[i].toObject().value("name").toString() == plan.name)
				list.removeAt(i);
		QJsonObject m;
		m["name"] = plan.name;
		m["source"] = plan.audio;
		m["mmdmusic"] = QtUtil::ToQString(descGame);
		m["offsetFrames"] = double(plan.offsetFrames);
		m["importedAt"] = d["importedAt"];
		list.append(m);
		rec["musics"] = list;
		if (!WriteJson(GameToAbs(plan.record), rec))
			warnings << "the MMD Model record could not be updated (" + QtUtil::ToQString(plan.record) + ")";
	}
	assets.push_back(pAsset);
	CryLogAlways("[EditorMMD] music %s -> %s (%s, %d Hz, %d ch, %.2f s, offset %.2f frames)", plan.name.toUtf8().constData(), descGame.c_str(),
	             plan.format.toUtf8().constData(), plan.sampleRate, plan.channels, plan.seconds, plan.offsetFrames);
	return assets;
}

std::vector<CAsset*> ReimportModel(const string& recordGamePath, QString& error, QStringList& warnings)
{
	SRecord rec;
	if (!ReadRecord(recordGamePath, rec))
	{
		error = "cannot read the MMD Model record " + QtUtil::ToQString(recordGamePath);
		return {};
	}
	SModelOptions o;
	o.scale = rec.scale;
	o.flipV = rec.flipV;
	o.forcedName = rec.name;
	o.kind = rec.kind;
	o.folderIsModelFolder = true;
	const SModelPlan plan = PrepareModel(rec.source, ParentOf(recordGamePath), o);
	if (!plan.ok)
	{
		error = plan.error;
		return {};
	}
	return InstallModel(plan, warnings);
}

// ---------------------------------------------------------------------------------------------------------------------
// Records, listing

bool ReadRecord(const string& recordGamePath, SRecord& out)
{
	bool              ok = false;
	const QJsonObject o = ReadRecordJson(recordGamePath, ok);
	if (!ok)
		return false;
	out.source = o.value("source").toString();
	out.name = o.value("name").toString();
	out.cdf = o.value("cdf").toString();
	out.folder = QtUtil::ToQString(ParentOf(recordGamePath));
	out.importedAt = o.value("importedAt").toString();
	out.scale = float(o.value("scale").toDouble(0.08));
	out.flipV = o.value("flipV").toBool(false);
	out.kind = o.value("kind").toString();   // "" for records written by an older version (the suggestion decides)
	if (out.name.isEmpty())
		out.name = QFileInfo(QtUtil::ToQString(recordGamePath)).completeBaseName();
	// the .cdf lives next to the record (robust to a folder moved in the Asset Browser); a stage's is its .cgf
	out.cdf = out.folder + "/" + out.name + (out.kind == "stage" ? ".cgf" : ".cdf");
	return true;
}

string CdfOfRecord(const string& recordGamePath)
{
	SRecord r;
	return ReadRecord(recordGamePath, r) ? QtUtil::ToString(r.cdf) : string();
}

std::vector<SModelEntry> ListModels()
{
	std::vector<SModelEntry> out;
	CAssetManager* pMan = CAssetManager::GetInstance();
	const CAssetType* pType = pMan ? pMan->FindAssetType(kModelType) : nullptr;
	if (!pType)
		return out;
	pMan->ForeachAssetOfType(pType, [&out](CAsset* pAsset) {
		if (!pAsset->GetFilesCount())
			return;
		SModelEntry e;
		e.record = GameNormalize(pAsset->GetFile(0));
		SRecord r;
		if (!ReadRecord(e.record, r))
			return;
		e.name = r.name;
		e.folder = ParentOf(e.record);
		e.importedAt = r.importedAt;
		out.push_back(e);
	});
	std::sort(out.begin(), out.end(), [](const SModelEntry& a, const SModelEntry& b) { return a.importedAt > b.importedAt; });
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Reporting

void ReportFailure(const QString& file, const QString& message, const char* title)
{
	CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_ERROR, "[EditorMMD] %s: %s: %s", title, file.toUtf8().constData(), message.toUtf8().constData());
	const QString t = QString::fromUtf8(title);
	ThreadingUtils::PostOnMainThread([file, message, t]() {
		if (INotificationCenter* p = GetIEditor()->GetNotificationCenter())
			p->ShowCritical(t, file + ": " + message);
	});
}

void ReportWarnings(const QString& file, const QStringList& warnings)
{
	if (warnings.isEmpty())
		return;
	for (const QString& w : warnings)
		CryLogAlways("[EditorMMD] %s: warning: %s", file.toUtf8().constData(), w.toUtf8().constData());
	const QString text = QString("%1: imported with %2 warning(s), first: %3 (all in the log)").arg(file).arg(warnings.size()).arg(warnings.front());
	ThreadingUtils::PostOnMainThread([text]() {
		if (INotificationCenter* p = GetIEditor()->GetNotificationCenter())
			p->ShowWarning(QObject::tr("MMD import"), text);
	});
}

void PreviewDrapeAfterImport(const string& recordGame)
{
	// after the asset system merged the import (ImportAssets returns first)
	QTimer::singleShot(1500, [recordGame]() {
		if (!GetIEditor()->IsDocumentReady())
		{
			CryLogAlways("[EditorMMD] drape preview after import: no level is open - open one, place %s and use MMD Tool > Drape...", recordGame.c_str());
			return;
		}
		CAsset* pAsset = CAssetManager::GetInstance()->FindAssetForMetadata((recordGame + ".cryasset").c_str());
		if (!pAsset)
			pAsset = CAssetManager::GetInstance()->FindAssetForFile(recordGame.c_str());
		const char* szClass = pAsset ? pAsset->GetType()->GetObjectClassName() : nullptr;
		if (!szClass)
		{
			CryLogAlways("[EditorMMD] drape preview after import: the asset %s is not known yet - place it and use MMD Tool > Drape...", recordGame.c_str());
			return;
		}
		// as the viewport drop (mmd_place): an ordinary entity of the level, 3 m in front of the camera on the ground
		CUndo        undo("Place MMD Model (drape preview)");
		CBaseObject* pObject = GetIEditor()->NewObject(szClass, pAsset->GetType()->GetObjectFilePath(pAsset).c_str());
		if (!pObject)
			return;
		const CCamera& cam = gEnv->pSystem->GetViewCamera();
		Vec3           dir = cam.GetViewdir();
		dir.z = 0.0f;
		dir = dir.GetLengthSquared() > 1e-6f ? dir.GetNormalized() : Vec3(0, 1, 0);
		Vec3 p = cam.GetPosition() + dir * 3.0f;
		p.z = gEnv->p3DEngine->GetTerrainElevation(p.x, p.y);
		pObject->SetPos(p);
		GetIEditor()->GetObjectManager()->ClearSelection();
		GetIEditor()->GetObjectManager()->SelectObject(pObject);
		GetIEditor()->ExecuteCommand("selection.go_to");   // the viewport frames it (as Go to Selection), so the settle is seen
		IPane* pPane = GetIEditor()->FindDockable("MMD Tool");
		if (!pPane)
			pPane = GetIEditor()->CreateDockable("MMD Tool");
		if (pPane)
			GetIEditor()->RaiseDockable(pPane);
		const EntityId id = static_cast<CEntityObject*>(pObject)->GetEntityId();
		CryLogAlways("[EditorMMD] drape preview after import: %s placed at %.2f, %.2f, %.2f - the preview starts when the model runs",
		             pObject->GetName().c_str(), p.x, p.y, p.z);
		// the model loads over a few frames: poll its state, then start the preview on it
		auto tries = std::make_shared<int>(0);
		auto poll = std::make_shared<std::function<void()>>();
		*poll = [id, tries, poll]() {
			IEntity*               pEntity = gEnv->pEntitySystem->GetEntity(id);
			CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
			CryMMD::SMmdModelState st;
			if (!pEntity || !pPlugin || ++*tries > 240)
			{
				CryLogAlways("[EditorMMD] drape preview after import: the model did not start (entity gone or still loading) - use MMD Tool > Drape...");
				return;
			}
			if (!pPlugin->GetModelState(*pEntity, st) || !st.running)
			{
				QTimer::singleShot(250, *poll);
				return;
			}
			CryMMD::SMmdDrapeState ds;
			pPlugin->GetDrapeState(*pEntity, ds);
			if (!ds.hasCloth)
			{
				CryLogAlways("[EditorMMD] drape preview after import: %s has no cloth part (VCloth) - nothing to drape", pEntity->GetName());
				return;
			}
			if (CMmdToolPane* pTool = CMmdToolPane::Instance())
				pTool->StartDrapeOn(id);
		};
		QTimer::singleShot(250, *poll);
	});
}

void ReportSuccess(const QString& what)
{
	CryLogAlways("[EditorMMD] %s", what.toUtf8().constData());
	ThreadingUtils::PostOnMainThread([what]() {
		if (INotificationCenter* p = GetIEditor()->GetNotificationCenter())
			p->ShowInfo(QObject::tr("MMD import"), what);
	});
}

void ReloadModelEntities(const string& cdf)
{
	ThreadingUtils::PostOnMainThread([cdf]() {
		if (CryMMD::ICryMMDPlugin* p = EnginePlugin())
		{
			const int n = p->ReloadModel(cdf.c_str());
			if (n)
				CryLogAlways("[EditorMMD] %d MMD Model(s) showing %s reload", n, cdf.c_str());
		}
	});
}

} // namespace MmdImport
