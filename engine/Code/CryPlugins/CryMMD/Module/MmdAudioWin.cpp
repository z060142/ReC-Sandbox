// CryMMD runtime plugin - Windows audio layer, see MmdAudioWin.h. No engine headers, no precompiled header:
// xaudio2.h needs _WIN32_WINNT >= Windows 8, the engine pins 0x0600 (Module/CMakeLists.txt compiles this file alone).
#ifndef _WIN32_WINNT
	#define _WIN32_WINNT 0x0A00
#endif
#ifndef NOMINMAX
	#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <xaudio2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <shlwapi.h>

#include "MmdAudioWin.h"

#include <cstdio>
#include <cstring>
#include <limits>

#pragma comment(lib, "xaudio2.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")

namespace CryMMD
{
namespace AudioWin
{
namespace
{

template<typename T> void SafeRelease(T*& p)
{
	if (p)
	{
		p->Release();
		p = nullptr;
	}
}

std::string HrText(const char* what, HRESULT hr)
{
	char b[200];
	std::snprintf(b, sizeof(b), "%s failed (hr 0x%08lx)", what, static_cast<unsigned long>(hr));
	return b;
}

std::wstring Wide(const char* utf8)
{
	if (!utf8 || !*utf8)
		return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
	std::wstring w(n > 0 ? size_t(n) : 0, L'\0');
	if (n > 0)
		MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], n);
	while (!w.empty() && w.back() == L'\0')
		w.pop_back();
	return w;
}

const char* FormatName(const GUID& g)
{
	if (g == MFAudioFormat_MP3) return "MP3";
	if (g == MFAudioFormat_MPEG) return "MPEG";
	if (g == MFAudioFormat_PCM) return "PCM";
	if (g == MFAudioFormat_Float) return "Float";
	if (g == MFAudioFormat_AAC) return "AAC";
	if (g == MFAudioFormat_WMAudioV8 || g == MFAudioFormat_WMAudioV9) return "WMA";
	if (g == MFAudioFormat_FLAC) return "FLAC";
	if (g == MFAudioFormat_ALAC) return "ALAC";
	if (g == MFAudioFormat_Opus) return "Opus";
	return "other";
}

struct SEngine
{
	IXAudio2*               pXA = nullptr;
	IXAudio2MasteringVoice* pMaster = nullptr;
	bool                    failed = false;
	std::string             error;
};

//! Live voices: the engine is released only when none is left (a component that outlives the plugin keeps it).
int& LiveVoices()
{
	static int s_n = 0;
	return s_n;
}

SEngine& Engine()
{
	static SEngine s;
	return s;
}

IXAudio2* GetEngine(std::string& error)
{
	SEngine& e = Engine();
	if (!e.pXA && !e.failed)
	{
		HRESULT hr = XAudio2Create(&e.pXA, 0, XAUDIO2_DEFAULT_PROCESSOR);
		if (SUCCEEDED(hr))
			hr = e.pXA->CreateMasteringVoice(&e.pMaster);
		if (FAILED(hr))
		{
			e.error = HrText("XAudio2 (xaudio2_9.dll) start", hr);
			e.failed = true;
			if (e.pMaster)
				e.pMaster->DestroyVoice();
			e.pMaster = nullptr;
			SafeRelease(e.pXA);
		}
	}
	error = e.error;
	return e.pXA;
}

} // namespace

