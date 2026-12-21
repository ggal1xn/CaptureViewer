#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <SDL.h>
#include <vector>
#include <string>
#include <mutex>
#include <atomic>
#include <thread>
#include <fstream>
#include <sstream>
#include <chrono>
#include <iomanip>
#include <filesystem>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

namespace fs = std::filesystem;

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

struct AppConfig {
    std::string deviceName = "";
    UINT32 width = 1280;
    UINT32 height = 720;
    bool preferMJPG = true;
    bool muted = false;
    float volume = 1.0f;
};

std::string WStringToUTF8(const std::wstring& wstr) {
    if (wstr.empty()) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, NULL, 0, NULL, NULL);
    std::string res(size - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, &res[0], size, NULL, NULL);
    return res;
}

std::string GetTimestampString() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_val;
    localtime_s(&tm_val, &t);
    std::ostringstream oss;
    oss << std::put_time(&tm_val, "%Y-%m-%d_%H-%M-%S");
    return oss.str();
}

void SaveConfig(const AppConfig& cfg) {
    std::ofstream out("config.ini");
    if (out.is_open()) {
        out << "device=" << cfg.deviceName << "\n";
        out << "width=" << cfg.width << "\n";
        out << "height=" << cfg.height << "\n";
        out << "mjpg=" << (cfg.preferMJPG ? 1 : 0) << "\n";
        out << "muted=" << (cfg.muted ? 1 : 0) << "\n";
        out << "volume=" << cfg.volume << "\n";
    }
}

AppConfig LoadConfig() {
    AppConfig cfg;
    std::ifstream in("config.ini");
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string key = line.substr(0, pos);
        std::string val = line.substr(pos + 1);
        if (key == "device") cfg.deviceName = val;
        else if (key == "width") cfg.width = std::stoul(val);
        else if (key == "height") cfg.height = std::stoul(val);
        else if (key == "mjpg") cfg.preferMJPG = (val == "1");
        else if (key == "muted") cfg.muted = (val == "1");
        else if (key == "volume") cfg.volume = std::stof(val);
    }
    return cfg;
}

// ==========================================
// Minimal 5x7 Bitmap Font for Lightweight HUD
// ==========================================
struct Glyph { char c; uint8_t rows[7]; };
static const Glyph kFont[] = {
    {' ', {0,0,0,0,0,0,0}},
    {'0', {14,17,19,21,25,17,14}}, {'1', {4,12,4,4,4,4,14}},
    {'2', {14,17,1,2,4,8,31}},     {'3', {31,2,4,2,1,17,14}},
    {'4', {2,6,10,18,31,2,2}},     {'5', {31,16,30,1,1,17,14}},
    {'6', {6,8,16,30,17,17,14}},   {'7', {31,1,2,4,8,8,8}},
    {'8', {14,17,17,14,17,17,14}}, {'9', {14,17,17,15,1,2,12}},
    {'A', {14,17,17,31,17,17,17}}, {'B', {30,17,17,30,17,17,30}},
    {'C', {14,17,16,16,16,17,14}}, {'D', {28,18,17,17,17,18,28}},
    {'E', {31,16,16,30,16,16,31}}, {'F', {31,16,16,30,16,16,16}},
    {'G', {14,17,16,23,17,17,15}}, {'H', {17,17,17,31,17,17,17}},
    {'I', {14,4,4,4,4,4,14}},      {'J', {7,2,2,2,2,18,12}},
    {'K', {17,18,20,24,20,18,17}}, {'L', {16,16,16,16,16,16,31}},
    {'M', {17,27,21,21,17,17,17}}, {'N', {17,17,25,21,19,17,17}},
    {'O', {14,17,17,17,17,17,14}}, {'P', {30,17,17,30,16,16,16}},
    {'Q', {14,17,17,17,21,18,13}}, {'R', {30,17,17,30,20,18,17}},
    {'S', {15,16,16,14,1,1,30}},   {'T', {31,4,4,4,4,4,4}},
    {'U', {17,17,17,17,17,17,14}}, {'V', {17,17,17,17,17,10,4}},
    {'W', {17,17,17,21,21,27,17}}, {'X', {17,17,10,4,10,17,17}},
    {'Y', {17,17,10,4,4,4,4}},     {'Z', {31,1,2,4,8,16,31}},
    {':', {0,4,4,0,4,4,0}},        {'.', {0,0,0,0,0,12,12}},
    {'-', {0,0,0,14,0,0,0}},       {'/', {1,2,2,4,8,8,16}},
    {'|', {4,4,4,4,4,4,4}},        {'%', {25,25,2,4,8,19,19}},
    {'[', {14,8,8,8,8,8,14}},      {']', {14,2,2,2,2,2,14}},
    {'(', {2,4,8,8,8,4,2}},        {')', {8,4,2,2,2,4,8}},
    {'+', {0,4,4,31,4,4,0}},       {'!', {4,4,4,4,4,0,4}}
};

