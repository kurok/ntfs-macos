# SPDX-License-Identifier: GPL-2.0-or-later
#
# Defines the INTERFACE target ntfsmac_options. Link it PRIVATE into every
# project target; it carries warnings, hardening and sanitizer flags.
# Third-party code (third_party/) must NOT link it, so -Werror never applies
# to upstream sources.

include(CheckCCompilerFlag)

add_library(ntfsmac_options INTERFACE)

target_compile_options(ntfsmac_options INTERFACE -Wall -Wextra -Werror)

# Strict C17 (CMAKE_C_EXTENSIONS OFF) makes glibc hide POSIX.1-2008 and BSD declarations
# (S_ISSOCK, fstatat, gmtime_r, pread, strnlen, O_CLOEXEC, clock_gettime, ...) that the daemon
# sources use; macOS shows them by default. Files that define it themselves guard with #ifndef.
if(NTFSMAC_PLATFORM_LINUX)
  target_compile_definitions(ntfsmac_options INTERFACE _DEFAULT_SOURCE)
endif()

# Hardening (docs/ARCHITECTURE.md section 6).
check_c_compiler_flag(-fstack-protector-strong NTFSMAC_HAVE_STACK_PROTECTOR_STRONG)
if(NTFSMAC_HAVE_STACK_PROTECTOR_STRONG)
  target_compile_options(ntfsmac_options INTERFACE -fstack-protector-strong)
endif()

check_c_compiler_flag(-ftrivial-auto-var-init=zero NTFSMAC_HAVE_AUTO_VAR_INIT)
if(NTFSMAC_HAVE_AUTO_VAR_INIT)
  target_compile_options(ntfsmac_options INTERFACE -ftrivial-auto-var-init=zero)
endif()

# _FORTIFY_SOURCE needs optimisation and conflicts with sanitizer runtimes.
if(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$" AND NOT NTFSMAC_SANITIZE)
  target_compile_options(ntfsmac_options INTERFACE -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2)
endif()

if(NTFSMAC_SANITIZE)
  target_compile_options(ntfsmac_options INTERFACE
    -fsanitize=${NTFSMAC_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(ntfsmac_options INTERFACE -fsanitize=${NTFSMAC_SANITIZE})
  message(STATUS "Sanitizers: ${NTFSMAC_SANITIZE}")
endif()

# Test coverage (T-M7-120): the counters that scripts/coverage.sh reads. On this target and not in the global C flags:
# the stand-in spawn_stub checks the state of its own process and must stay without them. Atomic, because threads that
# count at the same time would lose counts. coverage_fork.c gives each child of fork() counters of its own.
option(NTFSMAC_COVERAGE "Count the source lines that a program runs (macOS, clang; see scripts/coverage.sh)" OFF)
if(NTFSMAC_COVERAGE)
  if(NOT APPLE OR NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "NTFSMAC_COVERAGE needs macOS and clang, not ${CMAKE_SYSTEM_NAME} and ${CMAKE_C_COMPILER_ID}")
  endif()
  add_library(ntfsmac_coverage_fork OBJECT ${CMAKE_CURRENT_LIST_DIR}/coverage_fork.c)
  target_compile_options(ntfsmac_coverage_fork PRIVATE -Wall -Wextra -Werror)
  target_compile_options(ntfsmac_options INTERFACE
    -fprofile-instr-generate -fcoverage-mapping -fprofile-update=atomic)
  target_link_options(ntfsmac_options INTERFACE -fprofile-instr-generate)
  target_link_libraries(ntfsmac_options INTERFACE $<TARGET_OBJECTS:ntfsmac_coverage_fork>)
  message(STATUS "Coverage: on")
endif()
