# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-01: tests of the spawn module (U-SPN-*). spawn_stub is a stand-in for the
# probe, volmark and the worker; its behaviour is chosen by the base name of
# the path it is started under (the test makes one symlink per behaviour).

# check.h, the CHECK and REQUIRE macros of the unit tests
include_directories(${PROJECT_SOURCE_DIR}/tests/common)

# Issue 1 (audit M4 F-02): which holder of the device the sweep may kill, with a fake holder list
# (U-HLD-*). Pure code, so no test seams are needed.
add_executable(test_holder test_holder.c)
target_link_libraries(test_holder PRIVATE ntfsmac_daemon ntfsmac_options)
# U-SPN-51 (T-M7-79) compares the time limit of the device check with the number in ARCHITECTURE.md.
add_test(NAME daemon.spawn_holder COMMAND test_holder ${PROJECT_SOURCE_DIR}/integration/sandbox
         ${PROJECT_SOURCE_DIR}/docs/ARCHITECTURE.md)

# Issue 2 (audit M4 F-03, ADR-012): the grammar of the usermapping file and the decision whether
# `usermapping=` may be enabled (U-UMP-01..06, pure), and the daemon's reading and re-check of the
# file on real files in a scratch directory (U-UMP-10..17). Neither needs the test seams.
add_executable(test_usermap test_usermap.c)
target_link_libraries(test_usermap PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.usermap COMMAND test_usermap)

add_executable(test_usermap_file test_usermap_file.c)
target_link_libraries(test_usermap_file PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.usermap_file COMMAND test_usermap_file ${CMAKE_CURRENT_BINARY_DIR}/usermap_scratch)

# U-SPN-46 (M7-F04, T-M7-64): every posix_spawn() in src/daemon passes attributes with
# POSIX_SPAWN_CLOEXEC_DEFAULT; the second test runs the lint on mutated copies. No seams needed.
add_test(NAME daemon.spawn_flags_lint COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/spawn_flags_lint.sh
         ${PROJECT_SOURCE_DIR}/src/daemon)
add_test(NAME daemon.spawn_flags_lint_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/spawn_flags_lint_test.sh
         ${CMAKE_CURRENT_SOURCE_DIR}/spawn_flags_lint.sh ${PROJECT_SOURCE_DIR}/src/daemon)
set_tests_properties(daemon.spawn_flags_lint daemon.spawn_flags_lint_mutants PROPERTIES LABELS scripts)

# U-SPN-59 (T-M7-96): kill_guard.c takes the place of kill() and killpg() in the tests of the child code, the
# product code in them included, so that a fault cannot signal a process that the test did not start.
add_executable(test_kill_guard test_kill_guard.c kill_guard.c)
target_link_libraries(test_kill_guard PRIVATE ntfsmac_daemon ntfsmac_options ${CMAKE_DL_LIBS})
add_test(NAME daemon.kill_guard COMMAND test_kill_guard)

# The tests set the test seams of spawn_config.h, which a product build does not have
# (NTFSMAC_TEST_SEAMS=OFF, preset `product`); that build compiles the library and runs no spawn test.
if(NOT NTFSMAC_TEST_SEAMS)
  return()
endif()

# The stand-in checks the state of its own process (descriptors, signal handlers), which a
# sanitizer runtime changes, so it is built with the warning flags but without the sanitizers.
add_executable(spawn_stub spawn_stub.c)
target_compile_options(spawn_stub PRIVATE -Wall -Wextra -Werror)

# proc_hook.c takes the place of the system's functions that list processes (U-SPN-50, 53..55), wait_hook.c that of
# waitpid() and waitid() (U-SPN-62).
add_executable(test_spawn test_spawn.c proc_hook.c kill_guard.c wait_hook.c)
target_compile_definitions(test_spawn PRIVATE SPAWN_STUB_PATH="$<TARGET_FILE:spawn_stub>")
target_link_libraries(test_spawn PRIVATE ntfsmac_daemon ntfsmac_options ${CMAKE_DL_LIBS})
add_dependencies(test_spawn spawn_stub)
add_test(NAME daemon.spawn COMMAND test_spawn)
# Alone in a parallel run (T-M7-84): the cases measure how long a stop or a deadline takes, with upper limits of
# 2 to 4 s, and wait 2 s for the reports of the stand-in. Other tests on the same processors would use up that time.
# TIMEOUT: a wait without a limit of its own (T-M7-79) must end as a failure; the test needs about 60 s.
set_tests_properties(daemon.spawn PROPERTIES RUN_SERIAL TRUE TIMEOUT 600)

# T-M4-06: how the spawn module applies the sandbox profiles (U-SBX-01..07, 10..12), with a shell script
# in place of sandbox-exec, and the rules the profile files must keep (U-SBX-08). What the
# profiles allow and refuse is tested in a macOS guest (tests/integration/daemon/sandbox_vm.sh).
add_executable(test_sandbox test_sandbox.c kill_guard.c)
target_compile_definitions(test_sandbox PRIVATE SPAWN_STUB_PATH="$<TARGET_FILE:spawn_stub>")
target_link_libraries(test_sandbox PRIVATE ntfsmac_daemon ntfsmac_options ${CMAKE_DL_LIBS})
add_dependencies(test_sandbox spawn_stub)
add_test(NAME daemon.sandbox COMMAND test_sandbox)
add_test(NAME sandbox.profiles COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/sandbox_lint.sh
         ${PROJECT_SOURCE_DIR}/integration/sandbox)
# U-SBX-09: the lint is tested with mutated copies of the profiles.
add_test(NAME sandbox.lint_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/sandbox_lint_test.sh
         ${CMAKE_CURRENT_SOURCE_DIR}/sandbox_lint.sh ${PROJECT_SOURCE_DIR}/integration/sandbox)

# U-SBX-12: the test seams are not in spawn_config.h unless NTFSMAC_TEST_SEAMS is defined, so a build
# without it (preset `product`) cannot turn the sandbox off, point it at another tool or directory,
# or change the worker's vector. The first test must fail to compile; the second shows why.
add_test(NAME sandbox.seams_hidden
         COMMAND ${CMAKE_C_COMPILER} -fsyntax-only -I${PROJECT_SOURCE_DIR}/include
                 -I${PROJECT_SOURCE_DIR}/src/daemon ${CMAKE_CURRENT_SOURCE_DIR}/seam_leak.c)
set_tests_properties(sandbox.seams_hidden PROPERTIES WILL_FAIL TRUE)
add_test(NAME sandbox.seams_visible
         COMMAND ${CMAKE_C_COMPILER} -fsyntax-only -DNTFSMAC_TEST_SEAMS -I${PROJECT_SOURCE_DIR}/include
                 -I${PROJECT_SOURCE_DIR}/src/daemon ${CMAKE_CURRENT_SOURCE_DIR}/seam_leak.c)
# the compiler runs with options of its own here, so the build type cannot change the result
set_tests_properties(sandbox.profiles sandbox.lint_mutants sandbox.seams_hidden sandbox.seams_visible
                     PROPERTIES LABELS scripts)
