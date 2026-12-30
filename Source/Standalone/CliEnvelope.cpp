// CliEnvelope.cpp — the unified CLI's defensive JSON readers and the envelope emitters. Split out
// of CliArgs.cpp into its own tiny TU (the same way CliExitCodes.cpp was) so the stdout contract
// below is unit-tested directly, without linking the heavy CliArgs.cpp (httplib / winsock / command
// registry) into the doctest rig. See tests/Core/CliEnvelopeEmit.test.cpp.
//
// The product envelope goes to stdout; every diagnostic goes to stderr. A caller that captures both
// through one pipe (`out="$(Smatchet.exe cmd ... 2>&1)"`, as the Bucket-E lane does) makes stdout
// fully buffered, so the envelope has to be flushed explicitly: left in the stdio buffer it only
// reaches the pipe at process exit and is lost if the process dies in teardown first.

#include "CliCommandRunner_Internal.h"
#include "Commands/Command.h" // DumpWireJson

#include <nlohmann/json.hpp>

#include <cstdio>
#include <string>

namespace smatchet {
namespace cli {
namespace detail {

// Safe JSON value extractors — never throw on type mismatch or missing keys.
// ParseArgs stores every --key=value as a string, and external responses can
// have any shape; defensive reads avoid type_error.302 from nlohmann.

bool SafeBool(const nlohmann::json& j, const char* key, bool fallback) {
    try {
        if (!j.is_object() || !j.contains(key))
            return fallback;
        const auto& v = j[key];
        if (v.is_boolean())
            return v.get<bool>();
        if (v.is_number_integer())
            return v.get<long long>() != 0;
        if (v.is_string()) {
            const std::string s = v.get<std::string>();
            return s == "true" || s == "1" || s == "yes" || s == "on";
        }
        return fallback;
    } catch (...) { // catch-all-ok: defensive JSON read - any access/type error yields the fallback
        return fallback;
    }
}

std::string SafeString(const nlohmann::json& j, const char* key, const std::string& fallback) {
    try {
        if (!j.is_object() || !j.contains(key))
            return fallback;
        const auto& v = j[key];
        if (v.is_string())
            return v.get<std::string>();
        if (v.is_null())
            return fallback;
        // Numeric / boolean → stringify for display purposes.
        return v.dump();
    } catch (...) { // catch-all-ok: defensive JSON read - any access/type error yields the fallback
        return fallback;
    }
}

int SafeInt(const nlohmann::json& j, const char* key, int fallback) {
    try {
        if (!j.is_object() || !j.contains(key))
            return fallback;
        const auto& v = j[key];
        if (v.is_number_integer())
            return static_cast<int>(v.get<long long>());
        if (v.is_number_float())
            return static_cast<int>(v.get<double>());
        if (v.is_string()) {
            try {
                return std::stoi(v.get<std::string>());
            } catch (...) { // catch-all-ok: non-numeric string -> fallback int
                return fallback;
            }
        }
        return fallback;
    } catch (...) { // catch-all-ok: defensive JSON read - any access/type error yields the fallback
        return fallback;
    }
}

/// Return j[key] as a nested object, or an empty object on any mismatch.
nlohmann::json SafeObject(const nlohmann::json& j, const char* key) {
    try {
        if (!j.is_object() || !j.contains(key))
            return nlohmann::json::object();
        const auto& v = j[key];
        return v.is_object() ? v : nlohmann::json::object();
    } catch (...) { // catch-all-ok: defensive JSON read - non-object/access error yields an empty object
        return nlohmann::json::object();
    }
}

namespace {

void WriteEnvelopeToStdout(const nlohmann::json& envelope, bool pretty, bool quiet) {
    if (!quiet) {
        try {
            std::fprintf(
                stdout, "%s\n",
                pretty ? smatchet::cmd::DumpWireJson(envelope, 2).c_str()
                       : smatchet::cmd::DumpWireJson(envelope).c_str()); // CLI stdout — product output, not logging
        } catch (...) {          // catch-all-ok: serialize failure emits a handler-error envelope to stdout
            std::fprintf(stdout, // CLI stdout — product output, not logging
                         "{\"ok\":false,\"error\":{\"code\":\"handler-error\","
                         "\"message\":\"failed to serialize envelope\"}}\n");
        }
        return;
    }
    if (!SafeBool(envelope, "ok", false)) {
        return;
    }
    nlohmann::json data = SafeObject(envelope, "data");
    if (data.contains("items") && data["items"].is_array()) {
        for (const auto& it : data["items"]) {
            if (it.is_string()) {
                std::fprintf(stdout, "%s\n", it.get<std::string>().c_str()); // CLI stdout — product output, not logging
            } else if (it.is_object() && it.contains("id") && it["id"].is_string()) {
                std::fprintf(stdout, "%s\n",
                             it["id"].get<std::string>().c_str()); // CLI stdout — product output, not logging
            } else if (it.is_object() && it.contains("name") && it["name"].is_string()) {
                std::fprintf(stdout, "%s\n",
                             it["name"].get<std::string>().c_str()); // CLI stdout — product output, not logging
            } else {
                std::fprintf(stdout, "%s\n",
                             smatchet::cmd::DumpWireJson(it).c_str()); // CLI stdout — product output, not logging
            }
        }
        return;
    }
    if (data.is_string()) {
        std::fprintf(stdout, "%s\n", data.get<std::string>().c_str()); // CLI stdout — product output, not logging
        return;
    }
    if (data.is_number() || data.is_boolean() || data.is_null()) {
        std::fprintf(stdout, "%s\n",
                     smatchet::cmd::DumpWireJson(data).c_str()); // CLI stdout — product output, not logging
        return;
    }
    std::fprintf(stdout, "%s\n", smatchet::cmd::DumpWireJson(data).c_str()); // CLI stdout — product output, not logging
}

} // namespace

void EmitEnvelope(const nlohmann::json& envelope, bool pretty, bool quiet) {
    WriteEnvelopeToStdout(envelope, pretty, quiet);
    // Push the envelope to the pipe/file now rather than at exit. One flush after the shared body
    // covers the full, quiet and serialize-failure branches alike; a failed flush (closed pipe) has
    // no recovery here, so its result is intentionally not consulted.
    std::fflush(stdout); // CLI stdout — product output, not logging
}

void EmitErrorToStderr(const nlohmann::json& envelope) {
    // stderr is unbuffered (C11 7.21.3p7), so an error envelope never waits in a stdio buffer.
    std::fprintf(stderr, "%s\n",
                 smatchet::cmd::DumpWireJson(envelope).c_str()); // CLI stdout — product output, not logging
}

} // namespace detail

} // namespace cli
} // namespace smatchet
