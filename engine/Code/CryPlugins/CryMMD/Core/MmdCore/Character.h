// MmdCore - the converted character in CRYENGINE terms (CE space, metres), ready to be written.
#pragma once

#include "CgfFormat.h"
#include "CoordSpace.h"
#include "Diagnostics.h"
#include "Naming.h"
#include "Pmx.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

struct CeJoint
{
	std::string   name;            //!< ASCII
	std::string   originalName;    //!< UTF-8 (PMX name, or the morph name for morph joints)
	NameSource    nameSource = NameSource::Fixed;
	int           parent = -1;     //!< joint index, -1 only for joint 0
	Vec3          bindPosition;    //!< CE space, metres
	Quat          bindRotation;    //!< CE model space; identity for every joint except sheet joints that need their
	                               //!< X axis along the bone (CA_PROW rows, Sheets in Physics.h)
	int           pmxBone = -1;    //!< PMX bone index, -1 for synthetic joints
	int           pmxMorph = -1;   //!< PMX morph index for morph pseudo-joints
	std::uint32_t controllerId = 0; //!< Crc32(name)
	std::string   syntheticKind;   //!< "" for root/bone/morph; "tip" (chain end), "collider" (extra proxy) or "anchor"
	                               //!< (grid strand anchor: parent of a PMX bone)
	int           syntheticParentBone = -1; //!< PMX bone the synthetic joint hangs from
	int           pmxBody = -1;    //!< PMX rigid body a synthetic collider joint carries
};

//! Joints the physics stage adds to the skeleton (Physics.h), and rope-safe names for physics bones.
struct ExtraJoint
{
	std::string name;
	std::string kind;          //!< "tip" or "collider"
	int         parentBone = -1; //!< PMX bone
	Vec3        bindPosition;  //!< CE, metres
	int         pmxBody = -1;
	Quat        bindRotation;  //!< CE model space (identity unless the joint continues an oriented sheet bone)
};

struct SkeletonExtras
{
	std::vector<std::pair<int, std::string>> renames; //!< PMX bone -> ASCII joint name
	std::vector<ExtraJoint>                  joints;  //!< appended after the PMX children of their parent
	std::vector<std::pair<int, std::string>> reparent; //!< PMX bone -> extra joint that becomes its parent
	std::vector<std::pair<int, Quat>>        rotations; //!< PMX bone -> CE bind rotation (default identity)
	//! PMX bones placed first among their siblings - a CA_PROW row updates only its joint's first child
	//! (AttachmentPRow.cpp), so a sheet column's next row must be that child
	std::vector<int>                         leadChildren;
};

struct CeSkeleton
{
	std::vector<CeJoint> joints;            //!< [0] = mmd_root, then bones and morph joints in the engine's canonical
	                                        //!< hierarchy order (Skeleton.cpp): siblings consecutive, parents first
	std::vector<int>     pmxBoneToJoint;    //!< PMX bone index -> joint index
	std::vector<int>     pmxMorphToJoint;   //!< PMX morph index -> joint index or -1
	std::vector<std::string> morphAsciiNames; //!< PMX morph index -> ASCII morph id ("" if not a vertex morph)
	std::vector<NameSource>  morphNameSources;
};

//! Per PMX vertex: influences after SDEF/QDEF fallback, merge, sort, normalise and quantise.
struct VertexWeights
{
	int           count = 0;
	std::uint16_t joints[4] = { 0, 0, 0, 0 };
	float         weights[4] = { 0, 0, 0, 0 }; //!< normalised floats (IntSkinVertex)
	std::uint8_t  quantised[4] = { 0, 0, 0, 0 }; //!< sum exactly 255 (BONEMAPPING)
	bool          unweighted = false;           //!< no valid influence; bound to joint 0
};

struct CeSubset
{
	int   pmxMaterial = -1;
	int   firstIndex = 0, numIndices = 0;
	int   firstVertex = 0, numVertices = 0;
	Vec3  center;
	float radius = 0.0f;
};

