# System-level emulator: uses same generated Sail model with different
# platform base (PhysicalMemory instead of raw host memory).

add_library(x86_system_model
    x86-externals.cpp
    ../emu-shared/x86-externals-common.cpp
    x86-phys-mem.cpp
    "${CMAKE_BINARY_DIR}/sail_x86_model.cpp"
    "${CMAKE_BINARY_DIR}/sail_x86_model.h"
)

target_include_directories(x86_system_model
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared"
        "${CMAKE_BINARY_DIR}"
)

target_link_libraries(x86_system_model
    PUBLIC sail_runtime
)

target_compile_options(x86_system_model PRIVATE -maes -mpclmul -msha -mgfni -msse4.2 -mrdrnd -mrdseed -Wno-unused-parameter)

# Silence warnings from generated code.
set_source_files_properties(
    "${CMAKE_BINARY_DIR}/sail_x86_model.cpp"
    PROPERTIES COMPILE_OPTIONS "-Wno-extra;-Wno-unused;-Wno-uninitialized"
)

add_dependencies(x86_system_model generated_sail_x86_model)

# System emulator binary.
find_package(PkgConfig REQUIRED)
pkg_check_modules(NCURSESW REQUIRED ncursesw)
add_executable(sail-x86-system x86-system-sim.cpp)
target_include_directories(sail-x86-system PRIVATE ${NCURSESW_INCLUDE_DIRS})
target_link_libraries(sail-x86-system PRIVATE x86_system_model ${NCURSESW_LIBRARIES})
add_dependencies(sail-x86-system generated_sail_x86_model)

# ==================================================================
# "make linux" — download + build kernel, build initramfs, print boot command.
# ==================================================================
#
# Requires: curl, busybox-static, fakeroot, standard build tools.
# Downloads Linux kernel source automatically if not already present.

set(BZIMAGE "${CMAKE_BINARY_DIR}/bzImage")
set(INITRAMFS "${CMAKE_BINARY_DIR}/initramfs.cpio")

add_custom_command(
    OUTPUT "${INITRAMFS}"
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/mk-initramfs.sh" "${INITRAMFS}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mk-initramfs.sh"
            "${CMAKE_CURRENT_SOURCE_DIR}/hello32.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/kvm-test.c"
    COMMENT "Building initramfs"
)

add_custom_command(
    OUTPUT "${BZIMAGE}"
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/mk-linux.sh" "${CMAKE_BINARY_DIR}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mk-linux.sh"
    COMMENT "Building Linux kernel"
)

add_custom_target(linux
    DEPENDS sail-x86-system "${INITRAMFS}" "${BZIMAGE}"
    COMMAND ${CMAKE_COMMAND} -E echo ""
    COMMAND ${CMAKE_COMMAND} -E echo "Run:"
    COMMAND ${CMAKE_COMMAND} -E echo "  ./system-emu/sail-x86-system -i initramfs.cpio bzImage"
    COMMAND ${CMAKE_COMMAND} -E echo ""
    COMMAND ${CMAKE_COMMAND} -E echo "For VGA text mode display:"
    COMMAND ${CMAKE_COMMAND} -E echo "  ./system-emu/sail-x86-system -vga -i initramfs.cpio bzImage"
    COMMAND ${CMAKE_COMMAND} -E echo ""
)

# ==================================================================
# "make dos" — download + build SeaBIOS, create FreeDOS disk image.
# ==================================================================

add_custom_target(dos
    DEPENDS sail-x86-system
    COMMAND ${CMAKE_COMMAND} -E chdir "${CMAKE_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/mk-freedos.sh" .
    COMMENT "Building SeaBIOS + FreeDOS disk image"
)

# Tests.
add_executable(system_test_basic tests/test-basic.cpp)
target_link_libraries(system_test_basic PRIVATE x86_system_model)
add_dependencies(system_test_basic generated_sail_x86_model)
add_test(NAME system_basic COMMAND system_test_basic)

add_executable(system_test_paging tests/test-paging.cpp)
target_link_libraries(system_test_paging PRIVATE x86_system_model)
add_dependencies(system_test_paging generated_sail_x86_model)
add_test(NAME system_paging COMMAND system_test_paging)