bool Decode(const void* data, size_t size, const char* name, const char* mime, SDecoded& out, std::string& error, double maxSeconds)
{
	out = SDecoded();
	const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	HRESULT       hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
	if (FAILED(hr))
	{
		error = HrText("Media Foundation start (MFStartup)", hr);
		if (SUCCEEDED(hrCo))
			CoUninitialize();
		return false;
	}
	IStream*         pStream = SHCreateMemStream(static_cast<const BYTE*>(data), UINT(size));
	IMFByteStream*   pBs = nullptr;
	IMFSourceReader* pReader = nullptr;
	IMFMediaType*    pWant = nullptr;
	IMFMediaType*    pGot = nullptr;
	IMFMediaType*    pNative = nullptr;
	bool             ok = false;
	do
	{
		if (!pStream)
		{
			error = "out of memory";
			break;
		}
		if (FAILED(hr = MFCreateMFByteStreamOnStream(pStream, &pBs)))
		{
			error = HrText("MFCreateMFByteStreamOnStream", hr);
			break;
		}
		// the source resolver picks the byte-stream handler by name / MIME type (there is no URL)
		IMFAttributes* pAttr = nullptr;
		if (SUCCEEDED(pBs->QueryInterface(IID_PPV_ARGS(&pAttr))))
		{
			const std::wstring n = Wide(name), m = Wide(mime);
			if (!n.empty())
				pAttr->SetString(MF_BYTESTREAM_ORIGIN_NAME, n.c_str());
			if (!m.empty())
				pAttr->SetString(MF_BYTESTREAM_CONTENT_TYPE, m.c_str());
			pAttr->Release();
		}
		if (FAILED(hr = MFCreateSourceReaderFromByteStream(pBs, nullptr, &pReader)))
		{
			error = HrText("Windows (Media Foundation) cannot read this file: source reader", hr);
			break;
		}
		pReader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
		if (FAILED(hr = pReader->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE)))
		{
			error = HrText("the file has no audio stream", hr);
			break;
		}
		if (SUCCEEDED(pReader->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &pNative)))
		{
			GUID sub = GUID_NULL;
			pNative->GetGUID(MF_MT_SUBTYPE, &sub);
			out.format = FormatName(sub);
		}
		if (FAILED(hr = MFCreateMediaType(&pWant)))
		{
			error = HrText("MFCreateMediaType", hr);
			break;
		}
		pWant->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
		pWant->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
		pWant->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
		if (FAILED(hr = pReader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, pWant)))
		{
			error = HrText("Windows has no decoder for this audio format", hr);
			break;
		}
		if (FAILED(hr = pReader->GetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &pGot)))
		{
			error = HrText("GetCurrentMediaType", hr);
			break;
		}
		UINT32 rate = 0, channels = 0, bits = 0;
		pGot->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
		pGot->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
		pGot->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
		if (!rate || !channels || channels > 8 || bits != 16)
		{
			char b[128];
			std::snprintf(b, sizeof(b), "unexpected decoded format (%u Hz, %u channels, %u bits)", rate, channels, bits);
			error = b;
			break;
		}
		out.sampleRate = int(rate);
		out.channels = int(channels);
		const size_t maxSamples = maxSeconds > 0.0 ? size_t(maxSeconds * rate) * channels : std::numeric_limits<size_t>::max();
		bool         first = true;
		for (;;)
		{
			DWORD      flags = 0;
			LONGLONG   ts = 0;
			IMFSample* pSample = nullptr;
			if (FAILED(hr = pReader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, nullptr, &flags, &ts, &pSample)))
			{
				error = HrText("decoding (ReadSample)", hr);
				break;
			}
			if (pSample)
			{
				if (first)
				{
					out.firstTimestamp = double(ts) * 1e-7;
					first = false;
				}
				IMFMediaBuffer* pBuf = nullptr;
				if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuf)))
				{
					BYTE* pData = nullptr;
					DWORD len = 0;
					if (SUCCEEDED(pBuf->Lock(&pData, nullptr, &len)))
					{
						const size_t n = len / sizeof(int16_t);
						const size_t at = out.samples.size();
						out.samples.resize(at + n);
						std::memcpy(out.samples.data() + at, pData, n * sizeof(int16_t));
						pBuf->Unlock();
					}
					pBuf->Release();
				}
				pSample->Release();
			}
			if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) || out.samples.size() >= maxSamples)
				break;
			if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
			{
				error = "the decoded format changed in the middle of the file";
				break;
			}
		}
		if (!error.empty())
			break;
		if (out.samples.size() > maxSamples)
			out.samples.resize(maxSamples);
		out.samples.resize(out.samples.size() - out.samples.size() % size_t(channels));
		if (out.samples.empty())
		{
			error = "the file decoded to no samples";
			break;
		}
		ok = true;
	}
	while (false);
	SafeRelease(pNative);
	SafeRelease(pGot);
	SafeRelease(pWant);
	SafeRelease(pReader);
	SafeRelease(pBs);
	SafeRelease(pStream);
	MFShutdown();
	if (SUCCEEDED(hrCo))
		CoUninitialize();
	if (!ok)
		out = SDecoded();
	return ok;
}

bool EnsureEngine(std::string& error)
{
	return GetEngine(error) != nullptr;
}

std::unique_ptr<CVoice> CVoice::Create(int sampleRate, int channels, float maxRatio, std::string& error)
{
	IXAudio2* pXA = GetEngine(error);
	if (!pXA)
		return nullptr;
	WAVEFORMATEX wf = {};
	wf.wFormatTag = WAVE_FORMAT_PCM;
	wf.nChannels = WORD(channels);
	wf.nSamplesPerSec = DWORD(sampleRate);
	wf.wBitsPerSample = 16;
	wf.nBlockAlign = WORD(channels * 2);
	wf.nAvgBytesPerSec = DWORD(sampleRate * channels * 2);
	IXAudio2SourceVoice* pVoice = nullptr;
	const HRESULT        hr = pXA->CreateSourceVoice(&pVoice, &wf, 0, maxRatio);
	if (FAILED(hr) || !pVoice)
	{
		error = HrText("CreateSourceVoice", hr);
		return nullptr;
	}
	std::unique_ptr<CVoice> v(new CVoice());
	v->m_pVoice = pVoice;
	v->m_channels = channels;
	++LiveVoices();
	return v;
}

CVoice::~CVoice()
{
	if (m_pVoice)
	{
		m_pVoice->DestroyVoice();
		--LiveVoices();
	}
}

bool CVoice::Submit(const int16_t* data, int64_t frames, int64_t playBegin, bool endOfStream)
{
	XAUDIO2_BUFFER b = {};
	b.Flags = endOfStream ? XAUDIO2_END_OF_STREAM : 0;
	b.AudioBytes = UINT32(frames * m_channels * int64_t(sizeof(int16_t)));
	b.pAudioData = reinterpret_cast<const BYTE*>(data);
	b.PlayBegin = UINT32(playBegin);
	return SUCCEEDED(m_pVoice->SubmitSourceBuffer(&b));
}

bool     CVoice::Start()                 { return SUCCEEDED(m_pVoice->Start(0)); }
void     CVoice::SetRatio(float ratio)   { m_pVoice->SetFrequencyRatio(ratio); }
void     CVoice::SetVolume(float volume) { m_pVoice->SetVolume(volume); }

uint64_t CVoice::SamplesPlayed() const
{
	XAUDIO2_VOICE_STATE s;
	m_pVoice->GetState(&s, 0);
	return s.SamplesPlayed;
}

int CVoice::BuffersQueued() const
{
	XAUDIO2_VOICE_STATE s;
	m_pVoice->GetState(&s, XAUDIO2_VOICE_NOSAMPLESPLAYED);
	return int(s.BuffersQueued);
}

void ShutdownEngine()
{
	SEngine& e = Engine();
	if (LiveVoices() > 0)
		return;
	if (e.pMaster)
		e.pMaster->DestroyVoice();
	e.pMaster = nullptr;
	SafeRelease(e.pXA);
	e.failed = false;
	e.error.clear();
}

} // namespace AudioWin
} // namespace CryMMD
