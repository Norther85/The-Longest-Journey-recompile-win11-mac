# The Mac's programs: tlj and, over the Polish release's lift, tlj-pl. The
# Windows build is ../../CMakeLists.txt; build.command, at the top of the
# repository, runs this one.
#
#   cmake -S tlj-recomp/src/posix -B tlj-recomp/build-mac -G Ninja
#   ninja -C tlj-recomp/build-mac
#
# Needs Apple's command line tools and, from Homebrew, cmake ninja pkg-config
# sdl2 sdl2_ttf ffmpeg.
cmake_minimum_required(VERSION 3.20)
project(tlj_mac C)

set(RECOMP "${CMAKE_SOURCE_DIR}/../recomp" CACHE PATH "the folder with gen-mac and gen-mac-pl (run_lift.py)")
set(PCRECOMP "${CMAKE_SOURCE_DIR}/../../../pcrecomp" CACHE PATH "the pcrecomp toolkit")
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_C_FLAGS_RELEASE "-O2")

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL REQUIRED sdl2 SDL2_ttf)
pkg_check_modules(FFMPEG REQUIRED libavformat libavcodec libavutil libswresample)

# Everything is compiled with the same definitions: they say where the guest's
# memory is and what a register is, so a file built without one of them reads
# other registers than the rest.
#   RECOMP_MEM_BASE       the guest's 4 GB, at a fixed place of this process
#   RECOMP_LOCAL_REGS     guest registers in C locals inside a function
#   RECOMP_X87_*          the x87 stack as a ring, its top in a local
#   RECOMP_RESOLVE_CACHE  indirect calls: the last targets looked up
set(DEFS RECOMP_RETADDR=0u RECOMP_MEM_BASE=0x100000000000ull RECOMP_LOCAL_REGS RECOMP_X87_RING RECOMP_X87_LOCAL
         RECOMP_RESOLVE_CACHE=4096 HLE_WITH_FFMPEG)
# The guest's arithmetic wraps, its pointers alias, and its sums are rounded
# one operation at a time (no fused multiply-add). setjmp without the signal
# mask: the lifted code sets one for every C++ try block it enters.
set(FLAGS -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-omit-frame-pointer -Dsetjmp=_setjmp -Dlongjmp=_longjmp)

set(HLE ${PCRECOMP}/runtime/win32hle)
set(TOOLKIT advapi32 bink d3d d3d_raster ddraw dinput dsound gdi32 gdidc guest_mem hle_path host host_lite kernel32
            kernel32_crt kernel32_ext lz32 module mss ole32 pe_loader present screen storage user32 winmm wsock32)
list(TRANSFORM TOOLKIT PREPEND ${HLE}/)
list(TRANSFORM TOOLKIT APPEND .c)
if(APPLE)
  enable_language(OBJC)
  list(APPEND TOOLKIT ${HLE}/d3d_metal.m)
  set(MAC macmenu.m)
  set_source_files_properties(macmenu.m PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif()

function(tlj_host target gen)
  file(GLOB_RECURSE lifted CONFIGURE_DEPENDS "${gen}/*.c")
  add_executable(${target} host.c modules.c crt.c cxxrt.c eh.c winmore.c smack.c ${MAC}
                 ${TOOLKIT} ${lifted})
  set_source_files_properties(${lifted} ${TOOLKIT} PROPERTIES COMPILE_OPTIONS -w)
  target_compile_definitions(${target} PRIVATE ${DEFS})
  target_compile_options(${target} PRIVATE ${FLAGS} ${SDL_CFLAGS_OTHER} ${FFMPEG_CFLAGS_OTHER})
  target_include_directories(${target} PRIVATE ${gen} ${HLE} ${PCRECOMP}/runtime/recomp32 ${PCRECOMP}/runtime)
  target_include_directories(${target} SYSTEM PRIVATE ${SDL_INCLUDE_DIRS} ${FFMPEG_INCLUDE_DIRS})
  target_link_directories(${target} PRIVATE ${SDL_LIBRARY_DIRS} ${FFMPEG_LIBRARY_DIRS})
  target_link_libraries(${target} PRIVATE ${SDL_LIBRARIES} ${FFMPEG_LIBRARIES} m pthread)
  if(APPLE)
    target_link_libraries(${target} PRIVATE "-framework Cocoa" "-framework Metal" "-framework Foundation" "-framework CoreFoundation" "-framework QuartzCore")
    target_link_options(${target} PRIVATE -Wl,-stack_size,0x4000000)   # the game runs on the first thread
    target_link_options(${target} PRIVATE -Wl,-headerpad_max_install_names)   # tools/mac_app.py renames the libraries
  endif()
endfunction()

if(EXISTS ${RECOMP}/gen-mac/recomp_dispatch.c)
  tlj_host(tlj ${RECOMP}/gen-mac)
endif()
if(EXISTS ${RECOMP}/gen-mac-pl/recomp_dispatch.c)
  tlj_host(tlj-pl ${RECOMP}/gen-mac-pl)
  target_compile_definitions(tlj-pl PRIVATE TLJ_PL)
endif()
if(NOT TARGET tlj AND NOT TARGET tlj-pl)
  message(FATAL_ERROR "${RECOMP} has no gen-mac: run the lift first (build.command does)")
endif()
