#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <SDL.h>
#include <vector>
#include <string>
#include <mutex>
#include <atomic>
#include <thread>
#include <fstream>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <algorithm>

#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

template <class T> void SafeRelease(T** ppT) {
    if (*ppT) {
        (*ppT)->Release();
        *ppT = NULL;
    }
}

struct CaptureDevice {
    IMFActivate* activate;
    std::string name;
};

std::string WStringToUTF8(const std::wstring& wstr) {
    if (wstr.empty()) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, NULL, 0, NULL, NULL);
    std::string res(size - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, &res[0], size, NULL, NULL);
    return res;
}

std::string GetTimestampString() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d_%02d-%02d-%02d",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return std::string(buf);
}

// ==========================================
// 1. Settings persistence (config.ini)
// ==========================================
struct AppConfig {
    std::string lastDeviceName = "";
    UINT32 width = 1280;
    UINT32 height = 720;
    bool preferMJPG = true;
    bool muteAudio = false;
};

void SaveConfig(const AppConfig& cfg) {
    std::ofstream f("config.ini", std::ios::binary);
    if (!f.is_open()) return;
    f << "device=" << cfg.lastDeviceName << "\n";
    f << "width=" << cfg.width << "\n";
    f << "height=" << cfg.height << "\n";
    f << "mjpg=" << (cfg.preferMJPG ? 1 : 0) << "\n";
    f << "mute=" << (cfg.muteAudio ? 1 : 0) << "\n";
}

AppConfig LoadConfig() {
    AppConfig cfg;
    std::ifstream f("config.ini", std::ios::binary);
    if (!f.is_open()) return cfg;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        if (key == "device") cfg.lastDeviceName = val;
        else if (key == "width") cfg.width = (UINT32)std::stoul(val);
        else if (key == "height") cfg.height = (UINT32)std::stoul(val);
        else if (key == "mjpg") cfg.preferMJPG = (val == "1");
        else if (key == "mute") cfg.muteAudio = (val == "1");
    }
    return cfg;
}

// ==========================================
// 2. Async Hardware MP4 Recorder (H.264 + AAC)
// ==========================================
class HardwareRecorder {
    std::mutex recMutex;
    IMFSinkWriter* pSinkWriter = NULL;
    DWORD videoStreamIdx = 0;
    DWORD audioStreamIdx = 0;
    bool hasAudioStream = false;
    std::atomic<bool> recording{ false };
    LONGLONG startTime = -1;
    UINT32 width = 1280;
    UINT32 height = 720;
    bool isNV12 = true;
    std::string currentFile;

public:
    bool IsRecording() const { return recording.load(); }
    std::string GetFilename() const { return currentFile; }

