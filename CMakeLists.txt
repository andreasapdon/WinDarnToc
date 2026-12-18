cmake_minimum_required(VERSION 3.21)
project(DarnToc VERSION 1.6.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia)

# ---- Blackmagic RAW SDK (Windows) ---------------------------------------------------------
# The SDK ships an IDL, not a header: MIDL generates BlackmagicRawAPI.h and the interface IDs.
set(BRAW_SDK_DIR "${CMAKE_SOURCE_DIR}/../BRAW-SDK/Win" CACHE PATH "Blackmagic RAW SDK 'Win' folder")
if(NOT EXISTS "${BRAW_SDK_DIR}/Include/BlackmagicRawAPI.idl")
    message(FATAL_ERROR "Blackmagic RAW SDK not found at ${BRAW_SDK_DIR}. Set BRAW_SDK_DIR.")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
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

# ---- App -----------------------------------------------------------------------------------
qt_add_executable(DarnToc WIN32
    src/main.cpp
    src/Log.h src/Log.cpp
    src/MainWindow.h src/MainWindow.cpp
    src/PreviewWidget.h src/PreviewWidget.cpp
    src/TimelineWidget.h src/TimelineWidget.cpp
    src/AudioPlayer.h src/AudioPlayer.cpp
    src/Waveform.h src/Waveform.cpp
    src/Exporter.h src/Exporter.cpp
    src/TrimHelper.h src/TrimHelper.cpp
    src/braw/BrawClip.h src/braw/BrawClip.cpp
    "${BRAW_SDK_DIR}/Include/BlackmagicRawAPIDispatch.cpp"
    "${BRAW_GEN_DIR}/BlackmagicRawAPI_i.c"
    "${BRAW_GEN_DIR}/BlackmagicRawAPI.h"
)
target_include_directories(DarnToc PRIVATE src "${BRAW_GEN_DIR}" "${BRAW_SDK_DIR}/Include")
target_compile_definitions(DarnToc PRIVATE
    UNICODE _UNICODE NOMINMAX
    DARNTOC_VERSION="${PROJECT_VERSION}"
    BRAW_SDK_LIB_DIR="${BRAW_LIB_DIR}")
target_link_libraries(DarnToc PRIVATE Qt6::Widgets Qt6::Multimedia ole32 oleaut32 version)

# The SDK's runtime DLLs go next to DarnToc.exe, where its loader looks first.
file(GLOB BRAW_RUNTIME_DLLS "${BRAW_LIB_DIR}/*.dll")
add_custom_command(TARGET DarnToc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${BRAW_RUNTIME_DLLS} "$<TARGET_FILE_DIR:DarnToc>"
    COMMENT "Copying Blackmagic RAW runtime DLLs")
