# Hardening.cmake — exploit mitigations for every binary the build produces.
#
# Smatchet parses content written by other people (ticket text, attachments, tracker responses) in
# C and C++ code, its own and vendored. These flags do not remove a memory-safety bug; they make one
# much harder to turn into code execution. They are set directory-wide, before the third-party
# libraries are added, so vendored code (libcurl, SQLite, Lua, md4c, stb, ...) is built with them too.
#
# What is turned on (SMATCHET_HARDENING=ON, the default):
#   MSVC / clang-cl, non-Debug configurations
#     /guard:cf            Control Flow Guard: indirect calls may only land on real function entries.
#     /DYNAMICBASE         ASLR. /HIGHENTROPYVA: 64-bit ASLR. /NXCOMPAT: DEP (no executable data).
#     /CETCOMPAT           Intel CET shadow stack, only with SMATCHET_HARDENING_CET=ON (see below).
#   GCC / Clang on Linux and macOS
#     -fstack-protector-strong   stack canaries.
#     -fstack-clash-protection   no jumping over the stack guard page (when the compiler has it).
#     -fcf-protection=full       Intel CET branch tracking and return protection (x86, when available).
#     _FORTIFY_SOURCE=2          checked libc string and memory calls (optimized configurations only:
#                                glibc refuses it at -O0).
#     PIE                        position-independent executables, so ASLR covers the program itself.
#     -z relro -z now -z noexecstack   (Linux) read-only relocations, eager binding, no executable stack.
#
# What is deliberately left alone:
#   * A sanitizer build (SMATCHET_SANITIZER set): the sanitizer runtimes bring their own
#     instrumentation, and _FORTIFY_SOURCE hides calls from AddressSanitizer.
#   * Android: the NDK toolchain file already sets PIE, stack protection, FORTIFY and RELRO.
#   * Debug configurations on MSVC: /guard:cf conflicts with Edit and Continue (/ZI).
#   * CET shadow stack by default: a binary marked /CETCOMPAT is terminated on a CET-enforcing machine
#     if any linked code is not shadow-stack clean, and no CI runner enforces CET, so that cannot be
#     verified here. Turn it on with -DSMATCHET_HARDENING_CET=ON after testing on such a machine.
#   * The Unreal plugin: Unreal Build Tool, not CMake, chooses its flags.

option(SMATCHET_HARDENING "Build with exploit mitigations (CFG, ASLR, DEP, stack protector, FORTIFY, PIE, RELRO)" ON)
option(SMATCHET_HARDENING_CET "Also mark Windows binaries Intel CET shadow-stack compatible (/CETCOMPAT)" OFF)

macro(smatchet_enable_hardening)
    set(_smatchet_harden TRUE)
    if(NOT SMATCHET_HARDENING)
        set(_smatchet_harden FALSE)
    endif()
    if(DEFINED SMATCHET_SANITIZER AND NOT "${SMATCHET_SANITIZER}" STREQUAL "" AND
       NOT "${SMATCHET_SANITIZER}" STREQUAL "off")
        set(_smatchet_harden FALSE)
    endif()
    if(ANDROID)
        set(_smatchet_harden FALSE)
    endif()

    if(_smatchet_harden AND MSVC)
        add_compile_options("$<$<NOT:$<CONFIG:Debug>>:/guard:cf>")
        add_link_options("$<$<NOT:$<CONFIG:Debug>>:/guard:cf>" /DYNAMICBASE /NXCOMPAT)
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            add_link_options(/HIGHENTROPYVA)
            if(SMATCHET_HARDENING_CET)
                add_link_options("$<$<NOT:$<CONFIG:Debug>>:/CETCOMPAT>")
            endif()
        endif()
        message(STATUS "Smatchet hardening: Control Flow Guard, ASLR, DEP (CET shadow stack: ${SMATCHET_HARDENING_CET})")
    elseif(_smatchet_harden AND NOT WIN32)
        include(CheckCXXCompilerFlag)
        add_compile_options(-fstack-protector-strong)
        check_cxx_compiler_flag(-fstack-clash-protection SMATCHET_HAS_STACK_CLASH_PROTECTION)
        if(SMATCHET_HAS_STACK_CLASH_PROTECTION)
            add_compile_options(-fstack-clash-protection)
        endif()
        check_cxx_compiler_flag(-fcf-protection=full SMATCHET_HAS_CF_PROTECTION)
        if(SMATCHET_HAS_CF_PROTECTION)
            add_compile_options(-fcf-protection=full)
        endif()
        # Some distributions' compilers predefine _FORTIFY_SOURCE for optimized builds, at level 2 or
        # at the stricter 3. Such a toolchain is left alone, so a level 3 is never lowered. Elsewhere
        # level 2 is set: -U first, because redefining a macro is an error under -Werror, and for
        # optimized configurations only, because glibc rejects _FORTIFY_SOURCE at -O0.
        include(CheckCXXSourceCompiles)
        set(_smatchet_saved_required_flags "${CMAKE_REQUIRED_FLAGS}")
        set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -O2")
        check_cxx_source_compiles("
            #if !defined(_FORTIFY_SOURCE) || _FORTIFY_SOURCE < 2
            #error not predefined
            #endif
            int main() { return 0; }"
            SMATCHET_TOOLCHAIN_PREDEFINES_FORTIFY)
        set(CMAKE_REQUIRED_FLAGS "${_smatchet_saved_required_flags}")
        if(NOT SMATCHET_TOOLCHAIN_PREDEFINES_FORTIFY)
            add_compile_options(
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-U_FORTIFY_SOURCE>"
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-D_FORTIFY_SOURCE=2>")
        endif()
        set(CMAKE_POSITION_INDEPENDENT_CODE ON)
        include(CheckPIESupported)
        check_pie_supported(OUTPUT_VARIABLE _smatchet_pie_output LANGUAGES C CXX)
        if(NOT CMAKE_C_LINK_PIE_SUPPORTED OR NOT CMAKE_CXX_LINK_PIE_SUPPORTED)
            message(WARNING "Smatchet hardening: the linker cannot produce PIE executables: ${_smatchet_pie_output}")
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_link_options(LINKER:-z,relro LINKER:-z,now LINKER:-z,noexecstack)
        endif()
        message(STATUS "Smatchet hardening: stack protector, FORTIFY (optimized configs), PIE, RELRO")
    else()
        message(STATUS "Smatchet hardening: not applied (SMATCHET_HARDENING=${SMATCHET_HARDENING}, "
                       "sanitizer='${SMATCHET_SANITIZER}', toolchain defaults in effect)")
    endif()
endmacro()
