# =============================================================================
# The Longest Journey - static recompilation host (32-bit, MSVC x86)
#
#   py -3 tools/rebase.py && py -3 tools/catalog.py && py -3 run_lift.py
#   build.cmd                # vcvarsall amd64_x86 + CMake + Ninja -> build/tlj.exe
#   build\tlj.exe            # dry run
# =============================================================================
cmake_minimum_required(VERSION 3.20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(tlj C)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: use build.cmd (vcvarsall amd64_x86)")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
# The lifted C at /O2: at the toolkit's default /Od the first scene fell from 20
# frames a second to 9 on a slow core. The whole build takes 20 s.
option(PCRECOMP_GEN_OPT "optimise the generated C" ON)
include(${PCRECOMP}/cmake/pcrecomp_gen.cmake)
include(${PCRECOMP}/cmake/pcrecomp_present.cmake)

option(TLJ_TRACE "record a ring buffer of lifted function entries" OFF)
if(TLJ_TRACE)
  add_compile_definitions(RECOMP_TRACE=1)
endif()
if(EXISTS ${CMAKE_SOURCE_DIR}/work/tlj.rc)
  enable_language(RC)
endif()

# One program per language: the Polish release has engine DLLs of its own
# (TLJ_LANG=pl for the tools). Each is built when its lift is there.
function(tlj_host target gen)
add_executable(${target}
  src/runtime/host.c
  ${PCRECOMP}/runtime/native32/native32.c
  ${PCRECOMP}/runtime/native32/modules32.c
  ${PCRECOMP}/runtime/recomp32/image_loader.c
  ${PCRECOMP}/runtime/recomp32/recomp_trace.c
)
pcrecomp_gen_sources(${target} DIR ${CMAKE_SOURCE_DIR}/${gen})
pcrecomp_present(${target})       # the window: scaling, F11, the ini
target_include_directories(${target} PRIVATE
  src/runtime ${gen} ${PCRECOMP}/runtime ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(${target} PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
                             RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
# Linked high and not relocatable, so the guest's 0x00400000 and
# 0x10000000-0x1060E000 are free. /NXCOMPAT is load-bearing: a native call into
# guest code faults, and that fault is the callback trampoline. The small
# /STACK keeps the first stack below 0x00400000 (host.c).
target_link_options(${target} PRIVATE /BASE:0x60000000 /FIXED:NO /DYNAMICBASE:NO
                         /NXCOMPAT /LARGEADDRESSAWARE /STACK:0x40000 /MANIFESTUAC:NO /MAP)
set_source_files_properties(src/runtime/host.c PROPERTIES COMPILE_OPTIONS "/W3")
target_link_libraries(${target} PRIVATE user32 gdi32 kernel32 winmm advapi32 ole32 dxguid dbghelp)
if(EXISTS ${CMAKE_SOURCE_DIR}/work/tlj.rc)   # the game's own icon (tools/resources.py)
  target_sources(${target} PRIVATE work/tlj.rc)
endif()
endfunction()

if(EXISTS ${CMAKE_SOURCE_DIR}/src/recomp/gen/recomp_dispatch.c)
  tlj_host(tlj src/recomp/gen)
endif()
if(EXISTS ${CMAKE_SOURCE_DIR}/src/recomp/gen-pl/recomp_dispatch.c)
  tlj_host(tlj-pl src/recomp/gen-pl)
  target_compile_definitions(tlj-pl PRIVATE TLJ_PL)
endif()
