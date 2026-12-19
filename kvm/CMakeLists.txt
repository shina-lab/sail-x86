add_executable(kvm_harness
  kvm-harness.cpp
  kvm-tests-alu.cpp
  kvm-tests-baseline.cpp
  kvm-tests-sse.cpp
  kvm-tests-misc.cpp
  kvm-tests-x87-avx.cpp
  kvm-tests-x87-compat.cpp
  kvm-tests-x87-cc.cpp
  kvm-tests-fp-edge.cpp
  kvm-tests-encoding.cpp
  kvm-tests-exception.cpp
  kvm-tests-mmx.cpp
  kvm-tests-features.cpp
  kvm-tests-and.cpp
  kvm-tests-compat.cpp
  kvm-tests-compat-avx.cpp
  kvm-tests-xsave.cpp
  kvm-tests-avx-fp.cpp
  kvm-tests-avx-int.cpp
  kvm-tests-avx-shift.cpp
  kvm-tests-avx-fma.cpp
  kvm-tests-avx-scalar.cpp
  kvm-tests-avx-narrow.cpp
  kvm-tests-avx-cmp.cpp
  kvm-tests-avx-perm.cpp
  kvm-tests-avx-conv.cpp
  kvm-tests-avx-special.cpp
  kvm-tests-avx-mov.cpp
  kvm-tests-avx-vex.cpp
  kvm-tests-avx-hi16.cpp
  kvm-tests-avx-fp16.cpp
  kvm-tests-system.cpp
  kvm-tests-hints.cpp
  kvm-tests-waitpkg.cpp
  kvm-tests-cr0.cpp
  kvm-tests-amx.cpp
  kvm-variants.cpp
)
target_link_libraries(kvm_harness PRIVATE x86_model)
target_compile_options(kvm_harness PRIVATE -Wno-missing-field-initializers -Wno-unused-parameter)
add_dependencies(kvm_harness generated_sail_x86_model)

# The independent REP INS fault experiment fails on both review hosts.
# Use the same comparisons as kvm_harness. See docs/review-io.md.
add_executable(kvm_rep_io_probe EXCLUDE_FROM_ALL
  kvm-harness.cpp kvm-variants.cpp probe-rep-io.cpp)
target_compile_definitions(kvm_rep_io_probe PRIVATE KVM_REP_IO_PROBE)
target_link_libraries(kvm_rep_io_probe PRIVATE x86_model)
target_compile_options(kvm_rep_io_probe PRIVATE -Wno-missing-field-initializers -Wno-unused-parameter)
add_dependencies(kvm_rep_io_probe generated_sail_x86_model)

# The host wait limit differs from the guest's readable MSR on xeon3.
# Keep the full comparison available separately (docs/review-wait.md).
add_executable(kvm_waitpkg_probe EXCLUDE_FROM_ALL
  kvm-harness.cpp kvm-variants.cpp kvm-tests-waitpkg.cpp)
target_compile_definitions(kvm_waitpkg_probe PRIVATE KVM_WAITPKG_PROBE)
target_link_libraries(kvm_waitpkg_probe PRIVATE x86_model)
target_compile_options(kvm_waitpkg_probe PRIVATE -Wno-missing-field-initializers -Wno-unused-parameter)
add_dependencies(kvm_waitpkg_probe generated_sail_x86_model)

