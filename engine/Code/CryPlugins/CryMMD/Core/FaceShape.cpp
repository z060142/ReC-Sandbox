#include "MmdCore/FaceShape.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace mmd
{

namespace
{

std::string Lower(std::string s)
{
	for (char& c : s)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

bool Contains(const std::string& hay, std::initializer_list<const char*> needles)
{
	for (const char* n : needles)
		if (hay.find(n) != std::string::npos)
			return true;
	return false;
}

int FindBone(const PmxModel& model, std::initializer_list<const char*> jp, std::initializer_list<const char*> en)
{
	for (const char* n : jp)
		for (std::size_t b = 0; b < model.bones.size(); ++b)
			if (model.bones[b].name == n)
				return static_cast<int>(b);
	for (const char* n : en)
		for (std::size_t b = 0; b < model.bones.size(); ++b)
			if (Lower(model.bones[b].nameEn) == n)
				return static_cast<int>(b);
	return -1;
}

float Percentile(std::vector<float> v, float p)
{
	if (v.empty())
		return 0.0f;
	const std::size_t k = std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<float>(v.size() - 1) + 0.5f));
	std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
	return v[k];
}

float Smoothstep(float a, float b, float x)
{
	const float t = std::min(1.0f, std::max(0.0f, (x - a) / (b - a)));
	return t * t * (3.0f - 2.0f * t);
}

// Hair, eyes, brows, mouth interior and similar: never face skin even when weighted to the head (rigid hair caps, eyelashes)
bool ExcludedName(const std::string& lowerName)
{
	return Contains(lowerName, { "\xE9\xAB\xAA",                  // 髪
	                             "hair", "kami", "bang", "fringe", "\xE3\x82\xA2\xE3\x83\x9B\xE6\xAF\x9B", // アホ毛
	                             "\xE7\x9B\xAE", "eye", "\xE7\x9E\xB3", "hitomi", "pupil", "iris", // 目 瞳
	                             "\xE7\x9C\x89", "brow", "mayu", "\xE3\x81\xBE\xE3\x81\xA4", "lash", // 眉 まつ
	                             "\xE6\xAD\xAF", "teeth", "tooth", "\xE8\x88\x8C", "tongue", "\xE5\x8F\xA3\xE5\x86\x85", // 歯 舌 口内
	                             "\xE3\x83\x8F\xE3\x82\xA4\xE3\x83\xA9\xE3\x82\xA4\xE3\x83\x88", "highlight", // ハイライト
	                             "\xE6\xB6\x99", "tear", "hat", "\xE5\xB8\xBD", "glass", "\xE7\x9C\xBC\xE9\x8F\xA1" }); // 涙 帽 眼鏡
}

bool FaceName(const std::string& lowerName)
{
	return Contains(lowerName, { "\xE9\xA1\x94", "face", "kao", "\xE8\x82\x8C", "skin", "hada", "head", "\xE9\xA0\xAD" }); // 顔 肌 頭
}

} // namespace