add_executable(system_test_exceptions tests/test-exceptions.cpp)
target_link_libraries(system_test_exceptions PRIVATE x86_system_model)
add_dependencies(system_test_exceptions generated_sail_x86_model)
add_test(NAME system_exceptions COMMAND system_test_exceptions)

# Automated boot smoke tests: undriven Linux boots to the console banner,
# the machine-checkable criterion the timing measurements use.  A boot
# takes about ten minutes, so the tests are registered only when
# configured with -DSAIL_X86_BOOT_TESTS=ON (then run alone with
# ctest -L boot).  They skip when the boot images have not been built
# (make linux).
option(SAIL_X86_BOOT_TESTS "Register the Linux boot smoke tests" OFF)
if(SAIL_X86_BOOT_TESTS)
  add_test(NAME boot_linux_banner
           COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/boot-smoke.sh ${CMAKE_BINARY_DIR})
  set_tests_properties(boot_linux_banner PROPERTIES
    TIMEOUT 1800
    LABELS "boot"
    SKIP_RETURN_CODE 127)

  # The same boot with a 32-bit (i386) kernel and initramfs, placed in the
  # build directory as bzImage-i386 and initramfs-i386.cpio (tinyconfig
  # with the emulator's fragment, CONFIG_M686, no PAE, a 32-bit busybox).
  # Skips when they are absent.  The 32-bit kernel's timer tick (HZ=250)
  # costs more instructions than the default 1 MIPS virtual CPU gives it,
  # so it runs at -ips 4 (see the option's comment in x86-system-sim.cpp).
  add_test(NAME boot_linux_i386_banner
           COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/boot-smoke.sh ${CMAKE_BINARY_DIR})
  set_tests_properties(boot_linux_i386_banner PROPERTIES
    ENVIRONMENT "BOOT_SMOKE_KERNEL=${CMAKE_BINARY_DIR}/bzImage-i386;BOOT_SMOKE_INITRD=${CMAKE_BINARY_DIR}/initramfs-i386.cpio;BOOT_SMOKE_EMU_ARGS=-ips 4"
    TIMEOUT 1800
    LABELS "boot"
    SKIP_RETURN_CODE 127)
endif()

add_executable(system_test_a20 tests/test-a20.cpp)
target_link_libraries(system_test_a20 PRIVATE x86_system_model)
add_dependencies(system_test_a20 generated_sail_x86_model)
add_test(NAME system_a20 COMMAND system_test_a20)

add_executable(system_test_reset tests/test-reset.cpp)
target_link_libraries(system_test_reset PRIVATE x86_system_model)
add_dependencies(system_test_reset generated_sail_x86_model)
add_test(NAME system_reset COMMAND system_test_reset)

add_executable(system_test_mp tests/test-mp.cpp)
target_link_libraries(system_test_mp PRIVATE x86_system_model)
add_dependencies(system_test_mp generated_sail_x86_model)
add_test(NAME system_mp COMMAND system_test_mp)

add_executable(system_test_vmx tests/test-vmx.cpp)
target_link_libraries(system_test_vmx PRIVATE x86_system_model)
add_dependencies(system_test_vmx generated_sail_x86_model)
add_test(NAME system_vmx COMMAND system_test_vmx)

# IDE channel device model (ATA disk and ATAPI CD-ROM), driven through its
# ports without a CPU.
add_executable(system_test_ide tests/test-ide.cpp)
target_include_directories(system_test_ide PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_ide COMMAND system_test_ide)

add_executable(system_test_floppy tests/test-floppy.cpp)
target_include_directories(system_test_floppy PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared)
add_test(NAME system_floppy COMMAND system_test_floppy)

add_executable(system_test_apic tests/test-apic.cpp x86-phys-mem.cpp)
target_include_directories(system_test_apic PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_apic COMMAND system_test_apic)

add_executable(system_test_fw_cfg tests/test-fw-cfg.cpp)
target_include_directories(system_test_fw_cfg PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_fw_cfg COMMAND system_test_fw_cfg)

add_executable(system_test_vbe tests/test-vbe.cpp x86-phys-mem.cpp)
target_include_directories(system_test_vbe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_vbe COMMAND system_test_vbe)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME system_png COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test-png.py $<TARGET_FILE:system_test_vbe>)

add_executable(system_test_vga tests/test-vga.cpp x86-phys-mem.cpp)
target_include_directories(system_test_vga PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_vga COMMAND system_test_vga)

