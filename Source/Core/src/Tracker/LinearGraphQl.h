#ifndef SMATCHET_LINEAR_GRAPHQL_H
#define SMATCHET_LINEAR_GRAPHQL_H

// Private header: one read-only Linear GraphQL request, and what its reply means.

#include "LinearClientHelpers.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <string>

namespace smatchet {
namespace linear {

/// The error of a Linear reply the caller rejected: no reply (Transport, RequestNotSent kept), a refusal named in
/// `errors` (RateLimited, Auth), a rejected HTTP status, an unreadable 200 (Parse), or a 200 carrying any other
/// `errors` (Unknown). `parsed` is the parsed body, discarded when it is not JSON. Never Ok.
TrackerError ClassifyLinearFailure(const cpr::Response& response, const nlohmann::json& parsed);

/// Sends one read-only GraphQL document and returns the reply's `data` object, empty when it has none. Never for a
/// mutation: a read may be sent again. Blocks; worker threads only.
Result<nlohmann::json, TrackerError> PostLinearQuery(const LinearRequestAuth& auth, const std::string& document,
                                                     const nlohmann::json& variables);

/// PostLinearQuery for a document with one object, `key`, in its reply; a reply without it is a Parse error.
Result<nlohmann::json, TrackerError> PostLinearObjectQuery(const LinearRequestAuth& auth, const std::string& document,
                                                           const nlohmann::json& variables, const char* key);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_GRAPHQL_H