void DrawTextHUD(SDL_Renderer* r, int x, int y, int scale, const std::string& text) {
    int curX = x;
    for (char rawC : text) {
        char c = (char)toupper((unsigned char)rawC);
        const uint8_t* rows = nullptr;
        for (const auto& g : kFont) {
            if (g.c == c) { rows = g.rows; break; }
        }
        if (rows) {
            for (int row = 0; row < 7; row++) {
                for (int col = 0; col < 5; col++) {
                    if (rows[row] & (1 << (4 - col))) {
                        SDL_Rect px = { curX + col * scale, y + row * scale, scale, scale };
                        SDL_RenderFillRect(r, &px);
                    }
                }
            }
        }
        curX += 6 * scale;
    }
}

// ==========================================
// MP4 Hardware/Software Recorder (Video + Capture Audio)
// ==========================================
class MP4Recorder {
public:
    IMFSinkWriter* pWriter = NULL;
    DWORD videoStreamIndex = 0;
    DWORD audioStreamIndex = 0;
    bool hasAudioStream = false;
    std::atomic<bool> isRecording{ false };
    std::mutex writeMutex;
    LONGLONG startTime = -1;
    LONGLONG audioSamplesWritten = 0;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 audioSampleRate = 48000;
    UINT32 audioChannels = 2;

    bool Start(const std::wstring& filename, UINT32 w, UINT32 h, UINT32 fps, UINT32 sampleRate, UINT32 channels) {
        std::lock_guard<std::mutex> lock(writeMutex);
        if (isRecording) return false;

        width = w;
        height = h;
        audioSampleRate = sampleRate;
        audioChannels = channels;
        startTime = -1;
        audioSamplesWritten = 0;
        hasAudioStream = false;

        IMFAttributes* pAttr = NULL;
        MFCreateAttributes(&pAttr, 2);
        pAttr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        pAttr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

        HRESULT hr = MFCreateSinkWriterFromURL(filename.c_str(), NULL, pAttr, &pWriter);
        SafeRelease(&pAttr);
        if (FAILED(hr)) return false;

        // 1. Video Output (H.264)
        IMFMediaType* pVideoOut = NULL;
        MFCreateMediaType(&pVideoOut);
        pVideoOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        pVideoOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        pVideoOut->SetUINT32(MF_MT_AVG_BITRATE, (w >= 1920) ? 14000000 : 8000000);
        pVideoOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(pVideoOut, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(pVideoOut, MF_MT_FRAME_RATE, fps > 0 ? fps : 60, 1);
        MFSetAttributeRatio(pVideoOut, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

        if (FAILED(pWriter->AddStream(pVideoOut, &videoStreamIndex))) {
            SafeRelease(&pVideoOut);
            SafeRelease(&pWriter);
            return false;
        }
        SafeRelease(&pVideoOut);

        // Video Input (NV12)
        IMFMediaType* pVideoIn = NULL;
        MFCreateMediaType(&pVideoIn);
        pVideoIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        pVideoIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        pVideoIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(pVideoIn, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(pVideoIn, MF_MT_FRAME_RATE, fps > 0 ? fps : 60, 1);
        MFSetAttributeRatio(pVideoIn, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

        if (FAILED(pWriter->SetInputMediaType(videoStreamIndex, pVideoIn, NULL))) {
            SafeRelease(&pVideoIn);
            SafeRelease(&pWriter);
            return false;
        }
        SafeRelease(&pVideoIn);

        // 2. Audio Output (AAC) & Input (PCM 16-bit)
        IMFMediaType* pAudioOut = NULL;
        MFCreateMediaType(&pAudioOut);
        pAudioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        pAudioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        pAudioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        pAudioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, audioSampleRate);
        pAudioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, audioChannels);
        pAudioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000); // 192 kbps AAC

        if (SUCCEEDED(pWriter->AddStream(pAudioOut, &audioStreamIndex))) {
            IMFMediaType* pAudioIn = NULL;
            MFCreateMediaType(&pAudioIn);
            pAudioIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            pAudioIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            pAudioIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            pAudioIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, audioSampleRate);
            pAudioIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, audioChannels);
            pAudioIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, audioChannels * 2);
            pAudioIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, audioSampleRate * audioChannels * 2);

            if (SUCCEEDED(pWriter->SetInputMediaType(audioStreamIndex, pAudioIn, NULL))) {
                hasAudioStream = true;
            }
            SafeRelease(&pAudioIn);
        }
        SafeRelease(&pAudioOut);

        if (FAILED(pWriter->BeginWriting())) {
            SafeRelease(&pWriter);
            return false;
        }

        isRecording = true;
        return true;
    }

    void WriteVideoFrame(const BYTE* nv12Data, DWORD dataSize, LONGLONG timestamp, LONGLONG duration) {
        if (!isRecording) return;
        std::lock_guard<std::mutex> lock(writeMutex);
        if (!pWriter) return;

        if (startTime < 0) startTime = timestamp;
        LONGLONG relTime = timestamp - startTime;
        if (relTime < 0) relTime = 0;

        IMFSample* pSample = NULL;
        IMFMediaBuffer* pBuffer = NULL;
        if (SUCCEEDED(MFCreateMemoryBuffer(dataSize, &pBuffer))) {
            BYTE* pDst = NULL;
            if (SUCCEEDED(pBuffer->Lock(&pDst, NULL, NULL))) {
                memcpy(pDst, nv12Data, dataSize);
                pBuffer->Unlock();
            }
            pBuffer->SetCurrentLength(dataSize);
            if (SUCCEEDED(MFCreateSample(&pSample))) {
                pSample->AddBuffer(pBuffer);
                pSample->SetSampleTime(relTime);
                pSample->SetSampleDuration(duration > 0 ? duration : 166666);
                pWriter->WriteSample(videoStreamIndex, pSample);
                SafeRelease(&pSample);
            }
            SafeRelease(&pBuffer);
        }
    }

    void WriteAudioSamples(const int16_t* pcmData, UINT32 numFrames) {
        if (!isRecording || !hasAudioStream || numFrames == 0) return;
        std::lock_guard<std::mutex> lock(writeMutex);
        if (!pWriter || startTime < 0) return; // Wait for first video frame so A/V start in sync

        DWORD byteLen = numFrames * audioChannels * sizeof(int16_t);
        LONGLONG relTime = (audioSamplesWritten * 10000000LL) / audioSampleRate;
        LONGLONG duration = ((LONGLONG)numFrames * 10000000LL) / audioSampleRate;
        audioSamplesWritten += numFrames;

        IMFSample* pSample = NULL;
        IMFMediaBuffer* pBuffer = NULL;
        if (SUCCEEDED(MFCreateMemoryBuffer(byteLen, &pBuffer))) {
            BYTE* pDst = NULL;
            if (SUCCEEDED(pBuffer->Lock(&pDst, NULL, NULL))) {
                memcpy(pDst, pcmData, byteLen);
                pBuffer->Unlock();
            }
            pBuffer->SetCurrentLength(byteLen);
            if (SUCCEEDED(MFCreateSample(&pSample))) {
                pSample->AddBuffer(pBuffer);
                pSample->SetSampleTime(relTime);
                pSample->SetSampleDuration(duration);
                pWriter->WriteSample(audioStreamIndex, pSample);
                SafeRelease(&pSample);
            }
            SafeRelease(&pBuffer);
        }
    }

    void Stop() {
        std::lock_guard<std::mutex> lock(writeMutex);
        if (!isRecording) return;
        isRecording = false;
        if (pWriter) {
            pWriter->Finalize();
            SafeRelease(&pWriter);
        }
    }
};

