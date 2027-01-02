// CryMMD runtime plugin - the Windows audio layer of the dance's music: Media Foundation decode, XAudio2 voice.
//
// This header and MmdAudioWin.cpp include nothing of the engine: the engine's platform headers pin _WIN32_WINNT to 0x0600
// (CryCore/Platform/WindowsSpecific.h) while xaudio2.h needs Windows 8 or later, so MmdAudioWin.cpp is compiled on its own
// (no precompiled header) with _WIN32_WINNT 0x0A00. Plain std types cross the boundary.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct IXAudio2SourceVoice;

namespace CryMMD
{
namespace AudioWin
{

struct SDecoded
{
	int                  sampleRate = 0;
	int                  channels = 0;
	std::vector<int16_t> samples;            //!< interleaved, frames x channels
	double               firstTimestamp = 0;  //!< s, time stamp of the first decoded sample
	std::string          format;             //!< the file's audio format as Media Foundation names it (MP3, PCM, AAC, ...)
};

//! Decodes a whole file held in memory into 16-bit PCM (its own rate and channel count). `name` (file name, UTF-8) and `mime`
//! let the source resolver pick the format. Any thread. `maxSeconds` > 0 stops early.
bool Decode(const void* data, size_t size, const char* name, const char* mime, SDecoded& out, std::string& error, double maxSeconds);

//! One XAudio2 source voice (16-bit PCM). The engine (IXAudio2 + mastering voice) is shared and created on first use.
class CVoice
{
public:
	static std::unique_ptr<CVoice> Create(int sampleRate, int channels, float maxRatio, std::string& error);
	~CVoice();   //!< destroys the voice synchronously (the audio thread reads no buffer of ours afterwards)

	//! Queues `frames` frames starting at `data` (kept alive by the caller until the voice is gone), from frame `playBegin`.
	bool     Submit(const int16_t* data, int64_t frames, int64_t playBegin, bool endOfStream);
	bool     Start();
	void     SetRatio(float ratio);
	void     SetVolume(float volume);
	//! Source frames consumed since the voice started (updated per processing pass, 10 ms).
	uint64_t SamplesPlayed() const;
	int      BuffersQueued() const;

private:
	CVoice() = default;
	::IXAudio2SourceVoice*       m_pVoice = nullptr;
	int                         m_channels = 0;
};

//! Creates the shared XAudio2 engine now (it takes tens of milliseconds: done when a music is loaded, not at its first start).
bool EnsureEngine(std::string& error);

//! Releases the shared XAudio2 engine (plugin shutdown).
void ShutdownEngine();

} // namespace AudioWin
} // namespace CryMMD