FaceShapeData BuildFaceShape(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights, const CoordSpace& space,
                             const std::vector<bool>& faceMorphMaterial)
{
	FaceShapeData out;
	const std::size_t nv = model.vertices.size();
	out.proxy.assign(nv, Vec3());
	out.weight.assign(nv, 0.0f);
	out.chin.assign(nv, 0.0f);

	const int headBone = FindBone(model, { "\xE9\xA0\xAD" }, { "head" });   // 頭
	if (headBone < 0 || static_cast<std::size_t>(headBone) >= skel.pmxBoneToJoint.size() || skel.pmxBoneToJoint[static_cast<std::size_t>(headBone)] < 0)
	{
		out.reason = "no head bone (PMX name \xE9\xA0\xAD or English 'head'): face shape off, mesh normals";
		return out;
	}
	const int headJoint = skel.pmxBoneToJoint[static_cast<std::size_t>(headBone)];
	const Vec3 headPos = space.Position(model.bones[static_cast<std::size_t>(headBone)].position);

	// Head frame: up = model up (+Z), forward = horizontal direction from the head bone to the eyes (else the model's facing, +Y)
	const int eyeL = FindBone(model, { "\xE5\xB7\xA6\xE7\x9B\xAE" }, { "eye_l", "lefteye", "eye.l", "left eye" });   // 左目
	const int eyeR = FindBone(model, { "\xE5\x8F\xB3\xE7\x9B\xAE" }, { "eye_r", "righteye", "eye.r", "right eye" });  // 右目
	Vec3 up(0, 0, 1), forward(0, 1, 0);
	std::string frameNote = "forward = model facing";
	if (eyeL >= 0 && eyeR >= 0)
	{
		const Vec3 mid = (space.Position(model.bones[static_cast<std::size_t>(eyeL)].position) + space.Position(model.bones[static_cast<std::size_t>(eyeR)].position)) * 0.5f;
		Vec3 f = mid - headPos;
		f.z = 0;
		if (f.Length() > 0.003f && f.Normalized().Dot(Vec3(0, 1, 0)) > 0.5f)
		{
			forward = f.Normalized();
			frameNote = "forward = head to eyes";
		}
	}
	const Vec3 right = forward.Cross(up).Normalized();

	auto headWeight = [&](std::size_t v) {
		const VertexWeights& w = weights[v];
		float s = 0;
		for (int k = 0; k < w.count; ++k)
			if (w.joints[k] == headJoint)
				s += w.weights[k];
		return s;
	};

	// Face materials: mostly head-weighted vertices, not hair / eyes / mouth by name, and moved by a vertex morph or named as face / skin
	std::vector<std::size_t> firstIndex(model.materials.size() + 1, 0);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		firstIndex[m + 1] = firstIndex[m] + static_cast<std::size_t>(model.materials[m].indexCount);
	std::vector<char> inFace(nv, 0), inFaceMaterial(nv, 0), materialOfVertexIsHair(nv, 0);
	std::string names;
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const PmxMaterial& pm = model.materials[m];
		std::string key = Lower(pm.name + " " + pm.nameEn);
		if (pm.textureIndex >= 0 && static_cast<std::size_t>(pm.textureIndex) < model.textures.size())
			key += " " + Lower(model.textures[static_cast<std::size_t>(pm.textureIndex)]);
		const bool excluded = ExcludedName(Lower(pm.name + " " + pm.nameEn));
		if (Contains(key, { "\xE9\xAB\xAA", "hair" }))
			for (std::size_t i = firstIndex[m]; i < firstIndex[m + 1]; ++i)
				materialOfVertexIsHair[model.indices[i]] = 1;
		if (excluded || pm.indexCount == 0)
			continue;
		std::size_t total = 0, head = 0;
		for (std::size_t i = firstIndex[m]; i < firstIndex[m + 1]; ++i)
		{
			++total;
			head += headWeight(model.indices[i]) >= 0.5f ? 1u : 0u;
		}
		const bool morphMoved = m < faceMorphMaterial.size() && faceMorphMaterial[m];
		if (head * 10 < total * 6 || !(morphMoved || FaceName(key)))
			continue;
		out.faceMaterials.push_back(static_cast<int>(m));
		names += (names.empty() ? "" : ", ") + pm.name;
		for (std::size_t i = firstIndex[m]; i < firstIndex[m + 1]; ++i)
		{
			inFaceMaterial[model.indices[i]] = 1;
			if (headWeight(model.indices[i]) >= 0.5f)
				inFace[model.indices[i]] = 1;
		}
	}
	std::vector<std::size_t> faceVerts;
	for (std::size_t v = 0; v < nv; ++v)
		if (inFace[v])
			faceVerts.push_back(v);
	if (faceVerts.size() < 50)
	{
		out.reason = "no face skin found (materials mostly weighted to the head, moved by a vertex morph or named face / skin; " +
		             std::to_string(faceVerts.size()) + " vertices): face shape off, mesh normals";
		return out;
	}

	// Ellipsoid in the head frame: width and height from the face's extent, depth radius = half width, centre depth so the
	// cheek band (away from the nose and the outer rim) lies on it
	auto local = [&](std::size_t v) {
		const Vec3 p = space.Position(model.vertices[v].position) - headPos;
		return Vec3(p.Dot(right), p.Dot(forward), p.Dot(up));
	};
	std::vector<float> xs, zs;
	for (std::size_t v : faceVerts)
	{
		const Vec3 q = local(v);
		xs.push_back(q.x);
		zs.push_back(q.z);
	}
	const float x0 = Percentile(xs, 0.02f), x1 = Percentile(xs, 0.98f);
	const float z0 = Percentile(zs, 0.02f), z1 = Percentile(zs, 0.98f);
	const float a = 0.5f * (x1 - x0), c = 0.5f * (z1 - z0);
	const float cx = 0.5f * (x0 + x1), cz = 0.5f * (z0 + z1);
	if (a < 0.02f || c < 0.02f || a > 0.3f || c > 0.4f)
	{
		char b[200];
		std::snprintf(b, sizeof(b), "face skin extent %.1f x %.1f cm is not a face: face shape off, mesh normals", 200.0f * a, 200.0f * c);
		out.reason = b;
		return out;
	}
	const float rb = a;
	std::vector<float> centreY;
	for (std::size_t v : faceVerts)
	{
		const Vec3 q = local(v);
		const float xn = std::fabs(q.x - cx) / a, zn = (q.z - cz) / c;
		if (xn < 0.35f || xn > 0.75f || std::fabs(zn) > 0.45f)
			continue;
		const float r2 = 1.0f - xn * xn - zn * zn;
		if (r2 <= 0.05f)
			continue;
		centreY.push_back(q.y - rb * std::sqrt(r2));
	}
	if (centreY.size() < 10)
	{
		out.reason = "too few cheek vertices to place the head ellipsoid: face shape off, mesh normals";
		return out;
	}
	const float cy = Percentile(centreY, 0.5f);

	out.center = headPos + right * cx + forward * cy + up * cz;
	out.right = right;
	out.forward = forward;
	out.up = up;
	out.radii = Vec3(a, rb, c);

	// Per vertex: proxy normal, weight (protrusion keeps the mesh normal; faded out at the bottom rim and the back), chin bias
	for (std::size_t v = 0; v < nv; ++v)
	{
		const Vec3 q = local(v);
		const Vec3 e((q.x - cx) / a, (q.y - cy) / rb, (q.z - cz) / c);
		if (inFace[v])
		{
			// the nose keeps its mesh normal: outside the ellipsoid in the central band between the eyes and the mouth (the mouth,
			// lips and chin take the proxy: an anime chin sits in front of any ellipsoid, and its own normals are what made the
			// jaw patch)
			const float s = e.Length();
			const float noseBand = (1.0f - Smoothstep(0.18f, 0.3f, std::fabs(e.x))) * Smoothstep(-0.55f, -0.4f, e.z) * (1.0f - Smoothstep(0.15f, 0.3f, e.z));
			const float keep = 1.0f - noseBand * Smoothstep(1.02f, 1.1f, s);
			// faded only toward the back (ears, nape); the jawline and the underside of the chin keep the proxy (their mesh
			// normals point down and shaded the jaw on its own under a high sun)
			const float rim = Smoothstep(-0.55f, -0.2f, e.y);
			const float w = keep * rim;
			if (keep < 0.5f)
				++out.protrudingVertices;
			// the proxy is stored for every face vertex, also where the weight is 0 (nose, rim): MmdShade lets those darken
			// toward it but never lighten (no lit islands in the shade)
			{
				// proxy normal of the ellipsoid stretched vertically (x kVertical): the face's shading follows the side angle more
				// than the height, as painted faces do; the chin and forehead do not bend the terminator
				const float kVertical = 1.6f;
				// below kJawZ the normal is the one of the ellipsoid's front at kJawZ for the same side position (no
				// downward turn toward the jaw): the lower face, jawline and chin go into shade only with their side of the face
				const float kJawZ = -0.35f;
				Vec3 g = e;
				if (g.z < kJawZ)
				{
					g.z = kJawZ;
					g.y = std::max(g.y, std::sqrt(std::max(0.0f, 1.0f - std::min(1.0f, g.x * g.x) - kJawZ * kJawZ)));
				}
				const Vec3 nl(g.x / a, g.y / rb, g.z / (c * kVertical * kVertical));
				const Vec3 nh = nl.Normalized();
				out.proxy[v] = (right * nh.x + forward * nh.y + up * nh.z).Normalized();
				out.weight[v] = w;
				out.faceVertices += w > 0.0f ? 1u : 0u;
			}
		}
		// under the chin on the upper neck, in front of the head's centre, any non-hair material that is not face skin (
		// face-material vertices never take the bias; it made an isolated shaded strip along the jaw of a lit face)
		if (!materialOfVertexIsHair[v] && !inFaceMaterial[v] && std::fabs(e.x) < 0.95f && e.y > -0.5f && e.y < 1.2f)
		{
			const float band = Smoothstep(-1.7f, -1.4f, e.z) * (1.0f - Smoothstep(-1.0f, -0.8f, e.z));
			const float side = 1.0f - Smoothstep(0.65f, 0.95f, std::fabs(e.x));
			const float h = band * side;
			if (h > 0.01f)
			{
				out.chin[v] = h;
				++out.chinVertices;
			}
		}
	}

	char b[512];
	std::snprintf(b, sizeof(b), "%zu face vertices (%zu protruding keep mesh normals), %zu under-chin vertices; ellipsoid %.1f x %.1f x %.1f cm (w x d x h); %s; materials: ",
	              out.faceVertices, out.protrudingVertices, out.chinVertices, 200.0f * a, 200.0f * rb, 200.0f * c, frameNote.c_str());
	out.reason = b + names;
	out.ok = true;
	return out;
}

