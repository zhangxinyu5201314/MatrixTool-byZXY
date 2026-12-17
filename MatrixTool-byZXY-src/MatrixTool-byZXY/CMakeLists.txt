cmake_minimum_required(VERSION 3.20)
project(MatrixTool-byZXY VERSION 1.0.0 LANGUAGES CXX RC)

# 说明：本文件只描述工程与源码组织；本轮未执行配置/编译/链接。
# 推荐使用 MSVC x64 工具集；源码保持对 Win32（x86）构建的兼容分支。

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(MATRIXTOOL_SOURCES
    src/main.cpp
    src/common/StringUtil.cpp
    src/common/FileUtil.cpp
    src/common/Json.cpp
    src/common/Logger.cpp
    src/common/ErrorAnalyzer.cpp
    src/config/Config.cpp
    src/mem/Privilege.cpp
    src/mem/MemoryReader.cpp
    src/mem/ProcessEnumerator.cpp
    src/mem/AddressResolver.cpp
    src/mem/CandidateImporter.cpp
    src/mem/WindowFinder.cpp
    src/mem/ModuleScanner.cpp
    src/math/MatrixMath.cpp
    src/math/Projection.cpp
    src/algorithm/AntennaValidator.cpp
    src/render/OverlayWindow.cpp
    src/candidates/CandidateManager.cpp
    src/input/HotkeyManager.cpp
    src/app/AppController.cpp
    src/ui/MainWindow.cpp
    src/ui/ProcessPickerDialog.cpp
    src/ui/LogViewerDialog.cpp
    src/ui/PluginWarningDialog.cpp
    src/ui/PasteImportDialog.cpp
    src/plugin/PluginSignature.cpp
    src/plugin/PluginManager.cpp
)

add_executable(MatrixTool-byZXY WIN32
    ${MATRIXTOOL_SOURCES}
    include/matrix_tool_sdk.h
    resources/MatrixTool-byZXY.manifest
    resources/app.rc
)

target_include_directories(MatrixTool-byZXY PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/resources
)

target_compile_definitions(MatrixTool-byZXY PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

target_link_libraries(MatrixTool-byZXY PRIVATE
    user32
    gdi32
    gdiplus
    comctl32
    comdlg32
    shell32
    ole32
    advapi32
    bcrypt
)

if(MSVC)
    target_compile_options(MatrixTool-byZXY PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

set_target_properties(MatrixTool-byZXY PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# 官方插件内嵌签名工具（控制台程序，不随主程序分发；仅开发者/发布者使用）。
add_executable(MTSign tools/mtsign/MTSign.cpp)
target_compile_definitions(MTSign PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(MTSign PRIVATE bcrypt)
if(MSVC)
    target_compile_options(MTSign PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()