struct CeMorphFrame
{
	std::string ascii;      //!< frame name without the '#' prefix; joint = ascii + "_blendWeightVertex"
	int         pmxMorph = -1;
	bool        texCoords = false; //!< UV morph - name '$' + ascii, vertex value = (du, dv, 0) in CE texture space
	std::vector<cgf::MorphTargetVertex> intVertices;
	std::vector<cgf::MorphTargetVertex> extVertices;
};

struct CeSkin
{
	std::string name;                   //!< file stem, e.g. "MyModel_body"
	std::string role;                   //!< "body", "face", "sheet" (VCloth render skin) or "sim" (VCloth sim skin)
	std::string sheetKey;               //!< sheet / sim skins: the sheet's parameter-file key
	std::string sheetName;              //!< sheetextra skins: the sheet's name (attachment mmdclothx_<sheetName>)
	int         part = 0;               //!< 1..partCount when the skin was split at the internal-vertex limit, else 0
	int         partCount = 1;
	std::string baseName;               //!< the unsplit name (name without the part number)
	std::string partId;                 //!< a PMX hide-morph part (HideParts.h): attachment "mmdpart_<partId>[_face]"
	std::size_t droppedEmptyMorphFrames = 0; //!< morph frames left out of this part (no vertex of the morph in it)
	std::vector<int> materials;         //!< PMX material indices in this skin, PMX order

	// internal (one per PMX vertex used by the skin)
	std::vector<std::uint32_t>      intToPmx;
	std::vector<cgf::IntSkinVertex> intVertices;
	std::vector<std::array<std::uint16_t, 3>> intFaces;

	// external (render) vertices
	std::vector<std::uint32_t>     extToInt;
	std::vector<std::uint32_t>     extToPmx;
	std::vector<Vec3>              positions;
	std::vector<Vec3>              normals;
	std::vector<Vec2>              texcoords;
	std::vector<cgf::MeshTangents> tangents;
	std::vector<cgf::BoneMapping>  boneMapping;
	std::vector<std::uint32_t>     indices;
	std::vector<CeSubset>          subsets;
	std::vector<CeMorphFrame>      morphs;
	std::vector<std::uint32_t>     colors;            //!< optional colour stream (RGBA bytes, little endian); sim skins
	Vec3                           bboxMin, bboxMax;

	// statistics for the report
	std::size_t tangentSplitVertices = 0;   //!< extra ext vertices caused by differing tangent frames
	std::size_t materialSplitVertices = 0;  //!< extra ext vertices caused by one PMX vertex in several subsets
	std::size_t multiBoneVertices = 0;      //!< int vertices with more than one influence
	std::size_t morphedMultiBoneVertices = 0;
	std::size_t zeroDeltaMorphEntries = 0;  //!< PMX morph entries skipped because the offset is exactly 0
	std::size_t mergedDuplicateMorphEntries = 0;
	std::string tangentError;               //!< non-empty if the engine tangent code reported an error
	std::size_t simNonManifoldDropped = 0;  //!< sim skins: triangles left out to keep every edge on at most 2 triangles
	std::size_t simLoosePiecesDropped = 0;  //!< sim skins: triangles of pieces without a pinned vertex (left to the render skin)
	std::size_t simLayerTrianglesWrapped = 0; //!< sim skins: triangles of pieces lying over another piece (render wrap only)
	std::size_t simLayersWrapped = 0;       //!< sim skins: number of such pieces
	int         simCageColumns = 0, simCageRows = 0; //!< sim skins built as a cage (0 = the welded render triangles)
};

//! Internal vertices one skin file may hold: the engine keeps a skin's ext->int map and internal faces
//! as uint16 (CGFContent.h CSkinningInfo::m_arrExt2IntMap, TFace) and its loader asserts that no ext->int entry is 0xffff
//! (CGFLoader.cpp ReadCompiledExt2IntMap), so the indices are 0..65534.
constexpr std::size_t kMaxSkinInternalVertices = 65535;

