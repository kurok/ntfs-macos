# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-00: daemon library. Every .c file in this directory except main.c is
# collected by the glob, so a later task adds a source file without editing
# this file (docs/AGENT_TASKS.md, ownership table). CONFIGURE_DEPENDS makes
# the build re-run CMake when a file is added or removed.
#
# main.c is the program ntfsmacd (T-M4-08), which is built on macOS only (last
# lines of this file). It gets Disk Arbitration and CoreFoundation through the
# library.

file(GLOB NTFSMAC_DAEMON_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.c)
list(FILTER NTFSMAC_DAEMON_SOURCES EXCLUDE REGEX "/main\\.c$")

# T-M7-167: the product version, for include/ntfsmac/version.h
set_source_files_properties(ctl.c PROPERTIES COMPILE_DEFINITIONS NTFSMAC_VERSION=${PROJECT_VERSION})

find_package(Threads REQUIRED) # spawn.c (T-M4-01) uses a mutex around fork

add_library(ntfsmac_daemon STATIC ${NTFSMAC_DAEMON_SOURCES})
target_include_directories(ntfsmac_daemon PUBLIC ${PROJECT_SOURCE_DIR}/include
                           ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ntfsmac_daemon PUBLIC
  ntfsmac_policy ntfsmac_journal ntfsmac_sanitize ntfsmac_worker_options Threads::Threads)
target_link_libraries(ntfsmac_daemon PRIVATE ntfsmac_options)
# T-M7-59: da.c normalises paths with a supplementary code point by the probe's NFC tables. Only
# the normaliser (src/probe/nfc.c, nfc_utf8.c), never the probe's binary or its CLI. PRIVATE: the
# include directory of src/probe is not passed on to the daemon's users.
target_link_libraries(ntfsmac_daemon PRIVATE ntfsmac_nfc)

# T-M4-06: test seams of the spawn module (spawn_config.h): another sandbox directory or tool,
# no sandbox at all, a hook after argv_check(). They are on for the build that runs the tests and
# off for the build that ships (preset `product`), so a shipped daemon cannot start a child
# without the sandbox. The definition is PUBLIC: the tests include spawn_config.h and must see the
# same struct as the library.
option(NTFSMAC_TEST_SEAMS "Compile the test seams of the spawn module in" ON)
if(NTFSMAC_TEST_SEAMS)
  target_compile_definitions(ntfsmac_daemon PUBLIC NTFSMAC_TEST_SEAMS)
endif()

# T-M4-14: check 4 of ADR-019 has two implementations behind one function (ctl_peer.c). U17
# (2026-11-17, macOS 27.2 VM, tests/results/evidence/m4-14/u17_password.txt) showed that a password
# grant of the CLI does not satisfy the daemon's AuthorizationCopyRights (-60007), so the default
# is the fallback: journal_clear and repair are accepted only from a root peer (sudo ntfsmac ...);
# checks 1 to 3 still apply. OFF builds the external-form design, kept for a later macOS that
# allows it. The daemon may also choose at run time (ntfsmac_ctl_env.authz, set by main.c only).
option(NTFSMAC_AUTHZ_FALLBACK_ROOT "Check 4 of ADR-019: accept a root peer instead of the authorization form" ON)
if(NTFSMAC_AUTHZ_FALLBACK_ROOT)
  target_compile_definitions(ntfsmac_daemon PUBLIC NTFSMAC_CTL_AUTHZ_FALLBACK_ROOT=1)
endif()

# da.c (T-M4-02) is the only file here that uses Disk Arbitration.
# T-M7-98: media_below.c reads the I/O Registry (IOKit).
# T-M4-04: ctl_sys.c uses code signing and Authorization Services (Security).
if(APPLE)
  target_link_libraries(ntfsmac_daemon PUBLIC
    "-framework DiskArbitration" "-framework Security" "-framework CoreFoundation" "-framework IOKit")
endif()

# No test for the file: without main.c the configure step must fail, not leave the daemon out.
if(APPLE)
  add_executable(ntfsmacd main.c)
  target_link_libraries(ntfsmacd PRIVATE ntfsmac_daemon ntfsmac_options)
endif()
