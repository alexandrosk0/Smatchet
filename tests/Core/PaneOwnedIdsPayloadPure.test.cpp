// PaneOwnedIdsPayloadPure.test.cpp — the saved owned id set's payload (cache-hardening RP-4): {"v":1,"ids":[…]} both
// ways, the 4 MiB cap on both sides, and the strict shape the restore accepts (anything else is refused, never
// restored half-way).

#include "Sync/PaneOwnedIdsPayloadPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::paneowned::DecodePaneOwnedIds;
using smatchet::paneowned::EncodePaneOwnedIds;
using smatchet::paneowned::kMaxPaneOwnedPayloadBytes;

TEST_CASE("pane-owned payload: encode then decode round-trips the ids in order") {
    const std::vector<std::string> ids = {"ABC-2", "ABC-1", "issue \"quoted\" \\ id"};
    std::string payload;
    REQUIRE(EncodePaneOwnedIds(ids, payload));
    CHECK(payload.find("\"v\":1") != std::string::npos);
    std::vector<std::string> back;
    REQUIRE(DecodePaneOwnedIds(payload, back));
    CHECK(back == ids);

    REQUIRE(EncodePaneOwnedIds(std::vector<std::string>(), payload));
    REQUIRE(DecodePaneOwnedIds(payload, back));
    CHECK(back.empty());
}

TEST_CASE("pane-owned payload: the byte cap holds on both sides") {
    // About 4.5 MiB of ids: refused by the encoder, which leaves the output empty.
    std::vector<std::string> many(500000, std::string("PROJECT-1234"));
    std::string payload = "stale";
    CHECK_FALSE(EncodePaneOwnedIds(many, payload));
    CHECK(payload.empty());

    // A payload over the cap is not parsed at all.
    std::string big = "{\"v\":1,\"ids\":[\"";
    big.append(kMaxPaneOwnedPayloadBytes, 'x');
    big += "\"]}";
    std::vector<std::string> out = {"left over"};
    CHECK_FALSE(DecodePaneOwnedIds(big, out));
    CHECK(out.empty());

    // Just under the cap still round-trips.
    std::vector<std::string> fits(200000, std::string("PROJECT-1234"));
    REQUIRE(EncodePaneOwnedIds(fits, payload));
    CHECK(payload.size() <= kMaxPaneOwnedPayloadBytes);
    REQUIRE(DecodePaneOwnedIds(payload, out));
    CHECK(out.size() == fits.size());
}

TEST_CASE("pane-owned payload: an empty id or invalid UTF-8 is not encoded") {
    std::string payload;
    CHECK_FALSE(EncodePaneOwnedIds({"A-1", ""}, payload));
    CHECK(payload.empty());
    CHECK_FALSE(EncodePaneOwnedIds({std::string("\xff\xfe")}, payload));
    CHECK(payload.empty());
}

TEST_CASE("pane-owned payload: only the exact shape decodes") {
    const char* const rejected[] = {
        "",                                                                 // empty
        "not json",                                                         // malformed
        "{\"v\":1,\"ids\":[\"A-1\"]",                                       // truncated
        "[\"A-1\"]",                                                        // not an object
        "{\"ids\":[\"A-1\"]}",                                              // no version
        "{\"v\":2,\"ids\":[\"A-1\"]}",                                      // wrong version
        "{\"v\":0,\"ids\":[]}",                                             // wrong version
        "{\"v\":\"1\",\"ids\":[\"A-1\"]}",                                  // version as a string
        "{\"v\":1.0,\"ids\":[\"A-1\"]}",                                    // version as a float
        "{\"v\":true,\"ids\":[\"A-1\"]}",                                   // version as a bool
        "{\"v\":1}",                                                        // no ids
        "{\"v\":1,\"ids\":\"A-1\"}",                                        // ids not an array
        "{\"v\":1,\"ids\":[\"A-1\",2]}",                                    // a non-string id
        "{\"v\":1,\"ids\":[\"A-1\",null]}",                                 // a null id
        "{\"v\":1,\"ids\":[[\"A-1\"]]}",                                    // a nested array
        "{\"v\":1,\"ids\":[\"\"]}",                                         // an empty id
        "{\"v\":1,\"ids\":[],\"extra\":0}",                                 // an extra member
        "{\"v\":1,\"ids\":[]} trailing",                                    // trailing text
        "[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]", // too deep for the bounded parse
    };
    for (const char* text : rejected) {
        CAPTURE(text);
        std::vector<std::string> out = {"left over"};
        CHECK_FALSE(DecodePaneOwnedIds(text, out));
        CHECK(out.empty());
    }
    std::vector<std::string> out;
    CHECK(DecodePaneOwnedIds("{\"ids\":[\"A-1\"],\"v\":1}", out)); // member order does not matter
    CHECK(out == std::vector<std::string>({"A-1"}));
}
