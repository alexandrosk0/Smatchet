#ifndef SMATCHET_LINEAR_GRAPHQL_H
#define SMATCHET_LINEAR_GRAPHQL_H

// Private header: one Linear GraphQL request, and what its reply means.

#include "LinearClientHelpers.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <functional>
#include <string>

namespace smatchet {
namespace linear {

/// The error of a Linear reply the caller rejected: no reply (Transport, RequestNotSent kept), a refusal named in
/// `errors` (RateLimited, Auth, ServerError), a rejected HTTP status, an unreadable 200 (Parse), or a 200 carrying any
/// other `errors` (InvalidRequest; after a mutation that alone does not prove that nothing was written). `parsed` is
/// the parsed body, discarded when it is not JSON. Never Ok.
TrackerError ClassifyLinearFailure(const cpr::Response& response, const nlohmann::json& parsed);

/// Sends one read-only GraphQL document and returns the reply's `data` object, empty when it has none. Never for a
/// mutation: a read may be sent again. `cancelled` ends the waits between attempts; the error is then Cancelled.
/// Blocks; worker threads only.
Result<nlohmann::json, TrackerError> PostLinearQuery(const LinearRequestAuth& auth, const std::string& document,
                                                     const nlohmann::json& variables,
                                                     const std::function<bool()>& cancelled = nullptr);

/// PostLinearQuery for a document with one object, `key`, in its reply; a reply without it is a Parse error.
Result<nlohmann::json, TrackerError> PostLinearObjectQuery(const LinearRequestAuth& auth, const std::string& document,
                                                           const nlohmann::json& variables, const char* key,
                                                           const std::function<bool()>& cancelled = nullptr);

/// Sends one mutation, never twice once it may have left this machine, and returns its payload (`data.<mutationName>`)
/// when that says `success: true`. A failure keeps its kind, so an unreachable host is retryable. A kind that is
/// ProvablyNotApplied is only for a write Linear did not make; a reply that leaves it open (unreadable, no answer for
/// the mutation, an error from after the write) is Parse, ServerError or Unknown, never to be resent blind. Blocks;
/// worker threads only.
Result<nlohmann::json, TrackerError> PostLinearMutation(const LinearRequestAuth& auth, const std::string& document,
                                                        const nlohmann::json& variables, const char* mutationName);

/// Reads a list that belongs to one issue page by page, with `document($id, $after)`. `takePage` keeps one reply's
/// `data`, sets `cursor` to the next page (empty at the end) and returns false when it cannot read it. A list that is
/// not read to its end is an error, named by `what` ("comments"), so that a cut one never passes for the whole.
TrackerError ReadIssuePages(const LinearRequestAuth& auth, const std::string& document, const std::string& identifier,
                            const char* what, int maxPages,
                            const std::function<bool(const nlohmann::json& data, std::string& cursor)>& takePage);

/// The issue UUID behind a Linear identifier ("ENG-123"), which the grid carries (CachedTicket.id) and a write needs.
/// An Err keeps its kind and has RequestNotSent, since the write it is for was not sent.
Result<std::string, TrackerError> ResolveIssueUuid(const LinearRequestAuth& auth, const std::string& identifier);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_GRAPHQL_H
