// What the User Info window can show about a person on Linear: their recent changes, their teams and who is in them.
// A scripted server on the loopback address stands in for Linear.

#include "LinearClient.h"

#include <doctest/doctest.h>

TEST_CASE("Linear activity: not offered") {
    LinearClient client("http://127.0.0.1:1/graphql", "key");
    CHECK(client.Activity() == nullptr);
}
