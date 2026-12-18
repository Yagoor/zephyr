# SPDX-License-Identifier: Apache-2.0

# macOS has no GNU host compiler (gcc is Apple clang, Mach-O only): use LLVM there.
if(CMAKE_HOST_APPLE AND NOT DEFINED TOOLCHAIN_VARIANT_COMPILER)
  set(TOOLCHAIN_VARIANT_COMPILER "llvm" CACHE STRING "compiler used by the toolchain variant" FORCE)
endif()

if(TOOLCHAIN_VARIANT_COMPILER STREQUAL "gnu" OR
    NOT DEFINED TOOLCHAIN_VARIANT_COMPILER)

  if(NOT DEFINED TOOLCHAIN_VARIANT_COMPILER)
    set(TOOLCHAIN_VARIANT_COMPILER "gnu" CACHE STRING "compiler used by the toolchain variant" FORCE)
  endif()

  include(${ZEPHYR_BASE}/cmake/toolchain/host/gnu/generic.cmake)

  set(TOOLCHAIN_KCONFIG_DIR ${ZEPHYR_BASE}/cmake/toolchain/host/gnu)
  set(TOOLCHAIN_HAS_NEWLIB OFF CACHE BOOL "True if toolchain supports newlib")
  set(TOOLCHAIN_HAS_GLIBCXX ON CACHE BOOL "True if toolchain supports libstdc++")
elseif(TOOLCHAIN_VARIANT_COMPILER STREQUAL "llvm")

  include(${ZEPHYR_BASE}/cmake/toolchain/host/llvm/generic.cmake)
  set(TOOLCHAIN_KCONFIG_DIR ${ZEPHYR_BASE}/cmake/toolchain/host/llvm)
endif()