std::uint32_t FaceShapeColor(const Vec3& proxy, float weight, float chin, const cgf::MeshTangents& tg)
{
	const Vec3  t = Vec3(tg.tangent[0], tg.tangent[1], tg.tangent[2]).Normalized();
	const Vec3  b = Vec3(tg.bitangent[0], tg.bitangent[1], tg.bitangent[2]).Normalized();
	const float sign = tg.tangent[3] < 0 ? -1.0f : 1.0f;
	const Vec3  n = t.Cross(b).Normalized() * sign;
	float x = proxy.Dot(t), y = proxy.Dot(b);
	const bool hasProxy = proxy.LengthSq() > 0.5f;
	if (hasProxy && proxy.Dot(n) < 0.0f)
	{
		// behind the surface: the closest direction on its horizon
		const float l = std::sqrt(x * x + y * y);
		if (l > 1e-6f)
		{
			x /= l;
			y /= l;
		}
	}
	if (!hasProxy)
		x = y = 0.0f;
	auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(255.0f * std::min(1.0f, std::max(0.0f, v)))); };
	std::uint32_t r = byte(0.5f + 0.5f * x), g = byte(0.5f + 0.5f * y), bl = byte(1.0f - chin), al = byte(1.0f - weight);
	if (r == 0 && g == 0 && bl == 255)
		g = 1;   // RGB (0, 0, 255) asks CryAnimation to rebuild tangents (VertexData.cpp)
	return r | (g << 8) | (bl << 16) | (al << 24);
}

