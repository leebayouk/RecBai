cmake_minimum_required(VERSION 3.24)
project(RecBai VERSION 1.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "RecBai targets Windows 10/11 (MSVC x64) with Direct3D 11, DXGI, and Windows.Graphics.Capture.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Version & GitHub repo baked into RecBai.exe for automatic GitHub Releases updates.
set(RECBAI_VERSION "${PROJECT_VERSION}" CACHE STRING "RecBai semantic version string")
set(RECBAI_GITHUB_REPO "" CACHE STRING "GitHub repo in owner/name format for auto-updates (auto-set by GitHub Actions)")

# Optional external SDK paths (built-in Media Foundation hardware MFT works on NVIDIA & AMD without these).
set(NVENC_SDK_DIR "" CACHE PATH "Path to NVIDIA Video Codec SDK Interface directory containing nvEncodeAPI.h")
set(AMF_SDK_DIR "" CACHE PATH "Path to AMD AMF public/include directory")
option(FR_USE_FFMPEG "Enable FFmpeg libavformat/libavcodec muxing (MKV / crash-safe fragmented MP4 + AAC audio)" OFF)

add_executable(RecBai WIN32
    src/main.cpp
    src/app/version.h
    src/app/updater.h
    src/app/updater.cpp
    src/app/recorder_engine.h
    src/app/recorder_engine.cpp
    src/app/win32_ui.h
    src/app/win32_ui.cpp
    src/app/RecBai.manifest
    src/gpu/d3d_context.h
    src/gpu/d3d_context.cpp
    src/gpu/color_convert.h
    src/gpu/color_convert.cpp
    src/capture/capture_source.h
    src/capture/dxgi_capture.h
    src/capture/dxgi_capture.cpp
    src/capture/wgc_capture.h
    src/capture/wgc_capture.cpp
    src/capture/game_watcher.h
    src/capture/game_watcher.cpp
    src/encode/video_encoder.h
    src/encode/mf_hw_encoder.h
    src/encode/mf_hw_encoder.cpp
    src/encode/nvenc_encoder.h
    src/encode/nvenc_encoder.cpp
    src/encode/amf_encoder.h
    src/encode/amf_encoder.cpp
    src/encode/encoder_factory.h
    src/encode/encoder_factory.cpp
    src/audio/wasapi_capture.h
    src/audio/wasapi_capture.cpp
    src/mux/spsc_queue.h
    src/mux/async_writer.h
    src/mux/async_writer.cpp
    src/util/clock.h
    src/util/window_finder.h
    src/util/window_finder.cpp
)

target_include_directories(RecBai PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(RecBai PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    RECBAI_VERSION="${RECBAI_VERSION}"
    RECBAI_GITHUB_REPO="${RECBAI_GITHUB_REPO}"
)

if(MSVC)
    target_compile_options(RecBai PRIVATE
        /W4
        /permissive-
        /Zc:__cplusplus
        /EHsc
    )
endif()

target_link_libraries(RecBai PRIVATE
    d3d11
    dxgi
    windowsapp
    avrt
    dwmapi
    user32
    gdi32
    comctl32
    comdlg32
    shell32
    ole32
    winhttp
    mfplat
    mfuuid
    mfreadwrite
)

if(NVENC_SDK_DIR AND EXISTS "${NVENC_SDK_DIR}/nvEncodeAPI.h")
    message(STATUS "RecBai: Enabling direct NVIDIA NVENC SDK from ${NVENC_SDK_DIR}")
    target_include_directories(RecBai PRIVATE "${NVENC_SDK_DIR}")
    target_compile_definitions(RecBai PRIVATE FR_ENABLE_NVENC=1)
endif()

if(AMF_SDK_DIR AND EXISTS "${AMF_SDK_DIR}/core/Factory.h")
    message(STATUS "RecBai: Enabling direct AMD AMF SDK from ${AMF_SDK_DIR}")
    target_include_directories(RecBai PRIVATE "${AMF_SDK_DIR}")
    target_compile_definitions(RecBai PRIVATE FR_ENABLE_AMF=1)
endif()

if(FR_USE_FFMPEG)
    find_path(FFMPEG_INCLUDE_DIR libavformat/avformat.h REQUIRED)
    find_library(AVFORMAT_LIB avformat REQUIRED)
    find_library(AVCODEC_LIB avcodec REQUIRED)
    find_library(AVUTIL_LIB avutil REQUIRED)

    message(STATUS "RecBai: Enabling FFmpeg from ${FFMPEG_INCLUDE_DIR}")
    target_include_directories(RecBai PRIVATE "${FFMPEG_INCLUDE_DIR}")
    target_link_libraries(RecBai PRIVATE "${AVFORMAT_LIB}" "${AVCODEC_LIB}" "${AVUTIL_LIB}")
    target_compile_definitions(RecBai PRIVATE FR_ENABLE_FFMPEG=1)

    add_custom_command(TARGET RecBai POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:RecBai>
            $<TARGET_FILE_DIR:RecBai>
        COMMAND_EXPAND_LISTS
    )
endif()
