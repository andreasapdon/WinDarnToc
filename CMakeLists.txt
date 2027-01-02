cmake_minimum_required(VERSION 3.21)
project(DarnToc VERSION 2.2.0 LANGUAGES C CXX)

# As shown to people: 1.7, not 1.7.0. (The project version keeps three parts for the Windows resource.)
string(REGEX REPLACE "\\.0$" "" DARNTOC_VERSION "${PROJECT_VERSION}")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia)

# ---- Blackmagic RAW SDK (Windows) ---------------------------------------------------------
# The SDK ships an IDL, not a header: MIDL generates BlackmagicRawAPI.h and the interface IDs.
set(BRAW_SDK_DIR "${CMAKE_SOURCE_DIR}/../BRAW-SDK/Win" CACHE PATH "Blackmagic RAW SDK 'Win' folder")
# The Windows SDK's DLL carries no version number (it reports 0.0), so state it here.
# Update this when you install a newer SDK.
set(BRAW_SDK_VERSION "6.1" CACHE STRING "Blackmagic RAW SDK version, shown in the app and logs")
if(NOT EXISTS "${BRAW_SDK_DIR}/Include/BlackmagicRawAPI.idl")
    message(FATAL_ERROR "Blackmagic RAW SDK not found at ${BRAW_SDK_DIR}. Set BRAW_SDK_DIR.")
endif()

# The architecture being built for (not the PC doing the building: x64 can be built on ARM64).
if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64")
    set(MIDL_ENV arm64)
    set(BRAW_LIB_DIR "${BRAW_SDK_DIR}/Libraries/ARM64")
else()
    set(MIDL_ENV win64)
    set(BRAW_LIB_DIR "${BRAW_SDK_DIR}/Libraries")
endif()

find_program(MIDL_EXE midl)
if(NOT MIDL_EXE)
    file(GLOB _midl_candidates "C:/Program Files (x86)/Windows Kits/10/bin/*/arm64/midl.exe"
                               "C:/Program Files (x86)/Windows Kits/10/bin/*/x64/midl.exe")
    list(SORT _midl_candidates)
    list(REVERSE _midl_candidates)
    list(GET _midl_candidates 0 MIDL_EXE)
endif()
if(NOT MIDL_EXE)
    message(FATAL_ERROR "midl.exe not found (it comes with the Windows SDK in Visual Studio).")
endif()

set(BRAW_GEN_DIR "${CMAKE_BINARY_DIR}/braw-generated")
file(MAKE_DIRECTORY "${BRAW_GEN_DIR}")
add_custom_command(
    OUTPUT "${BRAW_GEN_DIR}/BlackmagicRawAPI.h" "${BRAW_GEN_DIR}/BlackmagicRawAPI_i.c"
    COMMAND "${MIDL_EXE}" /nologo /env ${MIDL_ENV}
            /h BlackmagicRawAPI.h /iid BlackmagicRawAPI_i.c /tlb BlackmagicRawAPI.tlb
            /out "${BRAW_GEN_DIR}" "${BRAW_SDK_DIR}/Include/BlackmagicRawAPI.idl"
    DEPENDS "${BRAW_SDK_DIR}/Include/BlackmagicRawAPI.idl"
    COMMENT "Generating Blackmagic RAW API header with MIDL"
    VERBATIM)

# ---- FFmpeg (LGPL, shared) for ProRes --------------------------------------------------------
# Unzip FFmpeg-8.1-for-DarnToc.zip next to this project (either ../FFmpeg or the folder Explorer makes).
set(FFMPEG_ROOT "" CACHE PATH "Folder containing FFmpeg arm64/ and x64/")
if(NOT FFMPEG_ROOT)
    foreach(candidate "${CMAKE_SOURCE_DIR}/../FFmpeg" "${CMAKE_SOURCE_DIR}/../FFmpeg-8.1-for-DarnToc/FFmpeg")
        if(EXISTS "${candidate}")
            set(FFMPEG_ROOT "${candidate}")
            break()
        endif()
    endforeach()
endif()
if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64")
    set(FFMPEG_DIR "${FFMPEG_ROOT}/arm64")
else()
    set(FFMPEG_DIR "${FFMPEG_ROOT}/x64")
endif()
if(NOT EXISTS "${FFMPEG_DIR}/include/libavcodec/avcodec.h")
    message(FATAL_ERROR "FFmpeg not found (looked for ${FFMPEG_DIR}). Unzip FFmpeg-8.1-for-DarnToc.zip into the Developer folder.")
endif()

