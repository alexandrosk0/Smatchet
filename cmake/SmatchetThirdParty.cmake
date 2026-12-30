# smatchet_patch_or_die(<var> <find> <replace> <label>)
#   In-place string(REPLACE) on the contents held in the variable named <var>,
#   but message(FATAL_ERROR) if NEITHER <find> NOR <replace> is present in the
#   contents — i.e. the patch target vanished (most likely a dependency version
#   bump changed the upstream source) so the REPLACE would silently no-op and a
#   load-bearing fix would be dropped while the build stays green.
#
#   This is the supply-chain guard the plain `string(REPLACE)` change-detector
#   pattern cannot give: that pattern only diffs before/after and cannot tell
#   "already patched / nothing to do" from "patch target VANISHED → silent
#   no-op → the load-bearing fix is gone."
#
#   Idempotent by construction: re-running after the patch has already been
#   applied is a clean no-op, because once <replace> is present the find-or-
#   already-present guard passes via the <replace> branch and the REPLACE has
#   nothing left to match. This also means a multi-step patch whose later steps
#   only rewrite text produced by earlier steps is safe to route here AS LONG AS
#   the earlier (primary) steps run first — on a fresh tree those later steps see
#   their <replace> text already present (produced by the primary step) and pass
#   via the already-present branch.
#
#   Use this for every patch whose silent no-op would be a real defect. A purely
#   cosmetic best-effort replace (e.g. a cmake_minimum_required bump that only
#   suppresses a deprecation warning) may stay a plain string(REPLACE) — FATAL-ing
#   when such a target legitimately disappears would be wrong.
function(smatchet_patch_or_die _var _find _replace _label)
    set(_contents "${${_var}}")
    string(FIND "${_contents}" "${_find}" _find_pos)
    string(FIND "${_contents}" "${_replace}" _replace_pos)
    if(_find_pos EQUAL -1 AND _replace_pos EQUAL -1)
        message(FATAL_ERROR
            "smatchet_patch_or_die: patch target for '${_label}' not found — neither the "
            "original nor the already-patched text is present. A dependency bump likely changed "
            "the upstream source; re-derive this patch before continuing.")
    endif()
    string(REPLACE "${_find}" "${_replace}" _contents "${_contents}")
    set(${_var} "${_contents}" PARENT_SCOPE)
endfunction()