std::size_t ApplyFaceShapeColors(const FaceShapeData& face, CeSkin& skin)
{
	if (!face.ok || skin.role == "sim" || skin.role == "sheetextra" || skin.role == "sheet")
		return 0;
	std::size_t used = 0;
	std::vector<std::uint32_t> colors(skin.positions.size(), 0xFFFFFFFFu);
	for (std::size_t e = 0; e < skin.positions.size() && e < skin.extToPmx.size(); ++e)
	{
		const std::uint32_t pv = skin.extToPmx[e];
		if (pv >= face.weight.size() || (face.proxy[pv].LengthSq() < 0.5f && face.chin[pv] <= 0.0f))
			continue;
		colors[e] = FaceShapeColor(face.proxy[pv], face.weight[pv], face.chin[pv], skin.tangents[e]);
		++used;
	}
	if (used)
		skin.colors.swap(colors);
	return used;
}

// ---- eyes --------------------------------------------------------------------------------------------

namespace
{

// Lashes, brows, tears, sweat, hair: never an eye part, whatever their place or weights (they keep the normal shading)
bool NotEyeName(const std::string& lowerName)
{
	return Contains(lowerName, { "\xE9\xAB\xAA", "hair", "kami",                                                   // 髪
	                             "\xE3\x81\xBE\xE3\x81\xA4", "\xE7\x9D\xAB", "lash", "matsu",                      // まつ 睫
	                             "\xE7\x9C\x89", "brow", "mayu",                                                   // 眉
	                             "\xE6\xB6\x99", "tear", "namida", "\xE6\xB1\x97", "sweat", "ase_" });             // 涙 汗
}

struct UnionFind
{
	std::vector<std::uint32_t> p;
	std::uint32_t Find(std::uint32_t x)
	{
		while (p[x] != x)
			x = p[x] = p[p[x]];
		return x;
	}
	void Join(std::uint32_t a, std::uint32_t b) { p[Find(a)] = Find(b); }
};

} // namespace