add_executable(system_test_apic_cpu tests/test-apic-cpu.cpp)
target_link_libraries(system_test_apic_cpu PRIVATE x86_system_model)
add_dependencies(system_test_apic_cpu generated_sail_x86_model)
add_test(NAME system_apic_cpu COMMAND system_test_apic_cpu)

add_executable(system_test_keyboard tests/test-keyboard.cpp)
target_include_directories(system_test_keyboard PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_keyboard COMMAND system_test_keyboard)

add_executable(system_test_rtc tests/test-rtc.cpp x86-phys-mem.cpp)
target_include_directories(system_test_rtc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../emu-shared")
add_test(NAME system_rtc COMMAND system_test_rtc)

add_executable(system_test_smm tests/test-smm.cpp)
target_link_libraries(system_test_smm PRIVATE x86_system_model)
add_dependencies(system_test_smm generated_sail_x86_model)
add_test(NAME system_smm COMMAND system_test_smm)

# Fuzz test: NecoFuzz's VMX harness VM (github.com/shina-lab/artifact_NecoFuzz)
# runs as guest code on the model.  Off by default: configuring with it on
# fetches NecoFuzz, which is GPL-2.0 and so is not vendored.
option(SAIL_X86_NECOFUZZ "Register the NecoFuzz VMX fuzz test" OFF)
if(SAIL_X86_NECOFUZZ)
  include(FetchContent)
  FetchContent_Declare(necofuzz
    GIT_REPOSITORY https://github.com/shina-lab/artifact_NecoFuzz.git
    GIT_TAG dd475356b8387a045842413c2b5433718ec2f120
    GIT_SUBMODULES "")
  FetchContent_MakeAvailable(necofuzz)
  find_program(NECOFUZZ_GCC gcc REQUIRED)  # the harness uses GCC nested functions
  set(neco "${necofuzz_SOURCE_DIR}/src")
  set(neco_dir "${CMAKE_CURRENT_SOURCE_DIR}/tests/necofuzz")
  set(neco_elf "${CMAKE_CURRENT_BINARY_DIR}/necofuzz-vmx.elf")
  set(neco_bin "${CMAKE_CURRENT_BINARY_DIR}/necofuzz-vmx.bin")
  # No -O flag: the harness relies on -O0 code (a failed LAR/LSL leaves its
  # output register holding the selector), and the exception handler in shim.c
  # relies on its frame pointers.
  add_custom_command(OUTPUT "${neco_bin}"
    COMMAND ${NECOFUZZ_GCC} -std=gnu11 -ffreestanding -fshort-wchar
            -fno-stack-protector -fcf-protection=none -fno-pic -no-pie
            -mno-red-zone -mno-sse -static -nostdlib
            -DSTATE_VALIDATOR -DHARNESS_COUNT=1 -DL2_HARNESS_COUNT=20
            -I${neco}/common -Wl,-T,${neco_dir}/harness.ld
            ${neco}/vmx/main.c ${neco}/vmx/vmx.c ${neco}/vmx/fuzz.c
            ${neco}/common/msr.c ${neco}/common/uefi.c ${neco}/common/cpu.c
            ${neco_dir}/shim.c -o ${neco_elf}
    COMMAND ${CMAKE_OBJCOPY} -O binary ${neco_elf} ${neco_bin}
    DEPENDS ${neco_dir}/shim.c ${neco_dir}/harness.ld
    VERBATIM)
  add_custom_target(necofuzz_harness DEPENDS "${neco_bin}")

  add_executable(system_fuzz_vmx_necofuzz tests/fuzz-vmx-necofuzz.cpp)
  target_link_libraries(system_fuzz_vmx_necofuzz PRIVATE x86_system_model)
  add_dependencies(system_fuzz_vmx_necofuzz generated_sail_x86_model necofuzz_harness)
  # 1000 inputs: about 3.3 CPU-seconds each on every core, after a 30 s
  # harness setup.
  add_test(NAME system_vmx_necofuzz
           COMMAND system_fuzz_vmx_necofuzz "${neco_bin}" --seed 1 --count 1000)
  set_tests_properties(system_vmx_necofuzz PROPERTIES TIMEOUT 1800 LABELS "fuzz")
endif()
