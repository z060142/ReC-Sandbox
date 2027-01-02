#include "StdAfx.h"
#include "MmdAssetType.h"

#include "MmdImport.h"

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetManager.h>
#include <Menu/AbstractMenu.h>
#include <QtUtil.h>
#include <ThreadingUtils.h>

#include <QAction>
#include <QFileInfo>

REGISTER_ASSET_TYPE(CMmdModelAssetType)
REGISTER_ASSET_TYPE(CMmdCameraAssetType)
REGISTER_ASSET_TYPE(CMmdLightAssetType)
REGISTER_ASSET_TYPE(CMmdMusicAssetType)

string CMmdModelAssetType::GetObjectFilePath(const CAsset* pAsset) const
{
	if (!pAsset || !pAsset->GetFilesCount())
		return string();
	const string cdf = MmdImport::CdfOfRecord(pAsset->GetFile(0));
	return cdf.empty() ? string(pAsset->GetFile(0)) : cdf;
}

void CMmdModelAssetType::AppendContextMenuActions(const std::vector<CAsset*>& assets, CAbstractMenu* pMenu) const
{
	std::vector<string> records;
	for (const CAsset* pAsset : assets)
		if (pAsset && pAsset->GetFilesCount())
			records.push_back(pAsset->GetFile(0));
	if (records.empty())
		return;
	const int section = pMenu->GetNextEmptySection();
	pMenu->SetSectionName(section, "MMD");
	QAction* pAction = pMenu->CreateAction(QObject::tr("Re-import from PMX"), section);
	QObject::connect(pAction, &QAction::triggered, [records]()
	{
		// on the editor's IO queue like a drop (the conversion takes seconds); assets merged on the main thread
		ThreadingUtils::AsyncQueue([records]()
		{
			for (const string& record : records)
			{
				QString     error;
				QStringList warnings;
				const QString file = QFileInfo(QtUtil::ToQString(record)).completeBaseName();
				std::vector<CAsset*> assets = MmdImport::ReimportModel(record, error, warnings);
				if (!error.isEmpty())
				{
					MmdImport::ReportFailure(file, error);
					continue;
				}
				MmdImport::ReportWarnings(file, warnings);
				MmdImport::ReportSuccess(QString("%1 re-imported (%2 assets)").arg(file).arg(assets.size()));
				ThreadingUtils::PostOnMainThread([](std::vector<CAsset*>&& a) { CAssetManager::GetInstance()->MergeAssets(a); }, assets);
			}
		});
	});
}