    bool Start(UINT32 w, UINT32 h, UINT32 fps, bool nv12Format, bool withAudio) {
        std::lock_guard<std::mutex> lock(recMutex);
        if (recording) return false;

        CreateDirectoryW(L"captures", NULL);
        currentFile = "captures\\rec_" + GetTimestampString() + ".mp4";
        std::wstring wFile(currentFile.begin(), currentFile.end());

        IMFAttributes* pAttr = NULL;
        MFCreateAttributes(&pAttr, 2);
        pAttr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        pAttr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

        HRESULT hr = MFCreateSinkWriterFromURL(wFile.c_str(), NULL, pAttr, &pSinkWriter);
        SafeRelease(&pAttr);
        if (FAILED(hr)) return false;

        width = w;
        height = h;
        isNV12 = nv12Format;
        if (fps < 15) fps = 60;

        // Output H.264 video stream
        IMFMediaType* pOutVid = NULL;
        MFCreateMediaType(&pOutVid);
        pOutVid->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        pOutVid->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        pOutVid->SetUINT32(MF_MT_AVG_BITRATE, (w >= 1920) ? 14000000 : 8000000);
        pOutVid->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(pOutVid, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(pOutVid, MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(pOutVid, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

        hr = pSinkWriter->AddStream(pOutVid, &videoStreamIdx);
        SafeRelease(&pOutVid);
        if (FAILED(hr)) { SafeRelease(&pSinkWriter); return false; }

        // Input video format matches capture format directly (zero conversion)
        IMFMediaType* pInVid = NULL;
        MFCreateMediaType(&pInVid);
        pInVid->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        pInVid->SetGUID(MF_MT_SUBTYPE, isNV12 ? MFVideoFormat_NV12 : MFVideoFormat_RGB32);
        pInVid->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(pInVid, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(pInVid, MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(pInVid, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

        hr = pSinkWriter->SetInputMediaType(videoStreamIdx, pInVid, NULL);
        SafeRelease(&pInVid);
        if (FAILED(hr)) { SafeRelease(&pSinkWriter); return false; }

        // Output AAC audio stream (48kHz Stereo)
        hasAudioStream = false;
        if (withAudio) {
            IMFMediaType* pOutAud = NULL;
            MFCreateMediaType(&pOutAud);
            pOutAud->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            pOutAud->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
            pOutAud->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            pOutAud->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            pOutAud->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            pOutAud->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);

            if (SUCCEEDED(pSinkWriter->AddStream(pOutAud, &audioStreamIdx))) {
                IMFMediaType* pInAud = NULL;
                MFCreateMediaType(&pInAud);
                pInAud->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                pInAud->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                pInAud->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                pInAud->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
                pInAud->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                pInAud->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                pInAud->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);

                if (SUCCEEDED(pSinkWriter->SetInputMediaType(audioStreamIdx, pInAud, NULL))) {
                    hasAudioStream = true;
                }
                SafeRelease(&pInAud);
            }
            SafeRelease(&pOutAud);
        }

        if (FAILED(pSinkWriter->BeginWriting())) {
            SafeRelease(&pSinkWriter);
            return false;
        }

        startTime = -1;
        recording = true;
        return true;
    }

    void WriteVideoFrame(const BYTE* data, DWORD dataLen, LONGLONG llTimestamp) {
        if (!recording) return;
        std::lock_guard<std::mutex> lock(recMutex);
        if (!recording || !pSinkWriter) return;

        if (startTime < 0) startTime = llTimestamp;
        LONGLONG relTime = llTimestamp - startTime;
        if (relTime < 0) relTime = 0;

        IMFSample* pSample = NULL;
        IMFMediaBuffer* pBuffer = NULL;
        if (SUCCEEDED(MFCreateMemoryBuffer(dataLen, &pBuffer))) {
            BYTE* pDst = NULL;
            if (SUCCEEDED(pBuffer->Lock(&pDst, NULL, NULL))) {
                memcpy(pDst, data, dataLen);
                pBuffer->Unlock();
                pBuffer->SetCurrentLength(dataLen);
                if (SUCCEEDED(MFCreateSample(&pSample))) {
                    pSample->AddBuffer(pBuffer);
                    pSample->SetSampleTime(relTime);
                    pSample->SetSampleDuration(166666); // ~60fps tick
                    pSinkWriter->WriteSample(videoStreamIdx, pSample);
                    SafeRelease(&pSample);
                }
            }
            SafeRelease(&pBuffer);
        }
    }

    void WriteAudioSamples(const BYTE* data, DWORD dataLen, LONGLONG llTimestamp) {
        if (!recording || !hasAudioStream) return;
        std::lock_guard<std::mutex> lock(recMutex);
        if (!recording || !pSinkWriter || startTime < 0) return;

        LONGLONG relTime = llTimestamp - startTime;
        if (relTime < 0) return;

        IMFSample* pSample = NULL;
        IMFMediaBuffer* pBuffer = NULL;
        if (SUCCEEDED(MFCreateMemoryBuffer(dataLen, &pBuffer))) {
            BYTE* pDst = NULL;
            if (SUCCEEDED(pBuffer->Lock(&pDst, NULL, NULL))) {
                memcpy(pDst, data, dataLen);
                pBuffer->Unlock();
                pBuffer->SetCurrentLength(dataLen);
                if (SUCCEEDED(MFCreateSample(&pSample))) {
                    pSample->AddBuffer(pBuffer);
                    pSample->SetSampleTime(relTime);
                    LONGLONG dur = (LONGLONG)dataLen * 10000000LL / (48000 * 4);
                    pSample->SetSampleDuration(dur);
                    pSinkWriter->WriteSample(audioStreamIdx, pSample);
                    SafeRelease(&pSample);
                }
            }
            SafeRelease(&pBuffer);
        }
    }

    void Stop() {
        std::lock_guard<std::mutex> lock(recMutex);
        if (!recording) return;
        recording = false;
        if (pSinkWriter) {
            pSinkWriter->Finalize();
            SafeRelease(&pSinkWriter);
        }
    }
};

// ==========================================
// 3. Low-Latency Async Audio Capture
// ==========================================
class LowLatencyAudioCallback : public IMFSourceReaderCallback {
    long m_refCount = 1;
public:
    std::mutex readerMutex;
    IMFSourceReader* pReader = NULL;
    IMFMediaSource* pSource = NULL;
    SDL_AudioDeviceID audioDev = 0;
    HardwareRecorder* recorder = nullptr;
    std::atomic<bool> muted{ false };
    std::atomic<bool> isStopping{ false };

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IMFSourceReaderCallback) {
            *ppv = static_cast<IMFSourceReaderCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG count = InterlockedDecrement(&m_refCount);
        if (count == 0) delete this;
        return count;
    }

    STDMETHODIMP OnReadSample(HRESULT hrStatus, DWORD, DWORD, LONGLONG llTimestamp, IMFSample* pSample) override {
        if (isStopping) return S_OK;

        if (SUCCEEDED(hrStatus) && pSample) {
            IMFMediaBuffer* pBuffer = NULL;
            if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuffer))) {
                BYTE* pData = NULL;
                DWORD maxLen = 0, curLen = 0;
                if (SUCCEEDED(pBuffer->Lock(&pData, &maxLen, &curLen)) && curLen > 0) {
                    // Audio passthrough via SDL with buffer drift control (< 40 ms)
                    if (audioDev != 0 && !muted) {
                        Uint32 queued = SDL_GetQueuedAudioSize(audioDev);
                        if (queued > 15360) {
                            SDL_ClearQueuedAudio(audioDev);
                        }
                        SDL_QueueAudio(audioDev, pData, curLen);
                    }
                    if (recorder && recorder->IsRecording()) {
                        recorder->WriteAudioSamples(pData, curLen, llTimestamp);
                    }
                    pBuffer->Unlock();
                }
                SafeRelease(&pBuffer);
            }
        }

        std::lock_guard<std::mutex> lock(readerMutex);
        if (pReader && !isStopping) {
            pReader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, NULL, NULL, NULL);
        }
        return S_OK;
    }

    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
};