//! One part of a skin split at the internal-vertex limit.
struct SkinPartPlan
{
	std::vector<int>  materials;        //!< PMX materials with at least one triangle in the part, PMX order
	std::vector<char> keep;             //!< per PMX triangle (index / 3): written in this part
	std::size_t       internalVertices = 0;
	std::size_t       triangles = 0;
};

struct SkinSplitPlan
{
	std::size_t               internalVertices = 0; //!< distinct PMX vertices of the whole skin
	std::size_t               limit = kMaxSkinInternalVertices;
	std::vector<SkinPartPlan> parts;                //!< one part = no split (its keep is empty)
	std::vector<int>          cutMaterials;         //!< materials whose triangles are spread over several parts
	std::size_t               cutVertices = 0;      //!< PMX vertices written in more than one part
};

//! Splits the triangles of `materials` (those kept by keepTriangle, if given) into parts of at most `limit` distinct
//! vertices. Materials that share a vertex stay together ("atoms"); atoms are packed greedily in PMX material order;
//! an atom above the limit is cut along the longest axis of its bounding box (triangle centroids, ties by triangle
//! index), and the vertices on the cut are written in both parts. Deterministic. One part (keep empty) when the skin fits.
SkinSplitPlan PlanSkinSplit(const PmxModel& model, const std::vector<int>& materials, const std::vector<char>* keepTriangle,
                            std::size_t limit = kMaxSkinInternalVertices);

//! Builds the skin as one file when it fits (exactly BuildSkin), else as the parts of PlanSkinSplit, named
//! name + "1".."N". Every part is built over all `materials` (tangent frames from one computation, so a vertex on a cut
//! gets the same frame in both parts) and keeps its triangles; morph frames without a vertex in a part are left out of it.
Expected<std::vector<CeSkin>> BuildSkinParts(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights,
                                             const CoordSpace& space, const std::vector<int>& materials, const std::vector<int>& morphs,
                                             bool flipV, const std::string& name, const std::string& role,
                                             const std::vector<char>* keepTriangle, SkinSplitPlan& plan,
                                             std::size_t limit = kMaxSkinInternalVertices);

struct ConvertOptions;

std::vector<VertexWeights> BuildVertexWeights(const PmxModel& model, const CeSkeleton& skel, IConvertListener* listener,
                                              std::size_t& sdefCount, std::size_t& qdefCount, std::size_t& unweightedCount,
                                              std::size_t& invalidBoneRefs);

//! joint name suffix of a material morph's weight joint ("<morph id>_mmdMaterial", child of mmd_root, weight = local t.x).
constexpr const char* kMaterialMorphJointSuffix = "_mmdMaterial";

//! a material morph gets a weight joint when at least one of its offsets names an existing material (or all, -1).
bool HasMaterialMorphJoint(const PmxModel& model, std::size_t morph);

//! Morph pseudo-joints: vertex morphs with morphHasFrame set ("_blendWeightVertex") and material morphs (HasMaterialMorphJoint).
Expected<CeSkeleton> BuildSkeleton(const PmxModel& model, const CoordSpace& space, const std::vector<bool>& morphHasFrame,
                                   IConvertListener* listener, const SkeletonExtras* extras = nullptr);

//! Builds one skin from the given PMX materials. morphs: vertex morphs that get a frame in this skin.
Expected<CeSkin> BuildSkin(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights,
                           const CoordSpace& space, const std::vector<int>& materials, const std::vector<int>& morphs,
                           bool flipV, const std::string& name, const std::string& role,
                           const std::vector<char>* keepTriangle = nullptr); //!< per PMX triangle (index / 3): keep it