// ==========================================
// Clean WASAPI Audio Passthrough + Recorder Feed (Zero Hiss)
// ==========================================
class CaptureAudioEngine {
public:
    std::atomic<bool> running{ false };
    std::atomic<bool> muted{ false };
    std::atomic<float> volume{ 1.0f };
    std::thread worker;
    MP4Recorder* recorder = nullptr;
    std::string activeAudioName = "None";
    UINT32 currentSampleRate = 48000;
    UINT32 currentChannels = 2;

    void Start(const std::string& videoDevName, MP4Recorder* rec) {
        Stop();
        recorder = rec;
        running = true;
        worker = std::thread([this, videoDevName]() {
            CoInitializeEx(NULL, COINIT_MULTITHREADED);
            IMMDeviceEnumerator* pEnum = NULL;
            IMMDeviceCollection* pCol = NULL;
            IMMDevice* pTargetDev = NULL;

            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnum))) {
                if (SUCCEEDED(pEnum->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &pCol))) {
                    UINT count = 0;
                    pCol->GetCount(&count);
                    int bestScore = -1;

                    for (UINT i = 0; i < count; i++) {
                        IMMDevice* pDev = NULL;
                        if (SUCCEEDED(pCol->Item(i, &pDev))) {
                            IPropertyStore* pProps = NULL;
                            if (SUCCEEDED(pDev->OpenPropertyStore(STGM_READ, &pProps))) {
                                PROPVARIANT varName;
                                PropVariantInit(&varName);
                                if (SUCCEEDED(pProps->GetValue(PKEY_Device_FriendlyName, &varName)) && varName.vt == VT_LPWSTR) {
                                    std::string name = WStringToUTF8(varName.pwszVal);
                                    std::string lower = name;
                                    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

                                    int score = 0;
                                    if (lower.find("digital audio") != std::string::npos) score += 10;
                                    if (lower.find("hdmi") != std::string::npos) score += 10;
                                    if (lower.find("usb") != std::string::npos) score += 8;
                                    if (lower.find("capture") != std::string::npos) score += 10;
                                    if (!videoDevName.empty() && lower.find(videoDevName.substr(0, std::min<size_t>(6, videoDevName.size()))) != std::string::npos) score += 5;

                                    if (score > bestScore) {
                                        bestScore = score;
                                        SafeRelease(&pTargetDev);
                                        pTargetDev = pDev;
                                        pTargetDev->AddRef();
                                        activeAudioName = name;
                                    }
                                }
                                PropVariantClear(&varName);
                                SafeRelease(&pProps);
                            }
                            SafeRelease(&pDev);
                        }
                    }
                    SafeRelease(&pCol);
                }
                SafeRelease(&pEnum);
            }

            if (!pTargetDev) {
                activeAudioName = "No Capture Audio";
                CoUninitialize();
                return;
            }

            IAudioClient* pAudioClient = NULL;
            IAudioCaptureClient* pCaptureClient = NULL;
            WAVEFORMATEX* pwfx = NULL;

            if (SUCCEEDED(pTargetDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&pAudioClient))) {
                if (SUCCEEDED(pAudioClient->GetMixFormat(&pwfx))) {
                    // Use device's exact native sample rate & channels (prevents resampling hiss/artifacts!)
                    currentSampleRate = pwfx->nSamplesPerSec;
                    currentChannels = pwfx->nChannels;

                    // 20ms low-latency shared buffer
                    if (SUCCEEDED(pAudioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, pwfx, NULL))) {
                        if (SUCCEEDED(pAudioClient->GetService(__uuidof(IAudioCaptureClient), (void**)&pCaptureClient))) {
                            SDL_AudioSpec want{}, have{};
                            want.freq = currentSampleRate;
                            want.format = AUDIO_S16SYS;
                            want.channels = (Uint8)currentChannels;
                            want.samples = 512;

                            SDL_AudioDeviceID outDev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
                            if (outDev > 0) {
                                SDL_PauseAudioDevice(outDev, 0);
                                pAudioClient->Start();

                                bool isFloat = false;
                                if (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
                                else if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
                                    WAVEFORMATEXTENSIBLE* pwfex = (WAVEFORMATEXTENSIBLE*)pwfx;
                                    if (IsEqualGUID(pwfex->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) isFloat = true;
                                }

                                // High-precision DC-blocker & Noise Gate state (eliminates static hiss/hum)
                                std::vector<float> dcPrevIn(currentChannels, 0.0f);
                                std::vector<float> dcPrevOut(currentChannels, 0.0f);
                                float gateEnvelope = 0.0f;
                                const float noiseFloor = 0.0025f; // ~ -52 dB threshold to silence analog hiss

                                std::vector<int16_t> cleanBuffer;

                                while (running) {
                                    UINT32 packetLength = 0;
                                    pCaptureClient->GetNextPacketSize(&packetLength);

                                    if (packetLength == 0) {
                                        SDL_Delay(2);
                                        continue;
                                    }

                                    while (packetLength > 0 && running) {
                                        BYTE* pData = NULL;
                                        UINT32 numFrames = 0;
                                        DWORD flags = 0;

                                        if (SUCCEEDED(pCaptureClient->GetBuffer(&pData, &numFrames, &flags, NULL, NULL))) {
                                            size_t totalSamples = (size_t)numFrames * currentChannels;
                                            cleanBuffer.resize(totalSamples);

                                            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                                                std::fill(cleanBuffer.begin(), cleanBuffer.end(), 0);
                                            } else {
                                                // Measure peak for smooth noise gate
                                                float peak = 0.0f;
                                                for (size_t s = 0; s < totalSamples; s++) {
                                                    float sample = isFloat ? ((float*)pData)[s] : (((int16_t*)pData)[s] / 32768.0f);
                                                    float absVal = std::fabs(sample);
                                                    if (absVal > peak) peak = absVal;
                                                }

                                                // Smooth envelope follower (fast attack, smooth release)
                                                float targetGain = (peak > noiseFloor) ? 1.0f : 0.0f;
                                                float coeff = (targetGain > gateEnvelope) ? 0.25f : 0.02f;
                                                gateEnvelope += coeff * (targetGain - gateEnvelope);

                                                float vol = volume.load();
                                                for (UINT32 f = 0; f < numFrames; f++) {
                                                    for (UINT32 ch = 0; ch < currentChannels; ch++) {
                                                        size_t idx = f * currentChannels + ch;
                                                        float inSample = isFloat ? ((float*)pData)[idx] : (((int16_t*)pData)[idx] / 32768.0f);

                                                        // 1. DC offset removal filter (removes hum/click)
                                                        float outSample = inSample - dcPrevIn[ch] + 0.995f * dcPrevOut[ch];
                                                        dcPrevIn[ch] = inSample;
                                                        dcPrevOut[ch] = outSample;

                                                        // 2. Apply noise gate + volume
                                                        outSample *= gateEnvelope * vol;

                                                        // 3. Soft limiter to prevent clipping distortion
                                                        if (outSample > 1.0f) outSample = 1.0f;
                                                        else if (outSample < -1.0f) outSample = -1.0f;

                                                        cleanBuffer[idx] = (int16_t)(outSample * 32767.0f);
                                                    }
                                                }
                                            }

                                            // Feed clean capture audio directly into MP4 recording
                                            if (recorder && recorder->isRecording) {
                                                recorder->WriteAudioSamples(cleanBuffer.data(), numFrames);
                                            }

                                            // Feed clean audio to speakers/headphones (if not muted)
                                            if (!muted) {
                                                Uint32 bytesPerSec = currentSampleRate * currentChannels * sizeof(int16_t);
                                                if (SDL_GetQueuedAudioSize(outDev) > bytesPerSec / 25) { // > 40ms drift
                                                    SDL_ClearQueuedAudio(outDev);
                                                }
                                                SDL_QueueAudio(outDev, cleanBuffer.data(), (Uint32)(totalSamples * sizeof(int16_t)));
                                            } else {
                                                SDL_ClearQueuedAudio(outDev);
                                            }

                                            pCaptureClient->ReleaseBuffer(numFrames);
                                        }
                                        pCaptureClient->GetNextPacketSize(&packetLength);
                                    }
                                }

                                pAudioClient->Stop();
                                SDL_CloseAudioDevice(outDev);
                            }
                            SafeRelease(&pCaptureClient);
                        }
                    }
                    CoTaskMemFree(pwfx);
                }
                SafeRelease(&pAudioClient);
            }
            SafeRelease(&pTargetDev);
            CoUninitialize();
        });
    }

    void Stop() {
        running = false;
        if (worker.joinable()) worker.join();
    }
};

