find_program(CITRA_NCE_RUNNER_CLANG NAMES clang REQUIRED)
set(CITRA_NCE_RUNNER_BUILTINS "" CACHE FILEPATH "ARM32 compiler-rt archive for the Linux NCE runner")
set(nce_builtins "${CITRA_NCE_RUNNER_BUILTINS}")
if (NOT nce_builtins)
    execute_process(
        COMMAND "${CITRA_NCE_RUNNER_CLANG}" --target=armv8a-linux-gnueabihf
            -rtlib=compiler-rt -print-libgcc-file-name
        OUTPUT_VARIABLE nce_builtins OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
endif()
if (NOT EXISTS "${nce_builtins}")
    message(FATAL_ERROR "ARM32 compiler-rt archive not found: ${nce_builtins}. Set CITRA_NCE_RUNNER_BUILTINS.")
endif()

set(nce_source "${PROJECT_SOURCE_DIR}/src/core/arm/nce")
set(CITRA_LINUX_NCE_RUNNER "${PROJECT_BINARY_DIR}/bin/libexec/azahar/azahar-nce-runner")
add_custom_command(OUTPUT "${CITRA_LINUX_NCE_RUNNER}"
    COMMAND "${nce_source}/runner/build-linux.sh" "${CITRA_LINUX_NCE_RUNNER}"
        "${CITRA_NCE_RUNNER_CLANG}" "${nce_builtins}"
    DEPENDS "${nce_source}/runner/build-linux.sh" "${nce_source}/runner/runner.c"
        "${nce_source}/runner/runner_asm.S" "${nce_source}/nce_shared.h" "${nce_builtins}"
    VERBATIM)
add_custom_target(citra_linux_nce_runner DEPENDS "${CITRA_LINUX_NCE_RUNNER}")
install(PROGRAMS "${CITRA_LINUX_NCE_RUNNER}" DESTINATION "libexec/azahar")