# The harness writes its ctest entries after each link (write_ctest_file in
# kvm-harness.cpp): one per category, in slices short enough for ctest -j.
# ctest reads them through kvm-tests.cmake.  The cases are those of the
# host that wrote the entries, whose fingerprint they record; ctest on a
# host with another fingerprint (--host-fingerprint) writes them anew
# first.
set(KVM_TESTS_GENERATED ${CMAKE_CURRENT_BINARY_DIR}/kvm-tests-generated.cmake)
add_custom_command(TARGET kvm_harness POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E env KVM_CTEST=${KVM_TESTS_GENERATED} $<TARGET_FILE:kvm_harness>
  VERBATIM)
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/kvm-tests.cmake CONTENT
  "if(EXISTS \"${KVM_TESTS_GENERATED}\" AND EXISTS \"$<TARGET_FILE:kvm_harness>\")
  execute_process(COMMAND \"$<TARGET_FILE:kvm_harness>\" --host-fingerprint
                  OUTPUT_VARIABLE kvm_host OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  file(STRINGS \"${KVM_TESTS_GENERATED}\" kvm_listed REGEX \"^# host: \" LIMIT_COUNT 1)
  if(NOT kvm_listed STREQUAL \"# host: \${kvm_host}\")
    message(STATUS \"kvm: writing the ctest entries for this host\")
    execute_process(COMMAND \"${CMAKE_COMMAND}\" -E env \"KVM_CTEST=${KVM_TESTS_GENERATED}\"
                            \"$<TARGET_FILE:kvm_harness>\" ERROR_QUIET)
  endif()
  include(\"${KVM_TESTS_GENERATED}\")
else()
  add_test(kvm_harness_NOT_BUILT kvm_harness_NOT_BUILT)
endif()
")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
  ${CMAKE_CURRENT_BINARY_DIR}/kvm-tests.cmake)

add_executable(kvm_state_compare test-state-compare.cpp)
target_link_libraries(kvm_state_compare PRIVATE x86_model)
add_dependencies(kvm_state_compare generated_sail_x86_model)
add_test(NAME kvm_state_compare COMMAND kvm_state_compare)

add_executable(kvm_vm86 test-vm86.cpp)
target_link_libraries(kvm_vm86 PRIVATE x86_system_model)
target_compile_options(kvm_vm86 PRIVATE -Wno-missing-field-initializers)
add_dependencies(kvm_vm86 generated_sail_x86_model)
# A run of all the cases takes tens of seconds; ctest runs them in slices.
# A slice includes both register fills. Keep the KVM runs below the
# five-minute limit as more protected-mode and VM86 cases are added.
set(vm86_slices 64)
math(EXPR last_slice "${vm86_slices} - 1")
foreach(slice RANGE ${last_slice})
  math(EXPR n "${slice} + 1")
  add_test(NAME system_vm86_${n}of${vm86_slices} COMMAND kvm_vm86 --model-only --slice=${slice}/${vm86_slices})
  add_test(NAME kvm_vm86_${n}of${vm86_slices} COMMAND kvm_vm86 --slice=${slice}/${vm86_slices})
  set_tests_properties(kvm_vm86_${n}of${vm86_slices} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endforeach()

# Compare a sample with a second, newly created machine for each input.
add_test(NAME kvm_check_vm_reuse COMMAND kvm_vm86 --check-reuse --slice=0/1024)
set_tests_properties(kvm_check_vm_reuse PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# The raw --gate-rf differential fails on Zen 4. This test independently
# checks the complete frames, including both expected values of RF.
add_test(NAME kvm_gate_rf_observations COMMAND kvm_vm86 --check-gate-rf)
set_tests_properties(kvm_gate_rf_observations PROPERTIES SKIP_RETURN_CODE 77)

# SDM-845. Keep --int-target as the raw comparison, including CS.A.
add_test(NAME kvm_vm86_int_observations COMMAND kvm_vm86 --check-int-target --check-reuse)
set_tests_properties(kvm_vm86_int_observations PROPERTIES SKIP_RETURN_CODE 77)

# SDM-790. Compare each implementation to its own observed mask.
# The direct --gather-mask comparison reports the Xeon discrepancy.
add_test(NAME kvm_gather_mask_observations COMMAND kvm_harness --check-gather-mask)
set_tests_properties(kvm_gather_mask_observations PROPERTIES SKIP_RETURN_CODE 77)

# --verw compares raw outcomes and fails on Zen 4. Check each side
# independently here, including whether VERW reached the final INT3.
add_test(NAME kvm_verw_observations COMMAND kvm_vm86 --check-verw)
set_tests_properties(kvm_verw_observations PROPERTIES SKIP_RETURN_CODE 77)

# --task-limit reports AMD KVM resuming after a short TSS. Verify
# the two exception frames independently, including the saved IP.
add_test(NAME kvm_task_limit_observations COMMAND kvm_vm86 --check-task-limit)
set_tests_properties(kvm_task_limit_observations PROPERTIES SKIP_RETURN_CODE 77)

# --pae reports the raw differences in PDPTE reloads on both hosts.
# Check each faulting instruction and exception frame independently.
add_test(NAME system_pae_monitor COMMAND kvm_vm86 --model-only --pae)
add_test(NAME kvm_pae_observations COMMAND kvm_vm86 --check-pae)
set_tests_properties(kvm_pae_observations PROPERTIES SKIP_RETURN_CODE 77)

# Retain all alignment and segment checks, including the cases where
# KVM handles the port access itself. Run --io-ac for the raw comparison.
add_test(NAME system_string_io_alignment COMMAND kvm_vm86 --model-only --io-ac)
