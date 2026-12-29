#ifndef SMATCHET_TESTS_CONFIG_CONTRACT_ENTRIES_H
#define SMATCHET_TESTS_CONFIG_CONTRACT_ENTRIES_H

// The entries of the settings-file contract surface. Shared by the test of the light build
// (tests/Commands/ConfigContractSnapshot.posix.test.cpp) and the test of the full application
// (tests/ui/contract_app_profile.test.cpp), so both write the same lines. Test-framework-free.

#include "ContractSnapshot.h"

#include <nlohmann/json.hpp>

#include <string>

namespace smatchet_tests {
namespace contract {

constexpr int kMaxFlattenDepth = 8;

inline const char* JsonTypeName(const nlohmann::json& value) {
    if (value.is_boolean()) {
        return "bool";
    }
    if (value.is_number_integer()) {
        return "int";
    }
    if (value.is_number()) {
        return "number";
    }
    if (value.is_string()) {
        return "string";
    }
    if (value.is_array()) {
        return "array";
    }
    if (value.is_object()) {
        return "object";
    }
    return "null";
}

// One entry per leaf. An empty object is a leaf too, so a key whose default is `{}` is still listed. The config
// nests two or three levels; the depth cap only bounds the recursion.
inline void AppendConfigKeys(const std::string& path, const nlohmann::json& value, int depth, Entries& entries) {
    if (value.is_object() && !value.empty() && depth < kMaxFlattenDepth) {
        for (nlohmann::json::const_iterator it = value.begin(); it != value.end(); ++it) {
            AppendConfigKeys(path.empty() ? it.key() : path + "." + it.key(), it.value(), depth + 1, entries);
        }
        return;
    }
    entries["key " + path] = std::string(JsonTypeName(value)) + " = " + value.dump();
}

} // namespace contract
} // namespace smatchet_tests

#endif // SMATCHET_TESTS_CONFIG_CONTRACT_ENTRIES_H