//! VCloth simulation skin: the given PMX triangles welded at weldDistance (>= 1 mm, the engine weld rule, so the
//! engine's weld is the identity on load; larger values collapse bevel strips into which tiny links would go), one
//! vertex per position, colour stream red = 255 * (1 - pinWeight[pmx vertex]).
//! wrapOuterLayers: a connected piece that lies over another piece (a coat panel over the skirt, both on the sheet's bones)
//! is left out of the simulation; its render vertices wrap onto the piece below with their normal offset (the engine's
//! render-to-sim wrap, CharacterManager.cpp WrapRenderVertexToSimMesh), so the layers keep their order.
//! cage: instead of the welded triangles, a smooth closed grid around the sheet's vertical axis (columns x rows on the
//! inner layer's surface, from its top edge down to the lowest vertex of any layer) is simulated and every render vertex
//! wraps onto it. The wrap rebuilds a vertex from its nearest particle's triangle plus its offset along the interpolated
//! particle normals; on the pleated real skirt that rebuild is off by up to 30 cm at bind (1 mm bevel triangles, folds),
//! on the cage by < 1 cm. Each particle takes its skinning weights and pin from the nearest
//! inner-layer vertex (the top row from the nearest pinned one).
struct SimCageParams
{
	bool  enabled = false;
	int   columns = 32;
	float rowSpacing = 0.03f;   //!< m between rows along the longest column
	float surface = 0.25f;      //!< radius quantile of the inner layer per cell (0 = pleat valleys, 1 = crests)
};
Expected<CeSkin> BuildSimSkin(const PmxModel& model, const std::vector<VertexWeights>& weights, const CoordSpace& space,
                              const std::vector<std::size_t>& triangles, int material, const std::vector<float>& pinWeight,
                              bool flipV, const std::string& name, float weldDistance = 0.001f, bool wrapOuterLayers = true,
                              const SimCageParams& cage = SimCageParams());

//! how well a VCloth render mesh wraps onto its sim mesh, measured with the engine's own mapping
//! (CharacterManager.cpp WrapRenderVertexToSimMesh: nearest particle; a copy below 1 mm, else (s, t, h) on one of its triangles,
//! the last with s, t >= 0, else the first). Every frame the engine rebuilds p = p_i + s (p_j - p_i) + t (p_k - p_i) + h n: a vertex
//! with a large |s|, |t| (extrapolated far beyond its triangle) or a large h swings by that lever when the triangle turns - the
//! spikes of some hair meshes. extrap = max(|s|, |t|, |s + t|) (1 = on the triangle's edge).
struct VClothWrapStats
{
	std::size_t render = 0, sim = 0;
	std::size_t far = 0;        //!< render vertices with extrap > kFarExtrap or |h| > kFarHeight
	float       maxExtrap = 0.0f, maxHeight = 0.0f;
	static constexpr float kFarExtrap = 5.0f;
	static constexpr float kFarHeight = 0.05f;   //!< m
	//! a safe default: at most 1 % of the render vertices far (a measured cape: 0 of 6 456, extrap <= 4.0, |h| <= 3.4 cm;
	//! a measured spiky hair: 34 %)
	bool Safe() const { return render > 0 && sim > 0 && far * 100 <= render; }
};
VClothWrapStats MeasureVClothWrap(const std::vector<Vec3>& renderPositions, const std::vector<Vec3>& simPositions,
                                  const std::vector<std::uint32_t>& simIndices);

//! Engine tangent space (CTangentSpaceCalculation, Mikkelsen path with custom normals) for an
//! indexed triangle list; returns one packed frame per triangle corner (3 * triCount).
bool ComputeEngineTangents(const std::vector<Vec3>& positions, const std::vector<Vec3>& normals, const std::vector<Vec2>& uvs,
                           const std::vector<std::array<std::uint32_t, 3>>& triangles, std::vector<cgf::MeshTangents>& cornerTangents,
                           std::string& error);

} // namespace mmd
