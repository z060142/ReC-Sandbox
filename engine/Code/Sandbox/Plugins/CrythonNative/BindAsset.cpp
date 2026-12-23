// CrythonNative - asset browser database (CAssetManager / CAsset / CAssetType).
#include "StdAfx.h"
#include "Bindings.h"

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetManager.h>
#include <AssetSystem/AssetType.h>
#include <AssetSystem/Browser/AssetBrowser.h>
#include <AssetSystem/Loader/AssetLoaderHelpers.h>
#include <CryString/StringUtils.h>
#include <PathUtils.h>

namespace CrythonNative
{
struct HAsset
{
	CryGUID guid;
};

namespace
{
CAssetManager& AssetManager()
{
	CN_MAIN_THREAD();
	CAssetManager* pAssets = CAssetManager::GetInstance();
	if (!pAssets)
		throw NotReadyError("asset manager is not available");
	return *pAssets;
}

CAsset* Resolve(const HAsset& handle)
{
	CAsset* pAsset = AssetManager().FindAssetById(handle.guid);
	if (!pAsset)
		throw InvalidHandleError("asset " + GuidToString(handle.guid) + " no longer exists");
	return pAsset;
}

std::string GamePath(const std::string& path)
{
	std::string result = PathUtil::ToGamePath(string(path.c_str())).c_str();
	for (char& c : result)
	{
		if (c == '\\')
			c = '/';
	}
	return result;
}

py::object AssetOrNone(CAsset* pAsset)
{
	if (!pAsset)
		return py::none();
	HAsset handle;
	handle.guid = pAsset->GetGUID();
	return py::cast(handle);
}

std::vector<std::string> ToStd(const std::vector<string>& values)
{
	std::vector<std::string> result;
	result.reserve(values.size());
	for (const string& value : values)
		result.emplace_back(value.c_str());
	return result;
}

const char* TypeName(const CAsset* pAsset)
{
	return (pAsset && pAsset->GetType()) ? pAsset->GetType()->GetTypeName() : "";
}

CAssetType* FindType(const std::string& typeName)
{
	CAssetType* pType = AssetManager().FindAssetType(typeName.c_str());
	if (!pType)
		throw py::key_error("unknown asset type '" + typeName + "' (see asset.get_types())");
	return pType;
}

py::list AssetsToPy(const std::vector<CAsset*>& assets)
{
	py::list result;
	for (CAsset* pAsset : assets)
	{
		if (pAsset)
			result.append(AssetOrNone(pAsset));
	}
	return result;
}
} // namespace

void RegisterAsset(py::module_& m)
{
	py::class_<HAsset>(m, "Asset", "Asset browser entry (resolved by asset GUID on every call).")
		.def_property_readonly("guid", [](const HAsset& h) { return GuidToString(h.guid); })
		.def_property_readonly("is_valid", [](const HAsset& h) { return AssetManager().FindAssetById(h.guid) != nullptr; })
		.def_property_readonly("name", [](const HAsset& h) { return Resolve(h)->GetName(); })
		.def_property_readonly("type_name", [](const HAsset& h) { return std::string(TypeName(Resolve(h))); })
		.def_property_readonly("folder", [](const HAsset& h) { return Resolve(h)->GetFolder(); })
		.def_property_readonly("metadata_file", [](const HAsset& h) { return Resolve(h)->GetMetadataFile(); },
		                       "The .cryasset path (asset-relative).")
		.def_property_readonly("files", [](const HAsset& h) { return ToStd(Resolve(h)->GetFiles()); }, "Data files (asset-relative).")
		.def_property_readonly("file", [](const HAsset& h) -> py::object
		{
			CAsset* pAsset = Resolve(h);
			return pAsset->GetFilesCount() ? py::cast(pAsset->GetFile(0)) : py::none();
		}, "First data file, e.g. the .cgf/.mtl/.dds path to use with editor/material APIs.")
		.def_property_readonly("source_file", [](const HAsset& h) -> py::object
		{
			CAsset* pAsset = Resolve(h);
			return pAsset->HasSourceFile() ? py::cast(pAsset->GetSourceFile()) : py::none();
		})
		.def_property_readonly("work_files", [](const HAsset& h) { return ToStd(Resolve(h)->GetWorkFiles()); })
		.def_property_readonly("details", [](const HAsset& h)
		{
			py::dict details;
			for (const auto& detail : Resolve(h)->GetDetails())
				details[py::cast(detail.first)] = detail.second;
			return details;
		}, "Type-specific details (triangle count, texture size, ...).")
		.def_property_readonly("dependencies", [](const HAsset& h)
		{
			py::list result;
			for (const SAssetDependencyInfo& dependency : Resolve(h)->GetDependencies())
				result.append(py::make_tuple(dependency.path, dependency.usageCount));
			return result;
		}, "[(path, usage_count)] of files this asset uses.")
		.def("get_reverse_dependencies", [](const HAsset& h)
		{
			py::list result;
			for (const auto& entry : AssetManager().GetReverseDependencies(*Resolve(h)))
				result.append(py::make_tuple(AssetOrNone(entry.first), entry.second));
			return result;
		}, "[(Asset, usage_count)] of assets that use this one.")
		.def_property_readonly("is_modified", [](const HAsset& h) { return Resolve(h)->IsModified(); })
		.def_property_readonly("is_writable", [](const HAsset& h) { return Resolve(h)->IsWritable(false); })
		.def_property_readonly("is_immutable", [](const HAsset& h) { return Resolve(h)->IsImmutable(); })
		.def_property_readonly("is_being_edited", [](const HAsset& h) { return Resolve(h)->IsBeingEdited(); })
		.def_property_readonly("can_be_edited", [](const HAsset& h) { return Resolve(h)->CanBeEdited(); })
		.def("edit", [](const HAsset& h) { Resolve(h)->Edit(); }, "Open the asset in its editor.")
		.def("reimport", [](const HAsset& h) { Resolve(h)->Reimport(); })
		.def("save", [](const HAsset& h) { Resolve(h)->Save(); })
		.def("reload", [](const HAsset& h) { Resolve(h)->Reload(); })
		.def("validate", [](const HAsset& h) { return Resolve(h)->Validate(); })
		.def("rename", [](const HAsset& h, const std::string& name) { return AssetManager().RenameAsset(Resolve(h), name.c_str()); },
		     py::arg("new_name"))
		.def("move_to", [](const HAsset& h, const std::string& folder)
		{
			std::vector<CAsset*> assets { Resolve(h) };
			AssetManager().MoveAssets(assets, GamePath(folder).c_str());
		}, py::arg("folder"), "Move to another asset folder (asset-relative or absolute).")
		.def("show_in_browser", [](const HAsset& h)
		{
			CAsset* pAsset = Resolve(h);
			IPane* pPane = GetIEditor()->CreateDockable("Asset Browser");
			if (pPane)
				static_cast<CAssetBrowser*>(pPane)->SelectAsset(*pAsset);
		}, "Open a new Asset Browser with this asset selected.")
		.def("__eq__", [](const HAsset& a, const HAsset& b) { return a.guid == b.guid; })
		.def("__hash__", [](const HAsset& h) { return std::hash<uint64>()(h.guid.hipart ^ h.guid.lopart); })
		.def("__repr__", [](const HAsset& h)
		{
			CN_MAIN_THREAD();
			CAsset* pAsset = CAssetManager::GetInstance() ? CAssetManager::GetInstance()->FindAssetById(h.guid) : nullptr;
			return pAsset ? "<Asset " + std::string(TypeName(pAsset)) + " '" + pAsset->GetMetadataFile().c_str() + "'>"
			              : "<Asset " + GuidToString(h.guid) + " (removed)>";
		});

	m.def("find", [](const std::string& path) { return AssetOrNone(AssetManager().FindAssetForFile(GamePath(path).c_str())); },
	      py::arg("path"), "Asset owning a data or .cryasset file (asset-relative or absolute path), or None.");

	m.def("get_by_guid", [](const std::string& guid) { return AssetOrNone(AssetManager().FindAssetById(GuidFromString(guid))); },
	      py::arg("guid"));

	m.def("get_assets", [](const std::string& typeName, const std::string& folder, const std::string& nameContains)
	{
		CAssetManager& assets = AssetManager();
		const CAssetType* pType = typeName.empty() ? nullptr : FindType(typeName);
		std::string folderFilter = folder.empty() ? std::string() : GamePath(folder);
		while (!folderFilter.empty() && folderFilter.back() == '/')
			folderFilter.pop_back();

		std::vector<CAsset*> result;
		auto visit = [&](CAsset* pAsset)
		{
			if (!folderFilter.empty())
			{
				const string& assetFolder = pAsset->GetFolder();
				if (strnicmp(assetFolder.c_str(), folderFilter.c_str(), folderFilter.size()) != 0)
					return;
				const char next = assetFolder.c_str()[folderFilter.size()];
				if (next != '\0' && next != '/')
					return;
			}
			if (!nameContains.empty() && !CryStringUtils::stristr(pAsset->GetName().c_str(), nameContains.c_str()))
				return;
			result.push_back(pAsset);
		};
		if (pType)
			assets.ForeachAssetOfType(pType, visit);
		else
			assets.ForeachAsset(visit);
		return AssetsToPy(result);
	}, py::arg("type") = "", py::arg("folder") = "", py::arg("name_contains") = "",
	"Assets filtered by type name ('Mesh', 'Material', 'Texture', 'Level', ...), folder\n"
	"(recursive, asset-relative or absolute) and a case-insensitive name substring.");

	m.def("get_asset_count", [](const std::string& typeName)
	{
		CAssetManager& assets = AssetManager();
		return typeName.empty() ? assets.GetAssetsCount() : assets.GetAssetsOfTypeCount(FindType(typeName));
	}, py::arg("type") = "");

	m.def("get_types", []()
	{
		py::list result;
		for (CAssetType* pType : AssetManager().GetAssetTypes())
		{
			if (!pType)
				continue;
			py::dict info;
			info["name"] = ToPyStr(pType->GetTypeName());
			info["ui_name"] = ToPyStr(pType->GetUiTypeName());
			info["extension"] = ToPyStr(pType->GetFileExtension());
			info["can_be_created"] = pType->CanBeCreated();
			info["can_be_edited"] = pType->CanBeEdited();
			result.append(info);
		}
		return result;
	});

	m.def("is_scanning", []() { return AssetManager().IsScanning(); }, "True while the initial asset scan runs.");

	m.def("import_file", [](const std::string& sourceFile, const std::string& outputFolder, const std::string& typeName, const std::string& assetName)
	{
		CAssetType* pType = FindType(typeName);
		const std::vector<CAsset*> imported = pType->Import(string(sourceFile.c_str()), string(GamePath(outputFolder).c_str()), string(assetName.c_str()));
		return AssetsToPy(imported);
	}, py::arg("source_file"), py::arg("output_folder"), py::arg("type"), py::arg("asset_name") = "",
	"Import a source file (e.g. FBX as type 'Mesh') into an asset folder without dialogs. Returns new Assets.");

	m.def("refresh", [](py::object paths)
	{
		std::vector<string> metadata;
		auto add = [&](const std::string& path)
		{
			std::string gamePath = GamePath(path);
			const size_t length = gamePath.size();
			if (length < 9 || stricmp(gamePath.c_str() + length - 9, ".cryasset") != 0)
				gamePath += ".cryasset";
			metadata.emplace_back(gamePath.c_str());
		};
		if (py::isinstance<py::str>(paths))
			add(paths.cast<std::string>());
		else
			for (py::handle item : paths)
				add(py::str(item).cast<std::string>());

		std::vector<CAsset*> loaded = AssetLoader::CAssetFactory::LoadAssetsFromMetadataFiles(metadata);
		std::vector<CAsset*> valid;
		for (CAsset* pAsset : loaded)
		{
			if (pAsset)
				valid.push_back(pAsset);
		}
		std::vector<CryGUID> guids;
		for (CAsset* pAsset : valid)
			guids.push_back(pAsset->GetGUID());
		AssetManager().MergeAssets(valid);

		py::list result;
		for (const CryGUID& guid : guids)
			result.append(AssetOrNone(AssetManager().FindAssetById(guid)));
		return result;
	}, py::arg("paths"),
	"Load/refresh assets from .cryasset files written outside the editor so they show up immediately\n"
	"(data paths get '.cryasset' appended). Returns the Assets.");

	m.def("open_browser", [](py::object select)
	{
		CN_MAIN_THREAD();
		IPane* pPane = GetIEditor()->CreateDockable("Asset Browser");
		if (pPane && !select.is_none())
			static_cast<CAssetBrowser*>(pPane)->SelectAsset(GamePath(select.cast<std::string>()).c_str());
		return pPane != nullptr;
	}, py::arg("select") = py::none(), "Open a new Asset Browser, optionally selecting a path.");
}

} // namespace CrythonNative
