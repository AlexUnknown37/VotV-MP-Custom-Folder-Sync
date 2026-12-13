cmake_minimum_required(VERSION 3.20)
project(folder_sync_addon LANGUAGES C CXX ASM_MASM)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(MULTIVOID_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/../../work/Multivoid/src/votv-coop/third_party" CACHE PATH "Pinned third-party source dependencies")
# Source file names compiled into the DLL must not carry the builder's folders.
get_filename_component(TRIM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(TRIM_DEPS "${MULTIVOID_DEPS}" ABSOLUTE)
file(TO_NATIVE_PATH "${TRIM_ROOT}" TRIM_ROOT)
file(TO_NATIVE_PATH "${TRIM_DEPS}" TRIM_DEPS)
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${TRIM_DEPS}>" "$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${TRIM_ROOT}>")
add_subdirectory(.. core)
add_library(addon-minhook STATIC
    ${MULTIVOID_DEPS}/minhook/src/buffer.c ${MULTIVOID_DEPS}/minhook/src/hook.c
    ${MULTIVOID_DEPS}/minhook/src/trampoline.c ${MULTIVOID_DEPS}/minhook/src/hde/hde32.c
    ${MULTIVOID_DEPS}/minhook/src/hde/hde64.c)
target_include_directories(addon-minhook PUBLIC ${MULTIVOID_DEPS}/minhook/include)
add_library(addon-imgui STATIC
    ${MULTIVOID_DEPS}/imgui/imgui.cpp ${MULTIVOID_DEPS}/imgui/imgui_draw.cpp
    ${MULTIVOID_DEPS}/imgui/imgui_tables.cpp ${MULTIVOID_DEPS}/imgui/imgui_widgets.cpp
    ${MULTIVOID_DEPS}/imgui/backends/imgui_impl_win32.cpp
    ${MULTIVOID_DEPS}/imgui/backends/imgui_impl_dx11.cpp)
target_include_directories(addon-imgui PUBLIC ${MULTIVOID_DEPS}/imgui ${MULTIVOID_DEPS}/imgui/backends)

# VotV Folder Sync 0.6.0: custom assets, walls/decor, posters/rugs/flags, TV/radio media sync, shared music,
# and optional VEmu folder sync (cores/roms/system). VEmu streaming, P2-P4 play, and True Netplay live in
# VotV True Netplay (native/netplay/), which auto-pairs via folder_sync_host_connect (emu_host.cpp) when installed.
add_library(folder-sync-addon SHARED entry.cpp noop.asm network.cpp overlay.cpp menu.cpp build.cpp emu_host.cpp)
set_target_properties(folder-sync-addon PROPERTIES OUTPUT_NAME main)
target_include_directories(folder-sync-addon PRIVATE ${MULTIVOID_DEPS}/GameNetworkingSockets/include)
target_compile_definitions(folder-sync-addon PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(folder-sync-addon PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/EHsc>)
target_link_libraries(folder-sync-addon PRIVATE folder-sync-core addon-minhook addon-imgui d3d11 dxgi d3dcompiler psapi version)
target_link_options(folder-sync-addon PRIVATE /MAP) # main.map next to the DLL: turns a crash report's "main + offset" into a function name
