cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{VCPKG_ROOT} AND EXISTS "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
        set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")
    elseif(DEFINED ENV{VCPKG_INSTALLATION_ROOT} AND EXISTS "$ENV{VCPKG_INSTALLATION_ROOT}/scripts/buildsystems/vcpkg.cmake")
        set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_INSTALLATION_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg/scripts/buildsystems/vcpkg.cmake")
        set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")
    endif()
endif()

# ============================================================================
#  Mendoza | GTA VI — Translation Layer & Shimming Engine
#  Target: Xbox Series S/X (GDK / DX12.X) → Windows PC (DirectX 12 + DXIL)
# ============================================================================
project(mendoza_gtavi
    VERSION 0.1.0
    DESCRIPTION "Mendoza | GTA VI — Xbox-to-PC Translation Layer (DirectX 12)"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── Compiler flags ──────────────────────────────────────────────────────────
if(MSVC)
    # Ensure MSVC /showIncludes emits bytes in Windows OEM codepage (CP850) matching
    # CMake's CP_OEMCP-encoded msvc_deps_prefix in Ninja rules.ninja (works under both
    # CP850 and UTF-8 shells; ASCII English output is unaffected).
    if(CMAKE_GENERATOR STREQUAL "Ninja" AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_CURRENT_SOURCE_DIR}/tools/cl_oemcp_launcher.cmd")
    endif()

    # Common
    add_compile_options(/W4 /permissive- /Zc:__cplusplus /utf-8 /EHsc)

    # Release: aggressive optimisation (AVX2, LTO) — preserve /MD
    set(CMAKE_CXX_FLAGS_RELEASE "/MD /O2 /Ob3 /GL /GS- /Gy /arch:AVX2 /fp:fast /DNDEBUG")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "/LTCG /OPT:REF /OPT:ICF")
    set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "/LTCG /OPT:REF /OPT:ICF")

    # Debug: full symbols (PDB) — preserve /MDd to match vcpkg x64-windows
    set(CMAKE_CXX_FLAGS_DEBUG "/MDd /Od /Zi /RTC1 /D_DEBUG /DMENDOZA_DEBUG=1")
    set(CMAKE_EXE_LINKER_FLAGS_DEBUG "/DEBUG:FULL")
    set(CMAKE_SHARED_LINKER_FLAGS_DEBUG "/DEBUG:FULL")

    # RelWithDebInfo
    set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "/MD /O2 /Zi /arch:AVX2 /fp:fast /DNDEBUG")
    set(CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO "/DEBUG:FULL /LTCG /OPT:REF")
    set(CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO "/DEBUG:FULL /LTCG /OPT:REF")
endif()

