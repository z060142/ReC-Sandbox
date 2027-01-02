// MmdCore - PMX 2.0 / 2.1 data model. Values are stored exactly as in the file (MMD space, MMD
// units); strings are UTF-8. Conversion to CRYENGINE space happens later (CoordSpace).
#pragma once

#include "Diagnostics.h"
#include "Math.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

enum class PmxWeightType : std::uint8_t
{
	BDEF1 = 0,
	BDEF2 = 1,
	BDEF4 = 2,
	SDEF  = 3,
	QDEF  = 4,
};

struct PmxVertex
{
	Vec3                position;
	Vec3                normal;
	Vec2                uv;
	std::array<Vec4, 4> additionalUv{};
	PmxWeightType       weightType = PmxWeightType::BDEF1;
	std::int32_t        bones[4] = { -1, -1, -1, -1 };
	float               weights[4] = { 0, 0, 0, 0 };
	Vec3                sdefC, sdefR0, sdefR1;
	float               edgeScale = 1.0f;
};

enum PmxMaterialFlags : std::uint8_t
{
	PMX_MTL_DOUBLE_SIDED   = 0x01,
	PMX_MTL_GROUND_SHADOW  = 0x02,
	PMX_MTL_CAST_SHADOW    = 0x04, //!< "draw to self-shadow map"
	PMX_MTL_RECEIVE_SHADOW = 0x08,
	PMX_MTL_EDGE           = 0x10,
	PMX_MTL_VERTEX_COLOR   = 0x20, //!< PMX 2.1
	PMX_MTL_POINT_DRAW     = 0x40, //!< PMX 2.1
	PMX_MTL_LINE_DRAW      = 0x80, //!< PMX 2.1
};

struct PmxMaterial
{
	std::string  name, nameEn;
	Vec4         diffuse;  //!< rgb + alpha
	Vec3         specular;
	float        specularPower = 0.0f;
	Vec3         ambient;
	std::uint8_t flags = 0;
	Vec4         edgeColor;
	float        edgeSize = 0.0f;
	std::int32_t textureIndex = -1;
	std::int32_t sphereTextureIndex = -1;
	std::uint8_t sphereMode = 0;  //!< 0 none, 1 multiply (sph), 2 add (spa), 3 sub-texture
	std::uint8_t sharedToon = 0;  //!< 1: toonIndex is the shared toon 0..9 (toon01.bmp..toon10.bmp)
	std::int32_t toonIndex = -1;  //!< texture index, or shared toon number
	std::string  memo;
	std::int32_t indexCount = 0;  //!< number of vertex indices (3 per triangle)
};

enum PmxBoneFlags : std::uint16_t
{
	PMX_BONE_TAIL_IS_BONE      = 0x0001,
	PMX_BONE_ROTATABLE         = 0x0002,
	PMX_BONE_MOVABLE           = 0x0004,
	PMX_BONE_VISIBLE           = 0x0008,
	PMX_BONE_OPERABLE          = 0x0010,
	PMX_BONE_IK                = 0x0020,
	PMX_BONE_APPEND_LOCAL      = 0x0080,
	PMX_BONE_APPEND_ROTATE     = 0x0100,
	PMX_BONE_APPEND_TRANSLATE  = 0x0200,
	PMX_BONE_FIXED_AXIS        = 0x0400,
	PMX_BONE_LOCAL_AXIS        = 0x0800,
	PMX_BONE_AFTER_PHYSICS     = 0x1000,
	PMX_BONE_EXTERNAL_PARENT   = 0x2000,
};

struct PmxIkLink
{
	std::int32_t bone = -1;
	bool         hasLimits = false;
	Vec3         lowerLimit; //!< radians
	Vec3         upperLimit; //!< radians
};

