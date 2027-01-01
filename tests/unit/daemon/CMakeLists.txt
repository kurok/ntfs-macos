# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-00: daemon state machine and stub module tests (U-DMN-SM-*).

# check.h, the CHECK and REQUIRE macros of the unit tests
include_directories(${PROJECT_SOURCE_DIR}/tests/common)

foreach(t transitions invalid stubs)
  add_executable(statemachine_${t} statemachine_${t}.c)
  target_include_directories(statemachine_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(statemachine_${t} PRIVATE ntfsmac_daemon ntfsmac_options)
  add_test(NAME daemon.statemachine_${t} COMMAND statemachine_${t})
endforeach()

# T-M4-03: mount point and unmount modules. T-M4-13: session channel (errwatch). T-M7-116: the search
# for the processes that hold a volume (holders).
# T-M7-98: the rule for the eject of the whole disk (eject).
# T-M7-76: the result codes of volmark (volmark_result, and the table in session and privops).
foreach(t mountpoint unmount holders unmount_ev unmount_verify errwatch session mountwatch notify startup qbounded
        volreuse volmark_result eject)
  add_executable(${t}_test ${t}_test.c)
  target_include_directories(${t}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${t}_test PRIVATE ntfsmac_daemon ntfsmac_options)
  add_test(NAME daemon.${t} COMMAND ${t}_test)
endforeach()
# U-DMN-SES-20 (T-M7-117) makes a sync of the journal fail: the variant of the library with the test
# hooks. It comes before the plain one, which only ntfsmac_daemon brings, so the linker takes it.
target_link_libraries(session_test PRIVATE ntfsmac_journal_testhooks)
# proc_hook.c takes the place of the system's functions that list processes (U-DMN-HOLD-05, -06).
target_sources(holders_test PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn/proc_hook.c)
target_include_directories(holders_test PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn)
target_link_libraries(holders_test PRIVATE ${CMAKE_DL_LIBS})

# kill_guard.c takes the place of kill() in the tests that start and end a child with the daemon's code (U-SPN-59).
# volreuse starts none; the registry brings that code with it.
foreach(t mountpoint mountwatch notify unmount holders volreuse)
  target_sources(${t}_test PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn/kill_guard.c)
  target_include_directories(${t}_test PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn)
  target_link_libraries(${t}_test PRIVATE ${CMAKE_DL_LIBS})
endforeach()
# wait_hook.c takes the place of waitpid() and waitid() (U-SPN-62).
target_sources(mountwatch_test PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn/wait_hook.c)

# U-DMN-RD-* (T-M7-174): mount and unmount of one disk in main.c, which the test includes; macOS only, as the program.
# It sets the console user through a test seam, so the preset `product` has no such test.
if(APPLE AND NTFSMAC_TEST_SEAMS)
  add_executable(request_disk_test request_disk_test.c ${PROJECT_SOURCE_DIR}/tests/unit/spawn/kill_guard.c)
  target_include_directories(request_disk_test PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit/spawn)
  target_link_libraries(request_disk_test PRIVATE ntfsmac_daemon ntfsmac_options ${CMAKE_DL_LIBS})
  add_test(NAME daemon.request_disk COMMAND request_disk_test)
endif()

# T-M7-75, T-M7-121: check.h itself: test_kill(), which the unit tests use in place of kill(), CHECK and REQUIRE.
add_executable(check_test check_test.c)
target_include_directories(check_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(check_test PRIVATE ntfsmac_options)
add_test(NAME daemon.check_h COMMAND check_test)

# T-M4-14: the privileged operations; the CLI library for the text it shows for their replies (T-M7-76).
add_executable(privops_test privops_test.c)
target_include_directories(privops_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(privops_test PRIVATE ntfsmac_cli ntfsmac_daemon ntfsmac_options)
target_link_libraries(privops_test PRIVATE ntfsmac_journal_testhooks) # U-DMN-PRV-13, as for session_test above
add_test(NAME daemon.privops COMMAND privops_test)

# U-DMN-UM-11 (T-M7-80): main.c asks for a holder only where the answer is read.
add_test(NAME daemon.unmount_search_lint COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/unmount_search_lint.sh
         ${PROJECT_SOURCE_DIR}/src/daemon/main.c)
set_tests_properties(daemon.unmount_search_lint PROPERTIES LABELS scripts)

# U-DMN-OPT-01, -02 (T-M7-118): the options and the exit codes of the real program, which is built on macOS only. A
# product build must refuse the test options; scripts/ci-local.sh and scripts/test-all.sh run the test there too.
if(TARGET ntfsmacd)
  set(_product)
  if(NOT NTFSMAC_TEST_SEAMS)
    set(_product --product)
  endif()
  add_test(NAME daemon.options COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/options_test.sh ${_product} $<TARGET_FILE:ntfsmacd>)
  set_tests_properties(daemon.options PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()

# U-DMN-OPT-03 (T-M7-91): the options as options.c reads them.
add_executable(options_parse_test options_parse_test.c)
target_link_libraries(options_parse_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.options_parse COMMAND options_parse_test)

# U-DMN-CW-01, -02 (T-M7-91): the watch for a user at the console; a program has one, so each case is a start.
add_executable(consolewatch_test consolewatch_test.c)
target_link_libraries(consolewatch_test PRIVATE ntfsmac_daemon ntfsmac_options)
foreach(t source poll)
  add_test(NAME daemon.consolewatch_${t} COMMAND consolewatch_test ${t})
endforeach()

# T-M7-16: what a volume record keeps of one disk; the status reply built from it.
add_executable(volrec_test volrec_test.c)
target_include_directories(volrec_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(volrec_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.volrec COMMAND volrec_test)

# T-M7-11: another driver's mount at attach time, with a fake Disk Arbitration layer.
add_executable(claim_test claim_test.c)
target_include_directories(claim_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(claim_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.claim COMMAND claim_test)

# T-M7-86: the decisions of an attach (U-DMN-ATR-*).
add_executable(attach_rules_test attach_rules_test.c)
target_include_directories(attach_rules_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(attach_rules_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.attach_rules COMMAND attach_rules_test)
# T-M7-87: the notice and the claim at every end of an attach (U-DMN-ATE-*).
add_executable(attach_end_test attach_end_test.c)
target_include_directories(attach_end_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(attach_end_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.attach_end COMMAND attach_end_test)

# T-M7-21: the attach pre-flight, macFUSE facts and extension state (U-DMN-ATT-*).
add_executable(preflight_test preflight_test.c)
target_include_directories(preflight_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(preflight_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.preflight COMMAND preflight_test)

# T-M7-20: the order of the stop of one volume at SIGTERM (U-DMN-SD-*).
add_executable(shutdown_test shutdown_test.c)
target_include_directories(shutdown_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(shutdown_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.shutdown COMMAND shutdown_test)

# T-M4-08: replies of list, status and doctor, parsed back with the CLI's reader.
add_executable(report_test report_test.c)
target_include_directories(report_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(report_test PRIVATE ntfsmac_cli ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.report COMMAND report_test)

# T-M4-08: the launchd job names the privileged XPC service.
add_executable(plist_test plist_test.c)
target_include_directories(plist_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(plist_test PRIVATE ntfsmac_daemon ntfsmac_options)
target_compile_definitions(plist_test PRIVATE
  NTFSMAC_PLIST_PATH="${PROJECT_SOURCE_DIR}/integration/launchd/org.ntfs-macos.ntfsmacd.plist")
add_test(NAME daemon.plist COMMAND plist_test)

# T-M7-22: the automount mode file and its precedence (U-DMN-CFG-01..04).
add_executable(config_test config_test.c)
target_include_directories(config_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(config_test PRIVATE ntfsmac_daemon ntfsmac_options)
add_test(NAME daemon.config COMMAND config_test)

# T-M7-99: the small files that the daemon trusts (U-DMN-TRF-01..03).
add_executable(trusted_file_test trusted_file_test.c)
target_include_directories(trusted_file_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(trusted_file_test PRIVATE ntfsmac_daemon ntfsmac_options ${CMAKE_DL_LIBS})
add_test(NAME daemon.trusted_file COMMAND trusted_file_test)
