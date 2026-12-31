# Negative-compile test for the format checks (COR-04, PLT-24): code with a wrong format string must not compile under
# SMATCHET_FORMAT_CHECK_FLAGS. It runs at configure time and fails the configure, so every lane that configures the
# tests enforces it, including those that build named targets and never run ctest.

set(_source "${CMAKE_CURRENT_SOURCE_DIR}/format_checks.cpp")
set(_include "${CMAKE_SOURCE_DIR}/Source/Core/include")
set(_include_dirs "${_include}")
set(_definitions ${SMATCHET_FORMAT_CHECK_FLAGS})
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# <case>=<diagnostic>. _diagnostic_prefix keeps the match off the command line, which the output repeats.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # Clang 20 moved a discarded SMATCHET_NODISCARD class from -Wunused-result to -Wunused-value.
    list(APPEND _definitions -Werror=unused-result -Werror=unused-value)
    set(_diagnostic_prefix "\\[-W[^\n]*")
    set(_cases
        LOG_WRONG_TYPE=format
        LOG_MISSING_ARGUMENT=format
        LOG_NOT_A_LITERAL=format-nonliteral
        LOCALIZED_WRONG_TYPE=format
        TRANSLATED_WRONG_TYPE=format
        RESULT_DISCARDED=unused-
        CLASS_DISCARDED=unused-)
    if(imgui_SOURCE_DIR)
        list(APPEND _include_dirs "${imgui_SOURCE_DIR}")
        list(APPEND _definitions -DSMATCHET_TEST_HAS_IMGUI "-DIMGUI_USER_CONFIG=\"SmatchetImConfig.h\"")
        list(APPEND _cases IMGUI_WRONG_TYPE=format IMGUI_COLORED_WRONG_TYPE=format)
    endif()
elseif(MSVC)
    set(_diagnostic_prefix "error ")
    set(_cases CRT_WRONG_TYPE=C4477 CRT_MISSING_ARGUMENT=C4473)
else()
    return()
endif()

# A configure whose inputs did not change skips the compiles.
set(_key "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} ${CMAKE_CXX_FLAGS} ${_definitions}")
foreach(_file "${_source}" "${CMAKE_CURRENT_LIST_FILE}" "${_include}/CompilerAttributes.h" "${_include}/Logger.h"
        "${_include}/SmatchetLocalization.h" "${_include}/SmatchetLocalizedImGui.h")
    file(SHA256 "${_file}" _hash)
    string(APPEND _key " ${_hash}")
endforeach()
string(SHA256 _key "${_key}")
if("${SMATCHET_FORMAT_CHECKS_PROVEN}" STREQUAL "${_key}")
    return()
endif()

function(_smatchet_try_format_case _case _compiled _output)
    try_compile(_ok "${CMAKE_CURRENT_BINARY_DIR}/${_case}" "${_source}"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${_include_dirs}"
        COMPILE_DEFINITIONS ${_definitions} "-DSMATCHET_CASE_${_case}"
        CXX_STANDARD 14
        CXX_STANDARD_REQUIRED ON
        OUTPUT_VARIABLE _log)
    set(${_compiled} "${_ok}" PARENT_SCOPE)
    set(${_output} "${_log}" PARENT_SCOPE)
    unset(_ok CACHE)
endfunction()

_smatchet_try_format_case(NONE _compiled _output)
if(NOT _compiled)
    message(FATAL_ERROR "tests/compile_fail/format_checks.cpp does not compile without a case:\n${_output}")
endif()
foreach(_entry IN LISTS _cases)
    string(REPLACE "=" ";" _entry "${_entry}")
    list(GET _entry 0 _case)
    list(GET _entry 1 _diagnostic)
    _smatchet_try_format_case("${_case}" _compiled _output)
    if(_compiled)
        message(FATAL_ERROR "The compiler accepted SMATCHET_CASE_${_case}: this mistake no longer fails a build (expected ${_diagnostic}).")
    elseif(NOT _output MATCHES "${_diagnostic_prefix}${_diagnostic}")
        message(FATAL_ERROR "SMATCHET_CASE_${_case} failed without ${_diagnostic}:\n${_output}")
    endif()
endforeach()
set(SMATCHET_FORMAT_CHECKS_PROVEN "${_key}" CACHE INTERNAL "Inputs of the last passing negative-compile test")
list(LENGTH _cases _count)
message(STATUS "Format checks: ${_count} wrong calls refused")
