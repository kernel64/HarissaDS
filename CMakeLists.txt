# HarissaDS - host builds (Windows MSVC, Linux gcc, big-endian PowerPC cross
# build run under qemu-ppc64). The Xbox 360 build uses the Visual Studio 2010
# project in platform/xbox360 instead.
cmake_minimum_required(VERSION 3.16)
project(HarissaDS C CXX)

file(READ "${CMAKE_SOURCE_DIR}/VERSION" HDS_VERSION_RAW)
string(STRIP "${HDS_VERSION_RAW}" HDS_VERSION)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/wd4100;/wd4127>" /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  # -fwrapv: the ARM cores rely on wrapping signed arithmetic.
  # -ffp-contract=off: no fused multiply-add, so x86 and PowerPC builds agree.
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -fwrapv -ffp-contract=off)
endif()

# ---- zlib (inflate only; Z_SOLO: no gz* file functions) ----
set(HDS_ZLIB_SOURCES adler32.c crc32.c inffast.c inflate.c inftrees.c zutil.c)
list(TRANSFORM HDS_ZLIB_SOURCES PREPEND "${CMAKE_SOURCE_DIR}/third_party/zlib/")
add_library(hdszlib STATIC ${HDS_ZLIB_SOURCES})
target_compile_definitions(hdszlib PUBLIC Z_SOLO)
if(MSVC)
  target_compile_options(hdszlib PRIVATE /W0)
else()
  target_compile_options(hdszlib PRIVATE -w)
endif()

# ---- Portable core ----
file(GLOB_RECURSE HDS_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/core/*.cpp")
add_library(hdscore STATIC ${HDS_CORE_SOURCES})
target_compile_definitions(hdscore PUBLIC HDS_VERSION=${HDS_VERSION})
target_link_libraries(hdscore PUBLIC hdszlib)

# ---- Unit tests (linked into every runner) ----
file(GLOB HDS_UNIT_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tests/unit/*.cpp")

# ---- Reference framework (tests/ref: comparisons with the oracle; hdstest --ref-*) ----
file(GLOB HDS_REF_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tests/ref/*.cpp")

# ---- Headless runner ----
file(GLOB HDS_HOST_EXTRA CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/platform/host/hds_*.cpp")
add_executable(hdstest platform/host/hdstest.cpp platform/host/png_write.cpp ${HDS_HOST_EXTRA} ${HDS_UNIT_SOURCES} ${HDS_REF_SOURCES})
target_link_libraries(hdstest PRIVATE hdscore)
if(NOT WIN32)
  # hds_thread_host.cpp: pthreads (3D rasterizer worker)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
  target_link_libraries(hdstest PRIVATE Threads::Threads)
endif()

enable_testing()
add_test(NAME unit COMMAND hdstest --unit)
