cmake_minimum_required(VERSION 3.20)
project(ShaderLens LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Dear ImGui (MIT) for the in-game settings panel, vendored in third_party/imgui.
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_options(imgui PRIVATE /W1 /utf-8)

add_executable(ShaderLens WIN32
    src/main.cpp
    src/App.cpp
    src/AppUi.cpp
    src/AppAuto.cpp
    src/AppPanel.cpp
    src/AppPanelSave.cpp
    src/Config.cpp
    src/Ini.cpp
    src/Log.cpp
    src/WindowFinder.cpp
    src/TargetTracker.cpp
    src/Capture.cpp
    src/Overlay.cpp
    src/Panel.cpp
    src/ShaderChain.cpp
    src/Tray.cpp
    src/Screenshot.cpp
    src/DataDir.cpp
)

target_compile_definitions(ShaderLens PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(ShaderLens PRIVATE /W4 /permissive- /EHsc /utf-8 /bigobj /wd4100)
target_link_libraries(ShaderLens PRIVATE imgui d3d11 dxgi d3dcompiler dwmapi windowsapp shell32 user32 shlwapi
                      windowscodecs ole32 avrt)

# The shaders, presets, effects, profiles and settings.ini are also built into the exe, so the exe
# alone is the complete app: with no shaders\ folder next to it, it unpacks them to
# %LOCALAPPDATA%\ShaderLens on start (see DataDir.cpp).
file(GLOB_RECURSE EMBED_FILES CONFIGURE_DEPENDS RELATIVE ${CMAKE_SOURCE_DIR}
     shaders/*.hlsl shaders/*.hlsli presets/*.preset effects/*.preset profiles/*.ini)
list(FILTER EMBED_FILES EXCLUDE REGEX "test")
list(APPEND EMBED_FILES settings.ini)
set(EMBED_RC "")
set(EMBED_INDEX "")
set(EMBED_DEPS "")
set(EMBED_ID 1000)
foreach(f ${EMBED_FILES})
    string(APPEND EMBED_RC "${EMBED_ID} RCDATA \"${CMAKE_SOURCE_DIR}/${f}\"\n")
    string(APPEND EMBED_INDEX "${EMBED_ID}\t${f}\n")
    list(APPEND EMBED_DEPS ${CMAKE_SOURCE_DIR}/${f})
    math(EXPR EMBED_ID "${EMBED_ID} + 1")
endforeach()
file(WRITE ${CMAKE_BINARY_DIR}/embedded_index.txt.tmp "${EMBED_INDEX}")
file(COPY_FILE ${CMAKE_BINARY_DIR}/embedded_index.txt.tmp ${CMAKE_BINARY_DIR}/embedded_index.txt ONLY_IF_DIFFERENT)
string(APPEND EMBED_RC "999 RCDATA \"${CMAKE_BINARY_DIR}/embedded_index.txt\"\n")
file(WRITE ${CMAKE_BINARY_DIR}/embedded.rc.tmp "${EMBED_RC}")
file(COPY_FILE ${CMAKE_BINARY_DIR}/embedded.rc.tmp ${CMAKE_BINARY_DIR}/embedded.rc ONLY_IF_DIFFERENT)
target_sources(ShaderLens PRIVATE ${CMAKE_BINARY_DIR}/embedded.rc)
set_source_files_properties(${CMAKE_BINARY_DIR}/embedded.rc PROPERTIES
    OBJECT_DEPENDS "${EMBED_DEPS};${CMAKE_BINARY_DIR}/embedded_index.txt")


# Ship shaders, presets, effects and profiles next to the exe so they can be edited live.
foreach(dir shaders presets effects profiles)
    add_custom_command(TARGET ShaderLens POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_SOURCE_DIR}/${dir} $<TARGET_FILE_DIR:ShaderLens>/${dir})
endforeach()
add_custom_command(TARGET ShaderLens POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_SOURCE_DIR}/settings.ini $<TARGET_FILE_DIR:ShaderLens>/settings.ini)
