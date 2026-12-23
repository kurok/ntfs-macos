# SPDX-License-Identifier: GPL-2.0-or-later
#
# Tests of the checkers that every milestone gate depends on (audit M5-F08): the CI runner and its
# --verify-result rules, the gate case list, and the selftests of the stress and performance result
# builders (none needs a VM, a mount or root). They run in `ctest` on the host and in the Linux
# container stage (linux-build-test). Exit status 77 is a skip (SKIP_RETURN_CODE), printed with its reason:
#   - the two CI shell tests need a git binary (the container has one, and mounts the whole repository,
#     .git included, at /work); ci.local_full only runs git in a throw-away repository of its own, ci.local
#     only through ci-local.sh, which passes `-c safe.directory=*` (no "dubious ownership" for root on a
#     uid-501 mount); the real-build part of test_ci_local.sh (ci.local_build) also needs the .git of the source;
#   - ci.guest_sources checks the copy and cc lists of the VM scripts against the includes of the sources they build
#     (and runs a self-test on a known-bad fixture); ci.guest_link (macOS hosts only) builds those cc lines on the host
#     from the copied lists, skipping the lines that need libntfs-3g or macFUSE;
#   - ci.local_build runs ci-local.sh --quick inside real copies, whose ctest would run these tests again:
#     NTFSMAC_CI_NESTED=1 makes them skip there.
find_program(NTFSMAC_PYTHON3 python3)
find_program(NTFSMAC_SH sh)
set(_ci_dir ${CMAKE_CURRENT_SOURCE_DIR})
set(_ci_env ${CMAKE_COMMAND} -E env PYTHONDONTWRITEBYTECODE=1)