EyeData BuildEyeData(const PmxModel& model, const CeSkeleton& skel, const std::vector<VertexWeights>& weights, const CoordSpace& space,
                     const FaceShapeData& face)
{
	EyeData out;
	const std::size_t nv = model.vertices.size();
	out.side.assign(nv, -1);
	out.placed.assign(nv, 0);
	out.surround.assign(nv, 0);
	if (weights.size() < nv)
	{
		out.reason = "no vertex weights: eye data off";
		return out;
	}
	const int eyeBone[2] = { FindBone(model, { "\xE5\xB7\xA6\xE7\x9B\xAE" }, { "eye_l", "lefteye", "eye.l", "left eye" }),     // 左目
	                         FindBone(model, { "\xE5\x8F\xB3\xE7\x9B\xAE" }, { "eye_r", "righteye", "eye.r", "right eye" }) };  // 右目
	const int bothBone = FindBone(model, { "\xE4\xB8\xA1\xE7\x9B\xAE" }, { "eyes", "both eyes" });                           // 両目
	const int headBone = FindBone(model, { "\xE9\xA0\xAD" }, { "head" });
	if (eyeBone[0] < 0 || eyeBone[1] < 0)
	{
		out.reason = "no eye bones (\xE5\xB7\xA6\xE7\x9B\xAE / \xE5\x8F\xB3\xE7\x9B\xAE): eye data off, eyes shade like the rest";
		return out;
	}

	// head frame: the face shape's when there is one, else up = model up, forward = model facing
	Vec3 up(0, 0, 1), forward(0, 1, 0);
	if (face.ok)
	{
		up = face.up;
		forward = face.forward;
	}
	const Vec3 right = forward.Cross(up).Normalized();
	auto local = [&](const Vec3& p) { return Vec3(p.Dot(right), p.Dot(forward), p.Dot(up)); };

	// joints of the eye bones and everything below them (eye return bones 目戻, eye tips 目先), per side (2 = 両目: side by place)
	auto boneSide = [&](int b) {
		for (int guard = 0; b >= 0 && guard < 64; ++guard)
		{
			if (b == eyeBone[0])
				return 0;
			if (b == eyeBone[1])
				return 1;
			if (b == bothBone)
				return 2;
			b = model.bones[static_cast<std::size_t>(b)].parent;
		}
		return -1;
	};
	std::vector<int> jointToSide;
	for (std::size_t b = 0; b < model.bones.size() && b < skel.pmxBoneToJoint.size(); ++b)
	{
		const int j = skel.pmxBoneToJoint[b];
		if (j < 0)
			continue;
		if (static_cast<std::size_t>(j) >= jointToSide.size())
			jointToSide.resize(static_cast<std::size_t>(j) + 1, -1);
		const int s = boneSide(static_cast<int>(b));
		if (s >= 0)
			jointToSide[static_cast<std::size_t>(j)] = s;
	}
	const int headJoint = headBone >= 0 && static_cast<std::size_t>(headBone) < skel.pmxBoneToJoint.size() ? skel.pmxBoneToJoint[static_cast<std::size_t>(headBone)] : -1;
	const Vec3 boneLocal[2] = { local(space.Position(model.bones[static_cast<std::size_t>(eyeBone[0])].position)),
	                            local(space.Position(model.bones[static_cast<std::size_t>(eyeBone[1])].position)) };
	const float midX = 0.5f * (boneLocal[0].x + boneLocal[1].x);
	const int   sideOfX0 = boneLocal[0].x < midX ? 0 : 1;   // the eye on the smaller x
	auto sideByX = [&](float x) { return x < midX ? sideOfX0 : 1 - sideOfX0; };

	// per vertex: weight on eye joints and its side
	std::vector<float> eyeW(nv, 0.0f), headW(nv, 0.0f);
	std::vector<int>   coreSide(nv, -1);
	std::vector<Vec3>  pos(nv);
	for (std::size_t v = 0; v < nv; ++v)
	{
		pos[v] = local(space.Position(model.vertices[v].position));
		const VertexWeights& w = weights[v];
		float sw[3] = { 0, 0, 0 };
		for (int k = 0; k < w.count; ++k)
		{
			const std::size_t j = w.joints[k];
			if (j < jointToSide.size() && jointToSide[j] >= 0)
				sw[jointToSide[j]] += w.weights[k];
			if (headJoint >= 0 && static_cast<int>(j) == headJoint)
				headW[v] += w.weights[k];
		}
		eyeW[v] = sw[0] + sw[1] + sw[2];
		if (eyeW[v] >= 0.5f)
			coreSide[v] = sw[0] + sw[1] <= sw[2] ? sideByX(pos[v].x) : (sw[0] >= sw[1] ? 0 : 1);
	}

	// material of each vertex (first one), names, connected pieces per material
	std::vector<std::size_t> firstIndex(model.materials.size() + 1, 0);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		firstIndex[m + 1] = std::min(model.indices.size(), firstIndex[m] + static_cast<std::size_t>(std::max(0, model.materials[m].indexCount)));
	std::vector<char> excludedMaterial(model.materials.size(), 0), eyeNamedMaterial(model.materials.size(), 0), hairMaterial(model.materials.size(), 0);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const PmxMaterial& pm = model.materials[m];
		const std::string n = Lower(pm.name + " " + pm.nameEn);
		excludedMaterial[m] = NotEyeName(n) ? 1 : 0;
		hairMaterial[m] = Contains(n, { "\xE9\xAB\xAA", "hair", "kami" }) ? 1 : 0;   // 髪
		eyeNamedMaterial[m] = Contains(n, { "\xE7\x9B\xAE", "eye", "\xE7\x9E\xB3", "hitomi", "iris", "pupil", "shirome", "sclera" }) ? 1 : 0;   // 目 瞳
	}

	// eye regions from the visible eye-bone vertices (in front of their eye bone: hidden expression parts behind the face, moved
	// forward by morphs, do not set the region): x / z extent (2-98 %), front = 90th percentile of the forward coordinate
	struct Region { float x0, x1, z0, z1, front; std::size_t n; };
	Region reg[2];
	for (int s = 0; s < 2; ++s)
	{
		std::vector<float> xs, zs, ys;
		for (std::size_t m = 0; m < model.materials.size(); ++m)
		{
			if (excludedMaterial[m])
				continue;
			for (std::size_t i = firstIndex[m]; i < firstIndex[m + 1]; ++i)
			{
				const std::uint32_t v = model.indices[i];
				if (v < nv && coreSide[v] == s && pos[v].y >= boneLocal[s].y)
				{
					xs.push_back(pos[v].x);
					zs.push_back(pos[v].z);
					ys.push_back(pos[v].y);
				}
			}
		}
		reg[s] = { Percentile(xs, 0.02f), Percentile(xs, 0.98f), Percentile(zs, 0.02f), Percentile(zs, 0.98f), Percentile(ys, 0.9f), xs.size() };
	}
	if (reg[0].n < 20 || reg[1].n < 20 || reg[0].x1 - reg[0].x0 < 0.003f || reg[1].x1 - reg[1].x0 < 0.003f)
	{
		out.reason = "too few vertices weighted to the eye bones in front of them: eye data off, eyes shade like the rest";
		return out;
	}

	// pieces: connected triangles of one material
	UnionFind uf;
	uf.p.resize(nv);
	for (std::uint32_t v = 0; v < nv; ++v)
		uf.p[v] = v;
	std::vector<int> vertexMaterial(nv, -1);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		for (std::size_t i = firstIndex[m]; i + 2 < firstIndex[m + 1]; i += 3)
		{
			const std::uint32_t a = model.indices[i], b = model.indices[i + 1], c = model.indices[i + 2];
			if (a >= nv || b >= nv || c >= nv)
				continue;
			for (std::uint32_t v : { a, b, c })
				if (vertexMaterial[v] < 0)
					vertexMaterial[v] = static_cast<int>(m);
			if (vertexMaterial[a] == static_cast<int>(m) && vertexMaterial[b] == static_cast<int>(m) && vertexMaterial[c] == static_cast<int>(m))
			{
				uf.Join(a, b);
				uf.Join(b, c);
			}
		}
	struct Piece { std::size_t n = 0, core = 0, head = 0; std::size_t coreBySide[2] = { 0, 0 }; Vec3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f }; Vec3 sum; };
	std::vector<Piece> pieces(nv);
	for (std::uint32_t v = 0; v < nv; ++v)
	{
		if (vertexMaterial[v] < 0 || hairMaterial[static_cast<std::size_t>(vertexMaterial[v])])
			continue;
		Piece& p = pieces[uf.Find(v)];
		++p.n;
		p.core += coreSide[v] >= 0 ? 1u : 0u;
		if (coreSide[v] >= 0)
			++p.coreBySide[coreSide[v]];
		p.head += headW[v] >= 0.5f ? 1u : 0u;
		p.lo = Vec3(std::min(p.lo.x, pos[v].x), std::min(p.lo.y, pos[v].y), std::min(p.lo.z, pos[v].z));
		p.hi = Vec3(std::max(p.hi.x, pos[v].x), std::max(p.hi.y, pos[v].y), std::max(p.hi.z, pos[v].z));
		p.sum = p.sum + pos[v];
	}
	// a piece is an eye part when most of it hangs on the eye bones, or (eye whites drawn in a face material) when it hangs on the
	// head, its centre lies on one eye's region (20 % margin), it is at most 3.5 x 2.5 times the iris region (a typical eye white:
	// 2.6 x 1.9) and lies between 5 cm behind and 8 mm in front of the eye's front; a piece of a material not named as an eye part
	// must also wrap back into the head like an eyeball (centre >= 4 mm and its back >= 18 mm behind the front). Lid lines, socket
	// skin rings, lash bases and shadow overlays lie on the face surface around the iris (lit as an eye they drew a
	// light ring in a shaded face): they stay face.
	std::vector<int> pieceSide(nv, -2);   // -2 = not decided yet
	std::vector<char> pieceByPlace(nv, 0);
	for (std::uint32_t v = 0; v < nv; ++v)
	{
		if (vertexMaterial[v] < 0 || excludedMaterial[static_cast<std::size_t>(vertexMaterial[v])])
			continue;
		const std::uint32_t r = uf.Find(v);
		if (pieceSide[r] == -2)
		{
			const Piece& p = pieces[r];
			int side = -1;
			if (p.core * 2 >= p.n)
				side = p.coreBySide[0] >= p.coreBySide[1] ? 0 : 1;
			else if (p.head * 10 >= p.n * 6)
			{
				const Vec3 c = p.sum * (1.0f / static_cast<float>(p.n));
				for (int s = 0; s < 2 && side < 0; ++s)
				{
					const Region& g = reg[s];
					const float w = g.x1 - g.x0, h = g.z1 - g.z0;
					const bool onEye = c.x >= g.x0 - 0.2f * w && c.x <= g.x1 + 0.2f * w && c.z >= g.z0 - 0.2f * h && c.z <= g.z1 + 0.2f * h &&
					                   p.hi.x - p.lo.x <= 3.5f * w && p.hi.z - p.lo.z <= 2.5f * h && p.hi.y <= g.front + 0.008f && p.lo.y >= g.front - 0.05f;
					// named as an eye part (e.g. "Shirome", a head-weighted piece of an eye material): its place is enough; unnamed
					// (an eye white that is part of the face material): it must also wrap back into the head like an eyeball
					const bool wraps = c.y <= g.front - 0.004f && p.lo.y <= g.front - 0.018f;
					if (onEye && (eyeNamedMaterial[static_cast<std::size_t>(vertexMaterial[v])] || wraps))
						side = s;
				}
				pieceByPlace[r] = side >= 0 ? 1 : 0;
			}
			pieceSide[r] = side;
		}
		if (pieceSide[r] >= 0)
		{
			out.side[v] = pieceSide[r];
			out.placed[v] = pieceByPlace[r];
			++out.vertices;
			(pieceByPlace[r] ? out.byPlace : out.byBones) += 1;
		}
	}
	// eye surround: small head-weighted pieces around an eye that are not eye parts - lashes, lid lines, lash bases - cast no
	// shadow into the character's own map (as the face skin and the eye parts): the eye's light point sits right under the lashes,
	// and lash shadows over the eye are not drawn in anime. Hair never (it shadows the eyes on purpose).
	std::vector<char> pieceSurround(nv, 2);   // 2 = not decided yet
	for (std::uint32_t v = 0; v < nv; ++v)
	{
		if (out.side[v] >= 0 || vertexMaterial[v] < 0 || hairMaterial[static_cast<std::size_t>(vertexMaterial[v])])
			continue;
		const std::uint32_t r = uf.Find(v);
		if (pieceSurround[r] == 2)
		{
			const Piece& p = pieces[r];
			pieceSurround[r] = 0;
			if (p.n > 0 && (p.head + p.core) * 10 >= p.n * 6)
			{
				const Vec3 c = p.sum * (1.0f / static_cast<float>(p.n));
				for (int s = 0; s < 2; ++s)
				{
					const Region& g = reg[s];
					const float w = g.x1 - g.x0, h = g.z1 - g.z0;
					if (c.x >= g.x0 - 0.6f * w && c.x <= g.x1 + 0.6f * w && c.z >= g.z0 - 0.6f * h && c.z <= g.z1 + 0.6f * h &&
					    p.hi.x - p.lo.x <= 4.0f * w && p.hi.z - p.lo.z <= 3.0f * h && p.hi.y <= g.front + 0.025f && p.lo.y >= g.front - 0.05f)
						pieceSurround[r] = 1;
				}
			}
		}
		if (pieceSurround[r] == 1)
		{
			out.surround[v] = 1;
			++out.surroundVertices;
		}
	}
	// vertices of eye bones outside any piece decision (shared with excluded materials) stay as they are
	if (out.vertices == 0)
	{
		out.reason = "no eye parts found: eye data off";
		return out;
	}
	std::vector<std::size_t> matUsed(model.materials.size(), 0);
	for (std::uint32_t v = 0; v < nv; ++v)
		if (out.side[v] >= 0 && vertexMaterial[v] >= 0)
			++matUsed[static_cast<std::size_t>(vertexMaterial[v])];
	std::string names;
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		if (matUsed[m])
		{
			out.materials.push_back(static_cast<int>(m));
			names += (names.empty() ? "" : ", ") + model.materials[m].name + " (" + std::to_string(matUsed[m]) + ")";
		}

	// the eye points and normals (the face ellipsoid's normal at the point, stretched as the face proxy is; else forward)
	for (int s = 0; s < 2; ++s)
	{
		const Region& g = reg[s];
		const Vec3 l(0.5f * (g.x0 + g.x1), g.front, 0.5f * (g.z0 + g.z1));
		out.point[s] = right * l.x + forward * l.y + up * l.z;
		Vec3 n = forward;
		if (face.ok)
		{
			const Vec3 d = out.point[s] - face.center;
			const Vec3 e(d.Dot(face.right) / face.radii.x, d.Dot(face.forward) / face.radii.y, d.Dot(face.up) / face.radii.z);
			const float kVertical = 1.6f;
			const Vec3 nl = Vec3(e.x / face.radii.x, std::max(e.y, 0.3f) / face.radii.y, e.z / (face.radii.z * kVertical * kVertical)).Normalized();
			n = (face.right * nl.x + face.forward * nl.y + face.up * nl.z).Normalized();
		}
		out.normal[s] = n;
	}
	char b[400];
	std::snprintf(b, sizeof(b), "%zu eye vertices (%zu on the eye bones, %zu placed on the eyes), %zu around the eyes out of the own shadow map; eye points %.1f cm apart, normals %.0f / %.0f deg off forward; materials: ",
	              out.vertices, out.byBones, out.byPlace, out.surroundVertices, 100.0f * (out.point[0] - out.point[1]).Length(),
	              std::acos(std::min(1.0f, std::max(-1.0f, out.normal[0].Dot(forward)))) * 57.29578f, std::acos(std::min(1.0f, std::max(-1.0f, out.normal[1].Dot(forward)))) * 57.29578f);
	out.reason = b + names;
	out.ok = true;
	return out;
}

