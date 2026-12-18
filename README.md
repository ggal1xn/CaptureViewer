# CaptureViewer

A lightweight, ultra-low-latency video capture and camera viewer for Windows built with C++, SDL2, and Windows Media Foundation.

## Features
- **Ultra-Low Latency**: Asynchronous Windows Media Foundation capture (`MF_LOW_LATENCY`) with hardware `NV12` decoding and Direct3D11 rendering without VSync.
- **Audio Passthrough**: Low-latency audio monitoring (~10 ms SDL buffer) with automatic drift correction (< 40 ms).
- **Screenshots & Recording**: Lock-free background `.bmp` screenshots and hardware-accelerated `.mp4` (H.264 + AAC) recording.
- **Persistent Settings**: Automatically saves your selected device, resolution, format, and mute state to `config.ini`.

## Controls
- `Tab` — Switch video capture device
- `1` / `2` / `3` — Switch resolution (`1080p` / `720p` / `600p`)
- `F` — Toggle stream format (`MJPEG` / `YUY2`)
- `M` — Mute / unmute audio passthrough
- `S` — Save screenshot to `captures/`
- `R` — Start / stop MP4 video recording to `captures/`
- `F11` — Toggle borderless fullscreen
- `Esc` — Exit

## Building from Source (Windows)
1. Download `SDL2-devel-2.30.x-VC.zip` from [libsdl-org/SDL releases](https://github.com/libsdl-org/SDL/releases) and extract it into `SDL2/` inside the project root (`SDL2/include/SDL.h`).
2. Open **x64 Native Tools Command Prompt for VS** and run:
```cmd
cl /EHsc /O2 /std:c++17 /I SDL2\include main.cpp /link /LIBPATH:SDL2\libd SDL2.lib SDL2main.lib mf.lib mfplat.lib mfreadwrite.lib mfuuid.lib ole32.lib user32.lib shell32.lib /SUBSYSTEM:WINDOWS /OUT:CaptureViewer.exe
copy SDL2\libd\SDL2.dll .
```