if(NTFSMAC_PYTHON3 AND NTFSMAC_SH)
  # --usage: the option and exit-code checks and the quick-mode stage propagation with fake cmake and ctest
  # (a few seconds, no build); the three real build-and-ctest runs of the
  # copies take two minutes: see ci.local_build below.
  add_test(NAME ci.local
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_ci_local.sh --usage)
  add_test(NAME ci.local_full
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_ci_local_full.sh)
  # the clang-tidy lookup of the static-analysis stage, on a fake PATH (seconds)
  add_test(NAME ci.local_tools
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_ci_local_tools.sh)
  set_tests_properties(ci.local_tools PROPERTIES TIMEOUT 60 LABELS ci)
  # scripts/bootstrap.sh with and without --install, with stand-ins for every tool (T-M7-130)
  add_test(NAME ci.bootstrap
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_bootstrap.sh)
  set_tests_properties(ci.bootstrap PROPERTIES TIMEOUT 60 LABELS ci)
  # the C standard and the presets that ADR-007 names are those of the tree (T-M7-130)
  add_test(NAME ci.build_docs
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_build_docs.py --self-test ${PROJECT_SOURCE_DIR})
  set_tests_properties(ci.build_docs PROPERTIES TIMEOUT 60 LABELS ci)
  # the VM slot protocol (stale takeover, EPERM) and the tart run start retry, with stubs only
  add_test(NAME ci.vm_slots
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_vm_slots.sh)
  # ci.vm_slots, ci.dmn_all and ci.local_full start many short processes and need up to 90 s beside other tests
  # (T-M7-84). Their limit only stops a test that hangs, so it is well above that.
  set_tests_properties(ci.vm_slots PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240 LABELS ci)
  # the small shared functions of the CI and VM scripts in scripts/lib (T-M7-128)
  add_test(NAME ci.libs
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_libs.sh)
  set_tests_properties(ci.libs PROPERTIES TIMEOUT 60 LABELS ci)
  # dmn_all.sh guest sharing and its second guest (CI speedup step 5): stub drivers and a stub tart.sh, no VM
  add_test(NAME ci.dmn_all
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/test_dmn_all.py)
  set_tests_properties(ci.dmn_all PROPERTIES TIMEOUT 360 LABELS ci)
  # a script deletes only the guest that its own run made: tart.sh, scripts/lib/guest.sh and the real scripts with a stub
  # tart, no VM (T-M7-137)
  add_test(NAME ci.guest_owner
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/test_guest_owner.py)
  set_tests_properties(ci.guest_owner PROPERTIES TIMEOUT 180 LABELS ci)
  # the waits and the questions to the daemon of the VM suites (dmn_waits.sh) with stand-in tools: no answer is not
  # "gone", every copy list with dmn_lib.sh has the file, --kill-daemon is refused in a criterion run (T-M7-82)
  add_test(NAME ci.dmn_waits
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/test_dmn_waits.py)
  set_tests_properties(ci.dmn_waits PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240 LABELS ci)
  # the time limits of the guest runs (T-M7-83): scripts/lib/supervise.pl, leaks/run.sh with a stub guest that hangs, and
  # every stage limit of run-suite.sh above the limits inside the stage
  add_test(NAME ci.time_limits
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/test_time_limits.py)
  set_tests_properties(ci.time_limits PROPERTIES TIMEOUT 180 LABELS ci)
  # deps-tar and fixtures keys, seals and stamps, with fake tars and a temp git repository (M5-F07)
  add_test(NAME ci.run_inputs
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_run_inputs.sh)
  set_tests_properties(ci.run_inputs PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS ci)
  # each stress entry makes the images that the dmn_vm.sh suite it names needs (broken 2026-12-09 to -15)
  add_test(NAME ci.stress_fixtures
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_stress_fixtures.py ${PROJECT_SOURCE_DIR})
  set_tests_properties(ci.stress_fixtures PROPERTIES TIMEOUT 30 LABELS ci)
  add_test(NAME ci.gate_cases
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/gate_cases_check.py ${PROJECT_SOURCE_DIR} M5)
  set_tests_properties(ci.local PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS ci)
  set_tests_properties(ci.local_full PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240 LABELS ci)
  set_tests_properties(ci.gate_cases PROPERTIES TIMEOUT 60 LABELS ci)
  # every test script under tests/unit and every selftest of tests/stress and tests/perf is named by a
  # CMakeLists.txt (T-M7-55), and in this build the label `scripts` is on the tests that start no program of the build,
  # and on no other (T-M7-123); plus the lint's own self-test on fixture trees
  add_test(NAME ci.tests_registered
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_tests_registered.py --self-test ${PROJECT_SOURCE_DIR}
            ${PROJECT_BINARY_DIR})
  set_tests_properties(ci.tests_registered PROPERTIES TIMEOUT 60 LABELS ci)
  # no direct kill() in the C files of tests/unit: test_kill() of check.h refuses a process id of 1 or less, which
  # would send to the whole test run or to every process of the user (T-M7-75); plus the lint's own self-test
  add_test(NAME ci.test_kill
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_test_kill.py --self-test ${PROJECT_SOURCE_DIR})
  set_tests_properties(ci.test_kill PROPERTIES TIMEOUT 60 LABELS ci)
  # --help prints the whole header of a script and nothing else, and every guest script refuses to run on a
  # machine that is no guest (T-M7-136)
  add_test(NAME ci.script_headers
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/test_script_headers.py)
  set_tests_properties(ci.script_headers PROPERTIES TIMEOUT 120 LABELS ci)
  # the number of jobs of each ctest call of the runners (T-M7-84), with stubs: no build, no container
  add_test(NAME ci.ctest_jobs
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_ctest_jobs.sh)
  set_tests_properties(ci.ctest_jobs PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 LABELS ci)
  # the tests that measure time have RUN_SERIAL in what CMake generated. daemon.spawn is built on macOS with the
  # test seams only, and ci.local_build is off by default: `?` means "when it is registered"
  set(_serial perf.result stress.soak_mixlib ci.local_build?)
  if(APPLE AND NTFSMAC_TEST_SEAMS)
    list(APPEND _serial daemon.spawn)
  else()
    list(APPEND _serial daemon.spawn?)
  endif()
  add_test(NAME ci.serial_tests
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_serial_tests.py ${PROJECT_BINARY_DIR} ${_serial})
  set_tests_properties(ci.serial_tests PROPERTIES TIMEOUT 60 LABELS ci)
  # the short fuzz stage (ci-local.sh fuzz-short): findings classified with the campaign's matcher and known.tsv
  # (tests/fuzz/campaign/shortcheck.py), and run.sh --known-ok, on fake logs and a fake container (no Docker)
  add_test(NAME ci.fuzz_short
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${PROJECT_SOURCE_DIR}/tests/fuzz/campaign/test_shortcheck.py)
  set_tests_properties(ci.fuzz_short PROPERTIES TIMEOUT 60 LABELS ci)
  # the guest build lists of the VM scripts (tar list and cc lines) against the includes of the sources they build
  add_test(NAME ci.guest_sources
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_guest_sources.py ${PROJECT_SOURCE_DIR})
  set_tests_properties(ci.guest_sources PROPERTIES TIMEOUT 60 LABELS ci)
  # the project files that build-ntfs3g.sh copies into NTFS-3G for patch 0017 (issue #72): present, sent with the
  # script by every VM script, hashed into --print-key and the stamp; the series applies to the pinned tarball
  add_test(NAME ci.ntfs3g_inputs
    COMMAND ${_ci_env} ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_ntfs3g_inputs.py ${PROJECT_SOURCE_DIR})
  set_tests_properties(ci.ntfs3g_inputs PROPERTIES TIMEOUT 120 LABELS ci)
  # the guards of build-ntfs3g.sh (T-M7-44): no test-only build (--enable-faultio, --no-patches) into the
  # default prefix by any spelling or link, or into a prefix with another build's stamp; "up to date" needs the
  # build-directory and the prefix stamp. Only --print-* runs with --fuse internal: nothing is built
  add_test(NAME ci.build_ntfs3g_guard
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_build_ntfs3g_guard.sh)
  set_tests_properties(ci.build_ntfs3g_guard PROPERTIES TIMEOUT 60 LABELS ci)
  # the NTFS-3G series is applied with fuzz 0 and no offset (T-M7-46): the -F0 of the three apply sites, and with the
  # pinned tarball in the cache the series applied that way, plus a mutant of patch 0010 that must fail (else exit 77)
  add_test(NAME ci.patches_exact
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_patches_exact.sh)
  set_tests_properties(ci.patches_exact PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS ci)
  # the plan of the guest-build stage of Environment B (every cc line of those scripts, built in one guest): no VM
  add_test(NAME ci.guest_plan
    COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_guest_plan.sh ${PROJECT_SOURCE_DIR})
  set_tests_properties(ci.guest_plan PROPERTIES TIMEOUT 60 LABELS ci)
  # the same guest cc lines built on the host, from the copied lists (macOS only: they link its frameworks; the
  # lines that need libntfs-3g or macFUSE are skipped); the script itself exits 77 on any other host
  if(APPLE)
    add_test(NAME ci.guest_link
      COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/check_guest_link.py ${PROJECT_SOURCE_DIR})
    set_tests_properties(ci.guest_link PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS ci)
    # scripts/lib/coverage.py on small C programs, with the tools of Xcode (T-M7-120)
    add_test(NAME ci.coverage COMMAND ${NTFSMAC_PYTHON3} -I -B ${_ci_dir}/test_coverage.py)
    set_tests_properties(ci.coverage PROPERTIES TIMEOUT 120 LABELS ci)
  endif()

  option(NTFSMAC_CI_BUILD_TESTS "Also register ci.local_build: ci-local.sh --quick on copies (about 2 minutes)" OFF)
  if(NTFSMAC_CI_BUILD_TESTS)
    add_test(NAME ci.local_build
      COMMAND ${_ci_env} ${NTFSMAC_SH} ${_ci_dir}/test_ci_local.sh)
    set_tests_properties(ci.local_build PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS ci RUN_SERIAL TRUE)
  endif()

  # selftests of the result builders and classifiers (they also run at the start of each VM run)
  set(_selftests
    stress.soak_mixlib=tests/stress/soak/mixlib.py
    stress.soak_result=tests/stress/soak/mix_result.py
    stress.kill_result=tests/stress/kill/result.py
    stress.disconnect_result=tests/stress/disconnect/disc_result.py
    stress.leaks_classify=tests/stress/leaks/classify.py
    perf.result=tests/perf/result.py
    perf.report=tests/perf/report.py
    harness.inputs=tests/harness/inputs.py)
  foreach(_t IN LISTS _selftests)
    string(REPLACE "=" ";" _pair "${_t}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _script)
    if(_name STREQUAL "stress.soak_mixlib")
      # its selftest starts workers and looks them up with pgrep (procps; the Linux image may lack it). The module
      # runs in the macOS guest only: its torn-read check of the shared slots (one aligned 8-byte store per field)
      # holds on macOS and was measured to fail on Linux in the container (229 torn reads of 1.6 million), so it
      # is skipped, visibly, off macOS.
      add_test(NAME ${_name}
        COMMAND ${NTFSMAC_SH} -c "[ \"$(uname -s)\" = Darwin ] || { echo 'SKIP: mixlib runs in the macOS guest only (slot store atomicity is not given on this OS)'; exit 77; }; command -v pgrep >/dev/null 2>&1 || { echo 'SKIP: pgrep not installed'; exit 77; }; exec \"$0\" -I -B \"$1\" selftest"
                ${NTFSMAC_PYTHON3} ${PROJECT_SOURCE_DIR}/${_script})
      set_tests_properties(${_name} PROPERTIES SKIP_RETURN_CODE 77)
    else()
      add_test(NAME ${_name}
        COMMAND ${NTFSMAC_PYTHON3} -I -B ${PROJECT_SOURCE_DIR}/${_script} selftest)
    endif()
    set_tests_properties(${_name} PROPERTIES TIMEOUT 120 LABELS ci)
    if(_name STREQUAL "perf.result")
      # about a minute: many short bench runs with a fake hook, and a 10-check settle of the generated guest hook
      set_tests_properties(${_name} PROPERTIES TIMEOUT 300)
    endif()
    # timing-sensitive asserts (6 s workload, process lookups, throughput numbers): alone in a parallel run
    if(_name STREQUAL "stress.soak_mixlib" OR _name STREQUAL "perf.result")
      set_tests_properties(${_name} PROPERTIES RUN_SERIAL TRUE)
    endif()
  endforeach()

  # Every test of this directory is a test of scripts: it gets the label `scripts` beside `ci`, and no sanitizer run
  # repeats it (T-M7-123). ci.tests_registered compares the label with the command of each test of the build.
  get_property(_tests DIRECTORY PROPERTY TESTS)
  set_property(TEST ${_tests} APPEND PROPERTY LABELS scripts)
else()
  message(STATUS "python3 or sh not found: the ci.* and selftest tests are not registered")
endif()
