#include "MmdCore/Vmd.h"

#include "MmdCore/FileIo.h"
#include "MmdCore/Sjis.h"

#include <algorithm>
#include <cstring>

namespace mmd
{

namespace
{

class Reader
{
public:
	Reader(const std::uint8_t* d, std::size_t n) : m_d(d), m_n(n) {}

	std::size_t Remaining() const { return m_n - m_o; }
	std::size_t Offset() const    { return m_o; }
	bool        Has(std::size_t k) const { return Remaining() >= k; }

	const std::uint8_t* Take(std::size_t k)
	{
		const std::uint8_t* p = m_d + m_o;
		m_o += k;
		return p;
	}
	std::uint32_t U32()
	{
		std::uint32_t v;
		std::memcpy(&v, Take(4), 4);
		return v;
	}
	float F32()
	{
		float v;
		std::memcpy(&v, Take(4), 4);
		return v;
	}
	std::uint8_t U8() { return *Take(1); }
	Vec3         V3()
	{
		Vec3 v;
		v.x = F32();
		v.y = F32();
		v.z = F32();
		return v;
	}

private:
	const std::uint8_t* m_d;
	std::size_t         m_n;
	std::size_t         m_o = 0;
};

Error Truncated(const char* section, std::size_t offset)
{
	return Error{ "MMD-VMD-TRUNCATED", std::string("VMD file ends inside the ") + section + " section (offset " + std::to_string(offset) + ")" };
}

} // namespace

std::uint32_t VmdMotion::LastFrameAll() const
{
	std::uint32_t last = 0;
	for (const auto& k : bones)
		last = std::max(last, k.frame);
	for (const auto& k : morphs)
		last = std::max(last, k.frame);
	for (const auto& k : cameras)
		last = std::max(last, k.frame);
	return last;
}

std::uint32_t VmdMotion::LastFrameBody() const
{
	std::uint32_t last = 0;
	for (const auto& k : bones)
		last = std::max(last, k.frame);
	for (const auto& k : morphs)
		last = std::max(last, k.frame);
	for (const auto& k : showIk)
		last = std::max(last, k.frame);
	return last;
}

Expected<VmdMotion> ParseVmd(const std::uint8_t* data, std::size_t size, IConvertListener* listener)
{
	VmdMotion m;
	Reader    r(data, size);
	if (!r.Has(30))
		return Error{ "MMD-VMD-HEADER", "file is too short for a VMD header" };
	{
		const std::uint8_t* h = r.Take(30);
		std::size_t         n = 0;
		while (n < 30 && h[n] != 0)
			++n;
		m.header.assign(reinterpret_cast<const char*>(h), n);
	}
	std::size_t nameSize = 0;
	if (m.header == "Vocaloid Motion Data 0002")
	{
		m.version = 2;
		nameSize = 20;
	}
	else if (m.header == "Vocaloid Motion Data file")
	{
		m.version = 1;
		nameSize = 10;
	}
	else
		return Error{ "MMD-VMD-HEADER", "not a VMD file (header '" + m.header + "')" };
	if (!r.Has(nameSize))
		return Truncated("header", r.Offset());
	bool valid = true;
	m.modelName = SjisFieldToUtf8(r.Take(nameSize), nameSize, &valid);
	if (!valid)
		++m.undecodableNames;

	auto readCount = [&](std::uint32_t& n) -> bool {
		if (!r.Has(4))
			return false;
		n = r.U32();
		return true;
	};

	std::uint32_t n = 0;
	// ---- bones (111 bytes each)
	if (readCount(n))
	{
		m.sections |= VMD_SECTION_BONE;
		if (r.Remaining() / 111 < n)
			return Truncated("bone", r.Offset());
		m.bones.resize(n);
		for (VmdBoneKey& k : m.bones)
		{
			k.name = SjisFieldToUtf8(r.Take(15), 15, &valid);
			if (!valid)
				++m.undecodableNames;
			k.frame = r.U32();
			k.position = r.V3();
			k.rotation.x = r.F32();
			k.rotation.y = r.F32();
			k.rotation.z = r.F32();
			k.rotation.w = r.F32();
			std::memcpy(k.interpolation, r.Take(64), 64);
		}
	}
	else
	{
		return Error{ "MMD-VMD-TRUNCATED", "VMD file has no bone section" };
	}
	// ---- morphs (23 bytes each)
	if (readCount(n))
	{
		m.sections |= VMD_SECTION_MORPH;
		if (r.Remaining() / 23 < n)
			return Truncated("morph", r.Offset());
		m.morphs.resize(n);
		for (VmdMorphKey& k : m.morphs)
		{
			k.name = SjisFieldToUtf8(r.Take(15), 15, &valid);
			if (!valid)
				++m.undecodableNames;
			k.frame = r.U32();
			k.weight = r.F32();
		}
	}
	// ---- camera (61 bytes each)
	if (m.sections & VMD_SECTION_MORPH && readCount(n))
	{
		m.sections |= VMD_SECTION_CAMERA;
		if (r.Remaining() / 61 < n)
			return Truncated("camera", r.Offset());
		m.cameras.resize(n);
		for (VmdCameraKey& k : m.cameras)
		{
			k.frame = r.U32();
			k.distance = r.F32();
			k.position = r.V3();
			k.rotation = r.V3();
			std::memcpy(k.interpolation, r.Take(24), 24);
			k.fov = r.U32();
			k.orthographic = r.U8();
		}
	}
	// ---- light (28 bytes each)
	if (m.sections & VMD_SECTION_CAMERA && readCount(n))
	{
		m.sections |= VMD_SECTION_LIGHT;
		if (r.Remaining() / 28 < n)
			return Truncated("light", r.Offset());
		m.lights.resize(n);
		for (VmdLightKey& k : m.lights)
		{
			k.frame = r.U32();
			k.color = r.V3();
			k.direction = r.V3();
		}
	}
	// ---- self shadow (9 bytes each)
	if (m.sections & VMD_SECTION_LIGHT && readCount(n))
	{
		m.sections |= VMD_SECTION_SHADOW;
		if (r.Remaining() / 9 < n)
			return Truncated("self-shadow", r.Offset());
		m.shadows.resize(n);
		for (VmdShadowKey& k : m.shadows)
		{
			k.frame = r.U32();
			k.mode = r.U8();
			k.distance = r.F32();
		}
	}
	// ---- show / IK (variable size)
	if (m.sections & VMD_SECTION_SHADOW && readCount(n))
	{
		m.sections |= VMD_SECTION_SHOWIK;
		m.showIk.reserve(std::min<std::size_t>(n, r.Remaining() / 9));
		for (std::uint32_t i = 0; i < n; ++i)
		{
			if (!r.Has(9))
				return Truncated("show/IK", r.Offset());
			VmdShowIkKey k;
			k.frame = r.U32();
			k.show = r.U8();
			const std::uint32_t count = r.U32();
			if (r.Remaining() / 21 < count)
				return Truncated("show/IK", r.Offset());
			k.ik.resize(count);
			for (VmdIkState& s : k.ik)
			{
				s.name = SjisFieldToUtf8(r.Take(20), 20, &valid);
				if (!valid)
					++m.undecodableNames;
				s.enabled = r.U8() != 0;
			}
			m.showIk.push_back(std::move(k));
		}
	}
	if (r.Remaining() != 0 && listener)
		listener->OnDiagnostic(Diagnostic{ Severity::Warning, "MMD-VMD-TRAILING",
		                                   std::to_string(r.Remaining()) + " bytes after the last VMD section were ignored", "" });
	if (m.undecodableNames && listener)
		listener->OnDiagnostic(Diagnostic{ Severity::Warning, "MMD-VMD-NAME", std::to_string(m.undecodableNames) + " names are not valid Shift-JIS", "" });
	return m;
}

Expected<VmdMotion> LoadVmdFile(const std::string& utf8Path, IConvertListener* listener)
{
	auto bytes = ReadFileBytes(utf8Path);
	if (!bytes)
		return bytes.GetError();
	return ParseVmd(bytes.Value().data(), bytes.Value().size(), listener);
}

} // namespace mmd