struct PmxBone
{
	std::string            name, nameEn;
	Vec3                   position;
	std::int32_t           parent = -1;
	std::int32_t           layer = 0;
	std::uint16_t          flags = 0;
	std::int32_t           tailBone = -1; //!< if PMX_BONE_TAIL_IS_BONE
	Vec3                   tailOffset;    //!< otherwise
	std::int32_t           appendParent = -1;
	float                  appendRatio = 0.0f;
	Vec3                   fixedAxis;
	Vec3                   localAxisX, localAxisZ;
	std::int32_t           externalKey = 0;
	std::int32_t           ikTarget = -1;
	std::int32_t           ikLoopCount = 0;
	float                  ikLimitAngle = 0.0f; //!< radians
	std::vector<PmxIkLink> ikLinks;
};

enum class PmxMorphType : std::uint8_t
{
	Group = 0,
	Vertex = 1,
	Bone = 2,
	Uv = 3,
	Uv1 = 4,
	Uv2 = 5,
	Uv3 = 6,
	Uv4 = 7,
	Material = 8,
	Flip = 9,
	Impulse = 10,
};

const char* MorphTypeName(PmxMorphType t);

struct PmxGroupOffset    { std::int32_t morph = -1; float weight = 0.0f; };  // group and flip
struct PmxVertexOffset   { std::int32_t vertex = -1; Vec3 offset; };
struct PmxBoneOffset     { std::int32_t bone = -1; Vec3 translation; Quat rotation; };
struct PmxUvOffset       { std::int32_t vertex = -1; Vec4 offset; };
struct PmxMaterialOffset
{
	std::int32_t material = -1; //!< -1: all materials
	std::uint8_t operation = 0; //!< 0 multiply, 1 add
	Vec4         diffuse;
	Vec3         specular;
	float        specularPower = 0.0f;
	Vec3         ambient;
	Vec4         edgeColor;
	float        edgeSize = 0.0f;
	Vec4         textureTint, sphereTint, toonTint;
};
struct PmxImpulseOffset  { std::int32_t rigidBody = -1; std::uint8_t local = 0; Vec3 velocity; Vec3 torque; };

struct PmxMorph
{
	std::string                    name, nameEn;
	std::uint8_t                   panel = 0;
	PmxMorphType                   type = PmxMorphType::Vertex;
	std::vector<PmxGroupOffset>    groupOffsets;    //!< Group, Flip
	std::vector<PmxVertexOffset>   vertexOffsets;   //!< Vertex
	std::vector<PmxBoneOffset>     boneOffsets;     //!< Bone
	std::vector<PmxUvOffset>       uvOffsets;       //!< Uv, Uv1..Uv4
	std::vector<PmxMaterialOffset> materialOffsets; //!< Material
	std::vector<PmxImpulseOffset>  impulseOffsets;  //!< Impulse

	std::size_t OffsetCount() const
	{
		return groupOffsets.size() + vertexOffsets.size() + boneOffsets.size() + uvOffsets.size() + materialOffsets.size() + impulseOffsets.size();
	}
};

struct PmxDisplayFrameElement
{
	std::uint8_t isMorph = 0; //!< 0 bone, 1 morph
	std::int32_t index = -1;
};

struct PmxDisplayFrame
{
	std::string                         name, nameEn;
	std::uint8_t                        special = 0;
	std::vector<PmxDisplayFrameElement> elements;
};

struct PmxRigidBody
{
	std::string   name, nameEn;
	std::int32_t  bone = -1;
	std::uint8_t  group = 0;
	std::uint16_t noCollisionMask = 0;
	std::uint8_t  shape = 0; //!< 0 sphere, 1 box, 2 capsule
	Vec3          size;
	Vec3          position;
	Vec3          rotation;  //!< radians, Euler as stored
	float         mass = 0.0f;
	float         linearDamping = 0.0f;
	float         angularDamping = 0.0f;
	float         restitution = 0.0f;
	float         friction = 0.0f;
	std::uint8_t  mode = 0; //!< 0 bone-follow, 1 physics, 2 physics + bone alignment
};

