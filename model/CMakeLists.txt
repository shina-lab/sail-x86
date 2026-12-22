set(project_file "x86.sail_project")

# Reconfigure if the project file changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${project_file})

# Get list of Sail source files for dependency tracking.
execute_process(
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMAND
        ${SAIL_BIN}
        ${project_file}
        --require-version ${SAIL_REQUIRED_VER}
        --all-modules
        --list-files
    OUTPUT_VARIABLE sail_list_files
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY
)

separate_arguments(sail_srcs UNIX_COMMAND "${sail_list_files}")

# Generate C++ code from Sail model.
set(c_model_no_ext "${CMAKE_BINARY_DIR}/sail_x86_model")
set(c_model "${c_model_no_ext}.cpp")
set(c_model_header "${c_model_no_ext}.h")
set(c_model_registers "${CMAKE_BINARY_DIR}/sail_x86_registers.inc")

# --Oconstant-fold requires Sail >= 0.20.3: earlier versions miscompile
# comparisons against enum registers (e.g. cur_mode == LongMode).
add_custom_command(
    DEPENDS ${sail_srcs} ${project_file}
    OUTPUT ${c_model} ${c_model_header} ${c_model_registers}
    VERBATIM
    COMMENT "Building C++ code from Sail model"
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMAND
        ${SAIL_BIN}
        --require-version ${SAIL_REQUIRED_VER}
        --memo-z3-path "${CMAKE_CURRENT_BINARY_DIR}/sail_smt_cache"
        -o ${c_model_no_ext}
        -O
        --Oconstant-fold
        --memo-z3
        --cpp
        --cpp-namespace x86
        --cpp-derive-from "public X86PlatformBase"
        --c-no-main
        --c-header-include x86-platform-base.h
        --c-include x86-platform-impl.h
        --c-preserve step
        --c-preserve run
        --c-preserve x86_init_signal
        --c-preserve x86_startup_ipi
        --c-preserve enable_features_v1
        --c-preserve enable_features_v2
        --c-preserve enable_features_v3
        --c-preserve enable_features_v4
        --c-preserve enable_features_all
        --all-modules
        ${project_file}
    # The generated code keeps its scratch values (zghz...) in file-scope
    # variables.  The user-mode emulator steps one model per guest thread on
    # concurrent host threads, so make them per thread; each thread's
    # model_init() initialises its own copies.
    COMMAND sed -i -E "s/^([A-Za-z_][A-Za-z0-9_ ]*) (zghz[0-9]+);$/thread_local \\1 \\2;/" ${c_model}
    # The list of registers, as X86_REGISTER(name) lines, for code that
    # copies a CPU's state (usermode-emu/x86-thread.cpp).
    COMMAND sh -c "sed -n -E 's|^  // register (z[A-Za-z0-9_]+)$|X86_REGISTER(\\1)|p' ${c_model_header} > ${c_model_registers}"
)

add_custom_target(generated_sail_x86_model DEPENDS ${c_model} ${c_model_header})
