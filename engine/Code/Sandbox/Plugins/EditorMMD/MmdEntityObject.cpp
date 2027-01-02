#include "StdAfx.h"
#include "MmdEntityObject.h"

#include "MmdImport.h"

#include <ICryMMDPlugin.h>

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetType.h>
#include <IObjectManager.h>
#include <PathUtils.h>
#include <QtUtil.h>

#include <CrySystem/ICryPluginManager.h>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

REGISTER_CLASS_DESC(CMmdEntityObjectClassDesc);
IMPLEMENT_DYNCREATE(CMmdEntityObject, CEntityObject)

namespace
{

CryMMD::ICryMMDPlugin* EnginePlugin()
{
	return gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

string FolderOf(const string& gamePath)
{
	const string s = PathUtil::ToUnixPath(gamePath);
	const size_t p = s.rfind('/');
	return p == string::npos ? string() : s.substr(0, p);
}

//! The newest motion (list "motions", file key "caf") or camera ("cameras", "mmdcam") the import record lists for the model of
//! this .cdf ("" when none).
string NewestMotion(const string& cdf, const char* szList = "motions", const char* szFileKey = "caf")
{
	const string record = PathUtil::ReplaceExtension(cdf, MmdImport::kModelExt);
	QFile        f(QtUtil::ToQString(PathUtil::Make(PathUtil::GetGameProjectAssetsPath(), record)));
	if (!f.open(QIODevice::ReadOnly))
		return string();
	const QJsonArray motions = QJsonDocument::fromJson(f.readAll()).object().value(szList).toArray();
	QString best, bestTime;
	for (const QJsonValue& v : motions)
	{
		const QJsonObject m = v.toObject();
		if (m.value("importedAt").toString() >= bestTime)
		{
			bestTime = m.value("importedAt").toString();
			best = m.value(szFileKey).toString();
		}
	}
	return QtUtil::ToString(best);
}

} // namespace

bool CMmdEntityObject::Init(CBaseObject* prev, const string& file)
{
	if (prev != nullptr)
	{
		if (IEntity* pEntity = static_cast<CEntityObject*>(prev)->GetIEntity())
			if (CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin())
				m_file = pPlugin->GetModelFile(*pEntity);
	}
	else
		m_file = PathUtil::ToUnixPath(file);
	return CEntityObject::Init(prev, "Entity");
}

bool CMmdEntityObject::CreateGameObject()
{
	if (!CEntityObject::CreateGameObject())
		return false;
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!pPlugin)
	{
		CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_ERROR,
		           "[EditorMMD] the project does not load the CryMMD plugin: add { \"guid\": \"\", \"type\": \"EType::Native\", \"path\": \"CryMMD\" } "
		           "to require.plugins of the .cryproject - the entity was created without the MMD Model component");
		return true;
	}
	if (m_file.empty())
		return true;
	const string motion = NewestMotion(m_file);
	if (!pPlugin->AddModelComponent(*m_pEntity, m_file.c_str(), motion.c_str(), false))
	{
		CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_ERROR, "[EditorMMD] could not add the MMD Model component for %s", m_file.c_str());
		return true;
	}
	const string camera = NewestMotion(m_file, "cameras", "mmdcam");
	if (!camera.empty())
		pPlugin->SetModelCamera(*m_pEntity, camera.c_str());
	const string light = NewestMotion(m_file, "lights", "mmdlight");
	if (!light.empty())
		pPlugin->SetModelLight(*m_pEntity, light.c_str());
	const string music = NewestMotion(m_file, "musics", "mmdmusic");
	if (!music.empty())
		pPlugin->SetModelMusic(*m_pEntity, music.c_str(), true);
	// name the entity after the model (MyModel, MyModel1, ...)
	const string stem = PathUtil::GetFileName(m_file);
	if (!stem.empty() && GetName().Find(stem.c_str()) < 0)
		SetName(GetIEditor()->GetObjectManager()->FindObject(stem.c_str()) ? GetIEditor()->GetObjectManager()->GenUniqObjectName(stem) : stem);
	CryLogAlways("[EditorMMD] placed MMD Model %s (%s), motion '%s'", GetName().c_str(), m_file.c_str(), motion.c_str());
	return true;
}

