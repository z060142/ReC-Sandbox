// MmdCore - Sandbox asset metadata (.cryasset) and game-path helpers shared by the model and motion
// converters.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace mmd
{

std::string XmlEscape(const std::string& s);

//! Deterministic GUID from a string (two FNV-1a 64 hashes), formatted like the asset system's GUIDs.
std::string GuidFromString(const std::string& s);

//! Looks for "<...>/Assets/<rest>" below a folder holding a *.cryproject; returns "<rest>" or empty.
std::string DetectAssetDir(const std::string& outputDirUtf8);

//! <AssetMetadata> sidecar text; the GUID is derived from guidSeed (the game path).
std::string CryAssetXml(const std::string& type, const std::string& guidSeed, const std::vector<std::string>& files,
                        const std::vector<std::pair<std::string, std::string>>& details, const std::vector<std::string>& deps);

} // namespace mmd