# ---- App -----------------------------------------------------------------------------------
configure_file(resources/DarnToc.rc.in "${CMAKE_BINARY_DIR}/DarnToc.rc" @ONLY)

qt_add_executable(DarnToc WIN32
    src/main.cpp
    src/Log.h src/Log.cpp
    src/Translation.h src/Translation.cpp
    src/Diagnostics.h src/Diagnostics.cpp
    src/FileDates.h src/FileDates.cpp
    src/HelpWindow.h src/HelpWindow.cpp
    src/MainWindow.h src/MainWindow.cpp
    src/PreviewWidget.h src/PreviewWidget.cpp
    src/TimelineWidget.h src/TimelineWidget.cpp
    src/AudioPlayer.h src/AudioPlayer.cpp
    src/Waveform.h src/Waveform.cpp
    src/WrappingRow.h src/WrappingRow.cpp
    src/ClipInfo.h src/ClipInfo.cpp
    src/LutCube.h src/LutCube.cpp
    src/LutLibrary.h src/LutLibrary.cpp
    src/Exporter.h src/Exporter.cpp
    src/Queue.h src/Queue.cpp
    src/QueuePanel.h src/QueuePanel.cpp
    src/Dialogs.h src/Dialogs.cpp
    src/TrimHelper.h src/TrimHelper.cpp
    src/Clip.h src/Clip.cpp
    src/ClipFolder.h src/ClipFolder.cpp
    src/ClipRatings.h src/ClipRatings.cpp
    src/WhiteBalance.h src/WhiteBalance.cpp
    src/ColourMath.h
    src/SoundBoost.h
    src/braw/BrawClip.h src/braw/BrawClip.cpp
    src/prores/ProResClip.h src/prores/ProResClip.cpp
    src/prores/MovTrim.h src/prores/MovTrim.cpp
    src/cinemadng/DngClip.h src/cinemadng/DngClip.cpp
    src/cinemadng/DngFile.h src/cinemadng/DngFile.cpp
    src/cinemadng/DngPicture.h src/cinemadng/DngPicture.cpp
    src/cinemadng/DngSequence.h src/cinemadng/DngSequence.cpp
    src/cinemadng/JPEG12.h src/cinemadng/JPEG12.cpp
    src/cinemadng/LosslessJpeg.h src/cinemadng/LosslessJpeg.cpp
    src/cinemadng/WavFile.h src/cinemadng/WavFile.cpp
    "${BRAW_SDK_DIR}/Include/BlackmagicRawAPIDispatch.cpp"
    "${BRAW_GEN_DIR}/BlackmagicRawAPI_i.c"
    "${BRAW_GEN_DIR}/BlackmagicRawAPI.h"
    "${CMAKE_BINARY_DIR}/DarnToc.rc"
)
qt_add_resources(DarnToc "translations"
    PREFIX "/"
    FILES translations/cy.json translations/es.json translations/ja.json resources/DarnToc.png)

target_include_directories(DarnToc PRIVATE src "${BRAW_GEN_DIR}" "${BRAW_SDK_DIR}/Include" "${FFMPEG_DIR}/include")
target_compile_definitions(DarnToc PRIVATE
    UNICODE _UNICODE NOMINMAX
    DARNTOC_VERSION="${DARNTOC_VERSION}"
    BRAW_SDK_LIB_DIR="${BRAW_LIB_DIR}"
    BRAW_SDK_VERSION="${BRAW_SDK_VERSION}")
target_link_libraries(DarnToc PRIVATE Qt6::Widgets Qt6::Multimedia ole32 oleaut32 version dbghelp dwmapi shlwapi
    "${FFMPEG_DIR}/lib/avcodec.lib" "${FFMPEG_DIR}/lib/avformat.lib" "${FFMPEG_DIR}/lib/avutil.lib"
    "${FFMPEG_DIR}/lib/swresample.lib" "${FFMPEG_DIR}/lib/swscale.lib")

# The SDK's runtime DLLs go next to DarnToc.exe, where its loader looks first.
message(STATUS "Building DarnToc ${DARNTOC_VERSION} for ${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}; Blackmagic RAW libraries from ${BRAW_LIB_DIR}")
file(GLOB BRAW_RUNTIME_DLLS "${BRAW_LIB_DIR}/*.dll" "${FFMPEG_DIR}/bin/*.dll")
add_custom_command(TARGET DarnToc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${BRAW_RUNTIME_DLLS} "$<TARGET_FILE_DIR:DarnToc>"
    COMMENT "Copying Blackmagic RAW and FFmpeg runtime DLLs")