std::uint32_t EyeColor(const Vec3& offset, const Vec3& normal, bool placed, const cgf::MeshTangents& tg)
{
	const Vec3  t = Vec3(tg.tangent[0], tg.tangent[1], tg.tangent[2]).Normalized();
	const Vec3  b = Vec3(tg.bitangent[0], tg.bitangent[1], tg.bitangent[2]).Normalized();
	const float sign = tg.tangent[3] < 0 ? -1.0f : 1.0f;
	const Vec3  n = t.Cross(b).Normalized() * sign;
	auto q6 = [](float v) {
		return static_cast<std::uint32_t>(std::lround(std::min(1.0f, std::max(0.0f, 0.5f + 0.5f * v / kEyeOffsetRange)) * 63.0f));
	};
	const std::uint32_t ox = q6(offset.Dot(t)), oy = q6(offset.Dot(b)), oz = q6(offset.Dot(n));
	// octahedral normal in the tangent frame
	Vec3 m(normal.Dot(t), normal.Dot(b), normal.Dot(n));
	const float l1 = std::fabs(m.x) + std::fabs(m.y) + std::fabs(m.z);
	float px = l1 > 1e-6f ? m.x / l1 : 0.0f, py = l1 > 1e-6f ? m.y / l1 : 0.0f;
	if (m.z < 0)
	{
		const float ax = (1.0f - std::fabs(py)) * (px >= 0 ? 1.0f : -1.0f);
		const float ay = (1.0f - std::fabs(px)) * (py >= 0 ? 1.0f : -1.0f);
		px = ax;
		py = ay;
	}
	auto q90 = [](float v) { return static_cast<std::uint32_t>(std::lround(std::min(1.0f, std::max(0.0f, 0.5f + 0.5f * v)) * 89.0f)); };
	std::uint64_t v = ((static_cast<std::uint64_t>(ox) * 64u + oy) * 64u + oz) * 16200u + (placed ? 8100u : 0u) + q90(px) * 90u + q90(py);
	const std::uint32_t al = static_cast<std::uint32_t>(v % 255u);
	v /= 255u;
	const std::uint32_t bl = static_cast<std::uint32_t>(v % 255u);
	v /= 255u;
	const std::uint32_t r = static_cast<std::uint32_t>(v % 256u);
	const std::uint32_t g = static_cast<std::uint32_t>(v / 256u);
	return r | (g << 8) | (bl << 16) | (al << 24);
}

