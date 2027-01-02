#include "MmdCore/CafWriter.h"

#include "MmdCore/CgfFormat.h"
#include "MmdCore/CgfWriter.h"

#include <cstring>

namespace mmd
{

namespace
{
template<class T>
void Append(std::vector<std::uint8_t>& out, const T& v)
{
	const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
	out.insert(out.end(), p, p + sizeof(T));
}

void Pad4(std::vector<std::uint8_t>& out)
{
	while (out.size() % 4)
		out.push_back(0);
}

void AppendTimes(std::vector<std::uint8_t>& out, std::size_t count)
{
	for (std::size_t i = 0; i < count; ++i)
		Append(out, static_cast<std::uint16_t>(i));
}
} // namespace

template<class T>
bool CollapseIfConstant(std::vector<T>& keys)
{
	if (keys.size() <= 1)
		return keys.size() == 1;
	for (std::size_t i = 1; i < keys.size(); ++i)
		if (std::memcmp(&keys[i], &keys[0], sizeof(T)) != 0)
			return false;
	keys.resize(1);
	return true;
}
template bool CollapseIfConstant<Quat>(std::vector<Quat>&);
template bool CollapseIfConstant<Vec3>(std::vector<Vec3>&);

Expected<std::vector<std::uint8_t>> WriteCafFile(const std::vector<CafTrack>& tracks, int lastFrame, const CafOptions& options)
{
	if (lastFrame < 0 || lastFrame > 65534)
		return Error{ "MMD-CAF-LENGTH", "motion has " + std::to_string(lastFrame + 1) + " frames; the lossless CAF writer supports at most 65535" };
	const std::size_t frames = static_cast<std::size_t>(lastFrame) + 1;

	ChunkFileBuilder b;
	{
		cgf::MotionParams0925 mp;
		std::memset(&mp, 0, sizeof(mp));
		mp.assetFlags = options.loop ? cgf::MotionParams0925::CA_ASSET_CYCLE : 0u;
		mp.compression = 0xFFFFFFFFu; // MotionParams905 default (-1): not compressed
		mp.ticksPerFrame = 0;
		mp.secsPerTick = 0.0f;
		mp.start = 0;
		mp.end = lastFrame;
		mp.moveSpeed = mp.turnSpeed = mp.assetTurn = mp.distance = mp.slope = -1.0f;
		mp.startLocation.q[3] = 1.0f;
		mp.endLocation.q[3] = 1.0f;
		mp.lHeelStart = mp.lHeelEnd = mp.lToe0Start = mp.lToe0End = -1.0f;
		mp.rHeelStart = mp.rHeelEnd = mp.rToe0Start = mp.rToe0End = -1.0f;
		std::vector<std::uint8_t> d;
		Append(d, mp);
		b.Add(cgf::ChunkType_MotionParameters, cgf::MotionParams0925::VERSION, std::move(d));
	}
	{
		cgf::TimingChunk0919 t;
		t.numberOfSamples = static_cast<std::int32_t>(frames);
		t.samplesPerSecond = 30.0f;
		t.startTimeInSeconds = 0.0f;
		std::vector<std::uint8_t> d;
		Append(d, t);
		b.Add(cgf::ChunkType_Timing, cgf::TimingChunk0919::VERSION, std::move(d));
	}
	for (const CafTrack& tr : tracks)
	{
		const std::size_t nr = tr.rotation.size(), np = tr.position.size();
		if (!(nr == 1 || nr == frames) || !(np == 0 || np == 1 || np == frames))
			return Error{ "MMD-CAF-KEYS", "controller " + std::to_string(tr.controllerId) + " has " + std::to_string(nr) + " rotation / " +
			                                  std::to_string(np) + " position keys for " + std::to_string(frames) + " frames" };
		cgf::ControllerChunk0832 h;
		std::memset(&h, 0, sizeof(h));
		h.controllerId = tr.controllerId;
		h.numRotationKeys = static_cast<std::uint16_t>(nr);
		h.numPositionKeys = static_cast<std::uint16_t>(np);
		h.numScaleKeys = 0;
		h.rotationFormat = cgf::eNoCompressQuat;
		h.rotationTimeFormat = cgf::eUINT16;
		h.positionFormat = np ? cgf::eNoCompressVec3 : 0;
		const bool shareTimes = np == nr;
		h.positionKeysInfo = static_cast<std::uint8_t>(np == 0 || shareTimes ? cgf::ControllerChunk0832::eKeyTimeRotation : cgf::ControllerChunk0832::eKeyTimePosition);
		h.positionTimeFormat = cgf::eUINT16;
		h.scaleFormat = 0;
		h.scaleKeysInfo = 0;
		h.scaleTimeFormat = 0;

		std::vector<std::uint8_t> d;
		Append(d, h);
		for (const Quat& q : tr.rotation)
		{
			Append(d, q.x);
			Append(d, q.y);
			Append(d, q.z);
			Append(d, q.w);
		}
		AppendTimes(d, nr); // array sizes are multiples of 4 so far; the next pad is the only one that matters
		if (np)
		{
			Pad4(d);
			for (const Vec3& p : tr.position)
			{
				Append(d, p.x);
				Append(d, p.y);
				Append(d, p.z);
			}
			if (!shareTimes)
				AppendTimes(d, np); // last array: not padded (ChunkFileBuilder aligns the next chunk)
		}
		b.Add(cgf::ChunkType_Controller, cgf::ControllerChunk0832::VERSION, std::move(d));
	}
	return b.Build();
}

} // namespace mmd
