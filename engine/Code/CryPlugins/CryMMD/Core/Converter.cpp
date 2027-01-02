#include "MmdCore/Converter.h"
#include "MmdCore/FaceShape.h"

#include "MmdCore/AssetMeta.h"

#include "MmdCore/CgfWriter.h"
#include "MmdCore/Character.h"
#include "MmdCore/ClothBake.h"
#include "MmdCore/Drape.h"
#include "MmdCore/FileIo.h"
#include "MmdCore/HideParts.h"
#include "MmdCore/Json.h"
#include "MmdCore/JsonReader.h"
#include "MmdCore/MaterialLook.h"
#include "MmdCore/MeshQuality.h"
#include "MmdCore/Naming.h"
#include "MmdCore/Physics.h"
#include "MmdCore/Pmx.h"
#include "MmdCore/Texture.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>

namespace mmd
{

namespace
{

constexpr int kSidecarVersion = 1;
constexpr int kReportVersion = 1;
//! Largest opacity that still puts a material into the transparent list (IShader.h IsTransparent: < 1).
constexpr float kBlendOpacityMax = 0.999f;

//! Forwards to the caller and keeps a copy for the report.
class RecordingListener : public IConvertListener
{
public:
	explicit RecordingListener(IConvertListener& inner) : m_inner(inner) {}
	void OnProgress(const char* stage, std::size_t done, std::size_t total) override { m_inner.OnProgress(stage, done, total); }
	void OnDiagnostic(const Diagnostic& d) override
	{
		all.push_back(d);
		m_inner.OnDiagnostic(d);
	}
	bool IsCancelled() const override { return m_inner.IsCancelled(); }

	std::vector<Diagnostic> all;

private:
	IConvertListener& m_inner;
};

std::string F(double v) { return JsonWriter::FormatFloat(v); }

bool EqualsNoCase(const std::string& a, const std::string& b)
{
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
}

float SrgbToLinear(float c)
{
	c = std::min(std::max(c, 0.0f), 1.0f);
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

std::string FileStem(const std::string& utf8Path)
{
	return PathToUtf8(PathFromUtf8(utf8Path).stem());
}

struct TextureOut
{
	int         pmxIndex = -1;
	std::string stored;   //!< path as written in the PMX
	std::string resolved; //!< absolute UTF-8 path, empty if missing
	std::string fileName; //!< "<ascii>.dds"
	bool        srgb = true;
	bool        ok = false;
	int         width = 0, height = 0, mips = 0;
	std::set<std::string> roles; //!< diffuse / sphere / toon
	std::string error;
	Image       image;
	std::string format;              //!< written format: "BC7" / "BGRA8"
	bool        alphaUnused = false; //!< only used as the diffuse map of opaque materials: alpha is set to 255 before BC7
	std::uint64_t sourceHash = 0;    //!< FNV-1a 64 of the source file bytes
	std::size_t   sourceBytes = 0;
	std::string   encodeKey;         //!< everything the written bytes depend on: equal key = equal output
	std::uint64_t outputBytes = 0;   //!< size of the written .dds
	bool          reused = false;    //!< copied from ConvertOptions::reuseTexturesDir instead of encoded
};

//! Bumped whenever the bytes written for the same source and settings change (mip filter, encoder, DDS layout): a deployed
//! texture with an older key is encoded again.
constexpr const char* kTextureEncoderVersion = "mmdtex1";

std::uint64_t Fnv1a64(const std::uint8_t* p, std::size_t n)
{
	std::uint64_t h = 0xcbf29ce484222325ull;
	for (std::size_t i = 0; i < n; ++i)
		h = (h ^ p[i]) * 0x100000001b3ull;
	return h;
}

std::string TextureEncodeKey(const TextureOut& t, const std::string& format)
{
	char hash[17];
	std::snprintf(hash, sizeof(hash), "%016llx", static_cast<unsigned long long>(t.sourceHash));
	return std::string(kTextureEncoderVersion) + " " + format + (t.srgb ? " srgb" : " linear") + (t.alphaUnused ? " a255" : " alpha") + " " +
	       std::to_string(t.sourceBytes) + " " + hash;
}

//! encoded textures shared by every conversion (ConvertOptions::textureCacheDir): <hex of FNV-1a 64 of the encode key>.dds
//! plus a .json with the full key, the size and the FNV-1a 64 of the bytes. An entry is used only when all three match, so a
//! damaged or overwritten entry is encoded again. Outputs are hard links of the entries where the file system allows it.
class CTextureCache
{
public:
	explicit CTextureCache(const std::string& dir) : m_dir(dir.empty() ? std::filesystem::path() : PathFromUtf8(dir)) {}
	bool Enabled() const { return !m_dir.empty(); }

	//! Puts the cached file for `encodeKey` at `to` (link or copy); false when there is no valid entry.
	bool Take(const std::string& encodeKey, const std::filesystem::path& to, int& mips, std::uint64_t& bytes)
	{
		namespace fs = std::filesystem;
		const fs::path dds = Entry(encodeKey, ".dds"), meta = Entry(encodeKey, ".json");
		auto           m = ReadFileBytes(PathToUtf8(meta));
		if (!m)
			return false;
		auto parsed = JsonValue::Parse(std::string(m.Value().begin(), m.Value().end()));
		if (!parsed || parsed.Value().Get("encodeKey").AsString() != encodeKey)
			return false;
		auto file = ReadFileBytes(PathToUtf8(dds));
		if (!file || static_cast<std::int64_t>(file.Value().size()) != parsed.Value().Get("bytes").AsInt(-1) ||
		    Hex(Fnv1a64(file.Value().data(), file.Value().size())) != parsed.Value().Get("fnv").AsString() || parsed.Value().Get("mips").AsInt() <= 0)
			return false;
		std::error_code ec;
		fs::remove(to, ec);
		ec.clear();
		fs::create_hard_link(dds, to, ec);
		if (ec && !WriteFileBytes(PathToUtf8(to), file.Value().data(), file.Value().size()))
			return false;
		mips = static_cast<int>(parsed.Value().Get("mips").AsInt());
		bytes = file.Value().size();
		Touch(meta, encodeKey, parsed.Value());
		return true;
	}

	//! Adds the file just written at `written` (its bytes `data`) under `encodeKey`. Failures only cost the next conversion time.
	void Store(const std::string& encodeKey, const std::filesystem::path& written, const std::vector<std::uint8_t>& data, int mips)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		fs::create_directories(m_dir, ec);
		const fs::path dds = Entry(encodeKey, ".dds"), meta = Entry(encodeKey, ".json");
		const fs::path tmp = Entry(encodeKey, ".dds.tmp");
		fs::remove(tmp, ec);
		ec.clear();
		fs::create_hard_link(written, tmp, ec);
		if (ec && !WriteFileBytes(PathToUtf8(tmp), data.data(), data.size()))
			return;
		fs::remove(meta, ec);
		fs::remove(dds, ec);
		ec.clear();
		fs::rename(tmp, dds, ec);
		if (ec)
		{
			fs::remove(tmp, ec);
			return;
		}
		JsonWriter j;
		j.BeginObject().Key("encodeKey").String(encodeKey).Key("bytes").UInt(data.size()).Key("fnv").String(Hex(Fnv1a64(data.data(), data.size())));
		j.Key("mips").Int(mips).EndObject();
		WriteFileText(PathToUtf8(meta), j.Str() + "\n");
	}

	//! Removes the least recently used entries (by the time of their .json) until the entries take at most maxBytes.
	void Trim(std::uint64_t maxBytes)
	{
		namespace fs = std::filesystem;
		struct SEntry { fs::file_time_type used; fs::path dds, meta; std::uint64_t bytes; };
		std::vector<SEntry> entries;
		std::uint64_t       total = 0;
		std::error_code     ec;
		for (fs::directory_iterator it(m_dir, ec), end; !ec && it != end; it.increment(ec))
		{
			if (it->path().extension() != ".json")
				continue;
			SEntry e;
			e.meta = it->path();
			e.dds = it->path();
			e.dds.replace_extension(".dds");
			std::error_code ec2;
			e.used = fs::last_write_time(e.meta, ec2);
			e.bytes = fs::file_size(e.dds, ec2);
			if (ec2)
				e.bytes = 0;
			total += e.bytes;
			entries.push_back(e);
		}
		std::sort(entries.begin(), entries.end(), [](const SEntry& a, const SEntry& b) { return a.used < b.used; });
		for (const SEntry& e : entries)
		{
			if (total <= maxBytes)
				break;
			std::error_code ec2;
			fs::remove(e.meta, ec2);
			fs::remove(e.dds, ec2);
			total -= e.bytes;
		}
	}

	static std::string Hex(std::uint64_t v)
	{
		char hash[17];
		std::snprintf(hash, sizeof(hash), "%016llx", static_cast<unsigned long long>(v));
		return hash;
	}

private:
	std::filesystem::path Entry(const std::string& encodeKey, const char* ext) const
	{
		return m_dir / PathFromUtf8(Hex(Fnv1a64(reinterpret_cast<const std::uint8_t*>(encodeKey.data()), encodeKey.size())) + ext);
	}
	//! Marks the entry as used (the .json is written again; the .dds is not touched: it may be linked into an asset folder,
	//! where a new time stamp would make the editor reload the texture).
	static void Touch(const std::filesystem::path& meta, const std::string& encodeKey, const JsonValue& v)
	{
		JsonWriter j;
		j.BeginObject().Key("encodeKey").String(encodeKey).Key("bytes").UInt(static_cast<std::uint64_t>(v.Get("bytes").AsInt()));
		j.Key("fnv").String(v.Get("fnv").AsString()).Key("mips").Int(static_cast<int>(v.Get("mips").AsInt())).EndObject();
		WriteFileText(PathToUtf8(meta), j.Str() + "\n");
	}

	std::filesystem::path m_dir;
};

//! makes the BC7 file at `file` stream or not (SetBc7Streaming); a file whose byte differs is written as a new file (never
//! through a hard link of the cache or another folder). False only when it had to be rewritten and could not be.
bool ApplyStreaming(const std::filesystem::path& file, bool streamed)
{
	std::uint8_t header[148] = {};
	{
		FILE* f = nullptr;
#if defined(_WIN32)
		f = _wfopen(file.c_str(), L"rb");
#else
		f = std::fopen(file.c_str(), "rb");
#endif
		if (!f)
			return false;
		const std::size_t n = std::fread(header, 1, sizeof(header), f);
		std::fclose(f);
		if (!SetBc7Streaming(header, n, streamed))
			return true; // already as wanted, or not a BC7 file of ours
	}
	auto bytes = ReadFileBytes(PathToUtf8(file));
	if (!bytes)
		return false;
	SetBc7Streaming(bytes.Value().data(), bytes.Value().size(), streamed);
	std::error_code ec;
	std::filesystem::remove(file, ec);
	return static_cast<bool>(WriteFileBytes(PathToUtf8(file), bytes.Value().data(), bytes.Value().size()));
}

//! What an earlier conversion recorded for one written texture (sidecar "textures" entry).
struct PreviousTexture
{
	std::string   encodeKey;
	std::uint64_t outputBytes = 0;
	int           mips = 0;
};

struct MaterialOut
{
	int           pmxIndex = -1;
	std::string   ascii;
	NameSource    source = NameSource::Fallback;
	std::string   skin;
	std::string   alphaMode = "opaque";
	AlphaDecision alpha;
	bool          coverageValid = false;
	AlphaCoverage coverage;
	std::size_t   triangles = 0;
	std::size_t   vertices = 0;
	std::uint32_t mtlFlags = 0;
	bool          noTexture = false;
	bool          textureMissing = false;
};

void Emit(IConvertListener& l, Severity s, const char* code, const std::string& msg, const std::string& where = std::string())
{
	l.OnDiagnostic(Diagnostic{ s, code, msg, where });
}

void WriteVec3(JsonWriter& j, const Vec3& v)
{
	const float a[3] = { v.x, v.y, v.z };
	j.Vec(a, 3);
}
void WriteVec4(JsonWriter& j, const Vec4& v)
{
	const float a[4] = { v.x, v.y, v.z, v.w };
	j.Vec(a, 4);
}

// ---- material steps shared by the full conversion and --materials-only: the same names, texture file names, alpha
// decision and .mtl text either way

//! ASCII material names (unique), PMX index, name source, triangle count. The skin role is set by the caller.
void NameMaterials(const PmxModel& model, std::vector<MaterialOut>& mats)
{
	mats.assign(model.materials.size(), MaterialOut());
	NameAllocator alloc;
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const PmxMaterial& pm = model.materials[m];
		const NameChoice   c = ChooseName(pm.name, pm.nameEn, "mat", static_cast<int>(m));
		mats[m].pmxIndex = static_cast<int>(m);
		mats[m].ascii = alloc.TakeUnique(c.ascii, static_cast<int>(m));
		mats[m].source = c.source;
		mats[m].triangles = static_cast<std::size_t>(pm.indexCount / 3);
	}
}

//! Roles, output file names and decoded images of the textures the materials use. `texUsed` = number of used textures.
//! False only when the listener cancelled (`error` set); a missing / unreadable texture is a diagnostic and `ok` false.
bool ReadTextures(const PmxModel& model, const std::string& pmxDir, IConvertListener& listener, std::vector<TextureOut>& texOut, std::size_t& texUsed,
                  Error& error)
{
	texOut.assign(model.textures.size(), TextureOut());
	texUsed = 0;
	NameAllocator texNames;
	auto          use = [&](int idx, const char* role, int material) {
		if (idx < 0)
			return;
		if (static_cast<std::size_t>(idx) >= model.textures.size())
		{
			Emit(listener, Severity::Warning, "MMD-TEX-INDEX", std::string(role) + " texture index " + std::to_string(idx) + " is out of range", "material:" + std::to_string(material));
			return;
		}
		texOut[static_cast<std::size_t>(idx)].roles.insert(role);
	};
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const PmxMaterial& pm = model.materials[m];
		use(pm.textureIndex, "diffuse", static_cast<int>(m));
		if (pm.sphereMode != 0)
			use(pm.sphereTextureIndex, "sphere", static_cast<int>(m));
		if (pm.sharedToon == 0)
			use(pm.toonIndex, "toon", static_cast<int>(m));
	}
	std::size_t& total = texUsed;
	for (const TextureOut& t : texOut)
		total += t.roles.empty() ? 0u : 1u;
	if (listener.IsCancelled())
	{
		error = Error{ "MMD-CANCELLED", "conversion cancelled" };
		return false;
	}
	listener.OnProgress("textures", 0, 2 * total); // second half: encoding (write textures)
	// names and paths in PMX order (the name allocator decides by order), then reading, hashing and decoding in parallel,
	// then the diagnostics in PMX order again
	std::vector<std::size_t> used;
	for (std::size_t i = 0; i < model.textures.size(); ++i)
	{
		TextureOut& t = texOut[i];
		t.pmxIndex = static_cast<int>(i);
		t.stored = model.textures[i];
		if (t.roles.empty())
			continue;
		std::string stored = t.stored;
		for (char& c : stored)
			if (c == '\\')
				c = '/';
		std::string stem = PathToUtf8(PathFromUtf8(stored).stem());
		std::string ascii = SanitizeAscii(stem);
		if (ascii.empty())
			ascii = TranslateName(stem);
		if (ascii.empty())
			ascii = "tex_" + std::to_string(i);
		t.fileName = texNames.TakeUnique(ascii, static_cast<int>(i)) + ".dds";
		t.srgb = true; // diffuse, sphere and toon maps are all authored as display colours
		used.push_back(i);
	}
	enum class EFail { None, Missing, Read, Decode };
	std::vector<EFail> failed(texOut.size(), EFail::None);
	ParallelFor(used.size(), 0, [&](std::size_t k) {
		TextureOut& t = texOut[used[k]];
		t.resolved = ResolvePathCaseInsensitive(pmxDir, t.stored);
		if (t.resolved.empty())
		{
			t.error = "file not found";
			failed[used[k]] = EFail::Missing;
			return;
		}
		auto bytes = ReadFileBytes(t.resolved);
		if (!bytes)
		{
			t.error = bytes.GetError().message;
			failed[used[k]] = EFail::Read;
			return;
		}
		t.sourceBytes = bytes.Value().size();
		t.sourceHash = Fnv1a64(bytes.Value().data(), bytes.Value().size());
		auto img = DecodeImage(bytes.Value());
		if (!img)
		{
			t.error = img.GetError().message;
			failed[used[k]] = EFail::Decode;
			return;
		}
		t.image = std::move(img.Value());
		t.width = t.image.width;
		t.height = t.image.height;
		t.ok = true;
	});
	for (std::size_t i : used)
	{
		const TextureOut& t = texOut[i];
		if (failed[i] == EFail::Missing)
			Emit(listener, Severity::Error, "MMD-TEX-MISSING", "texture '" + t.stored + "' not found next to the PMX", "texture:" + std::to_string(i));
		else if (failed[i] == EFail::Read)
			Emit(listener, Severity::Error, "MMD-TEX-READ", t.error, "texture:" + std::to_string(i));
		else if (failed[i] == EFail::Decode)
			Emit(listener, Severity::Error, "MMD-TEX-DECODE", "texture '" + t.stored + "': " + t.error, "texture:" + std::to_string(i));
	}
	listener.OnProgress("textures", total, 2 * total);
	return true;
}

//! Per material: 2-sided / no-shadow flags and the alpha mode (from the diffuse texture's alpha under the material's UVs);
//! per texture: whether its alpha is used.
//! a material with PMX diffuse alpha 0 that an add material morph raises (blush, tears, alternative parts): its alpha mode
//! is decided as if shown (alpha 1, the texture decides), its Opacity stays 0 and the CryMMD component draws it only while shown.
bool ShownByMaterialMorph(const PmxModel& model, std::size_t m)
{
	if (model.materials[m].diffuse.w > 0.0f)
		return false;
	for (const PmxMorph& mo : model.morphs)
		if (mo.type == PmxMorphType::Material)
			for (const PmxMaterialOffset& o : mo.materialOffsets)
				if (o.operation == 1 && o.diffuse.w > 0.0f && (o.material == -1 || o.material == static_cast<int>(m)))
					return true;
	return false;
}

