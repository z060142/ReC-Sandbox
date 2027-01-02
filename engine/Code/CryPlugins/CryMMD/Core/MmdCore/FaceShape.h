#pragma once
// face shadow shape for MmdShade: the converter finds the face skin
// (head bone, eye bones, materials), fits an ellipsoid to it in the head frame and bakes per PMX vertex a proxy normal, its
// blend weight (protrusions such as the nose keep the mesh normal) and an under-chin bias (neck only, never face skin;
// below the mouth the proxy keeps the ellipsoid front's normal, so the jaw shades only with its side). The skins carry it in the vertex
// colour (FaceShapeColor); MmdShade reads it. Only for MmdShade conversions: other outputs are unchanged.

#include "MmdCore/CgfFormat.h"
#include "MmdCore/Character.h"
#include "MmdCore/CoordSpace.h"
#include "MmdCore/Math.h"
#include "MmdCore/Pmx.h"

#include <string>
#include <vector>

namespace mmd
{

struct FaceShapeData
{
	bool                     ok = false;
	std::string              reason;            //!< why there is no face data (ok = false), else a one-line summary
	std::vector<int>         faceMaterials;     //!< PMX materials taken as face skin
	Vec3                     center;            //!< ellipsoid centre (CE model space, m)
	Vec3                     right, forward, up; //!< head frame (CE model space)
	Vec3                     radii;             //!< along right, forward, up (m)
	std::vector<Vec3>        proxy;             //!< per PMX vertex: proxy normal (CE model space) of every face vertex, zero elsewhere
	std::vector<float>       weight;            //!< per PMX vertex: blend weight 0..1 toward the proxy
	std::vector<float>       chin;              //!< per PMX vertex: under-chin bias 0..1 (upper neck, not face-material vertices)
	std::size_t              faceVertices = 0, chinVertices = 0, protrudingVertices = 0;
};

//! faceMorphMaterial: materials a vertex morph moves (the converter's face skin). Never fails hard: ok = false with a reason.
FaceShapeData BuildFaceShape(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights, const CoordSpace& space,
                             const std::vector<bool>& faceMorphMaterial);

//! Fills skin.colors (one RGBA8 per render vertex, white = no data) from the face data; skins without any data are left alone.
//! Returns the number of vertices with data.
std::size_t ApplyFaceShapeColors(const FaceShapeData& face, CeSkin& skin);

//! The colour of one vertex: RG = proxy in the tangent frame (0.5 + 0.5 x; neutral when proxy is zero), B = 1 - chin, A = 1 - weight.
std::uint32_t FaceShapeColor(const Vec3& proxy, float weight, float chin, const cgf::MeshTangents& tangents);

// eyes for MmdShade: every vertex of an eye part (iris, pupil, eye white, eye highlights; not lashes or
// brows) carries, instead of the face data, the offset from the vertex to one fixed point of its eye (the eye's front centre) and
// that eye's shading normal, both in the vertex's tangent frame. MmdShade decodes it in the vertex shader, so every pixel of one
// eye evaluates the light and the shadows at the same point: no terminator or hair-shadow edge inside an eye.
struct EyeData
{
	bool              ok = false;
	std::string       reason;               //!< why there is no eye data (ok = false), else a one-line summary
	Vec3              point[2];             //!< per eye (0 = PMX left eye 左目, 1 = right): front centre (CE model space, m)
	Vec3              normal[2];            //!< per eye: shading normal (the face ellipsoid's at the eye, else the head's forward)
	std::vector<int>  side;                 //!< per PMX vertex: -1 = not an eye part, 0 / 1 = which eye
	std::vector<char> placed;               //!< per PMX vertex: 1 = found by place (an eye white in a face material), 0 = on the eye bones
	std::vector<char> surround;             //!< per PMX vertex: 1 = lash / lid line around an eye: kept out of the own shadow map
	std::vector<int>  materials;            //!< PMX materials with at least one eye vertex
	std::size_t       vertices = 0, byBones = 0, byPlace = 0, surroundVertices = 0;
};

//! Eye parts: vertices weighted to the eye bones (両目 / 左目 / 右目 and their children, >= 0.5) and, in materials without eye
//! weights, connected pieces weighted to the head that lie on an eye (eye whites drawn in a face material). Hair, lashes, brows,
//! tears by material name never. face: for the head frame and the ellipsoid normal (optional: ok = false gives the model's facing).
EyeData BuildEyeData(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights, const CoordSpace& space,
                     const FaceShapeData& face);

//! The colour of one eye vertex: offset (m, to the eye point), the eye's normal in the vertex's tangent frame and the placed flag
//! (MmdShade shades skin-coloured texels of placed pieces - the painted margin of an eye white - with the face), packed so that
//! B < 255 and A < 255 (no face colour has both; white = no data): value = ((ox 64 + oy) 64 + oz) 16200 + placed 8100 + nx 90 + ny,
//! with o = 6 bits over +-kEyeOffsetRange, n = octahedral 90 x 90; bytes A = v % 255, B = v / 255 % 255, R = v / 65025 % 256,
//! G = v / 16646400.
constexpr float kEyeOffsetRange = 0.06f;
std::uint32_t EyeColor(const Vec3& offset, const Vec3& normal, bool placed, const cgf::MeshTangents& tangents);

//! Writes the eye colours of the eye vertices of a skin (creates the colour stream, white elsewhere, if the skin had none) and the
//! neutral face datum (0x80, 0x80, 0xFF, 0xFF: proxy = mesh normal, weight 0) on eye-surround vertices without face data.
//! Returns the number of vertices written.
std::size_t ApplyEyeColors(const EyeData& eyes, const CoordSpace& space, const PmxModel& model, CeSkin& skin);

} // namespace mmd