namespace
{
//! an MMD Model asset imported as a prop (record kind "prop"): its .cdf, else "".
string PropCdfOfAsset(const CAsset& asset)
{
	if (strcmp(asset.GetType()->GetTypeName(), MmdImport::kModelType) != 0 || !asset.GetFilesCount())
		return string();
	MmdImport::SRecord r;
	if (!MmdImport::ReadRecord(asset.GetFile(0), r) || r.kind != "prop")
		return string();
	return QtUtil::ToString(r.cdf);
}
} // namespace

bool CMmdEntityObject::CanApplyAsset(const CAsset& asset) const
{
	// a prop dropped on a character is placed in its right hand (MMD's outside parent)
	if (!PropCdfOfAsset(asset).empty())
	{
		const string cdf = m_pEntity && EnginePlugin() ? string(EnginePlugin()->GetModelFile(*m_pEntity)) : string();
		return !cdf.empty() && stricmp(PathUtil::GetExt(cdf.c_str()), "cdf") == 0;
	}
	if (!strcmp(asset.GetType()->GetTypeName(), "Animation") || !strcmp(asset.GetType()->GetTypeName(), MmdImport::kCameraType) ||
	    !strcmp(asset.GetType()->GetTypeName(), MmdImport::kMusicType) || !strcmp(asset.GetType()->GetTypeName(), MmdImport::kLightType))
		return m_pEntity && EnginePlugin() && *EnginePlugin()->GetModelFile(*m_pEntity);
	return CEntityObject::CanApplyAsset(asset);
}

bool CMmdEntityObject::AssignMotion(const string& cafGamePath, string& error)
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!m_pEntity || !pPlugin)
	{
		error = "no entity or no CryMMD plugin";
		return false;
	}
	const string cdf = PathUtil::ToUnixPath(string(pPlugin->GetModelFile(*m_pEntity)));
	const string caf = PathUtil::ToUnixPath(cafGamePath);
	// a clip baked for another model has other joints (garbage pose): only the model's own folder (anim/ below it)
	const string modelDir = FolderOf(cdf);
	if (modelDir.empty() || strnicmp(caf.c_str(), (modelDir + "/").c_str(), modelDir.size() + 1) != 0)
	{
		error.Format("%s was not baked for %s (its dances are in %s/anim) - import the VMD for this model", caf.c_str(), cdf.c_str(), modelDir.c_str());
		return false;
	}
	StoreUndo("Assign MMD motion");
	pPlugin->SetModelMotion(*m_pEntity, caf.c_str(), true);
	CryLogAlways("[EditorMMD] %s: motion %s, playing", GetName().c_str(), caf.c_str());
	return true;
}

bool CMmdEntityObject::AssignCamera(const string& mmdcamGamePath, string& error)
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!m_pEntity || !pPlugin)
	{
		error = "no entity or no CryMMD plugin";
		return false;
	}
	const string cdf = PathUtil::ToUnixPath(string(pPlugin->GetModelFile(*m_pEntity)));
	const string cam = PathUtil::ToUnixPath(mmdcamGamePath);
	// the camera carries the model's scale: only one baked for this model (its folder)
	const string modelDir = FolderOf(cdf);
	if (!cam.empty() && (modelDir.empty() || strnicmp(cam.c_str(), (modelDir + "/").c_str(), modelDir.size() + 1) != 0))
	{
		error.Format("%s was not baked for %s (its cameras are in %s/anim) - import the camera VMD for this model", cam.c_str(), cdf.c_str(), modelDir.c_str());
		return false;
	}
	StoreUndo("Assign MMD camera");
	pPlugin->SetModelCamera(*m_pEntity, cam.c_str());
	CryLogAlways("[EditorMMD] %s: camera %s", GetName().c_str(), cam.empty() ? "(none)" : cam.c_str());
	return true;
}

bool CMmdEntityObject::AssignMusic(const string& musicGamePath, string& error)
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!m_pEntity || !pPlugin)
	{
		error = "no entity or no CryMMD plugin";
		return false;
	}
	const string music = PathUtil::ToUnixPath(musicGamePath);
	StoreUndo("Assign MMD music");
	pPlugin->SetModelMusic(*m_pEntity, music.c_str(), true);
	CryLogAlways("[EditorMMD] %s: music %s", GetName().c_str(), music.empty() ? "(none)" : music.c_str());
	return true;
}