void DecideMaterialAlpha(const PmxModel& model, const ConvertOptions& opt, std::vector<TextureOut>& texOut, std::vector<MaterialOut>& mats,
                         IConvertListener& listener)
{
	{
		// the alpha coverage of every material in parallel (pure per material), the decisions and diagnostics in order below
		std::vector<std::size_t>   firstIndex(model.materials.size(), 0);
		std::vector<AlphaCoverage> coverage(model.materials.size());
		std::vector<char>          hasCoverage(model.materials.size(), 0);
		for (std::size_t m = 1; m < model.materials.size(); ++m)
			firstIndex[m] = firstIndex[m - 1] + static_cast<std::size_t>(model.materials[m - 1].indexCount);
		ParallelFor(model.materials.size(), 0, [&](std::size_t m) {
			const int         ti = model.materials[m].textureIndex;
			const std::size_t cnt = static_cast<std::size_t>(model.materials[m].indexCount);
			if (ti < 0 || static_cast<std::size_t>(ti) >= texOut.size() || !texOut[static_cast<std::size_t>(ti)].ok || cnt == 0)
				return;
			std::vector<Vec2> uvs;
			uvs.reserve(cnt);
			for (std::size_t i = firstIndex[m]; i < firstIndex[m] + cnt; ++i)
			{
				Vec2 uv = model.vertices[model.indices[i]].uv;
				if (opt.flipV)
					uv.y = 1.0f - uv.y;
				uvs.push_back(uv);
			}
			coverage[m] = AnalyseAlphaCoverage(texOut[static_cast<std::size_t>(ti)].image, uvs);
			hasCoverage[m] = 1;
		});
		for (std::size_t m = 0; m < model.materials.size(); ++m)
		{
			const PmxMaterial& pm = model.materials[m];
			MaterialOut&       mo = mats[m];
			const std::size_t  cnt = static_cast<std::size_t>(pm.indexCount);
			if (pm.flags & PMX_MTL_DOUBLE_SIDED)
				mo.mtlFlags |= 0x2; // MTL_FLAG_2SIDED
			// MMD has two ways to cast: the ground shadow (0x02, projected onto the floor) and the self-shadow map (0x04). The engine
			// has one shadow for both, so a material casts when either is set: models authored without
			// self shadow (ground shadow only, common on bodies) cast onto the ground as in MMD.
			if (!(pm.flags & (PMX_MTL_CAST_SHADOW | PMX_MTL_GROUND_SHADOW)))
				mo.mtlFlags |= 0x20; // MTL_FLAG_NOSHADOW
			const int ti = pm.textureIndex;
			const bool shownByMorph = ShownByMaterialMorph(model, m);
			const float classifyAlpha = shownByMorph ? 1.0f : pm.diffuse.w;
			AlphaCoverage none;
			mo.alpha = ClassifyAlpha(none, classifyAlpha, opt.alphaTestRef);
			if (ti < 0 || static_cast<std::size_t>(ti) >= texOut.size())
			{
				mo.noTexture = true;
			}
			else if (!texOut[static_cast<std::size_t>(ti)].ok)
			{
				mo.textureMissing = true;
			}
			else if (cnt > 0 && hasCoverage[m])
			{
				mo.coverage = coverage[m];
				mo.coverageValid = true;
				mo.alpha = ClassifyAlpha(mo.coverage, classifyAlpha, opt.alphaTestRef);
			}
			if (shownByMorph)
			{
				mo.alpha.reason = "shown by a material morph (PMX alpha 0, decided as shown): " + mo.alpha.reason;
				Emit(listener, Severity::Info, "MMD-MORPH-SHOWN", "PMX alpha 0, shown by a material morph: drawn only while a morph shows it",
				     "material:" + std::to_string(m) + ":" + mo.ascii);
			}
			mo.alphaMode = AlphaModeName(mo.alpha.mode);
			if (mo.alpha.mode == AlphaMode::Translucent)
				Emit(listener, Severity::Info, "MMD-ALPHA-BLEND", "alpha-blended: " + mo.alpha.reason, "material:" + std::to_string(m) + ":" + mo.ascii);
		}
	}

	// ---- texture alpha in use: a texture that is only the diffuse map of opaque materials does not need its alpha
	for (TextureOut& t : texOut)
		t.alphaUnused = t.ok && t.roles.size() == 1 && t.roles.count("diffuse");
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const int ti = model.materials[m].textureIndex;
		if (ti >= 0 && static_cast<std::size_t>(ti) < texOut.size() && mats[m].alpha.mode != AlphaMode::Opaque)
			texOut[static_cast<std::size_t>(ti)].alphaUnused = false;
	}
}

//! Shader name written into the .mtl: Illum, MmdFlat, or MmdShade (MmdFlat's parameters + the shade colour rule)
const char* MaterialShaderName(const ConvertOptions& opt)
{
	return !opt.mmdFlat ? "Illum" : opt.mmdShade ? "MmdShade" : "MmdFlat";
}

//! the materials a vertex or UV morph moves (the face skin of a full conversion), for the look's automatic part groups.
std::vector<bool> MorphedMaterials(const PmxModel& model)
{
	std::vector<int> materialOfVertex(model.vertices.size(), -1);
	std::size_t      at = 0;
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const std::size_t n = static_cast<std::size_t>(std::max(model.materials[m].indexCount, 0));
		for (std::size_t i = at; i < at + n && i < model.indices.size(); ++i)
			if (static_cast<std::size_t>(model.indices[i]) < materialOfVertex.size())
				materialOfVertex[static_cast<std::size_t>(model.indices[i])] = static_cast<int>(m);
		at += n;
	}
	std::vector<bool> out(model.materials.size(), false);
	auto mark = [&](int v) {
		if (v >= 0 && static_cast<std::size_t>(v) < materialOfVertex.size() && materialOfVertex[static_cast<std::size_t>(v)] >= 0)
			out[static_cast<std::size_t>(materialOfVertex[static_cast<std::size_t>(v)])] = true;
	};
	for (const PmxMorph& mo : model.morphs)
	{
		if (mo.type == PmxMorphType::Vertex)
			for (const auto& o : mo.vertexOffsets)
				mark(o.vertex);
		else if (mo.type == PmxMorphType::Uv)
			for (const PmxUvOffset& o : mo.uvOffsets)
				mark(o.vertex);
	}
	return out;
}

//! <outDir>/<name>.mmdlook.json, the MMD Material tool's tuning (a user file like physics.json); false when there is none.
bool LoadLook(const std::string& path, IConvertListener& listener, look::Look& out)
{
	auto bytes = ReadFileBytes(path);
	if (!bytes)
		return false;
	std::string error;
	if (!look::Read(std::string(bytes.Value().begin(), bytes.Value().end()), out, error))
	{
		Emit(listener, Severity::Warning, "MMD-LOOK-READ", path + ": " + error + " - the materials are written without the look");
		return false;
	}
	return true;
}

//! Writes <outDir>/<mtlFile> and its .cryasset (paths inside are below `assetDir`) and adds the .mtl to result.files. With a
//! look, the MmdFlat / MmdShade sub-materials get its resolved values in their PublicParams.
bool WriteMaterialFile(const PmxModel& model, const ConvertOptions& opt, const std::vector<MaterialOut>& mats, const std::vector<TextureOut>& texOut,
                       const std::string& mtlPath, const std::string& assetDir, const std::string& mtlFile, ConvertResult& result, Error& error,
                       const look::Look* pLook = nullptr)
{
	const std::vector<bool> morphed = pLook ? MorphedMaterials(model) : std::vector<bool>();
	auto gamePath = [&](const std::string& rel) { return assetDir + "/" + rel; };
	std::vector<std::string> mtlTextureDeps;
	std::string x = "<Material MtlFlags=\"524544\" vertModifType=\"0\">\n <SubMaterials>\n";
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		const PmxMaterial& pm = model.materials[m];
		const MaterialOut& mo = mats[m];
		const std::uint32_t flags = 0x80000u | 0x80u | mo.mtlFlags; // 64-bit genmask | pure child | 2-sided / no-shadow
		x += "  <Material Name=\"" + mo.ascii + "\" MtlFlags=\"" + std::to_string(flags) + "\" Shader=\"" + MaterialShaderName(opt) + "\" GenMask=\"0\" StringGenMask=\"\" SurfaceType=\"\" MatTemplate=\"\"";
		x += " Diffuse=\"" + F(SrgbToLinear(pm.diffuse.x)) + "," + F(SrgbToLinear(pm.diffuse.y)) + "," + F(SrgbToLinear(pm.diffuse.z)) + "\"";
		// Opacity: the PMX diffuse alpha. A blended material needs Opacity < 1 to enter the transparent list
		// (IRenderShaderResources::IsTransparent); the shader then multiplies it with the texture alpha
		// (Illum.cfx GatherAlpha), so a PMX alpha of 1 is written as kBlendOpacityMax.
		float opacity = std::min(std::max(pm.diffuse.w, 0.0f), 1.0f);
		if (mo.alpha.mode == AlphaMode::Translucent)
			opacity = std::min(opacity, kBlendOpacityMax);
		x += " Specular=\"0.04,0.04,0.04\" Opacity=\"" + F(opacity) + "\"";
		if (mo.alpha.mode == AlphaMode::Cutout)
			x += " AlphaTest=\"" + F(opt.alphaTestRef) + "\"";
		x += " Shininess=\"64\" vertModifType=\"0\" LayerAct=\"1\">\n";
		const int ti = pm.textureIndex;
		if (ti >= 0 && static_cast<std::size_t>(ti) < texOut.size() && texOut[static_cast<std::size_t>(ti)].ok && opt.writeTextures)
		{
			const std::string tp = gamePath("textures/" + texOut[static_cast<std::size_t>(ti)].fileName);
			x += "   <Textures>\n    <Texture Map=\"Diffuse\" File=\"" + XmlEscape(tp) + "\"/>\n   </Textures>\n";
			if (std::find(mtlTextureDeps.begin(), mtlTextureDeps.end(), tp) == mtlTextureDeps.end())
				mtlTextureDeps.push_back(tp);
		}
		else if (ti < 0)
		{
			// an untextured material (plain colour - common on props and stages) gets the engine's white map: with no diffuse map
			// the stock shaders sample the "Replace Me" texture (RendererResources.cpp s_ptexNoTexture), not white
			x += "   <Textures>\n    <Texture Map=\"Diffuse\" File=\"%ENGINE%/EngineAssets/Textures/White.dds\"/>\n   </Textures>\n";
		}
		else
		{
			x += "   <Textures />\n";   // a texture that was not written (--no-textures, unreadable): the missing map stays visible
		}
		if (opt.mmdFlat)
		{
			// MmdOutline.cfi parameters from the PMX edge: flag 0x10 -> Outline Edge, edge colour (sRGB) -> Outline Color
			// (linear, as Diffuse), its alpha -> Outline Opacity, edge size -> Outline Width = 3 x size px (0.5, the common size,
			// gives the shader default 1.5), clamped to the shader range 1..8
			const float w = std::min(std::max(3.0f * pm.edgeSize, 1.0f), 8.0f);
			std::vector<std::pair<std::string, std::string>> attrs = {
				{ "OutlineEdge", (pm.flags & PMX_MTL_EDGE) ? "1" : "0" },
				{ "OutlineColor", F(SrgbToLinear(pm.edgeColor.x)) + "," + F(SrgbToLinear(pm.edgeColor.y)) + "," + F(SrgbToLinear(pm.edgeColor.z)) + ",1" },
				{ "OutlineOpacity", F(std::min(std::max(pm.edgeColor.w, 0.0f), 1.0f)) },
				{ "OutlineWidth", F(w) } };
			if (pLook)
			{
				// the part group recorded in the look, else the automatic one (the editor uses the same rule)
				std::string tex;
				if (pm.textureIndex >= 0 && static_cast<std::size_t>(pm.textureIndex) < model.textures.size())
					tex = model.textures[static_cast<std::size_t>(pm.textureIndex)];
				const std::string autoGroup = look::Classify(mo.ascii + " " + pm.name + " " + pm.nameEn, tex, m < morphed.size() && morphed[m]);
				look::ApplyToParams(*pLook, mo.ascii, look::GroupOf(*pLook, mo.ascii, autoGroup), attrs);
			}
			x += "   <PublicParams";
			for (const auto& a : attrs)
				x += " " + a.first + "=\"" + XmlEscape(a.second) + "\"";
			x += "/>\n";
		}
		x += "  </Material>\n";
	}
	x += " </SubMaterials>\n</Material>\n";
	if (auto r = WriteFileText(mtlPath, x); !r)
	{
		error = r.GetError();
		return false;
	}
	const std::string meta = CryAssetXml("Material", gamePath(mtlFile), { mtlFile },
	                                     { { "subMaterialCount", std::to_string(model.materials.size()) }, { "textureCount", std::to_string(mtlTextureDeps.size()) } },
	                                     mtlTextureDeps);
	if (auto r = WriteFileText(mtlPath + ".cryasset", meta); !r)
	{
		error = r.GetError();
		return false;
	}
	result.files.push_back(OutputFile{ mtlPath, "Material" });
	return true;
}

//! The CDF attachment of a written skin: body / face (body1, body2, ... when split), mmdclothx_<sheet>, and the part skins
//! mmdpart_<id> (face-type: mmdpart_<id>_face; split: _p1, _p2, ...).
std::string SkinAttachmentName(const CeSkin& s)
{
	if (s.role == "sheetextra")
		return "mmdclothx_" + s.sheetName;
	if (!s.partId.empty())
		return "mmdpart_" + s.partId + (s.role == "face" ? "_face" : "") + (s.partCount > 1 ? "_p" + std::to_string(s.part) : std::string());
	return s.partCount > 1 ? s.role + std::to_string(s.part) : s.role;
}

//! the secondary motion that moves only part skins. A simulator of the physics fragment
//! (CA_BONE pendulum / spring / rope / grid strand, CA_PROW row) drives its joint's subtree (a row: every joint of its sheet); the skins
//! whose vertices any of those joints weighs are its owners. When every owner is a part ("mmdpart_..."), the simulator gets a line
//! <MMDPartSim AName=... Parts=...>: the runtime stops it while all of those parts are hidden and restarts it from rest when one is
//! shown again. Not an <Attachment>: the engine's attachment parser skips it (AttachmentManager.cpp:65-66).
std::string PartSimCdfFragment(const std::string& physicsFragment, const std::vector<CeSkin>& skins, const std::vector<VertexWeights>& weights,
                               const CeSkeleton& skel, const PhysicsPlan& plan, std::map<std::string, std::vector<std::string>>& simsOfPart)
{
	auto attr = [](const std::string& line, const char* key) {
		const std::string k = std::string(" ") + key + "=\"";
		const std::size_t a = line.find(k);
		if (a == std::string::npos)
			return std::string();
		const std::size_t b = line.find('"', a + k.size());
		return b == std::string::npos ? std::string() : line.substr(a + k.size(), b - a - k.size());
	};
	std::map<std::string, int> jointIndex;
	std::vector<std::vector<int>> children(skel.joints.size());
	for (std::size_t j = 0; j < skel.joints.size(); ++j)
	{
		jointIndex[skel.joints[j].name] = static_cast<int>(j);
		if (skel.joints[j].parent >= 0)
			children[static_cast<std::size_t>(skel.joints[j].parent)].push_back(static_cast<int>(j));
	}
	// owners per joint (index into owners)
	std::vector<std::string>   owners;
	std::vector<std::set<int>> jointOwners(skel.joints.size());
	for (const CeSkin& s : skins)
	{
		if (s.role == "sim")
			continue;   // the VCloth simulation mesh is not drawn
		const std::string owner = s.role == "sheet" ? "sheet:" + s.sheetKey : SkinAttachmentName(s);
		int oi = static_cast<int>(std::find(owners.begin(), owners.end(), owner) - owners.begin());
		if (oi == static_cast<int>(owners.size()))
			owners.push_back(owner);
		for (std::uint32_t pv : s.intToPmx)
		{
			const VertexWeights& w = weights[pv];
			for (int k = 0; k < w.count; ++k)
				if (w.weights[k] > 0.0f && w.joints[k] < jointOwners.size())
					jointOwners[w.joints[k]].insert(oi);
		}
	}
	auto collect = [&](int root, std::set<int>& out) {
		std::vector<int> stack{ root };
		while (!stack.empty())
		{
			const int j = stack.back();
			stack.pop_back();
			out.insert(jointOwners[static_cast<std::size_t>(j)].begin(), jointOwners[static_cast<std::size_t>(j)].end());
			for (int c : children[static_cast<std::size_t>(j)])
				stack.push_back(c);
		}
	};
	std::string x;
	std::size_t pos = 0;
	while (pos < physicsFragment.size())
	{
		std::size_t end = physicsFragment.find('\n', pos);
		if (end == std::string::npos)
			end = physicsFragment.size();
		const std::string line = physicsFragment.substr(pos, end - pos);
		pos = end + 1;
		const bool bone = line.find("<Attachment Type=\"CA_BONE\"") != std::string::npos;
		const bool row = line.find("<Attachment Type=\"CA_PROW\"") != std::string::npos;
		if (!bone && !row)
			continue;
		const std::string aname = attr(line, "AName");
		std::set<int>     simOwners;
		if (row)
		{
			const std::string key = attr(line, "MMD_Sheet");
			for (const PhysSheet& sh : plan.sheets)
				if (sh.key == key)
				{
					for (const auto& kv : sh.jointNames)
						if (const auto it = jointIndex.find(kv.second); it != jointIndex.end())
							collect(it->second, simOwners);
					for (const std::string& t : sh.tipNames)
						if (const auto it = jointIndex.find(t); it != jointIndex.end())
							collect(it->second, simOwners);
				}
		}
		else if (const auto it = jointIndex.find(attr(line, "BoneName")); it != jointIndex.end())
			collect(it->second, simOwners);
		if (simOwners.empty() ||
		    !std::all_of(simOwners.begin(), simOwners.end(), [&](int o) { return owners[static_cast<std::size_t>(o)].compare(0, 8, "mmdpart_") == 0; }))
			continue;
		std::string parts;
		for (int o : simOwners)
		{
			parts += (parts.empty() ? "" : ",") + owners[static_cast<std::size_t>(o)];
			simsOfPart[owners[static_cast<std::size_t>(o)]].push_back(aname);
		}
		x += "  <MMDPartSim AName=\"" + aname + "\"" + (line.find("PhysPropType=\"Rope\"") != std::string::npos ? " Rope=\"" + attr(line, "BoneName") + "\"" : std::string()) +
		     " Parts=\"" + parts + "\"/>\n";
	}
	return x;
}

} // namespace

std::string PartSimCdfLines(const std::string& physicsFragment, const std::vector<CeSkin>& skins, const std::vector<VertexWeights>& weights,
                            const CeSkeleton& skel, const PhysicsPlan& plan)
{
	std::map<std::string, std::vector<std::string>> simsOfPart;
	return PartSimCdfFragment(physicsFragment, skins, weights, skel, plan, simsOfPart);
}

std::string DefaultAssetName(const std::string& inputPmx, const PmxModel& model)
{
	std::string name = SanitizeAscii(FileStem(inputPmx));
	if (name.empty())
		name = TranslateName(FileStem(inputPmx));
	if (name.empty())
		name = SanitizeAscii(model.nameEn);
	if (name.empty())
		name = "mmd_model";
	return name;
}

