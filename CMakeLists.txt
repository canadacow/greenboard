cmake_minimum_required(VERSION 3.25)
project(bench VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(spdlog CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(zydis CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(cereal CONFIG REQUIRED)
find_path(MINIAUDIO_INCLUDE_DIRS "miniaudio.h")

# Performance: AVX2, aggressive inlining, whole program optimization
if(MSVC)
    add_compile_options(/arch:AVX2 /GL /Ob3 /GS- /Gw /Gy)
    add_link_options(/LTCG)
else()
    add_compile_options(-mavx2 -flto)
    add_link_options(-flto)
endif()

# Native File Dialog (lightweight OS file picker)
add_library(nfd STATIC
    third-party/nativefiledialog/src/nfd_common.c
    third-party/nativefiledialog/src/nfd_win.cpp)
target_include_directories(nfd PUBLIC third-party/nativefiledialog/src/include)
target_link_libraries(nfd PRIVATE ole32 uuid shell32)

# Execution trace recorder for offline reverse engineering (CFG + write log +
# port reads). Adds a predicted-not-taken null check per instruction and per
# memory write when ON; compiles out entirely when OFF.
option(BENCH_CFG_TRACE "Record execution trace (CFG, memory writes, port reads)" OFF)

# Collect all headers so they appear in Visual Studio Solution Explorer
file(GLOB_RECURSE BENCH_HEADERS CONFIGURE_DEPENDS src/*.h)

add_executable(bench
    src/main.cpp
    src/core/signal.cpp
    src/core/component.cpp
    src/core/threaded_component.cpp
    src/core/fiber_component.cpp
    src/core/callback_component.cpp
    src/core/save_state.cpp
    src/host_platform/fiber_minicoro.cpp
    src/host_platform/thread_util_win32.cpp
    src/board/socket.cpp
    src/board/isa_slot.cpp
    src/board/passive.cpp
    src/board/brd_parser.cpp
    src/ic/ic_8284a.cpp
    src/ic/ic_8288.cpp
    src/ic/ic_8253.cpp
    src/ic/ic_74s175.cpp
    src/ic/ic_8259a.cpp
    src/ic/ic_8255a.cpp
    src/ic/ic_dip_switch.cpp
    src/ic/ic_8237a.cpp
    src/ic/ic_8088.cpp
    src/ic/ic_rom_8k.cpp
    src/ic/ic_rom_40k.cpp
    src/ic/ic_74s373.cpp
    src/ic/ic_74s245.cpp
    src/ic/ic_74s138.cpp
    src/ic/ic_74s20.cpp
    src/ic/ic_74s00.cpp
    src/ic/ic_74s04.cpp
    src/ic/ic_74s08.cpp
    src/ic/ic_74s244.cpp
    src/ic/ic_74s158.cpp
    src/ic/ic_td1.cpp
    src/ic/ic_74s74.cpp
    src/ic/ic_74s00_u81.cpp
    src/ic/ic_74ls02.cpp
    src/ic/ic_74ls30.cpp
    src/ic/ic_74ls32.cpp
    src/ic/ic_74ls670.cpp
    src/ic/ic_74s10.cpp
    src/ic/ic_dram_256k.cpp
    src/isa/isa_bus.cpp
    src/isa/isa_testcard.cpp
    src/isa/isa_fdc.cpp
    src/isa/isa_mda.cpp
    src/isa/isa_cga.cpp
    src/isa/isa_ega.cpp
    src/audio/pc_speaker.cpp
    src/audio/speaker_driver.cpp
    src/audio/cms_audio.cpp
    src/display/renderer.cpp
    src/display/mda_display.cpp
    src/display/cga_display.cpp
    src/display/ega_display.cpp
    src/display/board_view.cpp
    src/debug/cfg_tracer.cpp
    src/test/test_keyboard.cpp
    ${BENCH_HEADERS}
)

target_include_directories(bench PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(bench PRIVATE ${MINIAUDIO_INCLUDE_DIRS})
target_link_libraries(bench PRIVATE spdlog::spdlog fmt::fmt imgui::imgui Zydis::Zydis nlohmann_json::nlohmann_json cereal::cereal nfd d3d11 d2d1 dwrite dxgi d3dcompiler windowscodecs)
target_compile_definitions(bench PRIVATE
    PROJECT_ROOT="${CMAKE_SOURCE_DIR}"
    $<$<BOOL:${BENCH_CFG_TRACE}>:BENCH_CFG_TRACE=1>
)

# Organize source files into VS filters matching directory structure
source_group(TREE ${CMAKE_SOURCE_DIR}/src PREFIX "Source Files" FILES ${BENCH_HEADERS})

# Pin validation: runtime checks that every read/write matches declared direction.
# Disable for release builds.
#add_compile_definitions(BENCH_PIN_VALIDATION)

# Set working directory to project root so relative paths (e.g. assets/) resolve correctly.
set_target_properties(bench PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

# 8088 test bench -- isolated CPU instruction tests.
# The same sources build two executables:
#   test_8088       -- instruction tests followed by the benchmark
#   bench_8088      -- benchmark only (no instruction tests)
set(TEST_8088_SOURCES
    src/test/test_8088.cpp
    src/core/signal.cpp
    src/core/component.cpp
    src/core/threaded_component.cpp
    src/core/fiber_component.cpp
    src/core/callback_component.cpp
    src/host_platform/fiber_minicoro.cpp
    src/host_platform/thread_util_win32.cpp
    src/board/socket.cpp
    src/board/isa_slot.cpp
    src/ic/ic_8088.cpp
    src/ic/ic_8288.cpp
    src/ic/ic_74s245.cpp
    src/ic/ic_8259a.cpp
    src/ic/ic_8284a.cpp
    src/ic/ic_74s373.cpp
    src/ic/ic_74s138.cpp
    src/ic/ic_74s20.cpp
    src/ic/ic_74s00.cpp
    src/ic/ic_74s04.cpp
    src/ic/ic_74s08.cpp
    src/ic/ic_74s244.cpp
    src/ic/ic_8237a.cpp
    src/ic/ic_74s158.cpp
    src/ic/ic_td1.cpp
    src/ic/ic_74s74.cpp
    src/ic/ic_74s175.cpp
    src/ic/ic_74s00_u81.cpp
    src/ic/ic_74ls30.cpp
    src/ic/ic_74ls670.cpp
    src/ic/ic_rom_8k.cpp
    src/ic/ic_rom_40k.cpp
    src/ic/ic_dram_256k.cpp
    src/ic/ic_74s10.cpp
    src/ic/ic_74ls02.cpp
    src/ic/ic_74ls32.cpp
    src/ic/ic_8253.cpp
    src/ic/ic_8255a.cpp
    src/ic/ic_dip_switch.cpp
    src/isa/isa_bus.cpp
    src/isa/isa_testcard.cpp
    src/isa/isa_fdc.cpp
    src/isa/isa_mda.cpp
    src/test/test_keyboard.cpp
    ${BENCH_HEADERS}
)

add_executable(test_8088 ${TEST_8088_SOURCES})
target_include_directories(test_8088 PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_8088 PRIVATE spdlog::spdlog fmt::fmt cereal::cereal)

# Benchmark-only build: skips the instruction test suite entirely and runs
# just the 64-bit increment benchmark. Same code, different gating.
add_executable(bench_8088 ${TEST_8088_SOURCES})
target_include_directories(bench_8088 PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(bench_8088 PRIVATE spdlog::spdlog fmt::fmt cereal::cereal)

# ---------- Compiled DAG ----------
# The scheduler compiles each plan ordering to straight-line code at
# runtime (src/core/cg_runtime.h): it writes a C++ file, runs this same
# compiler on it and loads the DLL. So each executable is told where the
# compiler environment is, which flags to use (a response file, so the DLL
# sees the same class layouts as the executable), and where to keep what
# it has compiled.
if(MSVC)
    # <VS>/VC/Tools/MSVC/<ver>/bin/Hostx64/x64/cl.exe -> <VS>/VC/Auxiliary/Build/vcvars64.bat
    cmake_path(SET CG_VC_DIR NORMALIZE "${CMAKE_CXX_COMPILER}/../../../../../../..")
    set(CG_VCVARS "${CG_VC_DIR}/Auxiliary/Build/vcvars64.bat")
    if(NOT EXISTS "${CG_VCVARS}")
        message(FATAL_ERROR "Compiled DAG: vcvars64.bat not found at ${CG_VCVARS}")
    endif()

    set(CG_FLAGS "/nologo /std:c++20 /utf-8 /EHsc /LD /arch:AVX2 /Ob3 /GS- /Gw /Gy\n")
    string(APPEND CG_FLAGS "$<IF:$<CONFIG:Debug>,/MDd /Od /D_DEBUG,/MD /O2 /DNDEBUG>\n")
    string(APPEND CG_FLAGS "/I\"${CMAKE_SOURCE_DIR}/src\"\n")
    foreach(dep spdlog::spdlog fmt::fmt cereal::cereal)
        get_target_property(dep_incs ${dep} INTERFACE_INCLUDE_DIRECTORIES)
        foreach(inc ${dep_incs})
            if(inc AND NOT inc MATCHES "\\$<")
                string(APPEND CG_FLAGS "/I\"${inc}\"\n")
            endif()
        endforeach()
        get_target_property(dep_defs ${dep} INTERFACE_COMPILE_DEFINITIONS)
        foreach(def ${dep_defs})
            if(def AND NOT def MATCHES "\\$<")
                string(APPEND CG_FLAGS "/D${def}\n")
            endif()
        endforeach()
    endforeach()
    if(BENCH_CFG_TRACE)
        string(APPEND CG_FLAGS "/DBENCH_CFG_TRACE=1\n")
    endif()

    foreach(tgt bench test_8088 bench_8088)
        set(CG_RSP "${CMAKE_BINARY_DIR}/cg/${tgt}_$<CONFIG>.rsp")
        # Chip logic that logs needs the same spdlog/fmt; cl hands .lib
        # inputs on to the linker.
        file(GENERATE OUTPUT "${CG_RSP}" CONTENT
            "${CG_FLAGS}\"$<TARGET_LINKER_FILE:spdlog::spdlog>\"\n\"$<TARGET_LINKER_FILE:fmt::fmt>\"\n")
        target_sources(${tgt} PRIVATE src/core/cg_runtime.cpp)
        target_compile_definitions(${tgt} PRIVATE
            CG_VCVARS="${CG_VCVARS}"
            CG_RSP="${CG_RSP}"
            CG_CACHE_DIR="${CMAKE_BINARY_DIR}/cg_cache/${tgt}_$<CONFIG>")
    endforeach()
endif()

# ---------- NASM assembler for test binaries ----------
find_program(NASM_EXECUTABLE nasm REQUIRED)
message(STATUS "Found NASM: ${NASM_EXECUTABLE}")

set(ASM_TEST_DIR ${CMAKE_SOURCE_DIR}/src/test/asm)
set(ASM_BIN_DIR  ${CMAKE_BINARY_DIR}/test_bins)
file(MAKE_DIRECTORY ${ASM_BIN_DIR})

file(GLOB ASM_SOURCES CONFIGURE_DEPENDS ${ASM_TEST_DIR}/*.asm)
set(ASM_BINS "")
foreach(asm_src ${ASM_SOURCES})
    get_filename_component(asm_name ${asm_src} NAME_WE)
    set(asm_bin ${ASM_BIN_DIR}/${asm_name}.bin)
    add_custom_command(
        OUTPUT  ${asm_bin}
        COMMAND ${NASM_EXECUTABLE} -f bin -o ${asm_bin} ${asm_src}
        DEPENDS ${asm_src}
        COMMENT "NASM: ${asm_name}.asm -> ${asm_name}.bin"
    )
    list(APPEND ASM_BINS ${asm_bin})
endforeach()

add_custom_target(asm_tests ALL DEPENDS ${ASM_BINS})
add_dependencies(test_8088 asm_tests)
add_dependencies(bench_8088 asm_tests)

# Pass bin directory to the test bench so it can find the assembled tests.
foreach(tgt test_8088 bench_8088)
    target_compile_definitions(${tgt} PRIVATE
        ASM_TEST_DIR="${ASM_BIN_DIR}"
        ASM_SRC_DIR="${ASM_TEST_DIR}"
        ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
        PROJECT_ROOT="${CMAKE_SOURCE_DIR}"
    )
endforeach()

# test_8088 runs the instruction tests then the benchmark;
# bench_8088 runs the benchmark alone.
target_compile_definitions(test_8088 PRIVATE RUN_TESTS RUN_BENCHMARK)
target_compile_definitions(bench_8088 PRIVATE RUN_BENCHMARK)

# Both need assets/ relative paths to resolve when launched from VS.
set_target_properties(test_8088 bench_8088 PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