# ── Find packages via vcpkg ────────────────────────────────────────────────
find_package(SDL3 CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(minhook CONFIG REQUIRED)
find_package(zydis CONFIG REQUIRED)

# miniaudio: header-only, vcpkg provides it
find_path(MINIAUDIO_INCLUDE_DIR "miniaudio.h")

# FFmpeg (avcodec)
find_package(FFMPEG REQUIRED)

# libopus (Xbox xapu.dll hardware Opus UI/SFX decode)
find_package(Opus CONFIG REQUIRED)

# ── Collect sources ─────────────────────────────────────────────────────────
set(MENDOZA_SOURCES
    # Loader
    src/loader/pe_parser.cpp
    src/loader/iat_analyzer.cpp

    # Hooks
    src/hooks/hook_engine.cpp
    src/hooks/iat_hook.cpp

    # GPU / DirectX 12 (M1 native context, swapchain, Bink2+ImGui, minimal COM wrappers)
    src/gpu_dx12/dx12_init.cpp
    src/gpu_dx12/dx12_context.cpp
    src/gpu_dx12/dx12_swapchain.cpp
    src/gpu_dx12/dx12_bink_overlay.cpp
    src/gpu_dx12/dx12_precompile_ui.cpp
    src/gpu_dx12/dx12_guest_blit.cpp
    src/gpu_dx12/dx12_device_x.cpp
    src/gpu_dx12/dx12_objects_x.cpp
    src/gpu_dx12/dx12_dxgi_x.cpp
    src/gpu_dx12/dx12_queue_fence_x.cpp
    src/gpu_dx12/dx12_cmdlist_x.cpp
    src/gpu_dx12/dx12_memory.cpp
    src/gpu_dx12/dx12_resource_tracker.cpp
    src/gpu_dx12/dx12_descriptors.cpp
    src/gpu_dx12/dx12_slot70.cpp
    src/gpu_dx12/dx12_detile.cpp
    src/gpu_dx12/dx12_pipeline.cpp
    src/gpu_dx12/dx12_pipeline_cache.cpp
    src/gpu_dx12/dx12_cmdlist_record.cpp
    src/gpu_dx12/dx12_cmdlist_draw.cpp
    src/gpu_dx12/dx12_framedump.cpp
    src/gpu_dx12/dx12_render_pass_graph.cpp
    src/gpu_dx12/dx12_stage_inspector.cpp
    src/gpu_dx12/dx12_command_list.cpp
    src/gpu_dx12/d3d12_device_dx12.cpp
    src/gpu_dx12/dx12_stubs.cpp

    # Audio
    src/audio/xaudio2_shim.cpp
    src/audio/xma2_decoder.cpp

    # Input
    src/input/input_bridge.cpp
    src/input/input_translator.cpp

    # OS / VFS
    src/os_vfs/runtime_config.cpp
    src/os_vfs/virtual_fs.cpp
    src/os_vfs/memory_emulation.cpp
    src/os_vfs/xgameruntime_shim.cpp
    src/os_vfs/bcpack_decoder.cpp
    src/os_vfs/dstorage_shim.cpp
    src/os_vfs/discord_rich_presence.cpp

    # Diagnostics
    src/diagnostics/veh_handler.cpp
    src/diagnostics/blk11a40_guard.cpp
    src/diagnostics/minidump_gen.cpp
    src/diagnostics/debug_overlay.cpp
    src/diagnostics/renderdoc_bridge.cpp

    # DLL entry point
    src/mendoza_dll_main.cpp
)

# ── Shared Static Library: RDNA2 -> DXIL Lifter + ISA Cache (Ronda 3) ──────
add_library(mendoza_shader_dxil STATIC
    src/shader_dxil/dxil_translator.cpp
    src/shader_dxil/dxil_compiler.cpp
    src/shader_dxil/isa_cache.cpp
    src/shader_dxil/rdna2_cfg.cpp
    src/shader_dxil/rdna2_ir.cpp
    src/shader_dxil/hlsl_emitter.cpp
    src/shader_dxil/hlsl_emitter_mesh.cpp
    src/shader_dxil/rdna2/rdna2_decoder.cpp
    src/shader_dxil/rdna2/rdna2_pso_parser.cpp
    src/shader_dxil/rdna2/rdna2_shader_hash.cpp
)

target_include_directories(mendoza_shader_dxil PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(mendoza_shader_dxil PUBLIC
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)
target_link_libraries(mendoza_shader_dxil PUBLIC spdlog::spdlog)

# ── Main DLL ────────────────────────────────────────────────────────────────
add_library(mendoza_gtavi SHARED ${MENDOZA_SOURCES})

target_include_directories(mendoza_gtavi PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/renderdoc
    ${MINIAUDIO_INCLUDE_DIR}
    ${FFMPEG_INCLUDE_DIRS}
)
target_link_directories(mendoza_gtavi PRIVATE
    ${FFMPEG_LIBRARY_DIRS}
)

target_link_libraries(mendoza_gtavi PRIVATE
    mendoza_shader_dxil

    # Native DirectX 12 / DXGI
    d3d12
    dxgi
    dxguid

    # Window / Input
    SDL3::SDL3

    # Logging & Debug overlay
    spdlog::spdlog
    imgui::imgui

    # Hooking & Disasm
    minhook::minhook
    Zydis::Zydis

    # FFmpeg & libopus
    ${FFMPEG_LIBRARIES}
    Opus::opus

    # Windows system libs
    dbghelp
    ntdll
    psapi
    shlwapi
)

target_compile_definitions(mendoza_gtavi PRIVATE
    MENDOZA_VERSION="${PROJECT_VERSION}"
    MENDOZA_EXPORTS
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

# ── Launcher EXE ────────────────────────────────────────────────────────────
set_source_files_properties(src/launcher/mendoza.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/mendoza.ico"
)
add_executable(mendoza_launcher
    src/launcher/launcher_main.cpp
    src/os_vfs/runtime_config.cpp
    src/launcher/mendoza.rc
)

target_include_directories(mendoza_launcher PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(mendoza_launcher PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    MENDOZA_VERSION="${PROJECT_VERSION}"
)
target_link_libraries(mendoza_launcher PRIVATE spdlog::spdlog)

# ── Import Scanner Tool ────────────────────────────────────────────────────
add_executable(import_scanner
    tools/import_scanner.cpp
    src/loader/pe_parser.cpp
    src/loader/iat_analyzer.cpp
    src/os_vfs/runtime_config.cpp
)

target_include_directories(import_scanner PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(import_scanner PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)
target_link_libraries(import_scanner PRIVATE spdlog::spdlog)

# ── Offline RDNA2 -> DXIL Micro-Test (M3) ──────────────────────────────────
add_executable(mendoza_dxil_microtest
    tools/dxil_microtest.cpp
)

target_link_libraries(mendoza_dxil_microtest PRIVATE mendoza_shader_dxil)

# ── Offline RDNA2 -> DXIL + Native PSO Baker (Ronda 3 / 3c) ─────────────────
add_executable(mendoza_shader_precompile
    tools/shader_precompile_main.cpp
    src/launcher/mendoza.rc
)

target_link_libraries(mendoza_shader_precompile PRIVATE mendoza_shader_dxil d3d12 dxgi dxguid)

# ── Output directories ─────────────────────────────────────────────────────
set_target_properties(mendoza_gtavi mendoza_launcher import_scanner mendoza_dxil_microtest mendoza_shader_precompile PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY     "${CMAKE_BINARY_DIR}/pdb"
)
set_target_properties(mendoza_shader_dxil PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY     "${CMAKE_BINARY_DIR}/pdb"
)

# ── Proxy / Shim DLLs (src/shims/ -> bin/shims/) ───────────────────────────
function(mendoza_add_shim SHIM_NAME)
    add_library(shim_${SHIM_NAME} SHARED
        src/shims/${SHIM_NAME}.cpp
        src/shims/${SHIM_NAME}.def
    )
    set_target_properties(shim_${SHIM_NAME} PROPERTIES
        OUTPUT_NAME "${SHIM_NAME}"
        PREFIX ""
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/shims"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/shims"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/shims"
        PDB_OUTPUT_DIRECTORY     "${CMAKE_BINARY_DIR}/pdb/shims"
    )
    target_include_directories(shim_${SHIM_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/shims
    )
    target_compile_definitions(shim_${SHIM_NAME} PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
    )
    if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        add_custom_command(TARGET shim_${SHIM_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/shims"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:shim_${SHIM_NAME}>"
                "${CMAKE_SOURCE_DIR}/shims/$<TARGET_FILE_NAME:shim_${SHIM_NAME}>"
            COMMENT "Deploying ${SHIM_NAME}.dll to repo root shims/"
        )
    endif()
endfunction()

set(MENDOZA_SHIMS
    d3d12_xs
    xg_xs
    xmem
    XCRDAPI
    xapu
    GameInput
    XAudio2_9
    xgameruntime
    chad
    AcpHal
)

foreach(SHIM_TARGET IN LISTS MENDOZA_SHIMS)
    mendoza_add_shim(${SHIM_TARGET})
endforeach()

# ── DirectX 12 Agility SDK (optional cached path, never hardcoded) ─────────
set(MENDOZA_AGILITY_SDK_DIR "" CACHE PATH "Directory containing DirectX 12 Agility SDK D3D12Core.dll and d3d12SDKLayers.dll")
if(NOT MENDOZA_AGILITY_SDK_DIR AND DEFINED ENV{MENDOZA_AGILITY_SDK_DIR})
    set(MENDOZA_AGILITY_SDK_DIR "$ENV{MENDOZA_AGILITY_SDK_DIR}")
endif()
if(MENDOZA_AGILITY_SDK_DIR AND EXISTS "${MENDOZA_AGILITY_SDK_DIR}/D3D12Core.dll")
    set(MENDOZA_AGILITY_DLLS "${MENDOZA_AGILITY_SDK_DIR}/D3D12Core.dll")
    if(EXISTS "${MENDOZA_AGILITY_SDK_DIR}/d3d12SDKLayers.dll")
        list(APPEND MENDOZA_AGILITY_DLLS "${MENDOZA_AGILITY_SDK_DIR}/d3d12SDKLayers.dll")
    endif()
    add_custom_command(TARGET mendoza_gtavi POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/bin/D3D12"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${MENDOZA_AGILITY_DLLS}
            "${CMAKE_BINARY_DIR}/bin/D3D12/"
        COMMENT "Deploying DirectX 12 Agility SDK DLLs to bin/D3D12/"
    )
    if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        add_custom_command(TARGET mendoza_gtavi POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/D3D12"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${MENDOZA_AGILITY_DLLS}
                "${CMAKE_SOURCE_DIR}/D3D12/"
            COMMENT "Deploying DirectX 12 Agility SDK DLLs to repo root D3D12/"
        )
    endif()
    message(STATUS "Mendoza Agility SDK: ${MENDOZA_AGILITY_SDK_DIR}")
else()
    message(STATUS "Mendoza Agility SDK: not configured (pass -DMENDOZA_AGILITY_SDK_DIR=<dir> to bundle D3D12Core.dll)")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    add_custom_command(TARGET mendoza_launcher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:mendoza_launcher>"
            $<TARGET_RUNTIME_DLLS:mendoza_launcher>
            "${CMAKE_SOURCE_DIR}/"
        COMMAND_EXPAND_LISTS
        COMMENT "Deploying mendoza_launcher.exe and runtime DLLs to repo root"
    )
    file(GLOB MENDOZA_FFMPEG_RUNTIME_DLLS
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/avcodec-*.dll"
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/avutil-*.dll"
    )
    add_custom_command(TARGET mendoza_gtavi POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:mendoza_gtavi>"
            $<TARGET_RUNTIME_DLLS:mendoza_gtavi>
            ${MENDOZA_FFMPEG_RUNTIME_DLLS}
            "${CMAKE_SOURCE_DIR}/"
        COMMAND_EXPAND_LISTS
        COMMENT "Deploying mendoza_gtavi.dll and runtime DLLs to repo root"
    )
    add_custom_command(TARGET mendoza_shader_precompile POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:mendoza_shader_precompile>"
            $<TARGET_RUNTIME_DLLS:mendoza_shader_precompile>
            "${CMAKE_SOURCE_DIR}/"
        COMMAND_EXPAND_LISTS
        COMMENT "Deploying mendoza_shader_precompile.exe to repo root"
    )
endif()

message(STATUS "")
message(STATUS "╔══════════════════════════════════════════════════════════╗")
message(STATUS "║       Mendoza | GTA VI — DX12 Build Configuration       ║")
message(STATUS "╠══════════════════════════════════════════════════════════╣")
message(STATUS "║  C++ Standard:  ${CMAKE_CXX_STANDARD}")
message(STATUS "║  Build Type:    ${CMAKE_BUILD_TYPE}")
message(STATUS "║  Compiler:      ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "║  Generator:     ${CMAKE_GENERATOR}")
message(STATUS "╚══════════════════════════════════════════════════════════╝")
message(STATUS "")