bool CMmdEntityObject::AssignLight(const string& mmdlightGamePath, string& error)
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!m_pEntity || !pPlugin)
	{
		error = "no entity or no CryMMD plugin";
		return false;
	}
	// a light motion has no scale: any model's light fits any entity
	const string light = PathUtil::ToUnixPath(mmdlightGamePath);
	StoreUndo("Assign MMD light");
	pPlugin->SetModelLight(*m_pEntity, light.c_str());
	CryLogAlways("[EditorMMD] %s: light %s", GetName().c_str(), light.empty() ? "(none)" : light.c_str());
	return true;
}

bool CMmdEntityObject::AttachNewProp(const string& propCdf, string& error)
{
	CryMMD::ICryMMDPlugin* pPlugin = EnginePlugin();
	if (!m_pEntity || !pPlugin)
	{
		error = "no entity or no CryMMD plugin";
		return false;
	}
	// a new MMD Model entity for the prop (inside the drop's undo step: Ctrl+Z removes it), then attached to this one's right hand
	CBaseObject* pNew = GetIEditor()->GetObjectManager()->NewObject("EntityWithMmdModelComponent", nullptr, propCdf.c_str());
	CEntityObject* pProp = pNew ? DYNAMIC_DOWNCAST(CEntityObject, pNew) : nullptr;
	if (!pProp || !pProp->GetIEntity())
	{
		error.Format("could not create an MMD Model for %s", propCdf.c_str());
		return false;
	}
	pProp->SetWorldTM(GetWorldTM());
	char msg[256] = {};
	if (!pPlugin->SetModelAttach(*pProp->GetIEntity(), GetName().c_str(), "", nullptr, false, msg, sizeof(msg)))
	{
		error.Format("%s placed, but not attached: %s", pProp->GetName().c_str(), msg);
		return false;
	}
	pProp->UpdateUIVars();
	CryLogAlways("[EditorMMD] %s: %s (dropped on %s)", pProp->GetName().c_str(), msg, GetName().c_str());
	return true;
}

bool CMmdEntityObject::ApplyAsset(const CAsset& asset, HitContext* pHitContext)
{
	const string propCdf = PropCdfOfAsset(asset);
	if (!propCdf.empty())
	{
		string error;
		if (!AttachNewProp(propCdf, error))
		{
			MmdImport::ReportFailure(QtUtil::ToQString(asset.GetName()), QtUtil::ToQString(error), "MMD prop not attached");
			return false;
		}
		return true;
	}
	if (!strcmp(asset.GetType()->GetTypeName(), MmdImport::kMusicType))
	{
		string error;
		if (!asset.GetFilesCount() || !AssignMusic(asset.GetFile(0), error))
		{
			if (!error.empty())
				MmdImport::ReportFailure(QtUtil::ToQString(asset.GetName()), QtUtil::ToQString(error), "MMD music not assigned");
			return false;
		}
		return true;
	}
	if (!strcmp(asset.GetType()->GetTypeName(), MmdImport::kLightType))
	{
		string error;
		if (!asset.GetFilesCount() || !AssignLight(asset.GetFile(0), error))
		{
			if (!error.empty())
				MmdImport::ReportFailure(QtUtil::ToQString(asset.GetName()), QtUtil::ToQString(error), "MMD light not assigned");
			return false;
		}
		return true;
	}
	if (!strcmp(asset.GetType()->GetTypeName(), MmdImport::kCameraType))
	{
		string error;
		if (!asset.GetFilesCount() || !AssignCamera(asset.GetFile(0), error))
		{
			if (!error.empty())
				MmdImport::ReportFailure(QtUtil::ToQString(asset.GetName()), QtUtil::ToQString(error), "MMD camera not assigned");
			return false;
		}
		return true;
	}
	if (strcmp(asset.GetType()->GetTypeName(), "Animation") != 0)
		return CEntityObject::ApplyAsset(asset, pHitContext);
	string error;
	if (!asset.GetFilesCount() || !AssignMotion(asset.GetFile(0), error))
	{
		if (!error.empty())
			MmdImport::ReportFailure(QtUtil::ToQString(asset.GetName()), QtUtil::ToQString(error), "MMD motion not assigned");
		return false;
	}
	return true;
}