// ==========================================
// 4. Low-Latency Async Video Capture
// ==========================================
class LowLatencyVideoCallback : public IMFSourceReaderCallback {
    long m_refCount = 1;
public:
    std::mutex readerMutex;
    IMFSourceReader* pReader = NULL;
    IMFMediaSource* pSource = NULL;

    std::mutex frameMutex;
    std::vector<BYTE> latestFrame;
    std::atomic<bool> hasNewFrame{ false };
    std::atomic<int> frameCounter{ 0 };
    std::atomic<bool> isSwitching{ false };
    UINT32 width = 1280;
    UINT32 height = 720;
    bool isNV12 = true;
    HardwareRecorder* recorder = nullptr;

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IMFSourceReaderCallback) {
            *ppv = static_cast<IMFSourceReaderCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG count = InterlockedDecrement(&m_refCount);
        if (count == 0) delete this;
        return count;
    }

    STDMETHODIMP OnReadSample(HRESULT hrStatus, DWORD, DWORD, LONGLONG llTimestamp, IMFSample* pSample) override {
        if (isSwitching) return S_OK;

        if (SUCCEEDED(hrStatus) && pSample) {
            IMFMediaBuffer* pBuffer = NULL;
            if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuffer))) {
                BYTE* pData = NULL;
                DWORD maxLen = 0, curLen = 0;
                if (SUCCEEDED(pBuffer->Lock(&pData, &maxLen, &curLen))) {
                    {
                        std::lock_guard<std::mutex> lock(frameMutex);
                        if (latestFrame.size() != curLen) latestFrame.resize(curLen);
                        memcpy(latestFrame.data(), pData, curLen);
                    }
                    hasNewFrame = true;
                    frameCounter++;

                    if (recorder && recorder->IsRecording()) {
                        recorder->WriteVideoFrame(pData, curLen, llTimestamp);
                    }
                    pBuffer->Unlock();
                }
                SafeRelease(&pBuffer);
            }
        }

        std::lock_guard<std::mutex> lock(readerMutex);
        if (pReader && !isSwitching) {
            pReader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, NULL, NULL, NULL);
        }
        return S_OK;
    }

    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
};