function(smatchet_prepare_cpr)
    # Bundled libcurl CMake probes ioctlsocket(FIONBIO) with int*; GCC 14+
    # rejects int* vs u_long*. Winsock uses u_long, so force the successful
    # result for GCC and clang-cl (native MSVC handles this internally).
    if(WIN32 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        set(HAVE_IOCTLSOCKET_FIONBIO 1 CACHE INTERNAL "curl: ioctlsocket FIONBIO (GCC14+ / clang-cl probe fix)" FORCE)
    endif()
    # Android: cpr 1.9.2 (cpr-src/CMakeLists.txt) FATAL_ERRORs at configure time if
    # no SSL backend is selected, because cpr::Response/Header/Error are PUBLIC types
    # the whole tree depends on. On Windows cpr auto-selects WinSSL; on Android there
    # is no system TLS the bundled curl can find, so we force the OpenSSL backend and
    # rely on a per-ABI prebuilt OpenSSL provisioned by the caller (CI / preset) via
    # OPENSSL_ROOT_DIR + explicit OPENSSL_{SSL,CRYPTO}_LIBRARY / OPENSSL_INCLUDE_DIR.
    #
    # CMAKE_FIND_ROOT_PATH_MODE_* default to ONLY under android.toolchain.cmake, which
    # re-roots every find_package() probe into the NDK sysroot and hides an OpenSSL
    # installed outside it. Both find_package(OpenSSL) calls (cpr's, then bundled
    # curl's) must succeed, so widen the modes to BOTH for this configure. The actual
    # absolute paths stay caller-supplied (runtime-dependent: $RUNNER_TEMP in CI) — do
    # not hardcode them here. This is the Slice 1 TLS-backend spike deliverable.
    #
    # This block is the SINGLE authoritative home for these TLS-backend cache vars: it
    # runs before add_subdirectory(cpr) and FORCE-wins over any pre-seed, so it applies
    # to a raw `cmake -DANDROID=...` invocation too — they are deliberately NOT mirrored
    # in the android-ndk-arm64 preset (that copy was removed to keep this DRY).
    if(ANDROID)
        set(CPR_FORCE_OPENSSL_BACKEND ON CACHE BOOL "Android: force cpr OpenSSL backend (no system TLS)" FORCE)
        set(OPENSSL_USE_STATIC_LIBS TRUE CACHE BOOL "Android: link the prebuilt static OpenSSL" FORCE)
        set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH CACHE STRING "Android: find OpenSSL outside the NDK sysroot" FORCE)
        set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH CACHE STRING "Android: find OpenSSL outside the NDK sysroot" FORCE)
        set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH CACHE STRING "Android: find OpenSSL outside the NDK sysroot" FORCE)

        # CA trust (WS2 / Issue #1068). A stock Android device exposes no CA bundle to the
        # NDK-built libcurl, and libcurl (unlike the curl CLI) never reads the CURL_CA_BUNDLE
        # *env* var — only the compile-time CURL_CA_BUNDLE define (its default CAINFO) or an
        # explicit CURLOPT_CAINFO.
        #
        # PRIMARY trust anchor is now the RUNTIME seam, NOT these compile-time defines:
        # android_main.cpp extracts the APK-bundled Mozilla cacert.pem to the app private dir at
        # boot and feeds the actual path into Core via TrackerHttpPure::SetCaBundlePath; every
        # tracker verb then sets an explicit CURLOPT_CAINFO from it (TrackerHttpUtils::
        # MakeTrackerSslOptions). That path is resolved at runtime — it does not assume a fixed
        # applicationId or user id, so it is correct on user 0, secondary users, and work profiles.
        #
        # The defines below are DEMOTED to a documented defense-in-depth fallback (kept, not
        # removed, to avoid a fail-closed regression should the runtime seam ever be skipped):
        #   * CURL_CA_BUNDLE — baked default CAINFO at the deterministic primary-user path. Only
        #     consulted if no explicit CURLOPT_CAINFO is set; the runtime seam normally sets one,
        #     so this is the backstop. (TLS proven live earlier: read HTTP 200 + write PUT HTTP 204
        #     against real Jira.)
        #   * CURL_CA_PATH=none — we FORCE it to disable curl's autodetected
        #     /system/etc/security/cacerts default CApath, but this does NOT survive: cpr's own
        #     CMakeLists.txt re-sets CURL_CA_PATH back to the system store AFTER this block runs
        #     (it is included via add_subdirectory below). Harmless — the runtime CAINFO is an
        #     explicit cafile and takes precedence, so the stale system CApath is never consulted.
        #     Left in for documentation + in case cpr's ordering changes upstream.
        # CURL_CA_FALLBACK stays on so OpenSSL's SSL_CERT_FILE env (also set by the host shell)
        # is honored as a secondary net if both the runtime CAINFO and the baked default are unset.
        set(CURL_CA_BUNDLE "/data/user/0/com.smatchet.mobile/files/cacert.pem" CACHE STRING "Android: defense-in-depth fallback CAINFO; runtime TrackerHttpPure seam is primary" FORCE)
        set(CURL_CA_PATH "none" CACHE STRING "Android: attempt to disable the autodetected system CApath (cpr re-sets this; explicit CAINFO wins anyway)" FORCE)
        set(CURL_CA_FALLBACK ON CACHE BOOL "Android: also honor OpenSSL SSL_CERT_FILE as a secondary CA net" FORCE)

        # Gradle multi-ABI convenience. CI / the arm64 preset pin OPENSSL_ROOT_DIR (+ the
        # explicit lib/include paths) per single-ABI build. The Gradle externalNativeBuild
        # path drives BOTH abis from one invocation and cannot interpolate ${ANDROID_ABI}
        # into a static -D argument, so when the caller did NOT pin OPENSSL_ROOT_DIR we
        # derive the per-ABI prebuilt from one base dir + ${ANDROID_ABI} (x86_64 /
        # arm64-v8a subdirs, the layout build-android-openssl.sh installs). The base may
        # arrive via -D or the environment; the explicit FindOpenSSL vars below make the
        # later find_package(OpenSSL) a direct path lookup (no sysroot probe).
        if(NOT OPENSSL_ROOT_DIR)
            if(NOT SMATCHET_ANDROID_OPENSSL_BASE AND DEFINED ENV{SMATCHET_ANDROID_OPENSSL_BASE})
                set(SMATCHET_ANDROID_OPENSSL_BASE "$ENV{SMATCHET_ANDROID_OPENSSL_BASE}")
            endif()
            if(SMATCHET_ANDROID_OPENSSL_BASE)
                set(_smatchet_ossl_abi "${SMATCHET_ANDROID_OPENSSL_BASE}/${ANDROID_ABI}")
                # Issue #1068: a complete static OpenSSL for the ABI means ALL THREE —
                # libssl.a, libcrypto.a, and the public headers. A partial tree (e.g. a
                # half-finished build-android-openssl.sh run, or a base dir missing one
                # ABI) used to emit message(WARNING) and fall through to a sysroot probe.
                # A stock NDK sysroot has NO OpenSSL, so that probe finds nothing and the
                # build silently ships a TLS-broken APK (no Jira over HTTPS). Fail-fast at
                # configure instead — a loud, actionable error beats a runtime TLS failure.
                if(EXISTS "${_smatchet_ossl_abi}/lib/libssl.a"
                   AND EXISTS "${_smatchet_ossl_abi}/lib/libcrypto.a"
                   AND EXISTS "${_smatchet_ossl_abi}/include/openssl/opensslv.h")
                    set(OPENSSL_ROOT_DIR "${_smatchet_ossl_abi}" CACHE PATH "Android per-ABI OpenSSL (derived from base)" FORCE)
                    set(OPENSSL_INCLUDE_DIR "${_smatchet_ossl_abi}/include" CACHE PATH "Android per-ABI OpenSSL include (derived)" FORCE)
                    set(OPENSSL_SSL_LIBRARY "${_smatchet_ossl_abi}/lib/libssl.a" CACHE FILEPATH "Android per-ABI libssl (derived)" FORCE)
                    set(OPENSSL_CRYPTO_LIBRARY "${_smatchet_ossl_abi}/lib/libcrypto.a" CACHE FILEPATH "Android per-ABI libcrypto (derived)" FORCE)
                    message(STATUS "Smatchet: derived Android OpenSSL for ${ANDROID_ABI}: ${_smatchet_ossl_abi}")
                else()
                    message(FATAL_ERROR
                        "SMATCHET_ANDROID_OPENSSL_BASE='${SMATCHET_ANDROID_OPENSSL_BASE}' is set but a complete "
                        "static OpenSSL for ABI '${ANDROID_ABI}' was not found under '${_smatchet_ossl_abi}' "
                        "(need lib/libssl.a, lib/libcrypto.a, include/openssl/opensslv.h). "
                        "Android requires a pinned static OpenSSL — silent sysroot fallback ships a TLS-broken build. "
                        "Build it with scripts/dev/build-android-openssl.sh, or pin OPENSSL_ROOT_DIR explicitly. (Issue #1068)")
                endif()
            endif()
        endif()

        # FindOpenSSL links the private libraries pkg-config lists for a static openssl. By default that is the
        # HOST's openssl.pc: a host OpenSSL built with zstd and jitterentropy (Ubuntu 26.04) put
        # `-lzstd -l:libjitterentropy.a` on the NDK link line. Let pkg-config see only the target OpenSSL. Not
        # CMAKE_DISABLE_FIND_PACKAGE_PkgConfig: before CMake 3.31 FindOpenSSL calls pkg_check_modules unguarded.
        # The results are cached, so a build tree configured before this needs a fresh configure.
        set(_smatchet_target_pkgconfig "${CMAKE_BINARY_DIR}/no-host-pkgconfig")
        if(OPENSSL_ROOT_DIR)
            set(_smatchet_target_pkgconfig "${OPENSSL_ROOT_DIR}/lib/pkgconfig")
        endif()
        set(ENV{PKG_CONFIG_LIBDIR} "${_smatchet_target_pkgconfig}")
        set(ENV{PKG_CONFIG_PATH} "")
    endif()
    # Smatchet uses libcurl for HTTPS transport but does not need zlib-backed
    # transfer decoding in the standalone runtime.
    set(CURL_ZLIB OFF CACHE BOOL "Disable optional curl zlib support" FORCE)
