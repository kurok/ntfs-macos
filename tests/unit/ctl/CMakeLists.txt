# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-04: control socket and CLI tests (U-CTL-*). Host tests: fake system
# facts, no root, no signing, no authorization. The VM probe (ctl_vm_probe.c)
# is not a ctest: it needs root, the installed right and a signed client, and
# runs in a disposable macOS VM only (see its header). Tests link ntfsmac_cli,
# which brings the daemon library with it.

# check.h, the CHECK and REQUIRE macros of the unit tests
include_directories(${PROJECT_SOURCE_DIR}/tests/common)

foreach(t parse peer handle fuzz socket cli xpc replies setup automount)
  add_executable(ctl_${t} ctl_${t}.c)
  target_include_directories(ctl_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(ctl_${t} PRIVATE ntfsmac_cli ntfsmac_options)
  add_test(NAME ctl.${t} COMMAND ctl_${t})
endforeach()
# T-M7-167: the version that the replies and `ntfsmac --version` must give
foreach(t handle socket cli replies)
  target_compile_definitions(ctl_${t} PRIVATE NTFSMAC_TEST_VERSION="${PROJECT_VERSION}")
endforeach()
# U-CTL-CLI-11 (T-M7-141) compares the tables of this document with the words in the code
target_compile_definitions(ctl_cli PRIVATE NTFSMAC_REASONS_DOC="${PROJECT_SOURCE_DIR}/docs/REASONS.md")
# T-M7-172: the recorded replies that the daemon, the CLI and a later Mac app share
target_compile_definitions(ctl_replies PRIVATE NTFSMAC_REPLIES_DIR="${PROJECT_SOURCE_DIR}/tests/replies"
  NTFSMAC_REQUESTS_FILE="${PROJECT_SOURCE_DIR}/tests/requests/app.txt"
  NTFSMAC_ARCHITECTURE_DOC="${PROJECT_SOURCE_DIR}/docs/ARCHITECTURE.md")
# the library brings code that calls kill(): kill_guard.c takes its place (U-SPN-59)
target_sources(ctl_replies PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn/kill_guard.c)
target_include_directories(ctl_replies PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn)
target_link_libraries(ctl_replies PRIVATE ${CMAKE_DL_LIBS})
# U-CTL-SET-05, -06 (T-M7-180): the table of the setup conditions, and the values that the package has too
target_compile_definitions(ctl_setup PRIVATE NTFSMAC_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
set_tests_properties(ctl.socket PROPERTIES TIMEOUT 60)
set_tests_properties(ctl.fuzz PROPERTIES TIMEOUT 120)
add_test(NAME ctl.no_fd_passing_lint COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/no_fd_passing_lint.sh ${PROJECT_SOURCE_DIR}/src)
set_tests_properties(ctl.no_fd_passing_lint PROPERTIES LABELS scripts)

# VM-only probe (not a test): see ctl_vm_probe.c and vm/u17.sh.
if(APPLE)
  add_executable(ctl_vm_probe ctl_vm_probe.c)
  target_include_directories(ctl_vm_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(ctl_vm_probe PRIVATE ntfsmac_cli ntfsmac_options)
endif()