std::size_t ApplyEyeColors(const EyeData& eyes, const CoordSpace& space, const PmxModel& model, CeSkin& skin)
{
	if (!eyes.ok || skin.role == "sim" || skin.role == "sheetextra" || skin.role == "sheet")
		return 0;
	std::size_t used = 0;
	for (std::size_t e = 0; e < skin.positions.size() && e < skin.extToPmx.size() && e < skin.tangents.size(); ++e)
	{
		const std::uint32_t pv = skin.extToPmx[e];
		if (pv >= eyes.side.size())
			continue;
		if (eyes.side[pv] < 0)
		{
			// eye surround: a face datum that changes no shading (proxy = the mesh normal, weight 0, no chin) but puts the vertex
			// with the face skin out of the own shadow map (MmdShadowGenPass.cfi); only where there is no face data already
			if (pv < eyes.surround.size() && eyes.surround[pv] && (skin.colors.empty() || skin.colors[e] == 0xFFFFFFFFu))
			{
				if (skin.colors.size() != skin.positions.size())
					skin.colors.assign(skin.positions.size(), 0xFFFFFFFFu);
				skin.colors[e] = 0xFFFF8080u;
				++used;
			}
			continue;
		}
		if (skin.colors.size() != skin.positions.size())
			skin.colors.assign(skin.positions.size(), 0xFFFFFFFFu);
		const int s = eyes.side[pv];
		skin.colors[e] = EyeColor(eyes.point[s] - space.Position(model.vertices[pv].position), eyes.normal[s], eyes.placed[pv] != 0, skin.tangents[e]);
		++used;
	}
	return used;
}


} // namespace mmd