ConvertResult ConvertModel(const ConvertOptions& opt, IConvertListener& callerListener)
{
	ConvertResult     result;
	RecordingListener listener(callerListener);
	auto fail = [&](const Error& e) {
		Emit(listener, Severity::Error, e.code.c_str(), e.message);
		result.ok = false;
		result.hasErrors = true;
		return result;
	};

	// wall time per phase (--timings) as info diagnostics to the caller only (not in the report: same bytes either way)
	using Clock = std::chrono::steady_clock;
	const auto t0 = Clock::now();
	auto timing = [&](const char* what, Clock::time_point since) {
		if (opt.timings)
			Emit(callerListener, Severity::Info, "MMD-TIME",
			     std::string(what) + ": " + F(std::chrono::duration<double>(Clock::now() - since).count()) + " s");
	};

	listener.OnProgress("parse", 0, 1);
	Expected<PmxModel> loaded = LoadPmxFile(opt.inputPmx, &listener);
	if (!loaded)
		return fail(loaded.GetError());
	PmxModel& model = loaded.Value();   // a baked drape moves vertices below (before the skins)
	listener.OnProgress("parse", 1, 1);
	if (!(opt.scale > 0.0f) || !std::isfinite(opt.scale))
		return fail(Error{ "MMD-OPT-SCALE", "scale must be a positive number" });

	// ---- names and paths
	std::string name = SanitizeAscii(opt.assetName);
	if (!opt.assetName.empty() && name != opt.assetName)
		return fail(Error{ "MMD-OPT-NAME", "--name must be ASCII [A-Za-z0-9_] without dots: '" + opt.assetName + "'" });
	if (name.empty())
		name = DefaultAssetName(opt.inputPmx, model);

	std::string assetDir = opt.assetDir;
	std::string assetDirSource = "option";
	if (assetDir.empty())
	{
		assetDir = DetectAssetDir(opt.outputDir);
		assetDirSource = "detected";
		if (assetDir.empty())
		{
			assetDir = "objects/mmd/" + name;
			assetDirSource = "default";
			Emit(listener, Severity::Info, "MMD-ASSETDIR-DEFAULT",
			     "output folder is not inside a project's asset folder; paths in .cdf/.mtl assume the files are placed at '" + assetDir + "'");
		}
	}
	for (char& c : assetDir)
		if (c == '\\')
			c = '/';
	while (!assetDir.empty() && assetDir.back() == '/')
		assetDir.pop_back();
	const std::string outDir = opt.outputDir;
	if (auto r = CreateDirectories(outDir); !r)
		return fail(r.GetError());
	auto outPath = [&](const std::string& rel) { return PathToUtf8(PathFromUtf8(outDir) / PathFromUtf8(rel)); };
	auto gamePath = [&](const std::string& rel) { return assetDir + "/" + rel; };

	CoordSpace space;
	space.scale = opt.scale;
	const std::string pmxDir = PathToUtf8(PathFromUtf8(opt.inputPmx).parent_path());

	// ---- --materials-only: the .mtl a full conversion with these options writes, and nothing else
	if (opt.materialsOnly)
	{
		std::vector<MaterialOut> mats;
		NameMaterials(model, mats);
		std::vector<TextureOut> texOut;
		std::size_t             texUsed = 0;
		Error                   e;
		if (!ReadTextures(model, pmxDir, listener, texOut, texUsed, e))
			return fail(e);
		for (const TextureOut& t : texOut)
			if (t.roles.count("diffuse") && !t.ok && opt.writeTextures)
				return fail(Error{ "MMD-MTL-TEXTURE", "texture '" + t.stored + "' cannot be read (" + t.error +
				                                      "); the material file is not rewritten (it would lose the map)" });
		DecideMaterialAlpha(model, opt, texOut, mats, listener);
		const std::string mtlFile = name + ".mtl";
		const std::string mtlPath = outPath(mtlFile);
		if (auto prev = ReadFileBytes(mtlPath))
		{
			if (auto r = WriteFileBytes(mtlPath + ".bak", prev.Value().data(), prev.Value().size()); !r)
				return fail(r.GetError());
			result.files.push_back(OutputFile{ mtlPath + ".bak", "" });
		}
		look::Look look;
		const bool hasLook = !opt.stage && LoadLook(outPath(name + ".mmdlook.json"), listener, look);
		if (!WriteMaterialFile(model, opt, mats, texOut, mtlPath, assetDir, mtlFile, result, e, hasLook ? &look : nullptr))
			return fail(e);
		if (hasLook && opt.mmdFlat)
			Emit(listener, Severity::Info, "MMD-LOOK", name + ".mmdlook.json: the material look is applied to the .mtl");
		Emit(listener, Severity::Info, "MMD-MTL-ONLY",
		     std::to_string(mats.size()) + " materials written with the " + MaterialShaderName(opt) + " shader; nothing else changed");
		result.ok = true;
		result.hasErrors = std::any_of(listener.all.begin(), listener.all.end(), [](const Diagnostic& d) { return d.severity == Severity::Error; });
		return result;
	}

	// ---- validation and morph statistics
	std::map<std::string, std::size_t> morphTypeCounts;
	for (const PmxMorph& mo : model.morphs)
		++morphTypeCounts[MorphTypeName(mo.type)];
	for (std::size_t m = 0; m < model.morphs.size(); ++m)
	{
		const PmxMorph& mo = model.morphs[m];
		// UV morphs are texture-coordinate frames (below), flip morphs are expanded in the motion bake like groups;
		// additional-UV and impulse morphs cannot be played: one line each, naming the morph and the reason
		if (mo.type == PmxMorphType::Uv || mo.type == PmxMorphType::Flip)
			continue;
		if (mo.type >= PmxMorphType::Uv1 && mo.type <= PmxMorphType::Uv4)
		{
			Emit(listener, Severity::Warning, "MMD-MORPH-UV-ADDITIONAL",
			     "morph '" + mo.name + "' (" + MorphTypeName(mo.type) + ") is not played: it moves additional UV channel " +
			         std::to_string(static_cast<int>(mo.type) - static_cast<int>(PmxMorphType::Uv)) +
			         ", which the converter does not carry (only MME effects read additional UVs)",
			     "morph:" + std::to_string(m));
			continue;
		}
		if (mo.type == PmxMorphType::Impulse)
		{
			Emit(listener, Severity::Warning, "MMD-MORPH-IMPULSE",
			     "morph '" + mo.name + "' (impulse) is not played: it pushes rigid bodies, and CryMMD has no runtime impulse hook (out of scope)",
			     "morph:" + std::to_string(m));
			continue;
		}
		if (mo.type != PmxMorphType::Vertex && !HasMaterialMorphJoint(model, m))
			Emit(listener, Severity::Warning, "MMD-MORPH-TYPE",
			     std::string("morph type '") + MorphTypeName(mo.type) + "' is kept in the sidecar only (handled in a later stage)", "morph:" + std::to_string(m));
	}

	// Materials touched by a vertex morph go to the face skin.
	std::vector<std::vector<int>> vertexMaterials(model.vertices.size());
	{
		std::size_t first = 0;
		for (std::size_t m = 0; m < model.materials.size(); ++m)
		{
			const std::size_t cnt = static_cast<std::size_t>(model.materials[m].indexCount);
			for (std::size_t i = first; i < first + cnt; ++i)
			{
				auto& list = vertexMaterials[model.indices[i]];
				if (list.empty() || list.back() != static_cast<int>(m))
					list.push_back(static_cast<int>(m));
			}
			first += cnt;
		}
	}
	std::vector<bool> faceMaterial(model.materials.size(), false);
	std::vector<std::set<int>> materialMorphs(model.materials.size()); // which morphs pulled a material in
	std::size_t invalidMorphVertices = 0, orphanMorphVertices = 0;
	for (std::size_t m = 0; m < model.morphs.size(); ++m)
	{
		const PmxMorph& mo = model.morphs[m];
		if (mo.type != PmxMorphType::Vertex)
			continue;
		for (const PmxVertexOffset& o : mo.vertexOffsets)
		{
			if (o.vertex < 0 || static_cast<std::size_t>(o.vertex) >= model.vertices.size())
			{
				++invalidMorphVertices;
				continue;
			}
			if (o.offset.x == 0.0f && o.offset.y == 0.0f && o.offset.z == 0.0f)
				continue;
			const auto& mats = vertexMaterials[static_cast<std::size_t>(o.vertex)];
			if (mats.empty())
				++orphanMorphVertices;
			for (int mat : mats)
			{
				faceMaterial[static_cast<std::size_t>(mat)] = true;
				materialMorphs[static_cast<std::size_t>(mat)].insert(static_cast<int>(m));
			}
		}
	}
	// a UV morph (type 3) is a texture-coordinate frame of the software-skinned face skin: its materials go there too
	std::vector<bool> uvMorphHasFrame(model.morphs.size(), false);
	for (std::size_t m = 0; m < model.morphs.size(); ++m)
	{
		const PmxMorph& mo = model.morphs[m];
		if (mo.type != PmxMorphType::Uv)
			continue;
		for (const PmxUvOffset& o : mo.uvOffsets)
		{
			if (o.vertex < 0 || static_cast<std::size_t>(o.vertex) >= model.vertices.size())
			{
				++invalidMorphVertices;
				continue;
			}
			if (o.offset.x == 0.0f && o.offset.y == 0.0f)
				continue;
			const auto& mats = vertexMaterials[static_cast<std::size_t>(o.vertex)];
			if (mats.empty())
				++orphanMorphVertices;
			for (int mat : mats)
			{
				faceMaterial[static_cast<std::size_t>(mat)] = true;
				materialMorphs[static_cast<std::size_t>(mat)].insert(static_cast<int>(m));
				uvMorphHasFrame[m] = true;
			}
		}
	}
	if (invalidMorphVertices)
		Emit(listener, Severity::Warning, "MMD-MORPH-INDEX", std::to_string(invalidMorphVertices) + " vertex morph entries reference vertices that do not exist; ignored");
	if (orphanMorphVertices)
		Emit(listener, Severity::Warning, "MMD-MORPH-ORPHAN", std::to_string(orphanMorphVertices) + " vertex morph entries move vertices that no face uses; ignored");

	if (opt.stage)
	{
		// a stage is one static mesh in its bind pose; morphs are not played (no face skin, no morph joints)
		std::fill(faceMaterial.begin(), faceMaterial.end(), false);
		std::fill(uvMorphHasFrame.begin(), uvMorphHasFrame.end(), false);
		if (!model.morphs.empty())
			Emit(listener, Severity::Info, "MMD-STAGE-MORPHS", std::to_string(model.morphs.size()) + " morph(s) are not played: a stage is a static mesh");
	}
	std::vector<int> bodyMaterials, faceMaterials;
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		if (model.materials[m].indexCount == 0)
			continue;
		(faceMaterial[m] ? faceMaterials : bodyMaterials).push_back(static_cast<int>(m));
	}
	const bool        hasFaceSkin = !faceMaterials.empty();
	std::vector<bool> morphHasFrame(model.morphs.size(), false);
	std::vector<int>  frameMorphs;
	for (std::size_t m = 0; m < model.morphs.size(); ++m)
		if (hasFaceSkin && (model.morphs[m].type == PmxMorphType::Vertex || uvMorphHasFrame[m]))
		{
			morphHasFrame[m] = true;
			frameMorphs.push_back(static_cast<int>(m));
		}
	{
		std::size_t uvFrames = 0;
		for (std::size_t m = 0; m < model.morphs.size(); ++m)
		{
			if (model.morphs[m].type != PmxMorphType::Uv)
				continue;
			if (morphHasFrame[m])
				++uvFrames;
			else
				Emit(listener, Severity::Warning, "MMD-MORPH-UV-EMPTY",
				     "morph '" + model.morphs[m].name + "' (uv) is not played: it moves no texture coordinate of a drawn vertex", "morph:" + std::to_string(m));
		}
		if (uvFrames)
			Emit(listener, Severity::Info, "MMD-MORPH-UV",
			     std::to_string(uvFrames) + " UV morph(s): texture-coordinate frames ('$<id>') of the face skin, weight joints <id>_blendWeightVertex");
	}
	if (!hasFaceSkin && morphTypeCounts["vertex"] > 0)
		Emit(listener, Severity::Warning, "MMD-MORPH-EMPTY", "vertex morphs exist but none moves a vertex; no face skin and no morph joints are written");

	// ---- skeleton and weights
	listener.OnProgress("skeleton", 0, 1);
	Expected<CeSkeleton> skelResult = BuildSkeleton(model, space, morphHasFrame, &listener);
	if (!skelResult)
		return fail(skelResult.GetError());

	// ---- physics plan: colliders, ropes; the skeleton is rebuilt with rope-safe names, rope
	// tips and extra collider joints. The per-model parameter file wins over the derived defaults.
	const std::string physicsFile = name + ".physics.json";
	Expected<PhysicsPlan> planResult = opt.stage ? Expected<PhysicsPlan>(PhysicsPlan{}) : BuildPhysicsPlan(model, skelResult.Value(), space, &listener);
	if (!planResult)
		return fail(planResult.GetError());
	PhysicsPlan plan = planResult.Value();
	bool        physicsFileExists = false;
	if (opt.stage && !model.rigidBodies.empty())
		Emit(listener, Severity::Info, "MMD-STAGE-PHYSICS", std::to_string(model.rigidBodies.size()) + " rigid bodies are not simulated: a stage is a static mesh");
	if (auto prev = opt.stage ? Expected<std::vector<std::uint8_t>>(Error{ "", "" }) : ReadFileBytes(outPath(physicsFile)))
	{
		physicsFileExists = true;
		auto parsed = JsonValue::Parse(std::string(prev.Value().begin(), prev.Value().end()));
		if (!parsed)
			return fail(Error{ "MMD-PHYS-PARAMS", physicsFile + ": " + parsed.GetError().message });
		ApplyPhysicsParams(parsed.Value(), model, plan, &listener);
		Emit(listener, Severity::Info, "MMD-PHYS-PARAMS", "physics parameters read from the existing " + physicsFile);
	}
	FinalizeSheets(plan, model, skelResult.Value(), space, &listener);
	FinalizeJiggle(plan, model, skelResult.Value(), space, &listener);
	FinalizePendulums(plan, &listener);
	if (!plan.ropes.empty() || !plan.colliders.empty() || !plan.sheets.empty())
	{
		const SkeletonExtras extras = MakeSkeletonExtras(plan, model, space);
		skelResult = BuildSkeleton(model, space, morphHasFrame, &listener, &extras);
		if (!skelResult)
			return fail(skelResult.GetError());
	}
	const CeSkeleton& skel = skelResult.Value();
	const std::vector<ChrProxy> chrProxies = BuildChrProxies(plan, skel);
	{
		std::size_t ropes = 0, tips = 0;
		for (const PhysRope& r : plan.ropes)
			if (r.enabled)
				++ropes, tips += r.syntheticTip ? 1 : 0;
		Emit(listener, Severity::Info, "MMD-PHYS-PLAN",
		     std::to_string(chrProxies.size()) + " colliders, " + std::to_string(ropes) + " ropes (" + std::to_string(tips) + " tip joints added), " +
		     std::to_string(plan.sheets.size()) + " sheets (" + [&]() { std::string s; for (const PhysSheet& sh : plan.sheets) s += (s.empty() ? "" : ", ") + sh.key + ": " + (sh.enabled ? sh.system : std::string("off")); return s; }() + "), " +
			     std::to_string(plan.lockedBodies.size()) + " locked bodies, " +
		     std::to_string(skel.joints.size()) + " joints");
		if (!plan.unhandledBodies.empty())
			Emit(listener, Severity::Warning, "MMD-PHYS-UNHANDLED", std::to_string(plan.unhandledBodies.size()) + " dynamic bodies are not simulated");
	}
	std::size_t       sdefCount = 0, qdefCount = 0, unweightedCount = 0, invalidBoneRefs = 0;
	const std::vector<VertexWeights> weights = BuildVertexWeights(model, skel, &listener, sdefCount, qdefCount, unweightedCount, invalidBoneRefs);
	if (sdefCount)
		Emit(listener, Severity::Warning, "MMD-WEIGHT-SDEF", std::to_string(sdefCount) + " SDEF vertices fall back to BDEF2 (same bones and weight)");
	if (qdefCount)
		Emit(listener, Severity::Warning, "MMD-WEIGHT-QDEF", std::to_string(qdefCount) + " QDEF vertices fall back to BDEF4");
	if (invalidBoneRefs)
		Emit(listener, Severity::Warning, "MMD-WEIGHT-BONE", std::to_string(invalidBoneRefs) + " vertex weights reference bones that do not exist; ignored");
	std::size_t unweightedUsed = 0;
	for (std::size_t v = 0; v < model.vertices.size(); ++v)
		if (weights[v].unweighted && !vertexMaterials[v].empty())
			++unweightedUsed;
	if (unweightedUsed)
		Emit(listener, Severity::Warning, "MMD-WEIGHT-NONE", std::to_string(unweightedUsed) + " rendered vertices have no valid bone weight; bound to mmd_root");
	listener.OnProgress("skeleton", 1, 1);

	// ---- drape bake: <name>.drape.json next to the parameter file moves the PMX vertices of a
	// VCloth part to the shape the engine's simulation settled them in, before any skin is built (render, sim, body share the move).
	// Without the file nothing changes.
	const std::string drapeFile = name + ".drape.json";
	std::unique_ptr<PmxModel> authoredModel;   // the PMX as read (a drape applied, or a capture to bake)
	DrapeFile                 drapeIn;
	bool                      drapeApplied = false;
	{
		auto bytes = opt.stage ? Expected<std::vector<std::uint8_t>>(Error{ "", "" }) : ReadFileBytes(outPath(drapeFile));   // no cloth on a stage
		if (bytes || !opt.drapeCapture.empty())
			authoredModel = std::make_unique<PmxModel>(model);
		if (bytes)
		{
			auto parsed = ParseDrapeFile(std::string(bytes.Value().begin(), bytes.Value().end()));
			std::string why;
			float       maxMove = 0.0f;
			if (!parsed)
				Emit(listener, Severity::Warning, "MMD-DRAPE-BAKE", drapeFile + " is ignored: " + parsed.GetError().message);
			else if (!ApplyDrape(model, parsed.Value(), why, &maxMove))
				Emit(listener, Severity::Warning, "MMD-DRAPE-BAKE", drapeFile + " is ignored (the authored shape is used): " + why);
			else
			{
				drapeIn = parsed.Value();
				drapeApplied = true;
				std::string parts;
				for (const std::string& p : drapeIn.parts)
					parts += (parts.empty() ? "" : ", ") + p;
				char msg[256];
				std::snprintf(msg, sizeof(msg), "%zu vertices moved, up to %.1f cm", drapeIn.offsets.size(), maxMove * space.scale * 100.0f);
				Emit(listener, Severity::Info, "MMD-DRAPE-BAKE", "baked drape of " + (parts.empty() ? std::string("a cloth part") : parts) + " applied from " + drapeFile + ": " + msg +
				                                                     " (delete the file or MMD Tool > Drape > Remove Drape for the authored shape)");
			}
		}
	}

	// ---- parts (HideParts.h): the materials a PMX hide morph switches leave the body /
	// face skin for skins of their own ("mmdpart_<id>"), so the runtime hides the whole attachment and stops what only moves it
	const std::vector<HidePart> hideParts = opt.stage ? std::vector<HidePart>() : PlanHideParts(model, skel.morphAsciiNames, skel.pmxMorphToJoint);
	std::vector<int> partOfMaterial(model.materials.size(), -1);
	for (std::size_t p = 0; p < hideParts.size(); ++p)
		for (int m : hideParts[p].materials)
			partOfMaterial[static_cast<std::size_t>(m)] = static_cast<int>(p);
	const std::size_t triCount = model.indices.size() / 3;
	std::vector<int>  triMaterial;   // PMX triangle -> material (built only for a model with parts)
	if (!hideParts.empty())
	{
		triMaterial.reserve(triCount);
		for (std::size_t m = 0; m < model.materials.size(); ++m)
			triMaterial.insert(triMaterial.end(), static_cast<std::size_t>(model.materials[m].indexCount) / 3, static_cast<int>(m));
		triMaterial.resize(triCount, -1);
	}

	// ---- material names
	std::vector<MaterialOut> mats;
	NameMaterials(model, mats);
	for (std::size_t m = 0; m < model.materials.size(); ++m)
	{
		mats[m].skin = model.materials[m].indexCount == 0 ? "" : (faceMaterial[m] ? "face" : "body");
		if (partOfMaterial[m] >= 0 && !mats[m].skin.empty())
			mats[m].skin = (faceMaterial[m] ? "face_part_" : "part_") + hideParts[static_cast<std::size_t>(partOfMaterial[m])].id;
	}

	// ---- skins
	std::vector<CeSkin> skins;
	std::vector<std::pair<std::string, SkinSplitPlan>> skinSplits; // skins split at the internal-vertex limit
	{
		int step = 0;
		const int total = (bodyMaterials.empty() ? 0 : 1) + (hasFaceSkin ? 1 : 0);
		// triangles of a VCloth sheet leave the body skin (region = a vertex weighted on the sheet's bones)
		const std::vector<int> triRegion = SheetTriangleRegions(plan, model);
		const bool anyRegion = std::any_of(triRegion.begin(), triRegion.end(), [](int r) { return r >= 0; });
		// what hangs on the sheet's ropes (belt straps, buckles) leaves the body too: a skin of its own next to the cloth
		std::vector<int> ropeRegion;
		if (anyRegion)
		{
			const std::vector<char> skipMats(faceMaterial.begin(), faceMaterial.end());
			ropeRegion = SheetRopeTriangleRegions(plan, model, triRegion, skipMats);
		}
		const bool anyPart = !hideParts.empty();
		// a triangle the body keeps when no sheet / rope region takes it
		auto bodyRegion = [&](std::size_t tr) { return !anyRegion || (triRegion[tr] < 0 && ropeRegion[tr] < 0); };
		std::vector<char> bodyKeep;
		if (anyRegion || anyPart)
		{
			bodyKeep.resize(anyRegion ? triRegion.size() : triCount);
			for (std::size_t tr = 0; tr < bodyKeep.size(); ++tr)
				bodyKeep[tr] = bodyRegion(tr) && (!anyPart || partOfMaterial[static_cast<std::size_t>(triMaterial[tr])] < 0) ? 1 : 0;
		}
		// a skin cut by part lists the materials it has triangles of (the tangent frames are still computed over every material of
		// the body / face, so a vertex on a part border gets the same frame in both skins); the engine refuses every morph frame of a
		// skin when one is empty (VertexData.cpp CSoftwareVertexFrames::Create), so empty ones are left out
		auto partSkinFixup = [](CeSkin& s) {
			s.materials.clear();
			for (const CeSubset& sub : s.subsets)
				s.materials.push_back(sub.pmxMaterial);
			std::vector<CeMorphFrame> frames;
			for (CeMorphFrame& f : s.morphs)
				if (!f.extVertices.empty())
					frames.push_back(std::move(f));
				else
					++s.droppedEmptyMorphFrames;
			s.morphs.swap(frames);
		};
		auto addPartSkins = [&](const std::vector<int>& skinMaterials, const std::vector<int>& morphs, bool face) -> bool {
			for (std::size_t p = 0; p < hideParts.size(); ++p)
			{
				std::vector<char> keep(triCount, 0);
				bool              any = false;
				for (std::size_t tr = 0; tr < triCount; ++tr)
				{
					const std::size_t m = static_cast<std::size_t>(triMaterial[tr]);
					if (partOfMaterial[m] == static_cast<int>(p) && faceMaterial[m] == face && (face || bodyRegion(tr)))
						keep[tr] = 1, any = true;
				}
				if (!any)
					continue;
				const std::string pname = name + (face ? "_face_part_" : "_part_") + hideParts[p].id;
				SkinSplitPlan     split;
				auto s = BuildSkinParts(model, skel, weights, space, skinMaterials, morphs, opt.flipV, pname, face ? "face" : "body", &keep, split);
				if (!s)
				{
					fail(s.GetError());
					return false;
				}
				if (split.parts.size() > 1)
					skinSplits.push_back({ pname, split });
				for (CeSkin& part : s.Value())
				{
					part.partId = hideParts[p].id;
					partSkinFixup(part);
					skins.push_back(std::move(part));
				}
			}
			return true;
		};
		if (!bodyMaterials.empty())
		{
			listener.OnProgress("mesh", static_cast<std::size_t>(step++), static_cast<std::size_t>(total));
			SkinSplitPlan split;
			auto s = BuildSkinParts(model, skel, weights, space, bodyMaterials, {}, opt.flipV, name + "_body", "body", (anyRegion || anyPart) ? &bodyKeep : nullptr, split);
			if (!s)
				return fail(s.GetError());
			if (split.parts.size() > 1)
				skinSplits.push_back({ name + "_body", split });
			for (CeSkin& part : s.Value())
			{
				if (anyPart)
					partSkinFixup(part);
				skins.push_back(std::move(part));
			}
			if (anyPart && !addPartSkins(bodyMaterials, {}, false))
				return result;
		}
		for (std::size_t si = 0; si < plan.sheets.size() && anyRegion; ++si)
		{
			const PhysSheet& sh = plan.sheets[si];
			std::vector<char> keep(triRegion.size(), 0);
			std::vector<int>  regionMats;
			std::map<int, std::vector<std::size_t>> trisOfMat;
			std::size_t first = 0;
			for (std::size_t m = 0; m < model.materials.size(); ++m)
			{
				const std::size_t cnt = static_cast<std::size_t>(model.materials[m].indexCount);
				for (std::size_t i = first; i < first + cnt; i += 3)
					if (triRegion[i / 3] == static_cast<int>(si))
					{
						keep[i / 3] = 1;
						trisOfMat[static_cast<int>(m)].push_back(i / 3);
					}
				first += cnt;
			}
			if (trisOfMat.empty())
				continue;
			for (const auto& kv : trisOfMat)
			{
				if (faceMaterial[static_cast<std::size_t>(kv.first)])
					return fail(Error{ "MMD-SHEET-MORPH", "sheet '" + sh.key + "' covers material " + std::to_string(kv.first) + ", which a vertex morph moves; VCloth sheets cannot carry morphs" });
				regionMats.push_back(kv.first);
			}
			auto rs = BuildSkin(model, skel, weights, space, regionMats, {}, opt.flipV, name + "_" + sh.name, "sheet", &keep);
			if (!rs)
				return fail(rs.GetError());
			rs.Value().sheetKey = sh.key;
			skins.push_back(std::move(rs.Value()));
			// sim skin: the material with the most region triangles (the outer layer; the coincident '_re' inner layer and
			// trims wrap onto it), pinned by the weight on bones outside the sheet
			int primary = regionMats.front();
			for (const auto& kv : trisOfMat)
				if (kv.second.size() > trisOfMat[primary].size())
					primary = kv.first;
			const std::vector<float> pin = SheetPinWeights(sh, model);
			SimCageParams cage;
			cage.enabled = sh.vcloth.simMesh == "cage" && sh.closed;
			cage.columns = sh.vcloth.cageColumns;
			cage.rowSpacing = sh.vcloth.cageRowSpacing;
			cage.surface = sh.vcloth.cageSurface;
			auto ss = BuildSimSkin(model, weights, space, trisOfMat[primary], primary, pin, opt.flipV, name + "_" + sh.name + "_sim", sh.vcloth.simWeld,
			                       sh.vcloth.wrapOuterLayers, cage);
			if (!ss)
				return fail(ss.GetError());
			ss.Value().sheetKey = sh.key;
			skins.push_back(std::move(ss.Value()));
			// the pieces hanging on the sheet's ropes, an ordinary (GPU-skinned) skin the ropes drive
			std::vector<char> keepExtra(ropeRegion.size(), 0);
			std::set<int>     extraMats;
			{
				std::size_t f = 0;
				for (std::size_t m = 0; m < model.materials.size(); ++m)
				{
					const std::size_t cnt = static_cast<std::size_t>(model.materials[m].indexCount);
					for (std::size_t i = f; i < f + cnt; i += 3)
						if (ropeRegion[i / 3] == static_cast<int>(si))
						{
							keepExtra[i / 3] = 1;
							extraMats.insert(static_cast<int>(m));
						}
					f += cnt;
				}
			}
			if (!extraMats.empty())
			{
				auto xs = BuildSkin(model, skel, weights, space, std::vector<int>(extraMats.begin(), extraMats.end()), {}, opt.flipV,
				                    name + "_" + sh.name + "Extra", "sheetextra", &keepExtra);
				if (!xs)
					return fail(xs.GetError());
				xs.Value().sheetKey = sh.key;
				xs.Value().sheetName = sh.name;
				skins.push_back(std::move(xs.Value()));
			}
		}
		if (hasFaceSkin)
		{
			listener.OnProgress("mesh", static_cast<std::size_t>(step++), static_cast<std::size_t>(total));
			// a part material the vertex morphs move (e.g. a pet or mascot piece) leaves the face skin for a face-type part skin
			std::vector<char> faceKeep;
			bool              facePart = false;
			if (anyPart)
			{
				faceKeep.assign(triCount, 0);
				for (std::size_t tr = 0; tr < triCount; ++tr)
				{
					const std::size_t m = static_cast<std::size_t>(triMaterial[tr]);
					if (!faceMaterial[m])
						continue;
					if (partOfMaterial[m] < 0)
						faceKeep[tr] = 1;
					else
						facePart = true;
				}
			}
			SkinSplitPlan split;
			if (!facePart || std::find(faceKeep.begin(), faceKeep.end(), 1) != faceKeep.end())
			{
				auto s = BuildSkinParts(model, skel, weights, space, faceMaterials, frameMorphs, opt.flipV, name + "_face", "face", facePart ? &faceKeep : nullptr, split);
				if (!s)
					return fail(s.GetError());
				if (split.parts.size() > 1)
					skinSplits.push_back({ name + "_face", split });
				for (CeSkin& part : s.Value())
				{
					if (facePart)
						partSkinFixup(part);
					skins.push_back(std::move(part));
				}
			}
			if (facePart && !addPartSkins(faceMaterials, frameMorphs, true))
				return result;
		}
		listener.OnProgress("mesh", static_cast<std::size_t>(total), static_cast<std::size_t>(total));
	}
	if (skins.empty())
		return fail(Error{ "MMD-MESH-EMPTY", "the model has no faces" });
	// say how a skin above the internal-vertex limit was split, and name the parts in the material table
	for (const auto& sp : skinSplits)
	{
		std::string parts;
		for (const CeSkin& s : skins)
			if (s.baseName == sp.first && s.partCount > 1)
			{
				parts += (parts.empty() ? "" : "; ") + s.name + ": " + std::to_string(s.materials.size()) + " materials, " +
				         std::to_string(s.intVertices.size()) + " internal vertices, " + std::to_string(s.indices.size() / 3) + " triangles, " +
				         std::to_string(s.morphs.size()) + " morph frames";
				for (int m : s.materials)
					if (mats[static_cast<std::size_t>(m)].skin == s.role)
						mats[static_cast<std::size_t>(m)].skin = s.role + std::to_string(s.part);
			}
		std::string cut;
		for (int m : sp.second.cutMaterials)
			cut += (cut.empty() ? "" : ", ") + mats[static_cast<std::size_t>(m)].ascii;
		Emit(listener, Severity::Info, "MMD-SKIN-SPLIT",
		     "skin '" + sp.first + "' needs " + std::to_string(sp.second.internalVertices) + " internal vertices; a skin file holds at most " +
		         std::to_string(sp.second.limit) + " (16-bit internal indices), so it is written as " + std::to_string(sp.second.parts.size()) +
		         " attached skins split by material" + (cut.empty() ? "" : " and inside " + cut + " (" + std::to_string(sp.second.cutVertices) + " vertices on the cuts, written in both parts)") +
		         ": " + parts);
	}

	// ---- drape bake capture: the runtime's settled particles -> <name>.drape.json, nothing else is written
	if (!opt.drapeCapture.empty())
	{
		auto bytes = ReadFileBytes(opt.drapeCapture);
		if (!bytes)
			return fail(bytes.GetError());
		auto capture = ParseDrapeCapture(std::string(bytes.Value().begin(), bytes.Value().end()));
		if (!capture)
			return fail(capture.GetError());
		std::map<std::uint32_t, Vec3> merged;   // offsets of parts not in this capture stay
		if (drapeApplied)
			for (const DrapeVertexOffset& o : drapeIn.offsets)
				merged[o.vertex] = o.offset;
		DrapeFile out;
		out.pmxVertices = static_cast<std::uint32_t>(authoredModel->vertices.size());
		out.settings = capture.Value().settings;
		if (drapeApplied)
			for (const std::string& p : drapeIn.parts)
				out.parts.push_back(p);
		for (const DrapeCapturePart& part : capture.Value().parts)
		{
			const PhysSheet* sheet = nullptr;
			for (const PhysSheet& sh : plan.sheets)
				if (EqualsNoCase("mmdcloth_" + sh.name, part.attachment))   // the engine lower-cases attachment names
					sheet = &sh;
			const CeSkin* render = nullptr;
			const CeSkin* sim = nullptr;
			for (const CeSkin& s : skins)
				if (sheet && s.sheetKey == sheet->key && s.role == "sim")
					sim = &s;
				else if (sheet && s.sheetKey == sheet->key && s.role == "sheet")
					render = &s;
			if (!sheet || !render || !sim)
				return fail(Error{ "MMD-DRAPE-CAPTURE", "the capture names '" + part.attachment + "', which this conversion does not write as a VCloth part" });
			// the particles are in the preview's pose: bind space only if no joint the preview posed (Arms down) skins this cloth
			if (!capture.Value().posedJoints.empty())
			{
				std::vector<char> posed(skel.joints.size(), 0);
				for (std::size_t j = 0; j < skel.joints.size(); ++j)
				{
					const int parent = skel.joints[j].parent;
					posed[j] = (parent >= 0 && posed[static_cast<std::size_t>(parent)]) ||
					           std::find(capture.Value().posedJoints.begin(), capture.Value().posedJoints.end(), skel.joints[j].name) != capture.Value().posedJoints.end();
				}
				for (std::uint32_t v : render->extToPmx)
					for (int k = 0; v < weights.size() && k < weights[v].count; ++k)
						if (weights[v].joints[k] < posed.size() && posed[weights[v].joints[k]])
							return fail(Error{ "MMD-DRAPE-CAPTURE", "'" + part.attachment + "' is skinned to " + skel.joints[weights[v].joints[k]].name +
							                                            ", which the preview turned (Arms down): drape it with Arms down 0" });
			}
			DrapeBakeStats st;
			auto offsets = ComputeDrapeOffsets(*authoredModel, model, space, *render, *sim, part.positions, st);
			if (!offsets)
				return fail(offsets.GetError());
			for (std::uint32_t v : render->extToPmx)
				merged.erase(v);
			for (const DrapeVertexOffset& o : offsets.Value())
				merged[o.vertex] = o.offset;
			if (std::find(out.parts.begin(), out.parts.end(), part.attachment) == out.parts.end())
				out.parts.push_back(part.attachment);
			out.stats.push_back({ part.attachment + ".renderVertices", static_cast<double>(st.renderVertices) });
			out.stats.push_back({ part.attachment + ".moved", static_cast<double>(st.moved) });
			out.stats.push_back({ part.attachment + ".meanMoveCm", st.meanMoveCm });
			out.stats.push_back({ part.attachment + ".maxMoveCm", st.maxMoveCm });
			out.stats.push_back({ part.attachment + ".pinnedMaxCm", st.pinnedMaxCm });
			out.stats.push_back({ part.attachment + ".edgeP95Pct", st.edgeP95Pct });
			out.stats.push_back({ part.attachment + ".edgeMaxStretchPct", st.edgeMaxStretchPct });
			out.stats.push_back({ part.attachment + ".edgeMaxCompressPct", st.edgeMaxCompressPct });
			char msg[512];
			std::snprintf(msg, sizeof(msg),
			              "%s: %zu of %zu render vertices moved (mean %.2f cm, max %.2f cm); pinned particles moved up to %.2f cm; sim edges against "
			              "the shape before: |change| p95 %.1f %%, max stretch %.1f %%, max compression %.1f %%",
			              part.attachment.c_str(), st.moved, st.renderVertices, st.meanMoveCm, st.maxMoveCm, st.pinnedMaxCm, st.edgeP95Pct,
			              st.edgeMaxStretchPct, st.edgeMaxCompressPct);
			Emit(listener, Severity::Info, "MMD-DRAPE-CAPTURE", msg);
		}
		for (const auto& kv : merged)
			out.offsets.push_back(DrapeVertexOffset{ kv.first, kv.second });
		out.fingerprint = DrapeFingerprint(*authoredModel, out.offsets);
		const std::string p = outPath(drapeFile);
		if (auto r = WriteFileText(p, DrapeFileJson(out)); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "" });
		Emit(listener, Severity::Info, "MMD-DRAPE-CAPTURE", drapeFile + " written: " + std::to_string(out.offsets.size()) + " vertex offsets");
		result.ok = true;
		result.hasErrors = std::any_of(listener.all.begin(), listener.all.end(), [](const Diagnostic& d) { return d.severity == Severity::Error; });
		return result;
	}

	// ---- drape pre-bake: the gravity-settled shape of a VCloth part, fitted to rotations of its joints (CDF <MMDDrape>)
	std::map<std::string, DrapeResult> drapes;
	for (const PhysSheet& sh : plan.sheets)
	{
		if (sh.partOf < 0 || !sh.enabled || static_cast<std::size_t>(sh.partOf) >= plan.sheets.size())
			continue;
		const PhysSheet& strip = plan.sheets[static_cast<std::size_t>(sh.partOf)];
		if (!strip.drape.enabled)
			continue;
		const CeSkin* sim = nullptr;
		for (const CeSkin& s : skins)
			if (s.role == "sim" && s.sheetKey == sh.key)
				sim = &s;
		if (!sim)
		{
			Emit(listener, Severity::Warning, "MMD-DRAPE", "sheet '" + strip.key + "': Drape is on but the part '" + sh.key + "' has no sim skin; no drape");
			continue;
		}
		listener.OnProgress("drape", 0, 1);
		auto dr = SolveSheetDrape(plan, strip, sh, skel, *sim, &listener);
		listener.OnProgress("drape", 1, 1);
		if (!dr)
		{
			Emit(listener, Severity::Warning, "MMD-DRAPE", "sheet '" + strip.key + "': " + dr.GetError().message + "; no drape");
			continue;
		}
		const DrapeResult& r = dr.Value();
		char msg[512];
		std::snprintf(msg, sizeof(msg),
		              "part '%s': %zu joints draped (%s, pose %s); fit error mean %.2f / p95 %.2f / max %.2f cm; target edges p95 %.1f %%, max stretch "
		              "%.1f %%; free particles > 1 cm in a collider: %d (pose), %d (bind); pinned moved max %.2f cm; self crossings %d",
		              sh.key.c_str(), r.rotations.size(), strip.drape.regions.c_str(), strip.drape.pose.c_str(), r.fitError.meanCm, r.fitError.p95Cm,
		              r.fitError.maxCm, r.fittedEdges.p95AbsPct, r.fittedEdges.maxStretchPct, r.penetrationsFitted, r.penetrationsBind, r.pinnedMoved.maxCm,
		              r.selfCrossingsFitted);
		Emit(listener, Severity::Info, "MMD-DRAPE", msg);
		drapes[sh.key] = r;
	}
	{
		std::map<int, std::size_t> partVertices; // a material cut between parts counts the render vertices of every part
		for (const CeSkin& s : skins)
			for (const CeSubset& sub : s.subsets)
			{
				if (s.partCount > 1)
					partVertices[sub.pmxMaterial] += static_cast<std::size_t>(sub.numVertices);
				else
					mats[static_cast<std::size_t>(sub.pmxMaterial)].vertices = static_cast<std::size_t>(sub.numVertices);
			}
		for (const auto& kv : partVertices)
			mats[static_cast<std::size_t>(kv.first)].vertices = kv.second;
	}
	// ---- face shape (MmdShade only): head-ellipsoid proxy normals, their weight and an
	// under-chin bias in the vertex colour of the render skins; every other output is unchanged
	if (opt.mmdFlat && opt.mmdShade && !opt.stage)
	{
		const FaceShapeData face = BuildFaceShape(model, skel, weights, space, faceMaterial);
		std::size_t coloured = 0;
		for (CeSkin& s : skins)
			coloured += ApplyFaceShapeColors(face, s);
		if (face.ok)
			Emit(listener, Severity::Info, "MMD-FACE-SHAPE", face.reason + " (" + std::to_string(coloured) + " render vertices carry the data)");
		else
			Emit(listener, Severity::Warning, "MMD-FACE-SHAPE", face.reason);
		// eye parts carry their eye's fixed point and normal instead (written over the face data of eye whites)
		const EyeData eyes = BuildEyeData(model, skel, weights, space, face);
		std::size_t eyeColoured = 0;
		for (CeSkin& s : skins)
			eyeColoured += ApplyEyeColors(eyes, space, model, s);
		if (eyes.ok)
			Emit(listener, Severity::Info, "MMD-EYE-SHADE", eyes.reason + " (" + std::to_string(eyeColoured) + " render vertices carry the data)");
		else
			Emit(listener, Severity::Warning, "MMD-EYE-SHADE", eyes.reason);
	}
	for (const CeSkin& s : skins)
		if (s.role == "face" && s.morphedMultiBoneVertices)
			Emit(listener, Severity::Info, "MMD-MORPH-DQ",
			     std::to_string(s.morphedMultiBoneVertices) + " morphed vertices have several bone influences; the software-skinned face skin uses dual-quaternion skinning there");
	for (std::size_t m = 0; m < model.materials.size(); ++m)
		if (faceMaterial[m])
			Emit(listener, Severity::Info, "MMD-MORPH-MATERIAL", "material is moved by " + std::to_string(materialMorphs[m].size()) + " vertex morph(s); placed in the face skin",
			     "material:" + std::to_string(m) + ":" + mats[m].ascii);

	timing("parse, skeleton, skins, physics", t0);
	// ---- textures (read and decoded), per-material alpha decision, texture alpha in use
	const auto              tex0 = Clock::now();
	std::vector<TextureOut> texOut;
	std::size_t             texUsed = 0; // textures some material uses: progress "textures" = decode (first half) + encode
	{
		Error e;
		if (!ReadTextures(model, pmxDir, listener, texOut, texUsed, e))
			return fail(e);
	}
	timing("textures: read, hash, decode", tex0);
	const auto tAlpha = Clock::now();
	DecideMaterialAlpha(model, opt, texOut, mats, listener);
	timing("textures: alpha decision", tAlpha);

	// ---- write textures: BC7 (squish-ccr, RC's settings) laid out like a loose RC asset; toon ramps and top levels that are not
	// multiples of 4 stay BGRA8; --textures bgra8 writes every texture as
	if (opt.writeTextures)
	{
		// textures of an earlier conversion that are still valid: keyed by output path; anything unreadable = encode.
		// The record is its own file, not part of <name>.mmd.json, so that the sidecar of a --no-textures run still equals the
		// deployed one (a runtime plugin of an older version compares the two to choose its fast path).
		const std::string textureRecordFile = "textures/" + name + ".textures.json";
		std::map<std::string, PreviousTexture> previous;
		if (!opt.reuseTexturesDir.empty())
		{
			const std::string record = PathToUtf8(PathFromUtf8(opt.reuseTexturesDir) / PathFromUtf8(textureRecordFile));
			if (auto bytes = ReadFileBytes(record))
				if (auto parsed = JsonValue::Parse(std::string(bytes.Value().begin(), bytes.Value().end())))
					for (const JsonValue& e : parsed.Value().Get("textures").Items())
						if (!e.Get("output").AsString().empty() && !e.Get("encodeKey").AsString().empty())
							previous[e.Get("output").AsString()] = PreviousTexture{ e.Get("encodeKey").AsString(), static_cast<std::uint64_t>(e.Get("outputBytes").AsInt()),
							                                                        static_cast<int>(e.Get("mips").AsInt()) };
		}
		std::size_t   reused = 0, encoded = 0, cached = 0;
		bool          madeDir = false;
		CTextureCache cache(opt.textureCacheDir);
		// 1. per texture in PMX order: format, encode key, reuse of an earlier output (diagnostics in PMX order)
		const auto tReuse = Clock::now();
		std::vector<TextureOut*>    toEncode;
		std::vector<TextureFormat>  formats(texOut.size(), opt.textureFormat);
		for (TextureOut& t : texOut)
		{
			if (!t.ok)
				continue;
			if (listener.IsCancelled())
				return fail(Error{ "MMD-CANCELLED", "conversion cancelled" });
			if (!madeDir)
			{
				if (auto r = CreateDirectories(outPath("textures")); !r)
					return fail(r.GetError());
				madeDir = true;
			}
			TextureFormat format = opt.textureFormat;
			if (format == TextureFormat::Bc7 && t.roles.count("toon"))
			{
				format = TextureFormat::Bgra8;
				Emit(listener, Severity::Info, "MMD-TEX-UNCOMPRESSED", "texture '" + t.stored + "' is a toon ramp: kept uncompressed (BGRA8; block compression bands a ramp)",
				     "texture:" + std::to_string(t.pmxIndex));
			}
			else if (format == TextureFormat::Bc7 && !CanBlockCompress(t.width, t.height))
			{
				format = TextureFormat::Bgra8;
				Emit(listener, Severity::Info, "MMD-TEX-UNCOMPRESSED",
				     "texture '" + t.stored + "' is " + std::to_string(t.width) + "x" + std::to_string(t.height) + ": not a multiple of 4, kept uncompressed (BGRA8)",
				     "texture:" + std::to_string(t.pmxIndex));
			}
			formats[static_cast<std::size_t>(t.pmxIndex)] = format;
			t.format = TextureFormatName(format);
			t.encodeKey = TextureEncodeKey(t, t.format);
			const std::string p = outPath("textures/" + t.fileName);
			auto prev = previous.find("textures/" + t.fileName);
			if (prev != previous.end() && prev->second.encodeKey == t.encodeKey && prev->second.mips > 0)
			{
				// same source bytes and settings as the earlier output: take it over (nothing to do when it is this very file).
				// a hard link where the file system allows it (the scratch folders of Sandbox's re-import and Rebuild are on
				// the asset folder's volume), else a copy; the callers' compare sees the same file and skips it
				namespace fs = std::filesystem;
				std::error_code ec;
				const fs::path  from = PathFromUtf8(opt.reuseTexturesDir) / PathFromUtf8("textures/" + t.fileName);
				const fs::path  to = PathFromUtf8(p);
				const std::uintmax_t size = fs::file_size(from, ec);
				if (!ec && size == prev->second.outputBytes)
				{
					bool same = fs::exists(to, ec) && fs::equivalent(from, to, ec);
					if (!same)
					{
						fs::remove(to, ec);
						ec.clear();
						fs::create_hard_link(from, to, ec);
						same = !ec;
					}
					if (same || fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec))
					{
						t.reused = true;
						t.mips = prev->second.mips;
						t.outputBytes = size;
					}
				}
			}
			if (!t.reused && cache.Enabled() && cache.Take(t.encodeKey, PathFromUtf8(p), t.mips, t.outputBytes))
			{
				t.reused = true;
				++cached;
			}
			else if (t.reused)
				++reused;
			if (t.reused && !ApplyStreaming(PathFromUtf8(p), opt.streamTextures))
				return fail(Error{ "MMD-TEX-WRITE", "cannot rewrite " + p });
			if (t.reused)
				t.image = Image(); // release memory
			else
				toEncode.push_back(&t);
		}
		timing("textures: reuse check", tReuse);

		// 2. mip chains of the textures to encode, in parallel; BGRA8 files are written out right there
		const auto tMips = Clock::now();
		std::vector<std::vector<Image>>         chains(toEncode.size());
		std::vector<std::vector<std::uint8_t>>  files(toEncode.size());
		ParallelFor(toEncode.size(), opt.textureThreads, [&](std::size_t k) {
			TextureOut& t = *toEncode[k];
			if (formats[static_cast<std::size_t>(t.pmxIndex)] == TextureFormat::Bc7 && t.alphaUnused)
				for (std::size_t i = 3; i < t.image.rgba.size(); i += 4)
					t.image.rgba[i] = 255;
			chains[k] = BuildMipChain(std::move(t.image), t.srgb);
			t.image = Image();
			if (formats[static_cast<std::size_t>(t.pmxIndex)] == TextureFormat::Bc7)
				t.mips = std::min(static_cast<int>(chains[k].size()), BlockMipCount(t.width, t.height));
			else
			{
				files[k] = WriteDdsBgra8(chains[k], t.srgb);
				t.mips = static_cast<int>(chains[k].size());
				chains[k].clear();
			}
		});
		timing("textures: mip chains", tMips);

		// 3. BC7: the blocks of every file in one worker pool (same bytes as one file at a time)
		const auto tBc7 = Clock::now();
		{
			std::vector<const std::vector<Image>*> bc7Chains;
			std::vector<char>                      bc7Srgb;
			std::vector<std::size_t>               bc7Index;
			for (std::size_t k = 0; k < toEncode.size(); ++k)
				if (!chains[k].empty())
				{
					bc7Chains.push_back(&chains[k]);
					bc7Srgb.push_back(toEncode[k]->srgb ? 1 : 0);
					bc7Index.push_back(k);
				}
			std::vector<std::vector<std::uint8_t>> bc7 = WriteDdsBc7Many(bc7Chains, bc7Srgb, opt.textureThreads);
			for (std::size_t j = 0; j < bc7Index.size(); ++j)
			{
				SetBc7Streaming(bc7[j].data(), bc7[j].size(), opt.streamTextures);
				files[bc7Index[j]] = std::move(bc7[j]);
				chains[bc7Index[j]].clear();
			}
		}
		timing("textures: BC7 encoding", tBc7);

		// 4. files in PMX order
		const auto tWrite = Clock::now();
		std::size_t written = 0;
		std::size_t next = 0; // into toEncode
		for (TextureOut& t : texOut)
		{
			if (!t.ok)
				continue;
			const std::string p = outPath("textures/" + t.fileName);
			if (!t.reused)
			{
				std::vector<std::uint8_t>& dds = files[next++];
				++encoded;
				t.outputBytes = dds.size();
				// a hard link of an earlier output in this folder must not be written through: a new file instead
				std::error_code ec;
				std::filesystem::remove(PathFromUtf8(p), ec);
				if (auto r = WriteFileBytes(p, dds.data(), dds.size()); !r)
					return fail(r.GetError());
				if (cache.Enabled())
					cache.Store(t.encodeKey, PathFromUtf8(p), dds, t.mips);
				dds = std::vector<std::uint8_t>();
			}
			listener.OnProgress("textures", texUsed + ++written, 2 * texUsed);
			const std::string meta = CryAssetXml("Texture", gamePath("textures/" + t.fileName), { t.fileName },
			                                     { { "width", std::to_string(t.width) }, { "height", std::to_string(t.height) }, { "mipCount", std::to_string(t.mips) } }, {});
			if (auto r = WriteFileText(p + ".cryasset", meta); !r)
				return fail(r.GetError());
			result.files.push_back(OutputFile{ p, "Texture" });
		}
		timing("textures: writing", tWrite);
		if (madeDir)
		{
			// what each written .dds was made from: read back by a later --reuse-textures conversion
			JsonWriter j;
			j.BeginObject();
			j.Key("version").Int(1);
			j.Key("textures").BeginArray();
			for (const TextureOut& t : texOut)
			{
				if (!t.ok)
					continue;
				j.BeginObject();
				j.Key("output").String("textures/" + t.fileName);
				j.Key("stored").String(t.stored);
				j.Key("encodeKey").String(t.encodeKey);
				j.Key("outputBytes").UInt(t.outputBytes);
				j.Key("mips").Int(t.mips);
				j.EndObject();
			}
			j.EndArray();
			j.EndObject();
			const std::string p = outPath(textureRecordFile);
			if (auto r = WriteFileText(p, j.Str() + "\n"); !r)
				return fail(r.GetError());
			result.files.push_back(OutputFile{ p, "" });
		}
		if (!opt.reuseTexturesDir.empty())
			Emit(listener, Severity::Info, "MMD-TEX-REUSED",
			     std::to_string(reused) + " texture(s) unchanged, taken from " + opt.reuseTexturesDir + "; " + std::to_string(encoded) + " encoded" +
			         (cache.Enabled() ? ", " + std::to_string(cached) + " from the texture cache" : std::string()));
		else if (cache.Enabled())
			Emit(listener, Severity::Info, "MMD-TEX-CACHED",
			     std::to_string(cached) + " texture(s) taken from the texture cache " + opt.textureCacheDir + "; " + std::to_string(encoded) + " encoded");
		if (cache.Enabled() && encoded)
			cache.Trim(opt.textureCacheMaxBytes);
	}

	const auto tFiles = Clock::now();
	// ---- .mtl
	const std::string mtlFile = name + ".mtl";
	{
		Error e;
		look::Look look;
		const bool hasLook = !opt.stage && LoadLook(outPath(name + ".mmdlook.json"), listener, look);
		if (!WriteMaterialFile(model, opt, mats, texOut, outPath(mtlFile), assetDir, mtlFile, result, e, hasLook ? &look : nullptr))
			return fail(e);
		if (hasLook && opt.mmdFlat)
			Emit(listener, Severity::Info, "MMD-LOOK", name + ".mmdlook.json: the material look is applied to the .mtl");
	}

	CgfMaterialInfo mtlInfo;
	mtlInfo.libraryName = name;
	for (const MaterialOut& mo : mats)
		mtlInfo.subMaterialNames.push_back(mo.ascii);

	// ---- .chr + .chrparams
	const std::string chrFile = name + ".chr";
	const std::string chrparamsFile = name + ".chrparams";
	std::vector<int>  bboxJoints;
	Vec3              bboxExtNeg, bboxExtPos;
	const std::string cgfFile = name + ".cgf";
	if (opt.stage)
	{
		// one static mesh of every body part, bind pose, no bones
		std::size_t tris = 0, verts = 0;
		for (const CeSkin& sk : skins)
			tris += sk.indices.size() / 3, verts += sk.positions.size();
		const std::vector<std::uint8_t> bytes = WriteStaticMeshFile(skins, mtlInfo, name);
		const std::string p = outPath(cgfFile);
		if (auto r = WriteFileBytes(p, bytes.data(), bytes.size()); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("Mesh", gamePath(cgfFile), { cgfFile },
		                                     { { "materialCount", std::to_string(mats.size()) },
		                                       { "triangleCount", std::to_string(tris) },
		                                       { "vertexCount", std::to_string(verts) } },
		                                     { "./" + mtlFile });
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "Mesh" });
		Emit(listener, Severity::Info, "MMD-STAGE", cgfFile + ": static mesh, " + std::to_string(tris) + " triangles, " + std::to_string(verts) + " vertices");
	}
	else
	{
		const std::vector<std::uint8_t> chr = WriteChrFile(skel, mtlInfo, chrProxies);
		const std::string p = outPath(chrFile);
		if (auto r = WriteFileBytes(p, chr.data(), chr.size()); !r)
			return fail(r.GetError());
		if (!physicsFileExists && (!plan.ropes.empty() || !plan.colliders.empty() || !plan.sheets.empty()))
			{
				if (auto r = WriteFileText(outPath(physicsFile), PhysicsParamsJson(plan, model)); !r)
					return fail(r.GetError());
				result.files.push_back(OutputFile{ outPath(physicsFile), "" });
			}
			else if (physicsFileExists && (plan.sheetsMissingInFile > 0 || plan.jiggle.missingInFile))
			{
				// Defaults are written only for what is absent: the file is rewritten from the plan, which holds every value
				// read from it, plus the default entries of the missing sheets; the previous file is kept next to it.
				if (auto prev = ReadFileBytes(outPath(physicsFile)))
					if (auto r = WriteFileBytes(outPath(physicsFile + ".bak"), prev.Value().data(), prev.Value().size()); !r)
						return fail(r.GetError());
				if (auto r = WriteFileText(outPath(physicsFile), PhysicsParamsJson(plan, model)); !r)
					return fail(r.GetError());
				Emit(listener, Severity::Info, "MMD-PHYS-PARAMS", std::to_string(plan.sheetsMissingInFile) + " sheet(s)" +
				     (plan.jiggle.missingInFile ? std::string(" and the jiggle group") : std::string()) + " were missing in " + physicsFile +
				     "; default entries added (previous file kept as " + physicsFile + ".bak)");
				result.files.push_back(OutputFile{ outPath(physicsFile), "" });
			}

		// Deform joints = joints with at least one rendered vertex weight > 0 (never joint 0, never morph joints).
		std::vector<char> deform(skel.joints.size(), 0);
		Vec3              vMin(1e30f, 1e30f, 1e30f), vMax(-1e30f, -1e30f, -1e30f);
		for (std::size_t v = 0; v < model.vertices.size(); ++v)
		{
			if (vertexMaterials[v].empty())
				continue;
			for (int k = 0; k < weights[v].count; ++k)
				if (weights[v].weights[k] > 0.0f)
					deform[weights[v].joints[k]] = 1;
			const Vec3 p3 = space.Position(model.vertices[v].position);
			vMin = Vec3(std::min(vMin.x, p3.x), std::min(vMin.y, p3.y), std::min(vMin.z, p3.z));
			vMax = Vec3(std::max(vMax.x, p3.x), std::max(vMax.y, p3.y), std::max(vMax.z, p3.z));
		}
		Vec3 jMin(1e30f, 1e30f, 1e30f), jMax(-1e30f, -1e30f, -1e30f);
		for (std::size_t j = 1; j < skel.joints.size(); ++j)
			if (deform[j] && skel.joints[j].pmxMorph < 0)
			{
				bboxJoints.push_back(static_cast<int>(j));
				const Vec3& b = skel.joints[j].bindPosition;
				jMin = Vec3(std::min(jMin.x, b.x), std::min(jMin.y, b.y), std::min(jMin.z, b.z));
				jMax = Vec3(std::max(jMax.x, b.x), std::max(jMax.y, b.y), std::max(jMax.z, b.z));
			}
		if (bboxJoints.empty())
		{
			// A prop bound only to mmd_root (or nothing): include every PMX joint so the box is not empty.
			for (std::size_t j = 1; j < skel.joints.size(); ++j)
				if (skel.joints[j].pmxMorph < 0)
				{
					bboxJoints.push_back(static_cast<int>(j));
					const Vec3& b = skel.joints[j].bindPosition;
					jMin = Vec3(std::min(jMin.x, b.x), std::min(jMin.y, b.y), std::min(jMin.z, b.z));
					jMax = Vec3(std::max(jMax.x, b.x), std::max(jMax.y, b.y), std::max(jMax.z, b.z));
				}
		}
		if (!bboxJoints.empty())
		{
			bboxExtNeg = Vec3(std::max(0.0f, jMin.x - vMin.x), std::max(0.0f, jMin.y - vMin.y), std::max(0.0f, jMin.z - vMin.z)) + Vec3(opt.bboxMargin, opt.bboxMargin, opt.bboxMargin);
			bboxExtPos = Vec3(std::max(0.0f, vMax.x - jMax.x), std::max(0.0f, vMax.y - jMax.y), std::max(0.0f, vMax.z - jMax.z)) + Vec3(opt.bboxMargin, opt.bboxMargin, opt.bboxMargin);
		}
		std::string x = "<Params>\n <BBoxIncludeList>\n";
		for (int j : bboxJoints)
			x += "  <Joint name=\"" + skel.joints[static_cast<std::size_t>(j)].name + "\"/>\n";
		x += " </BBoxIncludeList>\n <BBoxExtension>\n";
		x += "  <Axis negX=\"" + F(bboxExtNeg.x) + "\" negY=\"" + F(bboxExtNeg.y) + "\" negZ=\"" + F(bboxExtNeg.z) + "\" posX=\"" + F(bboxExtPos.x) +
		     "\" posY=\"" + F(bboxExtPos.y) + "\" posZ=\"" + F(bboxExtPos.z) + "\"/>\n";
		// Keep the animation registrations of an existing .chrparams (written by `mmdconv motion`), so
		// re-converting the model does not drop the baked motions. The block is copied verbatim.
		std::string animationList = " <AnimationList />\n";
		if (auto prev = ReadFileBytes(outPath(chrparamsFile)))
		{
			const std::string t(prev.Value().begin(), prev.Value().end());
			const std::size_t a = t.find("<AnimationList");
			if (a != std::string::npos)
			{
				const std::size_t tagEnd = t.find('>', a);
				std::size_t       e = std::string::npos;
				if (tagEnd != std::string::npos && t[tagEnd - 1] == '/')
					e = tagEnd + 1;
				else if (tagEnd != std::string::npos)
				{
					const std::size_t c = t.find("</AnimationList>", tagEnd);
					if (c != std::string::npos)
						e = c + 16;
				}
				if (e != std::string::npos)
				{
					animationList = " " + t.substr(a, e - a) + "\n";
					std::size_t entries = 0;
					for (std::size_t o = t.find("<Animation ", a); o != std::string::npos && o < e; o = t.find("<Animation ", o + 1))
						++entries;
					if (entries)
						Emit(listener, Severity::Info, "MMD-CHRPARAMS-KEPT",
						     "kept the AnimationList of the existing " + chrparamsFile + " (" + std::to_string(entries) + " entries incl. #filepath)");
				}
			}
		}
		x += " </BBoxExtension>\n" + animationList + "</Params>\n";
		if (auto r = WriteFileText(outPath(chrparamsFile), x); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("Skeleton", gamePath(chrFile), { chrFile, chrparamsFile }, {}, {});
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "Skeleton" });
	}

	// ---- .skin files
	for (const CeSkin& s : skins)
	{
		if (opt.stage)
			break;   // the stage's mesh is the .cgf
		listener.OnProgress("write", 0, 1);
		const std::vector<std::uint8_t> bytes = WriteSkinFile(skel, s, mtlInfo);
		const std::string               file = s.name + ".skin";
		const std::string               p = outPath(file);
		if (auto r = WriteFileBytes(p, bytes.data(), bytes.size()); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("SkinnedMesh", gamePath(file), { file },
		                                     { { "materialCount", std::to_string(s.subsets.size()) },
		                                       { "triangleCount", std::to_string(s.indices.size() / 3) },
		                                       { "vertexCount", std::to_string(s.positions.size()) },
		                                       { "16BitPrecision", "false" },
		                                       { "bonesCount", std::to_string(skel.joints.size()) } },
		                                     { "./" + mtlFile });
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "SkinnedMesh" });
	}

	// ---- .cdf
	const std::string cdfFile = name + ".cdf";
	if (!opt.stage)
	{
		// No Material on <Model>: the .chr has no mesh, so its skeleton's material is the engine default
		// (ModelMesh.h, m_pIDefaultMaterial). A CDF model material becomes the instance material, and
		// CharacterManager::SkelExtension (CharacterManager.cpp:3087) builds an extended skeleton copy
		// whenever the instance material differs from the skeleton's. Every skin attachment carries the
		// material itself.
		std::string x = "<CharacterDefinition>\n <Model File=\"" + gamePath(chrFile) + "\"/>\n <AttachmentList>\n";
		std::vector<std::string> deps = { gamePath(chrFile), gamePath(mtlFile) };
		SheetSkinPaths sheetSkins;
		sheetSkins.material = gamePath(mtlFile);
		for (const CeSkin& s : skins)
		{
			if (s.role == "sheet")
				sheetSkins.skins[s.sheetKey].first = gamePath(s.name + ".skin");
			else if (s.role == "sim")
				sheetSkins.skins[s.sheetKey].second = gamePath(s.name + ".skin");
			if (s.role == "sheet" || s.role == "sim")
			{
				deps.push_back(gamePath(s.name + ".skin"));
				continue;
			}
			// body: GPU linear skinning (MMD BDEF = LBS); face: software skinning so the morph frames play.
			const int flags = s.role == "face" ? 8 : 32;
			// the pieces on a VCloth sheet's ropes: "mmdclothx_<sheet>" next to the cloth's "mmdcloth_<sheet>" (the part switch
			// hides both)
			const std::string aname = SkinAttachmentName(s);   // body1, body2, ...; mmdpart_<id>
			x += "  <Attachment Type=\"CA_SKIN\" AName=\"" + aname + "\" Binding=\"" + gamePath(s.name + ".skin") + "\" Material=\"" + gamePath(mtlFile) +
			     "\" Flags=\"" + std::to_string(flags) + "\"/>\n";
			deps.push_back(gamePath(s.name + ".skin"));
		}
		const std::string physicsCdf = PhysicsCdfFragment(plan, sheetSkins);
		x += physicsCdf;
		if (!hideParts.empty())
		{
			// what stops with a part
			std::map<std::string, std::vector<std::string>> simsOfPart;
			x += PartSimCdfFragment(physicsCdf, skins, weights, skel, plan, simsOfPart);
			for (const HidePart& hp : hideParts)
			{
				std::string morphsTxt, matsTxt, atts, sims;
				for (int m : hp.hiders)
					morphsTxt += (morphsTxt.empty() ? "hidden by " : ", ") + model.morphs[static_cast<std::size_t>(m)].name;
				for (std::size_t k = 0; k < hp.showers.size(); ++k)
					morphsTxt += std::string(k == 0 ? (hp.hiders.empty() ? "shown by " : "; shown by ") : ", ") + model.morphs[static_cast<std::size_t>(hp.showers[k])].name;
				for (int m : hp.materials)
					matsTxt += (matsTxt.empty() ? "" : ", ") + mats[static_cast<std::size_t>(m)].ascii;
				std::size_t nSims = 0;
				for (const CeSkin& s : skins)
					if (s.partId == hp.id)
					{
						const std::string a = SkinAttachmentName(s);
						atts += (atts.empty() ? "" : ", ") + a + " (" + std::to_string(s.indices.size() / 3) + " triangles)";
						for (const std::string& n : simsOfPart[a])
							if (sims.find(n) == std::string::npos)
								sims += (sims.empty() ? "" : ", ") + n, ++nSims;
					}
				Emit(listener, Severity::Info, "MMD-PARTS",
				     "part '" + hp.id + "' (" + morphsTxt + "): materials " + matsTxt + " -> " + (atts.empty() ? std::string("no triangles left (VCloth / rope skins hold them)") : atts) +
				         "; stops with it: " + (nSims ? std::to_string(nSims) + " simulator(s) " + sims : std::string("nothing")));
			}
		}
		for (const auto& kv : drapes)
			x += DrapeCdfFragment(kv.first, kv.second, skel);
		x += " </AttachmentList>\n</CharacterDefinition>\n";
		const std::string p = outPath(cdfFile);
		if (auto r = WriteFileText(p, x); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("Character", gamePath(cdfFile), { cdfFile }, {}, deps);
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "Character" });
	}

	// ---- sidecar <name>.mmd.json
	listener.OnProgress("sidecar", 0, 1);
	{
		JsonWriter j;
		j.BeginObject();
		j.Key("schema").String("mmd-sidecar");
		j.Key("version").Int(kSidecarVersion);
		j.Key("source").BeginObject();
		j.Key("file").String(PathToUtf8(PathFromUtf8(opt.inputPmx).filename()));
		j.Key("pmxVersion").Float(model.header.version);
		if (model.header.pmd)
			j.Key("format").String("pmd"); // read by the PMD reader (pmxVersion 1.0)
		j.Key("encoding").String(model.header.encoding == 0 ? "utf-16le" : "utf-8");
		j.Key("additionalUvCount").Int(model.header.additionalUvCount);
		j.Key("name").String(model.name);
		j.Key("nameEn").String(model.nameEn);
		j.Key("comment").String(model.comment);
		j.Key("commentEn").String(model.commentEn);
		j.EndObject();
		j.Key("assetName").String(name);
		j.Key("assetDir").String(assetDir);
		j.Key("unitScale").Float(opt.scale);
		j.Key("axisMap").BeginObject();
		j.Key("position").String("ce = unitScale * (-x, -z, y)");
		j.Key("matrix");
		j.BeginArray();
		const Mat33 R = CoordSpace::AxisMatrix();
		for (int r = 0; r < 3; ++r)
			j.Vec(R.m[r], 3);
		j.EndArray();
		j.Key("determinant").Int(-1);
		j.Key("winding").String("flipped: PMX (a,b,c) -> CE (a,c,b)");
		j.Key("normals").String("same matrix, no scale");
		j.Key("rotations").String("conjugated: A_ce = R A_mmd R^T; quaternion (x,y,z,w) -> (-(R v), w)");
		j.EndObject();
		j.Key("uvFlipV").Bool(opt.flipV);
		const bool allIdentity = std::all_of(skel.joints.begin(), skel.joints.end(), [](const CeJoint& cj) { return cj.bindRotation.x == 0.0f && cj.bindRotation.y == 0.0f && cj.bindRotation.z == 0.0f; });
		j.Key("bindOrientation").String(allIdentity ? "identity for every joint" : "per joint: ceRotation (x,y,z,w), identity when absent");

		j.Key("joints").BeginArray();
		for (std::size_t ji = 0; ji < skel.joints.size(); ++ji)
		{
			const CeJoint& cj = skel.joints[ji];
			j.BeginObject();
			j.Key("index").Int(static_cast<std::int64_t>(ji));
			j.Key("name").String(cj.name);
			j.Key("controllerId").UInt(cj.controllerId);
			j.Key("nameSource").String(NameSourceName(cj.nameSource));
			j.Key("parent").Int(cj.parent);
			j.Key("cePosition"); WriteVec3(j, cj.bindPosition);
			if (cj.bindRotation.x != 0.0f || cj.bindRotation.y != 0.0f || cj.bindRotation.z != 0.0f)
			{
				const float q[4] = { cj.bindRotation.x, cj.bindRotation.y, cj.bindRotation.z, cj.bindRotation.w };
				j.Key("ceRotation").Vec(q, 4);
			}
			if (cj.pmxBone >= 0)
			{
				const PmxBone& b = model.bones[static_cast<std::size_t>(cj.pmxBone)];
				j.Key("kind").String("bone");
				j.Key("pmxIndex").Int(cj.pmxBone);
				j.Key("originalName").String(b.name);
				j.Key("originalNameEn").String(b.nameEn);
				j.Key("pmxParent").Int(b.parent);
				j.Key("pmxPosition"); WriteVec3(j, b.position);
				j.Key("flags").Int(b.flags);
				j.Key("transformLayer").Int(b.layer);
				j.Key("afterPhysics").Bool((b.flags & PMX_BONE_AFTER_PHYSICS) != 0);
				if (b.flags & PMX_BONE_TAIL_IS_BONE)
					j.Key("tailBone").Int(b.tailBone);
				else
				{
					j.Key("tailOffset"); WriteVec3(j, b.tailOffset);
				}
				if (b.flags & (PMX_BONE_APPEND_ROTATE | PMX_BONE_APPEND_TRANSLATE))
				{
					j.Key("append").BeginObject();
					j.Key("parent").Int(b.appendParent);
					j.Key("ratio").Float(b.appendRatio);
					j.Key("rotate").Bool((b.flags & PMX_BONE_APPEND_ROTATE) != 0);
					j.Key("translate").Bool((b.flags & PMX_BONE_APPEND_TRANSLATE) != 0);
					j.Key("local").Bool((b.flags & PMX_BONE_APPEND_LOCAL) != 0);
					j.EndObject();
				}
				if (b.flags & PMX_BONE_FIXED_AXIS)
				{
					j.Key("fixedAxis"); WriteVec3(j, b.fixedAxis);
				}
				if (b.flags & PMX_BONE_LOCAL_AXIS)
				{
					j.Key("localAxisX"); WriteVec3(j, b.localAxisX);
					j.Key("localAxisZ"); WriteVec3(j, b.localAxisZ);
				}
				if (b.flags & PMX_BONE_EXTERNAL_PARENT)
					j.Key("externalKey").Int(b.externalKey);
				j.Key("isIk").Bool((b.flags & PMX_BONE_IK) != 0);
			}
			else if (cj.pmxMorph >= 0)
			{
				j.Key("kind").String("morph");
				j.Key("pmxMorph").Int(cj.pmxMorph);
				j.Key("originalName").String(cj.originalName);
			}
			else if (!cj.syntheticKind.empty())
			{
				j.Key("kind").String(cj.syntheticKind);
				j.Key("parentBone").Int(cj.syntheticParentBone);
				if (cj.pmxBody >= 0)
					j.Key("pmxBody").Int(cj.pmxBody);
			}
			else
			{
				j.Key("kind").String("root");
			}
			j.EndObject();
		}
		j.EndArray();

		j.Key("pmxBoneToJoint").IntArray(skel.pmxBoneToJoint.begin(), skel.pmxBoneToJoint.end());

		j.Key("ikChains").BeginArray();
		for (std::size_t bi = 0; bi < model.bones.size(); ++bi)
		{
			const PmxBone& b = model.bones[bi];
			if (!(b.flags & PMX_BONE_IK))
				continue;
			j.BeginObject();
			j.Key("bone").Int(static_cast<std::int64_t>(bi));
			j.Key("joint").String(skel.joints[static_cast<std::size_t>(skel.pmxBoneToJoint[bi])].name);
			j.Key("target").Int(b.ikTarget);
			j.Key("loopCount").Int(b.ikLoopCount);
			j.Key("limitAngle").Float(b.ikLimitAngle);
			j.Key("links").BeginArray();
			for (const PmxIkLink& l : b.ikLinks)
			{
				j.BeginObject();
				j.Key("bone").Int(l.bone);
				j.Key("hasLimits").Bool(l.hasLimits);
				if (l.hasLimits)
				{
					j.Key("lower"); WriteVec3(j, l.lowerLimit);
					j.Key("upper"); WriteVec3(j, l.upperLimit);
				}
				j.EndObject();
			}
			j.EndArray();
			j.EndObject();
		}
		j.EndArray();

		j.Key("morphs").BeginArray();
		for (std::size_t mi = 0; mi < model.morphs.size(); ++mi)
		{
			const PmxMorph& mo = model.morphs[mi];
			j.BeginObject();
			j.Key("index").Int(static_cast<std::int64_t>(mi));
			j.Key("name").String(skel.morphAsciiNames[mi]);
			j.Key("nameSource").String(NameSourceName(skel.morphNameSources[mi]));
			j.Key("originalName").String(mo.name);
			j.Key("originalNameEn").String(mo.nameEn);
			j.Key("panel").Int(mo.panel);
			j.Key("type").String(MorphTypeName(mo.type));
			if (skel.pmxMorphToJoint[mi] >= 0 && mo.type == PmxMorphType::Material)
				j.Key("joint").String(skel.joints[static_cast<std::size_t>(skel.pmxMorphToJoint[mi])].name); // weight joint, <name>.mmdmorph.xml
			else if (skel.pmxMorphToJoint[mi] >= 0)
			{
				j.Key("joint").String(skel.joints[static_cast<std::size_t>(skel.pmxMorphToJoint[mi])].name);
				j.Key("frame").String((mo.type == PmxMorphType::Uv ? "$" : "#") + skel.morphAsciiNames[mi]); // '$' = texture-coordinate frame
				// a split face skin names the first part carrying the frame, and every such part in "skins"
				std::vector<std::string> carriers;
				// a face-type part skin carries frames too
				const bool faceSplit = std::any_of(skins.begin(), skins.end(), [](const CeSkin& s) { return s.role == "face" && (s.partCount > 1 || !s.partId.empty()); }) ||
				                       !std::any_of(skins.begin(), skins.end(), [&](const CeSkin& s) { return s.name == name + "_face"; });
				for (const CeSkin& s : skins)
					if (s.role == "face" && (s.partCount > 1 || faceSplit))
						for (const CeMorphFrame& f : s.morphs)
							if (f.pmxMorph == static_cast<int>(mi))
								carriers.push_back(s.name);
				if (!faceSplit)
					j.Key("skin").String(name + "_face");
				else
				{
					j.Key("skin").String(carriers.empty() ? std::string() : carriers.front());
					j.Key("skins").BeginArray();
					for (const std::string& c : carriers)
						j.String(c);
					j.EndArray();
				}
			}
			j.Key("offsets").BeginArray();
			for (const auto& o : mo.groupOffsets)
			{
				j.BeginObject(); j.Key("morph").Int(o.morph); j.Key("weight").Float(o.weight); j.EndObject();
			}
			for (const auto& o : mo.vertexOffsets)
			{
				const float a[4] = { static_cast<float>(o.vertex), o.offset.x, o.offset.y, o.offset.z };
				j.Vec(a, 4); // [pmxVertex, dx, dy, dz] (MMD space, MMD units)
			}
			for (const auto& o : mo.boneOffsets)
			{
				j.BeginObject(); j.Key("bone").Int(o.bone); j.Key("translation"); WriteVec3(j, o.translation);
				const float q[4] = { o.rotation.x, o.rotation.y, o.rotation.z, o.rotation.w };
				j.Key("rotation").Vec(q, 4); j.EndObject();
			}
			for (const auto& o : mo.uvOffsets)
			{
				const float a[5] = { static_cast<float>(o.vertex), o.offset.x, o.offset.y, o.offset.z, o.offset.w };
				j.Vec(a, 5);
			}
			for (const auto& o : mo.materialOffsets)
			{
				j.BeginObject();
				j.Key("material").Int(o.material); j.Key("operation").Int(o.operation);
				j.Key("diffuse"); WriteVec4(j, o.diffuse); j.Key("specular"); WriteVec3(j, o.specular);
				j.Key("specularPower").Float(o.specularPower); j.Key("ambient"); WriteVec3(j, o.ambient);
				j.Key("edgeColor"); WriteVec4(j, o.edgeColor); j.Key("edgeSize").Float(o.edgeSize);
				j.Key("textureTint"); WriteVec4(j, o.textureTint); j.Key("sphereTint"); WriteVec4(j, o.sphereTint);
				j.Key("toonTint"); WriteVec4(j, o.toonTint);
				j.EndObject();
			}
			for (const auto& o : mo.impulseOffsets)
			{
				j.BeginObject(); j.Key("rigidBody").Int(o.rigidBody); j.Key("local").Int(o.local);
				j.Key("velocity"); WriteVec3(j, o.velocity); j.Key("torque"); WriteVec3(j, o.torque); j.EndObject();
			}
			j.EndArray();
			j.EndObject();
		}
		j.EndArray();

		j.Key("materials").BeginArray();
		for (std::size_t m = 0; m < model.materials.size(); ++m)
		{
			const PmxMaterial& pm = model.materials[m];
			const MaterialOut& mo = mats[m];
			j.BeginObject();
			j.Key("index").Int(static_cast<std::int64_t>(m));
			j.Key("name").String(mo.ascii);
			j.Key("nameSource").String(NameSourceName(mo.source));
			j.Key("originalName").String(pm.name);
			j.Key("originalNameEn").String(pm.nameEn);
			j.Key("skin").String(mo.skin.empty() ? "" : name + "_" + mo.skin);
			j.Key("triangles").UInt(mo.triangles);
			j.Key("diffuse"); WriteVec4(j, pm.diffuse);
			j.Key("specular"); WriteVec3(j, pm.specular);
			j.Key("specularPower").Float(pm.specularPower);
			j.Key("ambient"); WriteVec3(j, pm.ambient);
			j.Key("flags").Int(pm.flags);
			j.Key("edgeColor"); WriteVec4(j, pm.edgeColor);
			j.Key("edgeSize").Float(pm.edgeSize);
			j.Key("texture").Int(pm.textureIndex);
			j.Key("sphereTexture").Int(pm.sphereTextureIndex);
			j.Key("sphereMode").Int(pm.sphereMode);
			j.Key("sharedToon").Bool(pm.sharedToon != 0);
			j.Key("toon").Int(pm.toonIndex);
			j.Key("memo").String(pm.memo);
			j.Key("alphaMode").String(mo.alphaMode);
			j.Key("alphaReason").String(mo.alpha.reason);
			j.EndObject();
		}
		j.EndArray();

		j.Key("textures").BeginArray();
		for (const TextureOut& t : texOut)
		{
			j.BeginObject();
			j.Key("index").Int(t.pmxIndex);
			j.Key("stored").String(t.stored);
			std::string roles;
			for (const std::string& r : t.roles)
				roles += (roles.empty() ? "" : ",") + r;
			j.Key("roles").String(roles);
			j.Key("output").String(t.ok && opt.writeTextures ? "textures/" + t.fileName : "");
			j.Key("srgb").Bool(t.srgb);
			j.EndObject();
		}
		j.EndArray();

		j.Key("rigidBodies").BeginArray();
		for (const PmxRigidBody& b : model.rigidBodies)
		{
			j.BeginObject();
			j.Key("name").String(b.name); j.Key("nameEn").String(b.nameEn);
			j.Key("bone").Int(b.bone); j.Key("group").Int(b.group); j.Key("noCollisionMask").Int(b.noCollisionMask);
			j.Key("shape").Int(b.shape);
			j.Key("size"); WriteVec3(j, b.size); j.Key("position"); WriteVec3(j, b.position); j.Key("rotation"); WriteVec3(j, b.rotation);
			j.Key("mass").Float(b.mass); j.Key("linearDamping").Float(b.linearDamping); j.Key("angularDamping").Float(b.angularDamping);
			j.Key("restitution").Float(b.restitution); j.Key("friction").Float(b.friction); j.Key("mode").Int(b.mode);
			j.EndObject();
		}
		j.EndArray();

		j.Key("physicsJoints").BeginArray();
		for (const PmxJoint& pj : model.joints)
		{
			j.BeginObject();
			j.Key("name").String(pj.name); j.Key("nameEn").String(pj.nameEn); j.Key("type").Int(pj.type);
			j.Key("rigidBodyA").Int(pj.rigidBodyA); j.Key("rigidBodyB").Int(pj.rigidBodyB);
			j.Key("position"); WriteVec3(j, pj.position); j.Key("rotation"); WriteVec3(j, pj.rotation);
			j.Key("positionMin"); WriteVec3(j, pj.positionMin); j.Key("positionMax"); WriteVec3(j, pj.positionMax);
			j.Key("rotationMin"); WriteVec3(j, pj.rotationMin); j.Key("rotationMax"); WriteVec3(j, pj.rotationMax);
			j.Key("springPosition"); WriteVec3(j, pj.springPosition); j.Key("springRotation"); WriteVec3(j, pj.springRotation);
			j.EndObject();
		}
		j.EndArray();

		j.Key("physics").BeginObject();
		j.Key("gravity").Float(plan.gravity);
		j.Key("parametersFile").String(physicsFile);
		j.Key("colliders").BeginArray();
		for (std::size_t ci = 0; ci < plan.colliders.size(); ++ci)
		{
			const PhysCollider& c = plan.colliders[ci];
			j.BeginObject();
			j.Key("body").Int(c.pmxBody); j.Key("name").String(c.bodyName); j.Key("joint").String(c.joint);
			j.Key("synthetic").Bool(c.syntheticJoint); j.Key("enabled").Bool(c.enabled);
			j.Key("shape").String(c.shape == 0 ? "sphere" : c.shape == 1 ? "box" : "capsule");
			j.Key("size"); WriteVec3(j, c.size);
			j.Key("center"); WriteVec3(j, c.center);
			const float bm[9] = { c.basis.m[0][0], c.basis.m[0][1], c.basis.m[0][2], c.basis.m[1][0], c.basis.m[1][1], c.basis.m[1][2], c.basis.m[2][0], c.basis.m[2][1], c.basis.m[2][2] };
			j.Key("basisRows").Vec(bm, 9);
			j.Key("group").Int(c.group); j.Key("mask").Int(c.mask); j.Key("proxyId").Int(c.proxyId);
			const auto it = plan.groupBits.find(static_cast<int>(ci));
			j.Key("bit").Int(it != plan.groupBits.end() ? it->second : 0);
			if (c.sheetBody)
				j.Key("sheetBody").Bool(true);   // a dynamic sheet body for the ropes; center / basis in the joint's bind frame
			j.EndObject();
		}
		j.EndArray();
		j.Key("ropes").BeginArray();
		for (const PhysRope& r : plan.ropes)
		{
			j.BeginObject();
			j.Key("key").String(r.key); j.Key("label").String(r.label); j.Key("enabled").Bool(r.enabled);
			j.Key("pmxBones").IntArray(r.pmxBones.begin(), r.pmxBones.end());
			j.Key("pmxBodies").IntArray(r.pmxBodies.begin(), r.pmxBodies.end());
			j.Key("joints").BeginArray();
			for (const std::string& n : r.jointNames)
				j.String(n);
			j.EndArray();
			j.Key("tip").String(r.tipJoint); j.Key("syntheticTip").Bool(r.syntheticTip);
			j.Key("system").String(r.system);
			j.Key("anchorBody").Int(r.anchorBody);
			const RopeParams& p = r.params;
			j.Key("params").BeginObject();
			j.Key("Gravity").Float(p.gravity); j.Key("Stiffness").Float(p.stiffness); j.Key("Damping").Float(p.damping);
			j.Key("SimDamping").Float(p.simDamping); j.Key("JointLimit").Float(p.jointLimit); j.Key("Mass").Float(p.mass);
			j.Key("Thickness").Float(p.thickness); j.Key("MaxTimestep").Float(p.maxTimestep);
			j.Key("BodyCollisions").Bool(p.bodyCollisions); j.Key("Hinge").Int(p.hinge); j.Key("CollideBits").Int(p.collideBits);
			j.EndObject();
			j.Key("hingeNote").String(r.source.hingeNote);
			j.EndObject();
		}
		j.EndArray();
		j.Key("sheets").BeginArray();
		for (const PhysSheet& sh : plan.sheets)
		{
			j.BeginObject();
			j.Key("label").String(sh.label);
			j.Key("pmxBodies").IntArray(sh.pmxBodies.begin(), sh.pmxBodies.end());
			j.Key("pmxBones").IntArray(sh.pmxBones.begin(), sh.pmxBones.end());
			j.Key("key").String(sh.key);
			j.Key("name").String(sh.name);
			j.Key("system").String(sh.enabled ? sh.system : "off");
			j.Key("closed").Bool(sh.closed);
			j.Key("columns").BeginArray();
			for (std::size_t k = 0; k < sh.columns.size(); ++k)
			{
				j.BeginObject();
				j.Key("pmxBones").IntArray(sh.columns[k].begin(), sh.columns[k].end());
				j.Key("joints").BeginArray();
				for (int b : sh.columns[k])
					j.String(sh.jointNames.count(b) ? sh.jointNames.at(b) : skel.joints[static_cast<std::size_t>(skel.pmxBoneToJoint[static_cast<std::size_t>(b)])].name);
				j.EndArray();
				j.Key("tip"); WriteVec3(j, sh.columnTips[k]);
				if (k < sh.tipNames.size() && !sh.tipNames[k].empty())
					j.Key("tipJoint").String(sh.tipNames[k]);
				if (k < sh.anchorNames.size())
					j.Key("anchorJoint").String(sh.anchorNames[k]);
				j.EndObject();
			}
			j.EndArray();
			j.Key("colliders").IntArray(sh.colliders.begin(), sh.colliders.end());
			for (const CeSkin& s : skins)
				if (s.sheetKey == sh.key)
				{
					j.Key(s.role == "sim" ? "simSkin" : s.role == "sheetextra" ? "ropeSkin" : "renderSkin").String(s.name);   // ropeSkin
					if (s.role == "sim")
					{
						j.Key("simVertices").Int(static_cast<std::int64_t>(s.positions.size()));
						j.Key("simWeld").Float(sh.vcloth.simWeld);
						j.Key("pinThreshold").Float(sh.vcloth.pinThreshold);
						j.Key("animFollow").Float(sh.vcloth.animFollow);
						if (!sh.pinBones.empty())
							j.Key("pinBones").IntArray(sh.pinBones.begin(), sh.pinBones.end());
						if (!sh.boneAnimFollow.empty())
						{
							j.Key("boneAnimFollow").BeginObject();
							for (const auto& kv : sh.boneAnimFollow)
								j.Key(std::to_string(kv.first).c_str()).Float(kv.second);
							j.EndObject();
						}
						j.Key("wrapOuterLayers").Bool(sh.vcloth.wrapOuterLayers);
						j.Key("simMesh").String(s.simCageColumns ? "cage" : "render");
						if (s.simCageColumns)
						{
							j.Key("cageColumns").Int(s.simCageColumns);
							j.Key("cageRows").Int(s.simCageRows);
						}
						j.Key("simTriangles").Int(static_cast<std::int64_t>(s.indices.size() / 3));
						j.Key("simNonManifoldDropped").Int(static_cast<std::int64_t>(s.simNonManifoldDropped));
						j.Key("simLoosePiecesDropped").Int(static_cast<std::int64_t>(s.simLoosePiecesDropped));
						j.Key("simLayersWrapped").Int(static_cast<std::int64_t>(s.simLayersWrapped));
						j.Key("simLayerTrianglesWrapped").Int(static_cast<std::int64_t>(s.simLayerTrianglesWrapped));
					}
				}
			if (drapes.count(sh.key))
			{
				// drape pre-bake: joint-local rotation deltas (relative = bind relative * delta) and the fit diagnostics
				const DrapeResult& r = drapes.at(sh.key);
				const DrapeParams& dp = plan.sheets[static_cast<std::size_t>(sh.partOf)].drape;
				j.Key("drape").BeginObject();
				j.Key("pose").String(dp.pose);
				j.Key("regions").String(dp.regions);
				j.Key("apply").String(dp.apply);
				j.Key("joints").BeginObject();
				for (std::size_t k = 0; k < r.rotations.size(); ++k)
				{
					const DQuat& q = r.rotations[k].second;
					const float  v[4] = { static_cast<float>(q.x), static_cast<float>(q.y), static_cast<float>(q.z), static_cast<float>(q.w) };
					j.Key(skel.joints[static_cast<std::size_t>(r.rotations[k].first)].name.c_str()).Vec(v, 4);
				}
				j.EndObject();
				auto stats = [&](const char* key, const DrapeStats& st) {
					j.Key(key).BeginObject();
					j.Key("meanCm").Float(st.meanCm); j.Key("p95Cm").Float(st.p95Cm); j.Key("maxCm").Float(st.maxCm);
					j.EndObject();
				};
				auto edges = [&](const char* key, const DrapeEdgeStats& st) {
					j.Key(key).BeginObject();
					j.Key("edges").Int(st.edges); j.Key("meanAbsPct").Float(st.meanAbsPct); j.Key("p95AbsPct").Float(st.p95AbsPct);
					j.Key("maxStretchPct").Float(st.maxStretchPct); j.Key("maxCompressPct").Float(st.maxCompressPct);
					j.Key("over5Pct").Int(st.over5Pct); j.Key("over10Pct").Int(st.over10Pct);
					j.EndObject();
				};
				j.Key("fit").BeginObject();
				stats("settledFromAuthored", r.settledFromAuthored);
				stats("fitError", r.fitError);
				stats("pinnedMoved", r.pinnedMoved);
				stats("fixedMoved", r.fixedMoved);
				edges("settledEdges", r.settledEdges);
				edges("fittedEdges", r.fittedEdges);
				j.Key("colliderPenetrationsPose").Int(r.penetrationsFitted);
				j.Key("colliderPenetrationPoseWorstCm").Float(r.penetrationFittedWorstCm);
				j.Key("colliderPenetrationsPoseAuthored").Int(r.penetrationsAuthored);
				j.Key("colliderPenetrationsBind").Int(r.penetrationsBind);
				j.Key("colliderPenetrationBindWorstCm").Float(r.penetrationBindWorstCm);
				j.Key("colliderPenetrationsBindAuthored").Int(r.penetrationsBindAuthored);
				j.Key("selfCrossingsSettled").Int(r.selfCrossingsSettled);
				j.Key("selfCrossingsFitted").Int(r.selfCrossingsFitted);
				j.Key("lmIterations").Int(r.lmIterations);
				j.Key("settleMaxSpeed").Float(r.settleMaxSpeed);
				j.Key("maxJointDeg").Float(r.jointDeg.empty() ? 0.0 : *std::max_element(r.jointDeg.begin(), r.jointDeg.end()));
				j.EndObject();
				j.EndObject();
			}
			j.EndObject();
		}
		j.EndArray();
		j.Key("lockedBodies").IntArray(plan.lockedBodies.begin(), plan.lockedBodies.end());
		j.Key("unhandledBodies").IntArray(plan.unhandledBodies.begin(), plan.unhandledBodies.end());
		// jiggle bones: what the CDF's mmdjig_ attachments simulate
		j.Key("jiggle").BeginObject();
		j.Key("enabled").Bool(plan.jiggle.enabled);
		j.Key("system").String(plan.jiggle.system);
		j.Key("bones").BeginArray();
		for (const JiggleBone& b : plan.jiggle.bones)
		{
			j.BeginObject();
			j.Key("pmxBone").Int(b.pmxBone);
			j.Key("joint").String(b.joint);
			j.Key("pivot").Vec(&b.pivot.x, 3);
			j.Key("rod").Vec(&b.rod.x, 3);
			j.Key("hingeNormal").Vec(&b.hingeNormal.x, 3);
			j.Key("weightedVertices").Int(b.weightedVertices);
			j.Key("trigger").String(b.trigger);
			j.EndObject();
		}
		j.EndArray();
		j.Key("skipped").BeginArray();
		for (const std::string& n : plan.jiggle.skipped)
			j.String(n);
		j.EndArray();
		j.EndObject();
		j.EndObject();

		j.Key("softBodies").BeginArray();
		for (const PmxSoftBody& sb : model.softBodies)
		{
			j.BeginObject();
			j.Key("name").String(sb.name); j.Key("nameEn").String(sb.nameEn); j.Key("shape").Int(sb.shape);
			j.Key("material").Int(sb.material); j.Key("group").Int(sb.group); j.Key("noCollisionMask").Int(sb.noCollisionMask);
			j.Key("flags").Int(sb.flags); j.Key("bendingLinkDistance").Int(sb.bendingLinkDistance); j.Key("clusterCount").Int(sb.clusterCount);
			j.Key("totalMass").Float(sb.totalMass); j.Key("collisionMargin").Float(sb.collisionMargin); j.Key("aeroModel").Int(sb.aeroModel);
			j.Key("config").Vec(sb.config.data(), 12); j.Key("cluster").Vec(sb.cluster.data(), 6);
			j.Key("iteration").IntArray(sb.iteration.begin(), sb.iteration.end());
			j.Key("material3").Vec(sb.materialParams.data(), 3);
			j.Key("anchors").BeginArray();
			for (const auto& a : sb.anchors)
			{
				const int v[3] = { a.rigidBody, a.vertex, a.nearMode };
				j.IntArray(v, v + 3);
			}
			j.EndArray();
			j.Key("pinnedVertices").IntArray(sb.pinnedVertices.begin(), sb.pinnedVertices.end());
			j.EndObject();
		}
		j.EndArray();

		j.Key("displayFrames").BeginArray();
		for (const PmxDisplayFrame& f : model.displayFrames)
		{
			j.BeginObject();
			j.Key("name").String(f.name); j.Key("nameEn").String(f.nameEn); j.Key("special").Int(f.special);
			j.Key("elements").BeginArray();
			for (const auto& e : f.elements)
			{
				const int v[2] = { e.isMorph, e.index };
				j.IntArray(v, v + 2);
			}
			j.EndArray();
			j.EndObject();
		}
		j.EndArray();

		if (!skinSplits.empty())
		{
			// skins above the internal-vertex limit, written as several attached skins
			j.Key("skinSplit").BeginArray();
			for (const auto& sp : skinSplits)
			{
				j.BeginObject();
				j.Key("skin").String(sp.first);
				j.Key("parts").BeginArray();
				for (const CeSkin& s : skins)
					if (s.baseName == sp.first && s.partCount > 1)
						j.String(s.name);
				j.EndArray();
				j.Key("cutMaterials").BeginArray();
				for (int m : sp.second.cutMaterials)
					j.String(mats[static_cast<std::size_t>(m)].ascii);
				j.EndArray();
				j.EndObject();
			}
			j.EndArray();
		}
		j.Key("vertexMaps").BeginObject();
		j.Key("note").String("per skin: intToPmx[i] = PMX vertex of internal vertex i; extToPmx[e] = PMX vertex of render vertex e; extToInt[e] = internal vertex");
		for (const CeSkin& s : skins)
		{
			j.Key(s.name.c_str()).BeginObject();
			j.Key("intToPmx").IntArray(s.intToPmx.begin(), s.intToPmx.end());
			j.Key("extToPmx").IntArray(s.extToPmx.begin(), s.extToPmx.end());
			j.Key("extToInt").IntArray(s.extToInt.begin(), s.extToInt.end());
			j.EndObject();
		}
		j.EndObject();
		j.EndObject();
		const std::string p = outPath(name + ".mmd.json");
		if (auto r = WriteFileText(p, j.Str() + "\n"); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "" });
	}

	// ---- material morphs <name>.mmdmorph.xml: read by the CryMMD component, only for models that have material morphs
	if (!opt.stage)   // a stage plays no morph
	{
		std::string x;
		std::size_t morphCount = 0, groupCount = 0;
		for (std::size_t mi = 0; mi < model.morphs.size(); ++mi)
		{
			if (skel.pmxMorphToJoint[mi] < 0 || model.morphs[mi].type != PmxMorphType::Material)
				continue;
			const PmxMorph& mo = model.morphs[mi];
			x += " <Morph index=\"" + std::to_string(mi) + "\" name=\"" + XmlEscape(skel.morphAsciiNames[mi]) + "\" originalName=\"" + XmlEscape(mo.name) +
			     "\" joint=\"" + XmlEscape(skel.joints[static_cast<std::size_t>(skel.pmxMorphToJoint[mi])].name) + "\">\n";
			for (const PmxMaterialOffset& o : mo.materialOffsets)
			{
				if (o.material != -1 && (o.material < 0 || static_cast<std::size_t>(o.material) >= model.materials.size()))
					continue;
				const float v[28] = { o.diffuse.x, o.diffuse.y, o.diffuse.z, o.diffuse.w, o.specular.x, o.specular.y, o.specular.z, o.specularPower,
				                      o.ambient.x, o.ambient.y, o.ambient.z, o.edgeColor.x, o.edgeColor.y, o.edgeColor.z, o.edgeColor.w, o.edgeSize,
				                      o.textureTint.x, o.textureTint.y, o.textureTint.z, o.textureTint.w, o.sphereTint.x, o.sphereTint.y, o.sphereTint.z,
				                      o.sphereTint.w, o.toonTint.x, o.toonTint.y, o.toonTint.z, o.toonTint.w };
				std::string vs;
				for (int k = 0; k < 28; ++k)
					vs += (k ? "," : "") + F(v[k]);
				x += "  <Offset material=\"" + std::to_string(o.material) + "\" op=\"" + (o.operation == 1 ? "add" : "mul") + "\" v=\"" + vs + "\"/>\n";
			}
			x += " </Morph>\n";
			++morphCount;
		}
		if (morphCount > 0)
		{
			// group morphs that reach a material morph: their material children with the weight products (nested groups flattened);
			// the runtime weight override of a group (mmd_morph) uses them - the baked motion already has the expanded weights
			for (std::size_t gi = 0; gi < model.morphs.size(); ++gi)
			{
				if (model.morphs[gi].type != PmxMorphType::Group)
					continue;
				std::map<int, float> refs;
				std::function<void(std::size_t, float, int)> walk = [&](std::size_t g, float w, int depth) {
					if (depth > 16)
						return;
					for (const PmxGroupOffset& o : model.morphs[g].groupOffsets)
					{
						if (o.morph < 0 || static_cast<std::size_t>(o.morph) >= model.morphs.size())
							continue;
						const std::size_t c = static_cast<std::size_t>(o.morph);
						if (model.morphs[c].type == PmxMorphType::Group)
							walk(c, w * o.weight, depth + 1);
						else if (model.morphs[c].type == PmxMorphType::Material && skel.pmxMorphToJoint[c] >= 0)
							refs[o.morph] += w * o.weight;
					}
				};
				walk(gi, 1.0f, 0);
				if (refs.empty())
					continue;
				x += " <Group index=\"" + std::to_string(gi) + "\" name=\"" + XmlEscape(skel.morphAsciiNames[gi]) + "\" originalName=\"" +
				     XmlEscape(model.morphs[gi].name) + "\">\n";
				for (const auto& r : refs)
					x += "  <Ref morph=\"" + std::to_string(r.first) + "\" weight=\"" + F(r.second) + "\"/>\n";
				x += " </Group>\n";
				++groupCount;
			}
			// base values of every PMX material (sub-material i of <name>.mtl): diffuse RGBA, specular, power, ambient, edge RGBA,
			// edge size (PMX, sRGB); blend = the .mtl draws it alpha-blended (Opacity capped below 1)
			std::string base;
			for (std::size_t m = 0; m < model.materials.size(); ++m)
			{
				const PmxMaterial& pm = model.materials[m];
				const float v[16] = { pm.diffuse.x, pm.diffuse.y, pm.diffuse.z, pm.diffuse.w, pm.specular.x, pm.specular.y, pm.specular.z, pm.specularPower,
				                      pm.ambient.x, pm.ambient.y, pm.ambient.z, pm.edgeColor.x, pm.edgeColor.y, pm.edgeColor.z, pm.edgeColor.w, pm.edgeSize };
				std::string vs;
				for (int k = 0; k < 16; ++k)
					vs += (k ? "," : "") + F(v[k]);
				base += " <Material index=\"" + std::to_string(m) + "\" name=\"" + XmlEscape(mats[m].ascii) + "\" blend=\"" +
				        (mats[m].alpha.mode == AlphaMode::Translucent ? "1" : "0") + "\" edge=\"" + ((pm.flags & PMX_MTL_EDGE) ? "1" : "0") +
				        "\" v=\"" + vs + "\"/>\n";
			}
			x = "<MmdMaterialMorphs version=\"1\" materials=\"" + std::to_string(model.materials.size()) + "\" morphs=\"" + std::to_string(morphCount) +
			    "\" groups=\"" + std::to_string(groupCount) + "\">\n" + base + x + "</MmdMaterialMorphs>\n";
			const std::string p = outPath(name + ".mmdmorph.xml");
			if (auto r = WriteFileText(p, x); !r)
				return fail(r.GetError());
			result.files.push_back(OutputFile{ p, "" });
			Emit(listener, Severity::Info, "MMD-MORPH-MATERIAL-DATA",
			     std::to_string(morphCount) + " material morph(s), " + std::to_string(groupCount) + " group morph(s) reaching them: weight joints + " + name + ".mmdmorph.xml");
		}
	}

	// ---- report
	listener.OnProgress("report", 0, 1);
	const MeshQualityReport quality = AnalyseMeshQuality(model);
	{
		std::size_t errors = 0, warnings = 0;
		for (const Diagnostic& d : listener.all)
		{
			if (d.severity == Severity::Error) ++errors;
			if (d.severity == Severity::Warning) ++warnings;
		}
		result.hasErrors = errors > 0;

		JsonWriter j;
		j.BeginObject();
		j.Key("schema").String("mmd-report");
		j.Key("version").Int(kReportVersion);
		j.Key("input").String(PathToUtf8(PathFromUtf8(opt.inputPmx).filename()));
		j.Key("assetName").String(name);
		j.Key("assetDir").String(assetDir);
		j.Key("assetDirSource").String(assetDirSource);
		j.Key("options").BeginObject();
		j.Key("scale").Float(opt.scale); j.Key("flipV").Bool(opt.flipV); j.Key("alphaTestRef").Float(opt.alphaTestRef);
		j.Key("bboxMargin").Float(opt.bboxMargin); j.Key("writeTextures").Bool(opt.writeTextures);
		j.Key("textureFormat").String(TextureFormatName(opt.textureFormat));
		if (opt.mmdFlat)
			j.Key("shader").String(MaterialShaderName(opt));   // only when set: default reports unchanged
		if (opt.stage)
			j.Key("kind").String("stage");       // only when set
		j.EndObject();
		if (opt.stage)
			j.Key("mesh").String(cgfFile);
		j.Key("errors").UInt(errors);
		j.Key("warnings").UInt(warnings);

		j.Key("pmx").BeginObject();
		j.Key("version").Float(model.header.version);
		if (model.header.pmd)
			j.Key("format").String("pmd");
		j.Key("vertices").UInt(model.vertices.size());
		j.Key("triangles").UInt(model.indices.size() / 3);
		j.Key("materials").UInt(model.materials.size());
		j.Key("textures").UInt(model.textures.size());
		j.Key("bones").UInt(model.bones.size());
		j.Key("morphs").UInt(model.morphs.size());
		j.Key("morphTypes").BeginObject();
		for (const auto& kv : morphTypeCounts)
			j.Key(kv.first.c_str()).UInt(kv.second);
		j.EndObject();
		j.Key("rigidBodies").UInt(model.rigidBodies.size());
		j.Key("joints").UInt(model.joints.size());
		j.Key("softBodies").UInt(model.softBodies.size());
		std::size_t wt[5] = { 0, 0, 0, 0, 0 };
		for (const PmxVertex& v : model.vertices)
			++wt[static_cast<int>(v.weightType)];
		j.Key("weightTypes").BeginObject();
		j.Key("BDEF1").UInt(wt[0]); j.Key("BDEF2").UInt(wt[1]); j.Key("BDEF4").UInt(wt[2]); j.Key("SDEF").UInt(wt[3]); j.Key("QDEF").UInt(wt[4]);
		j.EndObject();
		j.EndObject();

		std::size_t morphJoints = 0;
		std::map<std::string, std::size_t> nameSources;
		for (const CeJoint& cj : skel.joints)
		{
			if (cj.pmxMorph >= 0) ++morphJoints;
			if (cj.pmxBone >= 0) ++nameSources[NameSourceName(cj.nameSource)];
		}
		j.Key("skeleton").BeginObject();
		j.Key("file").String(chrFile);
		j.Key("joints").UInt(skel.joints.size());
		j.Key("boneJoints").UInt(model.bones.size());
		j.Key("morphJoints").UInt(morphJoints);
		j.Key("boneNameSources").BeginObject();
		for (const auto& kv : nameSources)
			j.Key(kv.first.c_str()).UInt(kv.second);
		j.EndObject();
		j.Key("bboxIncludeJoints").UInt(bboxJoints.size());
		j.Key("bboxExtensionNeg"); WriteVec3(j, bboxExtNeg);
		j.Key("bboxExtensionPos"); WriteVec3(j, bboxExtPos);
		j.EndObject();

		if (!skinSplits.empty())
		{
			// skins above the internal-vertex limit, written as several attached skins
			j.Key("skinSplit").BeginArray();
			for (const auto& sp : skinSplits)
			{
				j.BeginObject();
				j.Key("skin").String(sp.first);
				j.Key("internalVertices").UInt(sp.second.internalVertices);
				j.Key("limit").UInt(sp.second.limit);
				j.Key("parts").BeginArray();
				for (const CeSkin& s : skins)
					if (s.baseName == sp.first && s.partCount > 1)
						j.String(s.name);
				j.EndArray();
				j.Key("cutMaterials").BeginArray();
				for (int m : sp.second.cutMaterials)
					j.String(mats[static_cast<std::size_t>(m)].ascii);
				j.EndArray();
				j.Key("cutVertices").UInt(sp.second.cutVertices);
				j.EndObject();
			}
			j.EndArray();
		}
		j.Key("skins").BeginArray();
		for (const CeSkin& s : skins)
		{
			j.BeginObject();
			j.Key("file").String(s.name + ".skin");
			j.Key("role").String(s.role);
			j.Key("cdfFlags").Int(s.role == "face" ? 8 : 32);
			if (!s.partId.empty())
			{
				j.Key("partId").String(s.partId);
				if (s.partCount <= 1)
					j.Key("attachment").String(SkinAttachmentName(s));
			}
			if (s.partCount > 1)
			{
				j.Key("attachment").String(SkinAttachmentName(s));
				j.Key("part").Int(s.part);
				j.Key("partCount").Int(s.partCount);
				j.Key("splitOf").String(s.baseName);
				j.Key("morphFramesLeftOut").UInt(s.droppedEmptyMorphFrames);
			}
			j.Key("materials").BeginArray();
			for (int m : s.materials)
				j.String(mats[static_cast<std::size_t>(m)].ascii);
			j.EndArray();
			j.Key("intVertices").UInt(s.intVertices.size());
			j.Key("extVertices").UInt(s.positions.size());
			j.Key("triangles").UInt(s.indices.size() / 3);
			j.Key("subsets").UInt(s.subsets.size());
			j.Key("tangentSplitVertices").UInt(s.tangentSplitVertices);
			j.Key("materialSplitVertices").UInt(s.materialSplitVertices);
			j.Key("multiBoneVertices").UInt(s.multiBoneVertices);
			j.Key("morphFrames").UInt(s.morphs.size());
			std::size_t intD = 0, extD = 0, empty = 0;
			for (const CeMorphFrame& f : s.morphs)
			{
				intD += f.intVertices.size();
				extD += f.extVertices.size();
				empty += f.intVertices.empty() ? 1u : 0u;
			}
			j.Key("morphIntDeltas").UInt(intD);
			j.Key("morphExtDeltas").UInt(extD);
			j.Key("emptyMorphFrames").UInt(empty);
			j.Key("morphedMultiBoneVertices").UInt(s.morphedMultiBoneVertices);
			j.Key("zeroDeltaMorphEntriesSkipped").UInt(s.zeroDeltaMorphEntries);
			j.Key("duplicateMorphEntriesMerged").UInt(s.mergedDuplicateMorphEntries);
			j.Key("bboxMin"); WriteVec3(j, s.bboxMin);
			j.Key("bboxMax"); WriteVec3(j, s.bboxMax);
			j.EndObject();
		}
		j.EndArray();

		// Rendered vertices shared by both skins: duplicated, and skinned linear (body) vs DQ (face).
		{
			std::vector<char> inBody(model.vertices.size(), 0), inFace(model.vertices.size(), 0);
			for (const CeSkin& s : skins)
				for (std::uint32_t pv : s.intToPmx)
					(s.role == "face" ? inFace : inBody)[pv] = 1;
			std::size_t shared = 0, sharedMulti = 0;
			for (std::size_t v = 0; v < model.vertices.size(); ++v)
				if (inBody[v] && inFace[v])
				{
					++shared;
					if (weights[v].count > 1)
						++sharedMulti;
				}
			j.Key("skinSeam").BeginObject();
			j.Key("sharedVertices").UInt(shared);
			j.Key("sharedMultiBoneVertices").UInt(sharedMulti);
			j.Key("note").String("vertices used by both skins are duplicated; multi-bone ones may separate slightly because the face skin is DQ-skinned and the body skin linear");
			j.EndObject();
		}

		j.Key("weights").BeginObject();
		j.Key("sdefFallbacks").UInt(sdefCount);
		j.Key("qdefFallbacks").UInt(qdefCount);
		j.Key("invalidBoneReferences").UInt(invalidBoneRefs);
		j.Key("unweightedVertices").UInt(unweightedCount);
		j.Key("unweightedRenderedVertices").UInt(unweightedUsed);
		j.EndObject();

		// Bones without skinned vertices.
		{
			std::vector<char> skinned(model.bones.size(), 0);
			for (std::size_t v = 0; v < model.vertices.size(); ++v)
			{
				if (vertexMaterials[v].empty())
					continue;
				for (int k = 0; k < weights[v].count; ++k)
					if (weights[v].weights[k] > 0.0f && skel.joints[weights[v].joints[k]].pmxBone >= 0)
						skinned[static_cast<std::size_t>(skel.joints[weights[v].joints[k]].pmxBone)] = 1;
			}
			j.Key("bonesWithoutSkinnedVertices").BeginArray();
			for (std::size_t b = 0; b < model.bones.size(); ++b)
				if (!skinned[b])
					j.String(skel.joints[static_cast<std::size_t>(skel.pmxBoneToJoint[b])].name);
			j.EndArray();
		}

		j.Key("materials").BeginArray();
		for (std::size_t m = 0; m < model.materials.size(); ++m)
		{
			const MaterialOut&     mo = mats[m];
			const MaterialQuality& q = quality.perMaterial[m];
			j.BeginObject();
			j.Key("index").Int(static_cast<std::int64_t>(m));
			j.Key("name").String(mo.ascii);
			j.Key("originalName").String(model.materials[m].name);
			j.Key("skin").String(mo.skin);
			j.Key("triangles").UInt(mo.triangles);
			j.Key("extVertices").UInt(mo.vertices);
			j.Key("twoSided").Bool((mo.mtlFlags & 0x2) != 0);
			j.Key("noShadow").Bool((mo.mtlFlags & 0x20) != 0);
			j.Key("alphaMode").String(mo.alphaMode);
			j.Key("alphaReason").String(mo.alpha.reason);
			if (mo.coverageValid)
			{
				j.Key("alphaCoverage").BeginObject();
				j.Key("texelsTested").UInt(mo.coverage.texelsTested);
				j.Key("texelsTranslucent").UInt(mo.coverage.texelsTranslucent);
				j.Key("texelsBelowHalf").UInt(mo.coverage.texelsBelowHalf);
				j.Key("minAlpha").UInt(mo.coverage.minAlpha);
				j.Key("alphaTestCoverageError").Float(mo.alpha.testError);
				j.Key("partialShareOfVisible").Float(mo.alpha.partialShare);
				// Histogram in bands: 0, 1-7, 8-63, 64-127, 128-191, 192-247, 248-254, 255.
				static const int kBands[] = { 0, 1, 8, 64, 128, 192, 248, 255, 256 };
				j.Key("histogramBands").BeginArray();
				for (int b = 0; b + 1 < static_cast<int>(sizeof(kBands) / sizeof(kBands[0])); ++b)
				{
					std::size_t c = 0;
					for (int a = kBands[b]; a < kBands[b + 1]; ++a)
						c += mo.coverage.histogram[a];
					j.UInt(c);
				}
				j.EndArray();
				j.EndObject();
			}
			j.Key("noTexture").Bool(mo.noTexture);
			j.Key("textureMissing").Bool(mo.textureMissing);
			j.Key("quality").BeginObject();
			j.Key("indexDegenerate").UInt(q.indexDegenerate);
			j.Key("zeroArea").UInt(q.zeroArea);
			j.Key("duplicateSameIndices").UInt(q.duplicateSameIndices);
			j.Key("duplicateSamePositions").UInt(q.duplicateSamePositions);
			j.Key("oppositeCoincident").UInt(q.oppositeCoincident);
			j.EndObject();
			j.EndObject();
		}
		j.EndArray();

		j.Key("coincidentOppositePairs").BeginArray();
		for (const CoincidentPair& cp : quality.coincidentPairs)
		{
			j.BeginObject();
			j.Key("materialA").String(mats[static_cast<std::size_t>(cp.materialA)].ascii);
			j.Key("materialB").String(mats[static_cast<std::size_t>(cp.materialB)].ascii);
			j.Key("pairs").UInt(cp.count);
			j.EndObject();
		}
		j.EndArray();
		j.Key("orphanVertices").UInt(quality.orphanVertices);

		j.Key("textures").BeginArray();
		for (const TextureOut& t : texOut)
		{
			if (t.roles.empty())
				continue;
			j.BeginObject();
			j.Key("index").Int(t.pmxIndex);
			j.Key("stored").String(t.stored);
			j.Key("output").String(t.ok && opt.writeTextures ? "textures/" + t.fileName : "");
			j.Key("ok").Bool(t.ok);
			j.Key("width").Int(t.width);
			j.Key("height").Int(t.height);
			j.Key("mips").Int(t.mips);
			if (!t.format.empty())
				j.Key("format").String(t.format);
			if (!t.error.empty())
				j.Key("error").String(t.error);
			j.EndObject();
		}
		j.EndArray();

		j.Key("files").BeginArray();
		for (const OutputFile& f : result.files)
		{
			j.BeginObject();
			j.Key("file").String(PathToUtf8(PathFromUtf8(f.path).lexically_relative(PathFromUtf8(outDir))));
			j.Key("assetType").String(f.assetType);
			std::error_code ec;
			j.Key("bytes").UInt(static_cast<std::uint64_t>(std::filesystem::file_size(PathFromUtf8(f.path), ec)));
			j.EndObject();
		}
		j.EndArray();

		j.Key("diagnostics").BeginArray();
		for (const Diagnostic& d : listener.all)
		{
			j.BeginObject();
			j.Key("level").String(SeverityName(d.severity));
			j.Key("code").String(d.code);
			j.Key("message").String(d.message);
			if (!d.where.empty())
				j.Key("where").String(d.where);
			j.EndObject();
		}
		j.EndArray();
		j.EndObject();
		result.reportJson = j.Str() + "\n";
		const std::string p = outPath(name + ".report.json");
		if (auto r = WriteFileText(p, result.reportJson); !r)
			return fail(r.GetError());
		if (!opt.reportPath.empty())
			if (auto r = WriteFileText(opt.reportPath, result.reportJson); !r)
				return fail(r.GetError());
	}
	listener.OnProgress("report", 1, 1);
	timing("mtl, skeleton, skins, cdf, sidecar, report written", tFiles);
	timing("total", t0);
	result.ok = true;
	return result;
}

} // namespace mmd
