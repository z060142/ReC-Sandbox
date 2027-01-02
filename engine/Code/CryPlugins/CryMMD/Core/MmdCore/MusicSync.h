// MmdCore - the dance's music: frame <-> music time mapping and the sync controller.
//
// Header only and without dependencies: the CryMMD runtime player (Module/MmdMusic.cpp, XAudio2) and the unit tests share it.
//
// Mapping: MMD frames run at 30 per second. The music starts at dance frame `offsetFrames` (positive = the music starts later,
// like the `delayTime` of web MMD players), so the music time of a frame is (frame - offsetFrames) / 30 s; negative = before the first sample.
//
// Controller (the dance clock is the master): called once per entity update with the frame the drawn pose shows. The audio runs
// only while that frame advances; while the dance holds (pause, the reset of a seek / loop / play start, an out-of-range speed) the
// voice is stopped and the next advancing update starts it exactly at the frame's time. While running, the error
// e = audio position - target is low-pass filtered and trimmed by a small frequency-ratio change; a large error (a hitch, a
// fixed-step capture) restarts the voice at the target (a hard resync).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mmd
{
namespace music
{

constexpr double kFps = 30.0;

//! Music time (seconds) of an MMD frame.
inline double MusicSeconds(double frame, double offsetFrames) { return (frame - offsetFrames) / kFps; }
//! MMD frame at a music time.
inline double FrameAt(double musicSeconds, double offsetFrames) { return musicSeconds * kFps + offsetFrames; }
//! Sample index (per channel) of a music time; negative before the first sample.
inline std::int64_t SampleAt(double musicSeconds, int sampleRate) { return std::llround(musicSeconds * double(sampleRate)); }

struct Params
{
	double filterTau = 0.25;   //!< s, low-pass of the error
	double deadband = 0.004;   //!< s, |filtered error| below this: no trim
	double trimTau = 1.0;      //!< s, trim = filtered error / trimTau
	double maxTrim = 0.005;    //!< relative frequency change at most (0.5 % = 8.6 cents)
	double hardError = 0.030;  //!< s, |error| above this for `hardCount` updates in a row: resync (the noise is +-10 ms)
	int    hardCount = 5;
	double hugeError = 0.200;  //!< s, |error| above this once: resync
	double lead = 1.0;         //!< s, the voice starts at most this long before the music (silence first)
	double minSpeed = 0.25;    //!< outside [minSpeed, maxSpeed] the music holds (tape-style pitch inside)
	double maxSpeed = 4.0;
	int    stallUpdates = 2;   //!< a running voice is stopped after this many updates without an advance (while playing)
	double jumpFrames = 3.0;   //!< a step larger than this and 4x the frame time's worth is a jump (seek, loop), not an advance
};

struct Input
{
	double shownFrame = 0.0;   //!< frame the drawn pose shows in this update
	bool   playing = false;    //!< the dance plays and is not in a reset (the clock may move)
	double speed = 1.0;
	double dt = 0.0;           //!< s, frame time of this update (filter step)
	bool   voiceRunning = false;
	double position = 0.0;     //!< s, music time the voice is at (valid when voiceRunning)
};

enum class Action
{
	None,   //!< keep as is (ratio may change)
	Stop,   //!< stop the voice (pause); position irrelevant
	Start,  //!< start the voice at `at` (negative: silence first)
	Resync, //!< restart the running voice at `at` (counted as a correction)
};

enum class Hold
{
	None,
	Paused,      //!< not playing, or the dance holds (reset)
	Speed,       //!< speed outside the range
	BeforeMusic, //!< more than `lead` before the first sample
	AfterMusic,  //!< past the end
	Stall,       //!< playing, but the frame does not move
	Jump,        //!< the frame jumped (seek, loop wrap): stop now, start when the dance moves on from the new frame
};

struct Output
{
	Action action = Action::None;
	double at = 0.0;           //!< s, for Start / Resync
	double ratio = 1.0;        //!< frequency ratio for the voice (speed x trim)
	double target = 0.0;       //!< s, music time of the shown frame
	double error = 0.0;        //!< s, position - target (0 when not running)
	double filtered = 0.0;
	Hold   hold = Hold::None;
};

class Controller
{
public:
	explicit Controller(const Params& p = Params()) : m_p(p) {}

	void SetOffset(double offsetFrames) { m_offset = offsetFrames; }
	void SetDuration(double seconds)    { m_duration = seconds; }
	double Offset() const               { return m_offset; }
	int  HardResyncs() const            { return m_resyncs; }
	int  TrimUpdates() const            { return m_trimUpdates; }
	int  Starts() const                 { return m_starts; }
	const Params& GetParams() const     { return m_p; }

	//! The caller restarted the running voice at the target itself (a requested resync): the error filter starts over.
	void Restarted()
	{
		m_filtered = 0.0;
		m_over = 0;
	}

	//! Forget the last frame (a new song, a reload): the next advancing update starts the voice.
	void Reset()
	{
		m_havePrev = false;
		m_stall = 0;
		m_over = 0;
		m_filtered = 0.0;
	}

	Output Step(const Input& in)
	{
		Output o;
		o.target = MusicSeconds(in.shownFrame, m_offset);
		o.ratio = Clamp(in.speed, m_p.minSpeed, m_p.maxSpeed);
		// a jump (seek, loop wrap, Start Frame: the clock's reset holds the new frame for 2-3 updates) is not an advance: the voice
		// waits for the dance to move on from the new frame and starts there
		const double step = in.shownFrame - m_prevFrame;
		const double maxStep = std::max(m_p.jumpFrames, 4.0 * in.dt * kFps * in.speed);
		const bool   jumped = m_havePrev && (step < -1e-6 || step > maxStep);
		const bool   advanced = m_havePrev && !jumped && step > 1e-6;
		m_prevFrame = in.shownFrame;
		m_havePrev = true;

		Hold hold = Hold::None;
		if (!in.playing)
			hold = Hold::Paused;
		else if (in.speed < m_p.minSpeed || in.speed > m_p.maxSpeed)
			hold = Hold::Speed;
		else if (m_duration > 0.0 && o.target >= m_duration)
			hold = Hold::AfterMusic;
		else if (o.target < -m_p.lead)
			hold = Hold::BeforeMusic;
		else if (jumped)
			hold = Hold::Jump;
		else if (!advanced)
			hold = Hold::Stall;

		if (hold != Hold::None)
		{
			o.hold = hold;
			// a voice that runs keeps running through a single update without an advance (frame-time jitter) while playing
			const bool stallOnly = hold == Hold::Stall && ++m_stall < m_p.stallUpdates;
			if (in.voiceRunning && !stallOnly)
				o.action = Action::Stop;
			if (!stallOnly)
				m_filtered = 0.0;
			m_over = 0;
			return o;
		}
		m_stall = 0;
		if (!in.voiceRunning)
		{
			o.action = Action::Start;
			o.at = o.target;
			m_filtered = 0.0;
			m_over = 0;
			++m_starts;
			return o;
		}
		o.error = in.position - o.target;
		const double ae = std::fabs(o.error);
		m_over = ae > m_p.hardError ? m_over + 1 : 0;
		if (ae > m_p.hugeError || m_over >= m_p.hardCount)
		{
			o.action = Action::Resync;
			o.at = o.target;
			m_filtered = 0.0;
			m_over = 0;
			++m_resyncs;
			return o;
		}
		const double a = in.dt > 0.0 ? 1.0 - std::exp(-in.dt / m_p.filterTau) : 0.0;
		m_filtered += a * (o.error - m_filtered);
		o.filtered = m_filtered;
		if (std::fabs(m_filtered) >= m_p.deadband)
		{
			// audio ahead (positive error): play slower
			const double trim = Clamp(m_filtered / m_p.trimTau, -m_p.maxTrim, m_p.maxTrim);
			o.ratio *= 1.0 - trim;
			++m_trimUpdates;
		}
		return o;
	}

private:
	static double Clamp(double v, double lo, double hi) { return std::min(hi, std::max(lo, v)); }

	Params m_p;
	double m_offset = 0.0;
	double m_duration = 0.0;
	double m_prevFrame = 0.0;
	bool   m_havePrev = false;
	int    m_stall = 0;
	int    m_over = 0;
	double m_filtered = 0.0;
	int    m_resyncs = 0;
	int    m_trimUpdates = 0;
	int    m_starts = 0;
};

} // namespace music
} // namespace mmd
