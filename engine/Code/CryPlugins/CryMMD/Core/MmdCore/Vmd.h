// MmdCore - VMD (MikuMikuDance motion) data model. Values are stored exactly as in the file (MMD
// space, MMD units, keys in file order); names are UTF-8 decoded from Shift-JIS.
#pragma once

#include "Diagnostics.h"
#include "Math.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

struct VmdBoneKey
{
	std::string  name;          //!< UTF-8 (from a 15-byte Shift-JIS field)
	std::uint32_t frame = 0;
	Vec3         position;      //!< translation relative to the bind offset, MMD units
	Quat         rotation;      //!< (x, y, z, w) as stored, MMD space
	std::uint8_t interpolation[64] = {};
};

struct VmdMorphKey
{
	std::string   name;
	std::uint32_t frame = 0;
	float         weight = 0.0f;
};

struct VmdCameraKey
{
	std::uint32_t frame = 0;
	float         distance = 0.0f;
	Vec3          position;
	Vec3          rotation; //!< radians, Euler as stored
	std::uint8_t  interpolation[24] = {};
	std::uint32_t fov = 0;  //!< degrees
	std::uint8_t  orthographic = 0;
};

struct VmdLightKey
{
	std::uint32_t frame = 0;
	Vec3          color;
	Vec3          direction;
};

struct VmdShadowKey
{
	std::uint32_t frame = 0;
	std::uint8_t  mode = 0;
	float         distance = 0.0f;
};

struct VmdIkState
{
	std::string name; //!< IK bone name (from a 20-byte Shift-JIS field)
	bool        enabled = true;
};

struct VmdShowIkKey
{
	std::uint32_t           frame = 0;
	std::uint8_t            show = 1;
	std::vector<VmdIkState> ik;
};

enum VmdSection : std::uint32_t
{
	VMD_SECTION_BONE   = 0x01,
	VMD_SECTION_MORPH  = 0x02,
	VMD_SECTION_CAMERA = 0x04,
	VMD_SECTION_LIGHT  = 0x08,
	VMD_SECTION_SHADOW = 0x10,
	VMD_SECTION_SHOWIK = 0x20,
};

struct VmdMotion
{
	std::string                header;    //!< "Vocaloid Motion Data 0002" or "Vocaloid Motion Data file"
	int                        version = 2; //!< 1: 10-byte model name, 2: 20-byte model name
	std::string                modelName; //!< UTF-8
	std::uint32_t              sections = 0; //!< VmdSection bits of the sections present in the file
	std::vector<VmdBoneKey>    bones;
	std::vector<VmdMorphKey>   morphs;
	std::vector<VmdCameraKey>  cameras;
	std::vector<VmdLightKey>   lights;
	std::vector<VmdShadowKey>  shadows;
	std::vector<VmdShowIkKey>  showIk;
	std::size_t                undecodableNames = 0; //!< names that were not valid Shift-JIS

	//! Largest frame over bone, morph and camera keys (the convention of tools/vmdinfo.py).
	std::uint32_t LastFrameAll() const;
	//! Largest frame over bone, morph and show/IK keys: the length of the body motion.
	std::uint32_t LastFrameBody() const;
};

//! Parses a complete VMD file. Every section after the bone section is optional (older files end
//! early); a section cut in the middle is an error. Trailing bytes after the last section are reported
//! as a warning.
Expected<VmdMotion> ParseVmd(const std::uint8_t* data, std::size_t size, IConvertListener* listener);
Expected<VmdMotion> LoadVmdFile(const std::string& utf8Path, IConvertListener* listener);

//! A VPD pose (MmdCore/Vpd.h) as a motion that holds the pose: every bone and morph of the pose gets the same key at frame 0
//! and at frame kPoseHoldFrames, so the whole dance path (bind, IK / append solve, bake, hold frame, physics at
//! runtime) is reused unchanged. header = "Vocaloid Pose Data file", modelName = the pose's parent file name.
constexpr std::uint32_t kPoseHoldFrames = 30;
Expected<VmdMotion> ParseVpdAsMotion(const std::uint8_t* data, std::size_t size, IConvertListener* listener);
Expected<VmdMotion> LoadVpdFile(const std::string& utf8Path, IConvertListener* listener);

} // namespace mmd
