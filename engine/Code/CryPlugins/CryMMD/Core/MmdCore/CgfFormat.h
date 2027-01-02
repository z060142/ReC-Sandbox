// Derived from CRYENGINE 5.7.1 source (CryCommon/Cry3DEngine/CGF/CryHeaders.h, Crytek). This file is covered by
// the CRYENGINE licence, not by the MIT License of the rest of CryMMD.
// MmdCore - compiled CRYENGINE 5.7 chunk-file structures (.chr / .skin), byte-exact.
//
// Layouts follow Code/CryEngine/CryCommon/Cry3DEngine/CGF/CryHeaders.h and
// Cry3DEngine/CGF/ChunkFileComponents.h; sizes were checked against real RC 5.7.1 output.
// We write our own small writer instead of compiling
// CChunkFile / CSaverCGF in: those need CContentCGF, CMesh and most of CryCommon (platform.h,
// smart pointers, CryString, ISystem), which would cost far more shims than the ~300 lines here.
#pragma once

#include <cstdint>

namespace mmd
{
namespace cgf
{

enum ChunkType : std::uint16_t
{
	ChunkType_Mesh                    = 0x1000,
	ChunkType_Node                    = 0x100B,
	ChunkType_Controller              = 0x100D,
	ChunkType_Timing                  = 0x100E,
	ChunkType_MtlName                 = 0x1014,
	ChunkType_ExportFlags             = 0x1015,
	ChunkType_DataStream              = 0x1016,
	ChunkType_MeshSubsets             = 0x1017,
	ChunkType_CompiledBones           = 0x2000,
	ChunkType_CompiledPhysicalBones   = 0x2001,
	ChunkType_CompiledPhysicalProxies = 0x2003,
	ChunkType_CompiledMorphTargets    = 0x2002,
	ChunkType_CompiledIntFaces        = 0x2004,
	ChunkType_CompiledIntSkinVertices = 0x2005,
	ChunkType_CompiledExt2IntMap      = 0x2006,
	ChunkType_MotionParameters        = 0x3002,
};

enum StreamType : std::int32_t
{
	CGF_STREAM_POSITIONS   = 0,
	CGF_STREAM_NORMALS     = 1,
	CGF_STREAM_TEXCOORDS   = 2,
	CGF_STREAM_COLORS      = 3,
	CGF_STREAM_INDICES     = 5,
	CGF_STREAM_TANGENTS    = 6,
	CGF_STREAM_BONEMAPPING = 9,
	CGF_STREAM_COUNT       = 16,
};

constexpr std::int32_t PHYS_GEOM_TYPE_DEFAULT = 0x1000;

#pragma pack(push, 4)

struct FileHeader0746
{
	char          signature[4]; // "CrCh"
	std::uint32_t version;      // 0x746
	std::uint32_t chunkCount;
	std::uint32_t chunkTableOffset;
};
static_assert(sizeof(FileHeader0746) == 16, "FileHeader0746");

struct ChunkTableEntry0746
{
	std::uint16_t type;
	std::uint16_t version;
	std::uint32_t id;
	std::uint32_t size;
	std::uint32_t offsetInFile;
};
static_assert(sizeof(ChunkTableEntry0746) == 16, "ChunkTableEntry0746");

struct CryBonePhysicsComp
{
	std::int32_t nPhysGeom;
	std::int32_t flags;
	float        min[3];
	float        max[3];
	float        spring_angle[3];
	float        spring_tension[3];
	float        damping[3];
	float        framemtx[3][3];
};
static_assert(sizeof(CryBonePhysicsComp) == 104, "CryBonePhysicsComp");

struct CryBoneDescDataComp
{
	std::uint32_t      controllerId;
	CryBonePhysicsComp phys[2];
	float              mass;
	float              defaultW2B[3][4]; // row-major 3x4
	float              defaultB2W[3][4];
	char               name[256];
	std::int32_t       limbId;
	std::int32_t       offsetParent;
	std::uint32_t      numChildren;
	std::int32_t       offsetChildren;
};
static_assert(sizeof(CryBoneDescDataComp) == 584, "CryBoneDescDataComp");

struct BoneEntity
{
	std::int32_t       boneId;
	std::int32_t       parentId;
	std::int32_t       nChildren;
	std::uint32_t      controllerId;
	char               prop[32];
	CryBonePhysicsComp phys;
};
static_assert(sizeof(BoneEntity) == 152, "BoneEntity");

struct IntSkinVertex
{
	float         obsolete0[3];
	float         pos[3];
	float         obsolete2[3];
	std::uint16_t boneIds[4];
	float         weights[4];
	std::uint8_t  color[4];
};
static_assert(sizeof(IntSkinVertex) == 64, "IntSkinVertex");

struct MorphTargetHeader
{
	std::uint32_t meshId;
	std::uint32_t nameLength; // including the terminating NUL
	std::uint32_t numIntVertices;
	std::uint32_t numExtVertices;
};
static_assert(sizeof(MorphTargetHeader) == 16, "MorphTargetHeader");

struct MorphTargetVertex
{
	std::uint32_t vertexId;
	float         delta[3];
};
static_assert(sizeof(MorphTargetVertex) == 16, "MorphTargetVertex");

struct MeshChunk0801
{
	enum { HAS_TEX_MAPPING_DENSITY = 0x2, HAS_EXTRA_WEIGHTS = 0x4, HAS_FACE_AREA = 0x8 };
	std::int32_t nFlags;
	std::int32_t nFlags2;
	std::int32_t nVerts;
	std::int32_t nIndices;
	std::int32_t nSubsets;
	std::int32_t nSubsetsChunkId;
	std::int32_t nVertAnimID;
	std::int32_t nStreamChunkID[16];
	std::int32_t nPhysicsDataChunkId[4];
	float        bboxMin[3];
	float        bboxMax[3];
	float        texMappingDensity;
	float        geometricMeanFaceArea;
	std::int32_t reserved[31];
};
static_assert(sizeof(MeshChunk0801) == 264, "MeshChunk0801");

struct MeshSubsetsHeader
{
	std::int32_t nFlags;
	std::int32_t nCount;
	std::int32_t reserved[2];
};
static_assert(sizeof(MeshSubsetsHeader) == 16, "MeshSubsetsHeader");

struct MeshSubset
{
	std::int32_t nFirstIndexId;
	std::int32_t nNumIndices;
	std::int32_t nFirstVertId;
	std::int32_t nNumVerts;
	std::int32_t nMatID;
	float        fRadius;
	float        vCenter[3];
};
static_assert(sizeof(MeshSubset) == 36, "MeshSubset");

struct DataStreamHeader
{
	std::int32_t nFlags;
	std::int32_t nStreamType;
	std::int32_t nCount;
	std::int32_t nElementSize;
	std::int32_t reserved[2];
};
static_assert(sizeof(DataStreamHeader) == 24, "DataStreamHeader");

struct MeshTangents
{
	std::int16_t tangent[4];   // xyz * 32767, w = handedness * 32767
	std::int16_t bitangent[4];
};
static_assert(sizeof(MeshTangents) == 16, "MeshTangents");

struct BoneMapping
{
	std::uint16_t boneIds[4];
	std::uint8_t  weights[4]; // sum 255
};
static_assert(sizeof(BoneMapping) == 12, "BoneMapping");

struct NodeChunk0824
{
	char         name[64];
	std::int32_t objectId;
	std::int32_t parentId;
	std::int32_t nChildren;
	std::int32_t matId;
	std::uint8_t obsoleteA[4];
	float        tm[4][4]; // row vectors, translation row in cm
	float        obsoleteB[3];
	float        obsoleteC[4];
	float        obsoleteD[3];
	std::int32_t posControllerId;
	std::int32_t rotControllerId;
	std::int32_t sclControllerId;
	std::int32_t propStrLen;
};
static_assert(sizeof(NodeChunk0824) == 204, "NodeChunk0824");

struct ExportFlags0001
{
	enum { CUSTOM_NORMALS = 0x4, WANT_F32_VERTICES = 0x8, EIGHT_WEIGHTS_PER_VERTEX = 0x10 };
	std::uint32_t flags;
	std::uint32_t rcVersion[4];
	char          rcVersionString[16];
	std::uint32_t assetAuthorTool;
	std::uint32_t authorToolVersion;
	std::uint32_t reserved[30];
};
static_assert(sizeof(ExportFlags0001) == 164, "ExportFlags0001");

// ---- animation (.caf), CryHeaders.h / CryAnimation/ControllerPQ.h, QuatQuantization.h

enum ControllerFormat : std::uint8_t
{
	eNoCompressQuat = 1, //!< 16 B: x, y, z, w floats (ECompressionFormat)
	eNoCompressVec3 = 2, //!< 12 B: x, y, z floats
};

enum KeyTimesFormat : std::uint8_t
{
	eF32    = 0,
	eUINT16 = 1, //!< frame number as uint16 (EKeyTimesFormat)
};

struct ControllerChunk0832
{
	enum { VERSION = 0x0832 };
	enum { eKeyTimeRotation = 0, eKeyTimePosition = 1, eKeyTimeScale = 2 };
	std::uint32_t controllerId;
	std::uint16_t numRotationKeys;
	std::uint16_t numPositionKeys;
	std::uint16_t numScaleKeys;
	std::uint8_t  rotationFormat;
	std::uint8_t  rotationTimeFormat;
	std::uint8_t  positionFormat;
	std::uint8_t  positionKeysInfo;
	std::uint8_t  positionTimeFormat;
	std::uint8_t  scaleFormat;
	std::uint8_t  scaleKeysInfo;
	std::uint8_t  scaleTimeFormat;
	char          padding[2];
};
static_assert(sizeof(ControllerChunk0832) == 20, "ControllerChunk0832");

struct TimingChunk0919
{
	enum { VERSION = 0x0919 };
	std::int32_t numberOfSamples;
	float        samplesPerSecond;
	float        startTimeInSeconds;
};
static_assert(sizeof(TimingChunk0919) == 12, "TimingChunk0919");

struct QuatTComp
{
	float q[4]; //!< x, y, z, w
	float t[3];
};

struct MotionParams0925
{
	enum { VERSION = 0x0925 };
	enum { CA_ASSET_ADDITIVE = 0x1, CA_ASSET_CYCLE = 0x2 };
	std::uint32_t assetFlags;
	std::uint32_t compression;
	std::int32_t  ticksPerFrame;
	float         secsPerTick;
	std::int32_t  start;
	std::int32_t  end;
	float         moveSpeed, turnSpeed, assetTurn, distance, slope;
	QuatTComp     startLocation;
	QuatTComp     endLocation;
	float         lHeelStart, lHeelEnd, lToe0Start, lToe0End, rHeelStart, rHeelEnd, rToe0Start, rToe0End;
};
static_assert(sizeof(MotionParams0925) == 132, "MotionParams0925");

#pragma pack(pop)

} // namespace cgf
} // namespace mmd