struct PmxJoint
{
	std::string  name, nameEn;
	std::uint8_t type = 0; //!< 0 spring 6DOF (2.0); 2.1 adds 1..5
	std::int32_t rigidBodyA = -1, rigidBodyB = -1;
	Vec3         position, rotation;
	Vec3         positionMin, positionMax;
	Vec3         rotationMin, rotationMax;
	Vec3         springPosition, springRotation;
};

struct PmxSoftBodyAnchor
{
	std::int32_t rigidBody = -1;
	std::int32_t vertex = -1;
	std::uint8_t nearMode = 0;
};

struct PmxSoftBody
{
	std::string                    name, nameEn;
	std::uint8_t                   shape = 0;
	std::int32_t                   material = -1;
	std::uint8_t                   group = 0;
	std::uint16_t                  noCollisionMask = 0;
	std::uint8_t                   flags = 0;
	std::int32_t                   bendingLinkDistance = 0;
	std::int32_t                   clusterCount = 0;
	float                          totalMass = 0.0f;
	float                          collisionMargin = 0.0f;
	std::int32_t                   aeroModel = 0;
	std::array<float, 12>          config{};      //!< VCF DP DG LF PR VC DF MT CHR KHR SHR AHR
	std::array<float, 6>           cluster{};     //!< SRHR_CL SKHR_CL SSHR_CL SR_SPLT_CL SK_SPLT_CL SS_SPLT_CL
	std::array<std::int32_t, 4>    iteration{};   //!< V_IT P_IT D_IT C_IT
	std::array<float, 3>           materialParams{}; //!< LST AST VST
	std::vector<PmxSoftBodyAnchor> anchors;
	std::vector<std::int32_t>      pinnedVertices;
};

struct PmxHeader
{
	float        version = 2.0f;
	std::uint8_t encoding = 0; //!< 0 UTF-16LE, 1 UTF-8
	std::uint8_t additionalUvCount = 0;
	std::uint8_t vertexIndexSize = 4;
	std::uint8_t textureIndexSize = 4;
	std::uint8_t materialIndexSize = 4;
	std::uint8_t boneIndexSize = 4;
	std::uint8_t morphIndexSize = 4;
	std::uint8_t rigidBodyIndexSize = 4;
	std::uint8_t pmd = 0; //!< 1: read from a PMD 1.0 file (ParsePmd), version is then 1.0
};

struct PmxModel
{
	PmxHeader                    header;
	std::string                  name, nameEn, comment, commentEn;
	std::vector<PmxVertex>       vertices;
	std::vector<std::uint32_t>   indices; //!< 3 per triangle, as stored (MMD winding)
	std::vector<std::string>     textures; //!< paths as stored (UTF-8, backslashes kept)
	std::vector<PmxMaterial>     materials;
	std::vector<PmxBone>         bones;
	std::vector<PmxMorph>        morphs;
	std::vector<PmxDisplayFrame> displayFrames;
	std::vector<PmxRigidBody>    rigidBodies;
	std::vector<PmxJoint>        joints;
	std::vector<PmxSoftBody>     softBodies; //!< PMX 2.1 only
};

//! Parses a complete PMX file. Structural errors (truncation, bad indices that make the data
//! unusable) are returned as Error; recoverable oddities go to the listener as warnings.
Expected<PmxModel> ParsePmx(const std::uint8_t* data, std::size_t size, IConvertListener* listener);
//! Reads a PMX or a PMD file (chosen by the file's signature, not its extension).
Expected<PmxModel> LoadPmxFile(const std::string& utf8Path, IConvertListener* listener);

//! parses a PMD 1.0 file into the same model (see PmdReader.cpp for the mapping). Only the sections up to the
//! display lists are required; English names, toon list and physics are optional, unknown trailing data is ignored.
Expected<PmxModel> ParsePmd(const std::uint8_t* data, std::size_t size, IConvertListener* listener);
bool               IsPmdData(const std::uint8_t* data, std::size_t size);

} // namespace mmd