std::vector<CaptureDevice> EnumerateDevices(GUID sourceType) {
    std::vector<CaptureDevice> devices;
    IMFAttributes* pAttributes = NULL;
    IMFActivate** ppDevices = NULL;
    UINT32 count = 0;

    if (SUCCEEDED(MFCreateAttributes(&pAttributes, 1))) {
        pAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, sourceType);
        if (SUCCEEDED(MFEnumDeviceSources(pAttributes, &ppDevices, &count))) {
            for (UINT32 i = 0; i < count; i++) {
                WCHAR* szFriendlyName = NULL;
                UINT32 cchName = 0;
                if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &szFriendlyName, &cchName))) {
                    devices.push_back({ ppDevices[i], WStringToUTF8(szFriendlyName) });
                    CoTaskMemFree(szFriendlyName);
                } else {
                    ppDevices[i]->Release();
                }
            }
            CoTaskMemFree(ppDevices);
        }
        SafeRelease(&pAttributes);
    }
    return devices;
}

void StopVideoFast(LowLatencyVideoCallback* pCallback) {
    pCallback->isSwitching = true;
    IMFSourceReader* oldReader = NULL;
    IMFMediaSource* oldSource = NULL;
    {
        std::lock_guard<std::mutex> lock(pCallback->readerMutex);
        oldReader = pCallback->pReader;
        oldSource = pCallback->pSource;
        pCallback->pReader = NULL;
        pCallback->pSource = NULL;
    }
    if (oldSource) { oldSource->Stop(); oldSource->Shutdown(); oldSource->Release(); }
    if (oldReader) { oldReader->Release(); }
}

void StopAudioFast(LowLatencyAudioCallback* pCallback) {
    pCallback->isStopping = true;
    IMFSourceReader* oldReader = NULL;
    IMFMediaSource* oldSource = NULL;
    {
        std::lock_guard<std::mutex> lock(pCallback->readerMutex);
        oldReader = pCallback->pReader;
        oldSource = pCallback->pSource;
        pCallback->pReader = NULL;
        pCallback->pSource = NULL;
    }
    if (oldSource) { oldSource->Stop(); oldSource->Shutdown(); oldSource->Release(); }
    if (oldReader) { oldReader->Release(); }
}

// Match audio capture device to the selected video capture device
bool StartMatchingAudio(const std::string& videoDevName, const std::vector<CaptureDevice>& audioDevs, LowLatencyAudioCallback* pAudioCb) {
    StopAudioFast(pAudioCb);
    if (audioDevs.empty()) return false;

    int bestIdx = -1;
    for (int i = 0; i < (int)audioDevs.size(); i++) {
        if (audioDevs[i].name.find(videoDevName) != std::string::npos ||
            videoDevName.find(audioDevs[i].name) != std::string::npos) {
            bestIdx = i;
            break;
        }
    }
    if (bestIdx < 0) {
        for (int i = 0; i < (int)audioDevs.size(); i++) {
            std::string low = audioDevs[i].name;
            std::transform(low.begin(), low.end(), low.begin(), ::tolower);
            if (low.find("usb") != std::string::npos || low.find("hdmi") != std::string::npos ||
                low.find("capture") != std::string::npos || low.find("digital audio") != std::string::npos) {
                bestIdx = i;
                break;
            }
        }
    }
    if (bestIdx < 0) return false;

    IMFMediaSource* pSource = NULL;
    if (FAILED(audioDevs[bestIdx].activate->ActivateObject(IID_PPV_ARGS(&pSource)))) return false;

    IMFAttributes* pAttr = NULL;
    MFCreateAttributes(&pAttr, 2);
    pAttr->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, pAudioCb);
    pAttr->SetUINT32(MF_LOW_LATENCY, TRUE);

    IMFSourceReader* pReader = NULL;
    HRESULT hr = MFCreateSourceReaderFromMediaSource(pSource, pAttr, &pReader);
    SafeRelease(&pAttr);

    if (FAILED(hr)) {
        pSource->Shutdown();
        pSource->Release();
        return false;
    }

    IMFMediaType* pAudType = NULL;
    MFCreateMediaType(&pAudType);
    pAudType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    pAudType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    pAudType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    pAudType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    pAudType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    pReader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, pAudType);
    SafeRelease(&pAudType);

    {
        std::lock_guard<std::mutex> lock(pAudioCb->readerMutex);
        pAudioCb->pSource = pSource;
        pAudioCb->pReader = pReader;
        pAudioCb->isStopping = false;
        pAudioCb->pReader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, NULL, NULL, NULL);
    }
    return true;
}

