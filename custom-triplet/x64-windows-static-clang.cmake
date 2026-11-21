set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_KEEP_ENV_VARS PATH)

# 显式设置 VCPKG_COMMAND，确保 vcpkg_find_acquire_program 在 download mode 下能找到 vcpkg.exe
get_filename_component(_VCPKG_DIR "${CMAKE_CURRENT_LIST_DIR}/../third_party/vcpkg" ABSOLUTE)
if(EXISTS "${_VCPKG_DIR}/vcpkg.exe")
    set(ENV{VCPKG_COMMAND} "${_VCPKG_DIR}/vcpkg.exe")
endif()

# Adaptive Toolchain Discovery
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/AdaptiveToolchain.cmake")
adaptive_inject_env()

if(ADAPTIVE_NINJA)
    set(VCPKG_MAKE_PROGRAM "${ADAPTIVE_NINJA}")
endif()

if(ADAPTIVE_NASM)
    set(VCPKG_NASM "${ADAPTIVE_NASM}")
endif()

# Toolchain paths
set(VCPKG_C_COMPILER "${ADAPTIVE_CLANG_CL}")
set(VCPKG_CXX_COMPILER "${ADAPTIVE_CLANG_CL}")
set(VCPKG_LINKER "${ADAPTIVE_LLD_LINK}")
set(VCPKG_AR "${ADAPTIVE_LLVM_LIB}")

# Common flags (Clang-cl style)
set(COMMON_FLAGS "/DWIN32 /D_WINDOWS /W3 /utf-8 /Gw")
set(VCPKG_C_FLAGS "${COMMON_FLAGS}")
set(VCPKG_CXX_FLAGS "${COMMON_FLAGS}")

# [SIMD FIX] -march=native is disabled here because libjxl/highway 
# fails to dispatch correctly when forced at the global level in CI-like environments.
# Individual ports should handle their SIMD targeting.

# Release optimization: Max speed + ThinLTO
# 1. Compiler flags need /clang:-fuse-ld=lld for driver-led linking (Meson)
# 2. Linker flags MUST be pure lld-link flags
# 3. /GR- (Disable RTTI), /EHs-c- (Disable Exceptions), -fno-ident (Reduce bloat)
set(COMPILER_LTO_FLAGS "-flto /clang:-fuse-ld=lld /clang:-fno-ident")
set(VCPKG_C_FLAGS_RELEASE "/O2 /Oi /Ob2 ${COMPILER_LTO_FLAGS} /DNDEBUG -DHWY_BASELINE_TARGETS=0x800 -DHWY_DISABLED_TARGETS=0x7080")
set(VCPKG_CXX_FLAGS_RELEASE "/O2 /Oi /Ob2 ${COMPILER_LTO_FLAGS} /DNDEBUG -DHWY_BASELINE_TARGETS=0x800 -DHWY_DISABLED_TARGETS=0x7080")

# LibRaw and boost compiled libs require exceptions and RTTI. Disable for others to save size.
if(NOT PORT STREQUAL "libraw" AND NOT PORT MATCHES "^boost-" AND NOT PORT STREQUAL "libdxfrw")
    string(APPEND VCPKG_C_FLAGS_RELEASE " /GR- /EHs-c-")
    string(APPEND VCPKG_CXX_FLAGS_RELEASE " /GR- /EHs-c-")
endif()

# Pure Linker flags for lld-link
set(VCPKG_LINKER_FLAGS_RELEASE "/OPT:REF /OPT:ICF /opt:lldltojobs=all")

# Force internal CMake calls within vcpkg to use Clang-cl toolchain and LOCK identification
set(VCPKG_CMAKE_CONFIGURE_OPTIONS 
    "-DCMAKE_C_COMPILER=${ADAPTIVE_CLANG_CL}"
    "-DCMAKE_CXX_COMPILER=${ADAPTIVE_CLANG_CL}"
    "-DCMAKE_LINKER=${ADAPTIVE_LLD_LINK}"
    "-DCMAKE_AR=${ADAPTIVE_LLVM_LIB}"
    "-DCMAKE_RC_COMPILER=${ADAPTIVE_LLVM_RC}"
    # [中文路径] 显式指定 NASM 为项目 shim:NASM 2.16 无法打开非 ASCII 目录文件,
    # 且 CMake 会把 C 编译器目录(LLVM bin 自带 nasm)作为 HINTS 优先于 PATH。
    # shim 透明代理,把含非 ASCII 的参数改写到别名盘符 T:(subst T: -> 项目根)。
    "-DCMAKE_ASM_NASM_COMPILER=T:/tools/nasm_shim/nasm.exe"
    "-DCMAKE_C_COMPILER_FRONTEND_VARIANT=MSVC"
    "-DCMAKE_CXX_COMPILER_FRONTEND_VARIANT=MSVC"
    "-DJPEGXL_ENABLE_ENC=OFF"
    "-DJPEGXL_ENABLE_BENCHMARK=OFF"
    "-DJPEGXL_ENABLE_EXAMPLES=OFF"
    "-DLIBRAW_NO_JASPER=ON"
    "-DWEBP_BUILD_ENCODER=OFF"
    "-DWEBP_BUILD_CWEBP=OFF"
    "-DWEBP_BUILD_GIF2WEBP=OFF"
    "-DWEBP_BUILD_IMG2WEBP=OFF"
    "-DWEBP_BUILD_EXTRAS=OFF"
    "-DBROTLI_DISABLE_ENCODER=ON"
    "-DZLIB_GZFILEOP=OFF"
    "-DZLIB_ENABLE_TESTS=OFF"
    "-DHWY_BASELINE_TARGETS=0x800"
    "-DHWY_DISABLED_TARGETS=0x7080"
)

# Per-port optimization overrides
if(PORT STREQUAL "zlib-ng" OR PORT STREQUAL "highway")
    string(APPEND VCPKG_C_FLAGS_RELEASE " /fp:fast")
    string(APPEND VCPKG_CXX_FLAGS_RELEASE " /fp:fast")
endif()

set(ZLIB_COMPAT ON)

# [FreeType Fix] vcpkg 默认设置 CMAKE_RC_FLAGS="/c65001 /DWIN32"，
# 但 /c65001 会被 clang-cl 误判为文件路径。覆盖为仅 /DWIN32。
set(VCPKG_CMAKE_CONFIGURE_OPTIONS "${VCPKG_CMAKE_CONFIGURE_OPTIONS}"
    "-DCMAKE_RC_FLAGS=/DWIN32"
)