// ==========================================
// Background Lock-Free BMP Screenshot Saver
// ==========================================
void SaveNV12ScreenshotAsync(std::vector<BYTE> nv12Data, UINT32 w, UINT32 h) {
    std::thread([nv12 = std::move(nv12Data), w, h]() {
        fs::create_directories("captures");
        std::string filename = "captures/shot_" + GetTimestampString() + ".bmp";

        SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 24, SDL_PIXELFORMAT_RGB24);
        if (!surf) return;

        const BYTE* yPlane = nv12.data();
        const BYTE* uvPlane = nv12.data() + (size_t)w * h;
        BYTE* dstPixels = (BYTE*)surf->pixels;

        for (UINT32 y = 0; y < h; y++) {
            BYTE* row = dstPixels + y * surf->pitch;
            for (UINT32 x = 0; x < w; x++) {
                int Y = yPlane[y * w + x];
                size_t uvIdx = (y / 2) * w + (x & ~1);
                int U = uvPlane[uvIdx] - 128;
                int V = uvPlane[uvIdx + 1] - 128;

                int C = Y - 16;
                int R = (298 * C + 409 * V + 128) >> 8;
                int G = (298 * C - 100 * U - 208 * V + 128) >> 8;
                int B = (298 * C + 516 * U + 128) >> 8;

                row[x * 3 + 0] = (BYTE)std::clamp(R, 0, 255);
                row[x * 3 + 1] = (BYTE)std::clamp(G, 0, 255);
                row[x * 3 + 2] = (BYTE)std::clamp(B, 0, 255);
            }
        }

        SDL_SaveBMP(surf, filename.c_str());
        SDL_FreeSurface(surf);
    }).detach();
}