bool StartCapture(IMFActivate* pActivate, LowLatencyVideoCallback* pCallback, UINT32 targetW, UINT32 targetH, bool preferMJPG) {
    StopVideoFast(pCallback);

    IMFMediaSource* pSource = NULL;
    IMFAttributes* pAttributes = NULL;

    if (FAILED(pActivate->ActivateObject(IID_PPV_ARGS(&pSource)))) {
        pCallback->isSwitching = false;
        return false;
    }

    MFCreateAttributes(&pAttributes, 4);
    pAttributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, pCallback);
    pAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    pAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    pAttributes->SetUINT32(MF_LOW_LATENCY, TRUE);

    IMFSourceReader* pNewReader = NULL;
    HRESULT hr = MFCreateSourceReaderFromMediaSource(pSource, pAttributes, &pNewReader);
    SafeRelease(&pAttributes);

    if (FAILED(hr)) {
        pSource->Shutdown();
        pSource->Release();
        pCallback->isSwitching = false;
        return false;
    }

    IMFMediaType* pBestNativeType = NULL;
    GUID desiredFormat = preferMJPG ? MFVideoFormat_MJPG : MFVideoFormat_YUY2;
    UINT32 bestFps = 0;

    for (DWORD i = 0; ; i++) {
        IMFMediaType* pNativeType = NULL;
        if (FAILED(pNewReader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &pNativeType))) break;

        GUID subtype;
        UINT32 w = 0, h = 0, fpsNum = 0, fpsDen = 1;
        pNativeType->GetGUID(MF_MT_SUBTYPE, &subtype);
        MFGetAttributeSize(pNativeType, MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(pNativeType, MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
        UINT32 fps = (fpsDen > 0) ? (fpsNum / fpsDen) : 0;

        if (w == targetW && h == targetH && subtype == desiredFormat) {
            if (!pBestNativeType || fps > bestFps) {
                SafeRelease(&pBestNativeType);
                pBestNativeType = pNativeType;
                pBestNativeType->AddRef();
                bestFps = fps;
            }
        }
        SafeRelease(&pNativeType);
    }

    if (pBestNativeType) {
        pNewReader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pBestNativeType);
        SafeRelease(&pBestNativeType);
    }

    IMFMediaType* pOutType = NULL;
    MFCreateMediaType(&pOutType);
    pOutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    pOutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(pOutType, MF_MT_FRAME_SIZE, targetW, targetH);
    MFSetAttributeRatio(pOutType, MF_MT_FRAME_RATE, (bestFps > 0) ? bestFps : 60, 1);

    if (FAILED(pNewReader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pOutType))) {
        pOutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        pNewReader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pOutType);
    }
    SafeRelease(&pOutType);

    IMFMediaType* pActualType = NULL;
    if (SUCCEEDED(pNewReader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pActualType))) {
        MFGetAttributeSize(pActualType, MF_MT_FRAME_SIZE, &pCallback->width, &pCallback->height);
        GUID sub = MFVideoFormat_NV12;
        pActualType->GetGUID(MF_MT_SUBTYPE, &sub);
        pCallback->isNV12 = (sub == MFVideoFormat_NV12);
        SafeRelease(&pActualType);
    }

    {
        std::lock_guard<std::mutex> lock(pCallback->readerMutex);
        pCallback->pSource = pSource;
        pCallback->pReader = pNewReader;
        pCallback->isSwitching = false;
        pCallback->pReader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, NULL, NULL, NULL);
    }
    return true;
}