endfunction()

# A git clone has no time limit of its own: when the server stops sending, the configure step waits
# until the CI job is cancelled. With these two variables git gives up after a minute without data,
# and FetchContent's clone script tries again (three times in all). They reach git because every
# child process of this configure inherits them. A variable the caller has set is kept; http.lowSpeed*
# from the git configuration is not, because git lets the environment win.
# They count once the connection is up: a server that goes silent during the TLS handshake costs 300
# seconds a try, a limit of libcurl for which git has no setting.
function(smatchet_limit_stalled_git_transfers)
    if(NOT DEFINED ENV{GIT_HTTP_LOW_SPEED_LIMIT})
        set(ENV{GIT_HTTP_LOW_SPEED_LIMIT} 1) # bytes per second: slow is fine, silent is not
    endif()
    if(NOT DEFINED ENV{GIT_HTTP_LOW_SPEED_TIME})
        set(ENV{GIT_HTTP_LOW_SPEED_TIME} 60) # seconds
    endif()
endfunction()

# Time limits of an archive download, in seconds: without data, and for one try as a whole. The second
# also covers the TLS handshake, which the first does not. After a timeout CMake 3.27 and later tries
# again, up to six times in all; an older one stops.
set(SMATCHET_ARCHIVE_TIME_LIMITS INACTIVITY_TIMEOUT 60 TIMEOUT 120)