// ==========================================
// Asynchronous Video Capture Callback
// ==========================================
class LowLatencyCallback : public IMFSourceReaderCallback {
    long m_refCount = 1;
public:
    IMFSourceReader* pReader = NULL;
    std::mutex frameMutex;
    std::vector<BYTE> latestFrame;
    std::atomic<bool> hasNewFrame{ false };
    std::atomic<int> frameCounter{ 0 };
    UINT32 width = 1280;
    UINT32 height = 720;
    MP4Recorder* recorder = nullptr;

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

    STDMETHODIMP OnReadSample(HRESULT hrStatus, DWORD dwStreamIndex, DWORD dwStreamFlags, LONGLONG llTimestamp, IMFSample* pSample) override {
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

                    if (recorder && recorder->isRecording) {
                        LONGLONG dur = 166666;
                        pSample->GetSampleDuration(&dur);
                        recorder->WriteVideoFrame(pData, curLen, llTimestamp, dur);
                    }
                    pBuffer->Unlock();
                }
                SafeRelease(&pBuffer);
            }
        }
        if (pReader) {
            pReader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, NULL, NULL, NULL);
        }
        return S_OK;
    }

    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
};

std::vector<CaptureDevice> EnumerateVideoDevices() {
    std::vector<CaptureDevice> devices;
    IMFAttributes* pAttributes = NULL;
    IMFActivate** ppDevices = NULL;
    UINT32 count = 0;

    if (SUCCEEDED(MFCreateAttributes(&pAttributes, 1))) {
        pAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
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

bool StartCapture(IMFActivate* pActivate, LowLatencyCallback* pCallback, UINT32 targetW, UINT32 targetH, bool preferMJPG) {
    if (pCallback->pReader) {
        SafeRelease(&pCallback->pReader);
    }

    IMFMediaSource* pSource = NULL;
    IMFAttributes* pAttributes = NULL;

    if (FAILED(pActivate->ActivateObject(IID_PPV_ARGS(&pSource)))) return false;

    MFCreateAttributes(&pAttributes, 4);
    pAttributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, pCallback);
    pAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    pAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    pAttributes->SetUINT32(MF_LOW_LATENCY, TRUE);

    HRESULT hr = MFCreateSourceReaderFromMediaSource(pSource, pAttributes, &pCallback->pReader);
    SafeRelease(&pAttributes);
    SafeRelease(&pSource);

    if (FAILED(hr)) return false;

    IMFMediaType* pBestNativeType = NULL;
    GUID desiredFormat = preferMJPG ? MFVideoFormat_MJPG : MFVideoFormat_YUY2;
    UINT32 bestFps = 0;

    for (DWORD i = 0; ; i++) {
        IMFMediaType* pNativeType = NULL;
        if (FAILED(pCallback->pReader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &pNativeType))) break;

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
        pCallback->pReader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pBestNativeType);
        SafeRelease(&pBestNativeType);
    }

    IMFMediaType* pOutType = NULL;
    MFCreateMediaType(&pOutType);
    pOutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    pOutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(pOutType, MF_MT_FRAME_SIZE, targetW, targetH);
    MFSetAttributeRatio(pOutType, MF_MT_FRAME_RATE, 60, 1);
    pCallback->pReader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pOutType);
    SafeRelease(&pOutType);

    IMFMediaType* pActualType = NULL;
    if (SUCCEEDED(pCallback->pReader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pActualType))) {
        MFGetAttributeSize(pActualType, MF_MT_FRAME_SIZE, &pCallback->width, &pCallback->height);
        SafeRelease(&pActualType);
    }

    pCallback->pReader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, NULL, NULL, NULL);
    return true;
}