// ==========================================
// 5. Async BMP Screenshot Writer
// ==========================================
void SaveScreenshotAsync(std::vector<BYTE> frameCopy, UINT32 w, UINT32 h, bool isNV12) {
    std::thread([frame = std::move(frameCopy), w, h, isNV12]() {
        CreateDirectoryW(L"captures", NULL);
        std::string filename = "captures\\shot_" + GetTimestampString() + ".bmp";

        std::vector<BYTE> bgr(w * h * 3);
        if (isNV12 && frame.size() >= (size_t)w * h * 3 / 2) {
            const BYTE* yPlane = frame.data();
            const BYTE* uvPlane = frame.data() + (w * h);
            for (UINT32 y = 0; y < h; y++) {
                for (UINT32 x = 0; x < w; x++) {
                    int Y = yPlane[y * w + x];
                    int uvIdx = (y / 2) * w + (x & ~1);
                    int U = uvPlane[uvIdx] - 128;
                    int V = uvPlane[uvIdx + 1] - 128;

                    int C = Y - 16;
                    int R = (298 * C + 409 * V + 128) >> 8;
                    int G = (298 * C - 100 * U - 208 * V + 128) >> 8;
                    int B = (298 * C + 516 * U + 128) >> 8;

                    size_t dstIdx = ((h - 1 - y) * w + x) * 3;
                    bgr[dstIdx + 0] = (BYTE)std::clamp(B, 0, 255);
                    bgr[dstIdx + 1] = (BYTE)std::clamp(G, 0, 255);
                    bgr[dstIdx + 2] = (BYTE)std::clamp(R, 0, 255);
                }
            }
        } else if (!isNV12 && frame.size() >= (size_t)w * h * 4) {
            for (UINT32 y = 0; y < h; y++) {
                for (UINT32 x = 0; x < w; x++) {
                    size_t srcIdx = (y * w + x) * 4;
                    size_t dstIdx = ((h - 1 - y) * w + x) * 3;
                    bgr[dstIdx + 0] = frame[srcIdx + 0];
                    bgr[dstIdx + 1] = frame[srcIdx + 1];
                    bgr[dstIdx + 2] = frame[srcIdx + 2];
                }
            }
        } else {
            return;
        }

        BITMAPFILEHEADER bfh = {};
        BITMAPINFOHEADER bih = {};
        bfh.bfType = 0x4D42;
        bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        bfh.bfSize = bfh.bfOffBits + (DWORD)bgr.size();

        bih.biSize = sizeof(BITMAPINFOHEADER);
        bih.biWidth = (LONG)w;
        bih.biHeight = (LONG)h;
        bih.biPlanes = 1;
        bih.biBitCount = 24;
        bih.biCompression = BI_RGB;

        std::ofstream out(filename, std::ios::binary);
        if (out.is_open()) {
            out.write((char*)&bfh, sizeof(bfh));
            out.write((char*)&bih, sizeof(bih));
            out.write((char*)bgr.data(), bgr.size());
        }
    }).detach();
}