# nlohmann/json pin: the release archive (111 KB: headers, CMake files, natvis, licence), because a
# clone brings the whole history of a header-only library (331 MB). Its files are the ones of the
# commit below. scripts/dev/gen-sbom.py reads these three values. To bump: change the version, take
# the archive's SHA-256 from a download of the URL below, and the commit from
#   git ls-remote https://github.com/nlohmann/json.git refs/tags/v<version>
set(SMATCHET_JSON_VERSION "3.11.3")
set(SMATCHET_JSON_SHA256 "d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d")
set(SMATCHET_JSON_GIT_COMMIT "9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03")

function(smatchet_declare_json)
    FetchContent_Declare(json
        URL "https://github.com/nlohmann/json/releases/download/v${SMATCHET_JSON_VERSION}/json.tar.xz"
        URL_HASH "SHA256=${SMATCHET_JSON_SHA256}"
        ${SMATCHET_ARCHIVE_TIME_LIMITS}
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
endfunction()

# libcurl pin. cpr 1.9.2 bundles libcurl 7.80.0 (November 2021), which has a long list of
# published vulnerabilities; cpr itself cannot move (1.10 and later need C++17). FetchContent
# keeps the FIRST declaration of a name, so declaring `curl` here, before cpr's CMakeLists runs,
# makes cpr's own FetchContent_MakeAvailable(curl) build this release instead.
#
# These three values are the single source of truth for the pin: scripts/dev/gen-sbom.py reads
# them so the bill of materials and the OSV scan cover libcurl. To bump: change the version,
# take the archive's SHA-256 from a download of the URL below, and the commit from
#   git ls-remote https://github.com/curl/curl.git 'refs/tags/curl-<major>_<minor>_<patch>^{}'
set(SMATCHET_CURL_VERSION "8.24.0")
set(SMATCHET_CURL_SHA256 "fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174")
set(SMATCHET_CURL_GIT_COMMIT "e84766b621302deca6061aa5687a24e73bfaabbe")

function(smatchet_declare_curl)
    string(REPLACE "." "_" _curl_tag "${SMATCHET_CURL_VERSION}")
    FetchContent_Declare(curl
        URL "https://github.com/curl/curl/releases/download/curl-${_curl_tag}/curl-${SMATCHET_CURL_VERSION}.tar.xz"
        URL_HASH "SHA256=${SMATCHET_CURL_SHA256}"
        ${SMATCHET_ARCHIVE_TIME_LIMITS}
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)

    # TLS backend. cpr 1.9.2 selects it with the pre-7.81 option names (CMAKE_USE_SCHANNEL,
    # CMAKE_USE_OPENSSL), which this libcurl no longer reads, so it is set here under the
    # current names: the Windows native stack on Windows, OpenSSL everywhere else (the
    # host's on Linux, the pinned static build on Android).
    if(WIN32)
        set(CURL_USE_SCHANNEL ON CACHE BOOL "libcurl: Windows native TLS" FORCE)
        set(CURL_USE_OPENSSL OFF CACHE BOOL "libcurl: OpenSSL is not used on Windows" FORCE)
    else()
        set(CURL_USE_OPENSSL ON CACHE BOOL "libcurl: OpenSSL TLS" FORCE)
    endif()

    # HTTP and HTTPS only. cpr asks for this with HTTP_ONLY, which this libcurl no longer
    # reads either; without the list below every protocol handler (FTP, SMTP, FILE, ...)
    # would be compiled in and reachable from a URL.
    foreach(_smatchet_curl_protocol
            DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMTP TELNET TFTP WEBSOCKETS)
        set(CURL_DISABLE_${_smatchet_curl_protocol} ON CACHE BOOL "libcurl: HTTP(S) only" FORCE)
    endforeach()

    # Optional dependencies libcurl would otherwise pick up from whatever the build machine has
    # installed. Off, so every build has the same feature set and links nothing unpinned.
    foreach(_smatchet_curl_optional
            CURL_USE_LIBPSL CURL_USE_LIBSSH2 CURL_USE_LIBSSH USE_LIBIDN2 USE_NGHTTP2 CURL_BROTLI CURL_ZSTD
            CURL_USE_GSSAPI CURL_USE_GSASL ENABLE_ARES CURL_USE_PKGCONFIG CURL_USE_CMAKECONFIG CURL_LTO
            BUILD_LIBCURL_DOCS BUILD_MISC_DOCS ENABLE_CURL_MANUAL BUILD_EXAMPLES CURL_ENABLE_EXPORT_TARGET
            PICKY_COMPILER)
        set(${_smatchet_curl_optional} OFF CACHE BOOL "libcurl: not used by Smatchet" FORCE)
    endforeach()
    set(BUILD_STATIC_LIBS ON CACHE BOOL "libcurl: static library" FORCE)
    set(CURL_DISABLE_INSTALL ON CACHE BOOL "libcurl: no install rules" FORCE)
endfunction()

# After cpr has added libcurl: the version actually configured must be the pinned one. A stale
# source cache, or a FETCHCONTENT_SOURCE_DIR_CURL left pointing at an old checkout, would otherwise
# build the previous libcurl without a word. A git checkout of the tag reports "<version>-DEV",
# which is the same code. Same escalation as the credits drift guard: warn locally, fail under CI.
function(smatchet_check_curl_version)
    FetchContent_GetProperties(curl SOURCE_DIR _curl_source_dir)
    set(_curlver_h "${_curl_source_dir}/include/curl/curlver.h")
    set(_curl_found "unknown")
    if(_curl_source_dir AND EXISTS "${_curlver_h}")
        file(STRINGS "${_curlver_h}" _curlver_line REGEX "^#define LIBCURL_VERSION \"")
        if(_curlver_line MATCHES "\"([0-9]+\\.[0-9]+\\.[0-9]+)")
            set(_curl_found "${CMAKE_MATCH_1}")
        endif()
    endif()
    if(_curl_found STREQUAL SMATCHET_CURL_VERSION)
        return()
    endif()
    set(_msg
        "libcurl ${_curl_found} was configured, but cmake/SmatchetThirdParty.cmake pins ${SMATCHET_CURL_VERSION}.\n"
        "Remove the stale source directory (${_curl_source_dir}) or the FETCHCONTENT_SOURCE_DIR_CURL override and configure again.")
    if(DEFINED ENV{CI})
        message(FATAL_ERROR ${_msg})
    else()
        message(WARNING ${_msg})
    endif()
endfunction()

function(smatchet_patch_cpr_after_fetch cpr_source_dir)
    # cpr 1.9.2 sets an IDE folder on the `libcurl` target. In the pinned libcurl that name is an
    # alias (the real target is libcurl_static), and CMake refuses set_property on an alias.
    set(_cpr_cmakelists "${cpr_source_dir}/CMakeLists.txt")
    file(READ "${_cpr_cmakelists}" _cpr_cmakelists_contents)
    set(_cpr_cmakelists_patched "${_cpr_cmakelists_contents}")
    smatchet_patch_or_die(_cpr_cmakelists_patched
        "    set_property(TARGET libcurl PROPERTY FOLDER \"external\")"
        "    # (IDE folder for libcurl dropped: an alias target in the pinned libcurl)"
        "cpr CMakeLists.txt libcurl FOLDER property")
    if(NOT _cpr_cmakelists_patched STREQUAL _cpr_cmakelists_contents)
        file(WRITE "${_cpr_cmakelists}" "${_cpr_cmakelists_patched}")
        message(STATUS "Patched cpr CMakeLists.txt (libcurl alias target).")
    endif()
    # MSVC C4244: Body(File) used int for tellg() (streamoff). Patch vendored
    # header after fetch rather than carrying a fork.
    set(_cpr_body_h "${cpr_source_dir}/include/cpr/body.h")
    if(EXISTS "${_cpr_body_h}")
        file(READ "${_cpr_body_h}" _cpr_body_h_contents)
        set(_cpr_body_h_patched "${_cpr_body_h_contents}")
        # Load-bearing: these silence MSVC C4244 under /WX. A silent no-op after a
        # cpr bump would resurface the warning-as-error; FATAL at configure is the
        # clearer failure (names which patch target vanished).
        smatchet_patch_or_die(_cpr_body_h_patched
            "int length = is.tellg();"
            "const std::streamoff length = is.tellg();"
            "cpr body.h tellg streamoff")
        smatchet_patch_or_die(_cpr_body_h_patched
            "buffer.resize(length);"
            "buffer.resize(static_cast<size_t>(length));"
            "cpr body.h buffer.resize cast")
        smatchet_patch_or_die(_cpr_body_h_patched
            "is.read(&buffer[0], length);"
            "is.read(buffer.data(), static_cast<std::streamsize>(length));"
            "cpr body.h is.read cast")
        if(NOT _cpr_body_h_patched STREQUAL _cpr_body_h_contents)
            file(WRITE "${_cpr_body_h}" "${_cpr_body_h_patched}")
            message(STATUS "Patched cpr include/cpr/body.h (streamoff / resize / read).")
        endif()
    endif()
    # cpr 1.9.2 callback.h names intptr_t but includes neither <cstdint> nor a header that brings it in. Toolchains
    # that stop including it transitively (the Clang ASan monkey lane, the posix-core-check lane) fail with
    # "unknown type name 'intptr_t'" (#2453). Add the include once; the guard keeps repeated configures from
    # stacking it.
    set(_cpr_callback_h "${cpr_source_dir}/include/cpr/callback.h")
    if(EXISTS "${_cpr_callback_h}")
        file(READ "${_cpr_callback_h}" _cpr_callback_h_contents)
        string(FIND "${_cpr_callback_h_contents}" "#include <cstdint>" _cpr_has_cstdint)
        if(_cpr_has_cstdint EQUAL -1)
            set(_cpr_callback_h_patched "${_cpr_callback_h_contents}")
            smatchet_patch_or_die(_cpr_callback_h_patched
                "#include <functional>"
                "#include <cstdint>\n#include <functional>"
                "cpr callback.h intptr_t include")
            file(WRITE "${_cpr_callback_h}" "${_cpr_callback_h_patched}")
            message(STATUS "Patched cpr include/cpr/callback.h (intptr_t needs <cstdint>).")
        endif()
    endif()
endfunction()

# For a git dependency whose checkout this build patches in place: call before FetchContent_Populate.
# When an existing checkout (a local one, or a CI cache restored by its fallback key) is not at the
# pinned commit, FetchContent's update step stashes the patched files, moves to the new commit and
# re-applies the stash. That conflicts as soon as upstream changed the same lines, and the configure
# fails. The patches are applied again after populate, so they are dropped from the old checkout first.
# Only tracked files are restored, and only when the commit is about to change. The pinned commit is
# read from the dependency's own `FetchContent_Declare(<name> ... GIT_TAG <sha>` line in the root
# CMakeLists.txt (the line the SBOM generator reads too), so it is written in one place only.
function(smatchet_unpatch_checkout_before_pin_change name)
    file(STRINGS "${CMAKE_SOURCE_DIR}/CMakeLists.txt" _declare_line
         REGEX "^FetchContent_Declare\\(${name} .*GIT_TAG [0-9a-fA-F]+")
    if(NOT _declare_line MATCHES "GIT_TAG ([0-9a-fA-F]+)")
        return()
    endif()
    set(_pinned_commit "${CMAKE_MATCH_1}")
    string(TOUPPER "${name}" _upper_name)
    if(FETCHCONTENT_SOURCE_DIR_${_upper_name})
        return() # a checkout the developer supplied is never touched
    endif()
    set(_checkout "${FETCHCONTENT_BASE_DIR}/${name}-src")
    if(NOT EXISTS "${_checkout}/.git")
        return()
    endif()
    find_package(Git QUIET)
    if(NOT GIT_FOUND)
        return()
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${_checkout}" rev-parse HEAD
        OUTPUT_VARIABLE _head
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _head_result)
    if(NOT _head_result EQUAL 0 OR _head STREQUAL _pinned_commit)
        return()
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${_checkout}" checkout -- .
        RESULT_VARIABLE _restore_result
        OUTPUT_QUIET
        ERROR_QUIET)
    if(_restore_result EQUAL 0)
        message(STATUS "${name}: pin changed, restored the patched files of the previous checkout before updating.")
    else()
        message(WARNING "${name}: could not restore the patched files in ${_checkout}; delete that directory if the update fails.")
    endif()