int main(int argc, char* argv[]) {
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) return -1;

    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");

    auto devices = EnumerateVideoDevices();
    if (devices.empty()) {
        MessageBoxW(NULL, L"No video capture devices found!", L"Error", MB_ICONERROR);
        return -1;
    }

    AppConfig cfg = LoadConfig();
    int devIdx = (int)devices.size() - 1;
    if (!cfg.deviceName.empty()) {
        for (int i = 0; i < (int)devices.size(); i++) {
            if (devices[i].name == cfg.deviceName) {
                devIdx = i;
                break;
            }
        }
    }

    MP4Recorder recorder;
    CaptureAudioEngine audioEngine;
    audioEngine.muted = cfg.muted;
    audioEngine.volume = cfg.volume;

    LowLatencyCallback* callback = new LowLatencyCallback();
    callback->recorder = &recorder;

    StartCapture(devices[devIdx].activate, callback, cfg.width, cfg.height, cfg.preferMJPG);
    audioEngine.Start(devices[devIdx].name, &recorder);

    SDL_Window* window = SDL_CreateWindow("CaptureViewer",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);

    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_RenderSetLogicalSize(renderer, callback->width, callback->height);

    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_NV12,
        SDL_TEXTUREACCESS_STREAMING, callback->width, callback->height);

    int currentFps = 0;
    Uint32 lastFpsTime = SDL_GetTicks();
    Uint32 lastActivityTime = SDL_GetTicks();
    Uint32 toastExpireTime = 0;
    std::string toastMessage = "";
    bool showHud = true;

    auto ShowToast = [&](const std::string& msg) {
        toastMessage = msg;
        toastExpireTime = SDL_GetTicks() + 2500;
        lastActivityTime = SDL_GetTicks();
    };

    auto UpdateTitle = [&]() {
        std::string title = devices[devIdx].name + " [" + std::to_string(callback->width) + "x" + std::to_string(callback->height) +
            (cfg.preferMJPG ? " MJPEG" : " YUY2") + " | " + std::to_string(currentFps) + " FPS]" +
            (recorder.isRecording ? " [REC]" : "") + " (H: Toggle HUD)";
        SDL_SetWindowTitle(window, title.c_str());
    };
    UpdateTitle();

    bool running = true;
    bool fullscreen = false;
    SDL_Event e;

    while (running) {
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN) {
                lastActivityTime = SDL_GetTicks();
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int mx = e.button.x;
                    int my = e.button.y;
                    // Clickable top-right minimal HUD pills
                    int hudY = 14;
                    int pillH = 26;
                    if (my >= hudY && my <= hudY + pillH) {
                        int w = (int)callback->width;
                        if (mx >= w - 95 && mx <= w - 15) { // [REC]
                            SDL_Event ke{}; ke.type = SDL_KEYDOWN; ke.key.keysym.sym = SDLK_r; SDL_PushEvent(&ke);
                        } else if (mx >= w - 185 && mx <= w - 105) { // [SHOT]
                            SDL_Event ke{}; ke.type = SDL_KEYDOWN; ke.key.keysym.sym = SDLK_s; SDL_PushEvent(&ke);
                        } else if (mx >= w - 285 && mx <= w - 195) { // [MUTE/SND]
                            SDL_Event ke{}; ke.type = SDL_KEYDOWN; ke.key.keysym.sym = SDLK_m; SDL_PushEvent(&ke);
                        } else if (mx >= w - 375 && mx <= w - 295) { // [DEV]
                            SDL_Event ke{}; ke.type = SDL_KEYDOWN; ke.key.keysym.sym = SDLK_TAB; SDL_PushEvent(&ke);
                        }
                    }
                }
            }
            else if (e.type == SDL_QUIT) running = false;
            else if (e.type == SDL_KEYDOWN) {
                lastActivityTime = SDL_GetTicks();
                bool needRestart = false;
                switch (e.key.keysym.sym) {
                case SDLK_ESCAPE: running = false; break;
                case SDLK_h:
                    showHud = !showHud;
                    break;
                case SDLK_F11:
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    break;
                case SDLK_TAB:
                    if (devices.size() > 1) {
                        if (recorder.isRecording) recorder.Stop();
                        devIdx = (devIdx + 1) % devices.size();
                        needRestart = true;
                        ShowToast("DEVICE: " + devices[devIdx].name);
                    }
                    break;
                case SDLK_1:
                    if (recorder.isRecording) recorder.Stop();
                    cfg.width = 1920; cfg.height = 1080; needRestart = true;
                    ShowToast("RES: 1920X1080");
                    break;
                case SDLK_2:
                    if (recorder.isRecording) recorder.Stop();
                    cfg.width = 1280; cfg.height = 720; needRestart = true;
                    ShowToast("RES: 1280X720");
                    break;
                case SDLK_3:
                    if (recorder.isRecording) recorder.Stop();
                    cfg.width = 800; cfg.height = 600; needRestart = true;
                    ShowToast("RES: 800X600");
                    break;
                case SDLK_f:
                    if (recorder.isRecording) recorder.Stop();
                    cfg.preferMJPG = !cfg.preferMJPG; needRestart = true;
                    ShowToast(cfg.preferMJPG ? "FORMAT: MJPEG" : "FORMAT: YUY2");
                    break;
                case SDLK_m:
                    cfg.muted = !cfg.muted;
                    audioEngine.muted = cfg.muted;
                    SaveConfig(cfg);
                    ShowToast(cfg.muted ? "AUDIO: MUTED" : "AUDIO: ON");
                    break;
                case SDLK_UP:
                    cfg.volume = std::min(1.5f, cfg.volume + 0.1f);
                    audioEngine.volume = cfg.volume;
                    SaveConfig(cfg);
                    ShowToast("VOL: " + std::to_string((int)std::round(cfg.volume * 100)) + "%");
                    break;
                case SDLK_DOWN:
                    cfg.volume = std::max(0.0f, cfg.volume - 0.1f);
                    audioEngine.volume = cfg.volume;
                    SaveConfig(cfg);
                    ShowToast("VOL: " + std::to_string((int)std::round(cfg.volume * 100)) + "%");
                    break;
                case SDLK_s: {
                    std::lock_guard<std::mutex> lock(callback->frameMutex);
                    if (!callback->latestFrame.empty()) {
                        SaveNV12ScreenshotAsync(callback->latestFrame, callback->width, callback->height);
                        ShowToast("SCREENSHOT SAVED");
                    }
                    break;
                }
                case SDLK_r:
                    if (!recorder.isRecording) {
                        fs::create_directories("captures");
                        std::string fname = "captures/rec_" + GetTimestampString() + ".mp4";
                        std::wstring wfname(fname.begin(), fname.end());
                        if (recorder.Start(wfname, callback->width, callback->height, currentFps > 10 ? currentFps : 60,
                            audioEngine.currentSampleRate, audioEngine.currentChannels)) {
                            ShowToast("RECORDING STARTED");
                        } else {
                            ShowToast("REC ERROR (CHECK CODEC)");
                        }
                    } else {
                        recorder.Stop();
                        ShowToast("RECORDING SAVED");
                    }
                    UpdateTitle();
                    break;
                }

                if (needRestart) {
                    cfg.deviceName = devices[devIdx].name;
                    SaveConfig(cfg);
                    StartCapture(devices[devIdx].activate, callback, cfg.width, cfg.height, cfg.preferMJPG);
                    audioEngine.Start(devices[devIdx].name, &recorder);
                    SDL_DestroyTexture(texture);
                    SDL_RenderSetLogicalSize(renderer, callback->width, callback->height);
                    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_NV12,
                        SDL_TEXTUREACCESS_STREAMING, callback->width, callback->height);
                    UpdateTitle();
                }
            }
        }

        if (callback->hasNewFrame.exchange(false)) {
            void* pixels = nullptr;
            int pitch = 0;
            if (SDL_LockTexture(texture, NULL, &pixels, &pitch) == 0) {
                std::lock_guard<std::mutex> lock(callback->frameMutex);
                size_t ySize = (size_t)callback->width * callback->height;
                size_t totalExpected = ySize + ySize / 2;
                if (callback->latestFrame.size() >= totalExpected) {
                    BYTE* dst = (BYTE*)pixels;
                    const BYTE* src = callback->latestFrame.data();
                    for (UINT32 y = 0; y < callback->height; y++) {
                        memcpy(dst + y * pitch, src + y * callback->width, callback->width);
                    }
                    BYTE* dstUV = dst + callback->height * pitch;
                    const BYTE* srcUV = src + ySize;
                    for (UINT32 y = 0; y < callback->height / 2; y++) {
                        memcpy(dstUV + y * pitch, srcUV + y * callback->width, callback->width);
                    }
                }
                SDL_UnlockTexture(texture);
            }

            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, texture, NULL, NULL);

            // Minimal, zero-overhead native SDL HUD overlay (auto-hides after 3s of inactivity)
            Uint32 now = SDL_GetTicks();
            bool hudVisible = showHud && ((now - lastActivityTime < 3000) || recorder.isRecording);

            if (hudVisible) {
                int w = (int)callback->width;
                int hudY = 14;
                int pillH = 26;

                // Top-left status bar: FPS | RES | VOL
                std::string leftText = std::to_string(currentFps) + " FPS | " +
                    std::to_string(callback->width) + "X" + std::to_string(callback->height) +
                    (cfg.preferMJPG ? " MJPG" : " YUY2") + " | VOL " +
                    (cfg.muted ? "MUTE" : std::to_string((int)std::round(cfg.volume * 100)) + "%");

                SDL_Rect leftBg = { 14, hudY, (int)leftText.size() * 12 + 18, pillH };
                SDL_SetRenderDrawColor(renderer, 15, 18, 24, 185);
                SDL_RenderFillRect(renderer, &leftBg);
                SDL_SetRenderDrawColor(renderer, 235, 240, 245, 255);
                DrawTextHUD(renderer, 22, hudY + 6, 2, leftText);

                // Top-right clickable pills: [TAB:DEV] [M:SND] [S:SHOT] [R:REC]
                auto DrawPill = [&](int rx, int rw, const std::string& label, SDL_Color bg, SDL_Color fg) {
                    SDL_Rect box = { rx, hudY, rw, pillH };
                    SDL_SetRenderDrawColor(renderer, bg.r, bg.g, bg.b, bg.a);
                    SDL_RenderFillRect(renderer, &box);
                    SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b, fg.a);
                    DrawTextHUD(renderer, rx + 8, hudY + 6, 2, label);
                };

                SDL_Color darkBg = { 15, 18, 24, 185 };
                SDL_Color whiteFg = { 235, 240, 245, 255 };
                SDL_Color recBg = recorder.isRecording ? SDL_Color{ 200, 35, 45, 230 } : darkBg;
                SDL_Color muteBg = cfg.muted ? SDL_Color{ 180, 110, 20, 215 } : darkBg;

                DrawPill(w - 375, 80, "TAB:DEV", darkBg, whiteFg);
                DrawPill(w - 285, 90, cfg.muted ? "M:MUTE" : "M:SND", muteBg, whiteFg);
                DrawPill(w - 185, 80, "S:SHOT", darkBg, whiteFg);
                DrawPill(w - 95,  80, recorder.isRecording ? "R:STOP" : "R:REC", recBg, whiteFg);
            }

            // Bottom-left temporary toast notification
            if (now < toastExpireTime && !toastMessage.empty()) {
                int h = (int)callback->height;
                int boxW = (int)toastMessage.size() * 12 + 20;
                SDL_Rect toastBg = { 14, h - 42, boxW, 28 };
                SDL_SetRenderDrawColor(renderer, 15, 18, 24, 210);
                SDL_RenderFillRect(renderer, &toastBg);
                SDL_SetRenderDrawColor(renderer, 110, 235, 150, 255);
                DrawTextHUD(renderer, 24, h - 35, 2, toastMessage);
            }

            SDL_RenderPresent(renderer);
        } else {
            SDL_Delay(1);
        }

        Uint32 now = SDL_GetTicks();
        if (now - lastFpsTime >= 1000) {
            currentFps = callback->frameCounter.exchange(0);
            lastFpsTime = now;
            UpdateTitle();
        }
    }

    if (recorder.isRecording) recorder.Stop();
    audioEngine.Stop();
    SafeRelease(&callback->pReader);
    callback->Release();
    for (auto& dev : devices) SafeRelease(&dev.activate);

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    MFShutdown();
    CoUninitialize();
    return 0;
}