int main(int argc, char* argv[]) {
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) return -1;

    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");

    auto videoDevices = EnumerateDevices(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    auto audioDevices = EnumerateDevices(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID);

    if (videoDevices.empty()) {
        MessageBoxW(NULL, L"No video capture devices found!", L"Error", MB_ICONERROR);
        return -1;
    }

    // Load saved settings
    AppConfig cfg = LoadConfig();
    int devIdx = (int)videoDevices.size() - 1;
    if (!cfg.lastDeviceName.empty()) {
        for (int i = 0; i < (int)videoDevices.size(); i++) {
            if (videoDevices[i].name == cfg.lastDeviceName) {
                devIdx = i;
                break;
            }
        }
    }

    UINT32 targetW = cfg.width;
    UINT32 targetH = cfg.height;
    bool preferMJPG = cfg.preferMJPG;

    // Open SDL audio device with minimal latency (512 samples ~ 10 ms)
    SDL_AudioSpec want = {}, have = {};
    want.freq = 48000;
    want.format = AUDIO_S16LSB;
    want.channels = 2;
    want.samples = 512;
    SDL_AudioDeviceID audioDev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (audioDev != 0) SDL_PauseAudioDevice(audioDev, 0);

    HardwareRecorder recorder;
    LowLatencyVideoCallback* videoCb = new LowLatencyVideoCallback();
    LowLatencyAudioCallback* audioCb = new LowLatencyAudioCallback();
    videoCb->recorder = &recorder;
    audioCb->recorder = &recorder;
    audioCb->audioDev = audioDev;
    audioCb->muted = cfg.muteAudio;

    SDL_Window* window = SDL_CreateWindow("Starting...",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);

    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    SDL_Texture* texture = NULL;
    UINT32 texW = 0, texH = 0;
    bool texNV12 = true;

    std::atomic<bool> switchInProgress{ false };
    std::atomic<bool> switchCompleted{ false };
    std::string statusBanner = "";
    Uint32 bannerExpireTime = 0;

    auto ShowBanner = [&](const std::string& msg, Uint32 durationMs = 2000) {
        statusBanner = " [" + msg + "]";
        bannerExpireTime = SDL_GetTicks() + durationMs;
    };

    auto TriggerAsyncSwitch = [&]() {
        if (switchInProgress.exchange(true)) return;
        if (recorder.IsRecording()) recorder.Stop();

        SDL_SetWindowTitle(window, ("Switching to " + videoDevices[devIdx].name + "...").c_str());

        IMFActivate* act = videoDevices[devIdx].activate;
        std::string devName = videoDevices[devIdx].name;
        UINT32 w = targetW, h = targetH;
        bool mjpg = preferMJPG;

        cfg.lastDeviceName = devName;
        cfg.width = w;
        cfg.height = h;
        cfg.preferMJPG = mjpg;
        SaveConfig(cfg);

        std::thread([act, devName, &audioDevices, videoCb, audioCb, w, h, mjpg, &switchInProgress, &switchCompleted]() {
            CoInitializeEx(NULL, COINIT_MULTITHREADED);
            StartCapture(act, videoCb, w, h, mjpg);
            StartMatchingAudio(devName, audioDevices, audioCb);
            switchCompleted = true;
            switchInProgress = false;
            CoUninitialize();
        }).detach();
    };

    TriggerAsyncSwitch();

    int currentFps = 0;
    Uint32 lastFpsTime = SDL_GetTicks();

    auto UpdateTitle = [&]() {
        if (switchInProgress) return;
        Uint32 now = SDL_GetTicks();
        if (now > bannerExpireTime) statusBanner = "";

        std::string recTag = recorder.IsRecording() ? "[REC] " : "";
        std::string muteTag = audioCb->muted ? "MUTE" : "SND";
        std::string title = recTag + videoDevices[devIdx].name + " [" +
            std::to_string(videoCb->width) + "x" + std::to_string(videoCb->height) +
            (preferMJPG ? " MJPEG" : " YUY2") + " | " + std::to_string(currentFps) + " FPS | " + muteTag + "]" +
            statusBanner + " (Tab:Dev, 1/2/3:Res, F:Fmt, M:Mute, S:Shot, R:Rec, F11:Full)";
        SDL_SetWindowTitle(window, title.c_str());
    };

    bool running = true;
    bool fullscreen = false;
    SDL_Event e;

    while (running) {
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                bool needRestart = false;
                switch (e.key.keysym.sym) {
                case SDLK_ESCAPE: running = false; break;
                case SDLK_F11:
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    break;
                case SDLK_TAB:
                    if (videoDevices.size() > 1 && !switchInProgress) {
                        devIdx = (devIdx + 1) % videoDevices.size();
                        needRestart = true;
                    }
                    break;
                case SDLK_1: if (!switchInProgress) { targetW = 1920; targetH = 1080; needRestart = true; } break;
                case SDLK_2: if (!switchInProgress) { targetW = 1280; targetH = 720;  needRestart = true; } break;
                case SDLK_3: if (!switchInProgress) { targetW = 800;  targetH = 600;  needRestart = true; } break;
                case SDLK_f: if (!switchInProgress) { preferMJPG = !preferMJPG; needRestart = true; } break;
                case SDLK_m:
                    audioCb->muted = !audioCb->muted;
                    cfg.muteAudio = audioCb->muted;
                    SaveConfig(cfg);
                    if (audioCb->muted && audioDev != 0) SDL_ClearQueuedAudio(audioDev);
                    ShowBanner(audioCb->muted ? "Sound Muted" : "Sound On", 1500);
                    UpdateTitle();
                    break;
                case SDLK_s:
                    if (!switchInProgress) {
                        std::vector<BYTE> snap;
                        {
                            std::lock_guard<std::mutex> lock(videoCb->frameMutex);
                            snap = videoCb->latestFrame;
                        }
                        if (!snap.empty()) {
                            SaveScreenshotAsync(std::move(snap), videoCb->width, videoCb->height, videoCb->isNV12);
                            ShowBanner("Screenshot Saved!", 2000);
                            UpdateTitle();
                        }
                    }
                    break;
                case SDLK_r:
                    if (!switchInProgress) {
                        if (!recorder.IsRecording()) {
                            UINT32 recFps = (currentFps >= 45) ? 60 : ((currentFps >= 20) ? 30 : 60);
                            if (recorder.Start(videoCb->width, videoCb->height, recFps, videoCb->isNV12, audioCb->pReader != NULL)) {
                                ShowBanner("Recording Started", 2000);
                            } else {
                                ShowBanner("Rec Error!", 2000);
                            }
                        } else {
                            recorder.Stop();
                            ShowBanner("Saved: " + recorder.GetFilename(), 3000);
                        }
                        UpdateTitle();
                    }
                    break;
                }

                if (needRestart) {
                    TriggerAsyncSwitch();
                }
            }
        }

        if (switchCompleted.exchange(false)) {
            if (texture) SDL_DestroyTexture(texture);
            texW = videoCb->width;
            texH = videoCb->height;
            texNV12 = videoCb->isNV12;
            SDL_RenderSetLogicalSize(renderer, texW, texH);
            texture = SDL_CreateTexture(renderer,
                texNV12 ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_ARGB8888,
                SDL_TEXTUREACCESS_STREAMING, texW, texH);
            UpdateTitle();
        }

        if (texture && !switchInProgress && videoCb->hasNewFrame.exchange(false)) {
            void* pixels = nullptr;
            int pitch = 0;
            if (SDL_LockTexture(texture, NULL, &pixels, &pitch) == 0) {
                std::lock_guard<std::mutex> lock(videoCb->frameMutex);
                if (texNV12) {
                    size_t expectedBytes = (size_t)texW * texH * 3 / 2;
                    if (videoCb->latestFrame.size() >= expectedBytes) {
                        BYTE* dst = (BYTE*)pixels;
                        BYTE* src = videoCb->latestFrame.data();
                        for (UINT32 y = 0; y < texH * 3 / 2; y++) {
                            memcpy(dst + y * pitch, src + y * texW, texW);
                        }
                    }
                } else {
                    size_t expectedBytes = (size_t)texW * texH * 4;
                    if (videoCb->latestFrame.size() >= expectedBytes) {
                        BYTE* dst = (BYTE*)pixels;
                        BYTE* src = videoCb->latestFrame.data();
                        int rowBytes = texW * 4;
                        for (UINT32 y = 0; y < texH; y++) {
                            memcpy(dst + y * pitch, src + y * rowBytes, rowBytes);
                        }
                    }
                }
                SDL_UnlockTexture(texture);
            }
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, texture, NULL, NULL);
            SDL_RenderPresent(renderer);
        } else {
            SDL_Delay(1);
        }

        Uint32 now = SDL_GetTicks();
        if (now - lastFpsTime >= 1000) {
            currentFps = videoCb->frameCounter.exchange(0);
            lastFpsTime = now;
            UpdateTitle();
        }
    }

    while (switchInProgress) SDL_Delay(5);
    if (recorder.IsRecording()) recorder.Stop();

    StopVideoFast(videoCb);
    StopAudioFast(audioCb);
    videoCb->Release();
    audioCb->Release();

    for (auto& dev : videoDevices) SafeRelease(&dev.activate);
    for (auto& dev : audioDevices) SafeRelease(&dev.activate);

    if (audioDev != 0) SDL_CloseAudioDevice(audioDev);
    if (texture) SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    MFShutdown();
    CoUninitialize();
    return 0;
}