endfunction()

function(smatchet_prepare_sqlitecpp)
    set(SQLITECPP_RUN_CPPLINT OFF CACHE BOOL "Disable linting" FORCE)
    set(SQLITECPP_RUN_CPPCHECK OFF CACHE BOOL "Disable cppcheck" FORCE)
endfunction()

function(smatchet_patch_sqlitecpp_after_populate sqlitecpp_source_dir)
    # Cosmetic / best-effort: only suppresses a CMake deprecation warning about
    # pre-3.10 compatibility. Left a plain string(REPLACE) — if a future SQLiteCpp
    # bumps its own cmake_minimum_required past 3.10 this target legitimately
    # disappears, and FATAL-ing on that would be wrong. Not routed through
    # smatchet_patch_or_die.
    set(_sqlitecpp_cmakelists "${sqlitecpp_source_dir}/CMakeLists.txt")
    if(EXISTS "${_sqlitecpp_cmakelists}")
        file(READ "${_sqlitecpp_cmakelists}" _sqlitecpp_cmakelists_contents)
        string(REPLACE "cmake_minimum_required(VERSION 3.5)"
                       "cmake_minimum_required(VERSION 3.10)"
                       _sqlitecpp_patched_contents
                       "${_sqlitecpp_cmakelists_contents}")
        if(NOT _sqlitecpp_patched_contents STREQUAL _sqlitecpp_cmakelists_contents)
            file(WRITE "${_sqlitecpp_cmakelists}" "${_sqlitecpp_patched_contents}")
        endif()
    endif()

    # MinGW/GCC: fixed-width integer typedefs no longer leak from libstdc++
    # transitive includes; SQLiteCpp up to 3.3.1 used int32_t/int64_t/... without
    # <cstdint> in Statement.h (later releases include it, and the guard below skips them). Load-bearing on MinGW/GCC (compile failure if
    # dropped) → routed through smatchet_patch_or_die.
    #
    # The outer `NOT MATCHES "#include <cstdint>"` is a real idempotency guard
    # here (NOT redundant with the helper): the patch's <find> is "#include
    # <memory>", which stays a substring of the patched "#include <memory>\n
    # #include <cstdint>" form, so re-running the bare helper would append a
    # second <cstdint>. The guard skips entirely once <cstdint> is present. On a
    # fresh fetch (new dep version) where <cstdint> is absent, the guard lets the
    # helper run — and the helper FATALs if "#include <memory>" itself vanished.
    set(_sqlitecpp_statement_h "${sqlitecpp_source_dir}/include/SQLiteCpp/Statement.h")
    if(EXISTS "${_sqlitecpp_statement_h}")
        file(READ "${_sqlitecpp_statement_h}" _sqlitecpp_statement_h_contents)
        if(NOT _sqlitecpp_statement_h_contents MATCHES "#include <cstdint>")
            set(_sqlitecpp_statement_h_patched "${_sqlitecpp_statement_h_contents}")
            smatchet_patch_or_die(_sqlitecpp_statement_h_patched
                "#include <memory>"
                "#include <memory>\n#include <cstdint>"
                "SQLiteCpp Statement.h <cstdint> for MinGW/GCC")
            if(NOT _sqlitecpp_statement_h_patched STREQUAL _sqlitecpp_statement_h_contents)
                file(WRITE "${_sqlitecpp_statement_h}" "${_sqlitecpp_statement_h_patched}")
                message(STATUS "Patched SQLiteCpp include/SQLiteCpp/Statement.h (<cstdint> for MinGW/GCC).")
            endif()
        endif()
    endif()
endfunction()

function(smatchet_prepare_httplib)
    # We only use the plain HTTP server surface today. Letting cpp-httplib
    # auto-detect compression/TLS support pulls unnecessary runtime
    # dependencies into the standalone publish artifact.
    set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "Disable optional cpp-httplib OpenSSL auto-linking" FORCE)
    set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "Disable optional cpp-httplib zlib auto-linking" FORCE)
    set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "Disable optional cpp-httplib brotli auto-linking" FORCE)
    # cpp-httplib >= v0.20 adds a zstd auto-detect (v0.49 bump, #1588). Same
    # rationale as the three above — plus a cross-compile hazard: find_package
    # on a host with zstd dev headers marks the INTERFACE target
    # CPPHTTPLIB_ZSTD_SUPPORT, and the Android NDK sysroot then fails
    # `#include <zstd.h>` while compiling SmatchetMergeWatchNotifyServer.cpp.
    set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "Disable optional cpp-httplib zstd auto-linking" FORCE)
endfunction()
