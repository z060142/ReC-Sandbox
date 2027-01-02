// MmdCore - writes compiled .chr / .skin chunk files (format 0x746) into memory.
#pragma once

#include "Character.h"
#include "Physics.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

class ChunkFileBuilder
{
public:
	//! Adds a chunk; returns its id (1-based, in insertion order).
	std::uint32_t Add(std::uint16_t type, std::uint16_t version, std::vector<std::uint8_t> data);
	std::vector<std::uint8_t> Build() const;

private:
	struct Chunk
	{
		std::uint16_t             type;
		std::uint16_t             version;
		std::uint32_t             id;
		std::vector<std::uint8_t> data;
	};
	std::vector<Chunk> m_chunks;
};

struct CgfMaterialInfo
{
	std::string              libraryName;      //!< MtlName chunk name = .mtl file stem (resolved next to the file)
	std::vector<std::string> subMaterialNames; //!< ASCII, PMX order
};

//! proxies: physical proxies (Physics.h BuildChrProxies); joints carrying one get CompiledBones.phys[0]
//! = (proxy id, locked limits) and BONE_ENTITY.prop = the primitive the engine fits to the mesh.
std::vector<std::uint8_t> WriteChrFile(const CeSkeleton& skel, const CgfMaterialInfo& mtl, const std::vector<ChrProxy>& proxies = {});
std::vector<std::uint8_t> WriteSkinFile(const CeSkeleton& skel, const CeSkin& skin, const CgfMaterialInfo& mtl);

//! stage: a static mesh (.cgf, no bones) from the render vertices of the given skins (a split skin's parts), concatenated
//! into one mesh node named `nodeName` (32-bit indices: no 16-bit internal-vertex limit for a static mesh). Bone mapping,
//! internal vertices and morphs of the skins are not written.
std::vector<std::uint8_t> WriteStaticMeshFile(const std::vector<CeSkin>& parts, const CgfMaterialInfo& mtl, const std::string& nodeName);

} // namespace mmd
