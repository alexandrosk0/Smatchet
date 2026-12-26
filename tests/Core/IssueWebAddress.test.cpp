// IssueWebAddress: the address a double-click on an issue key opens (#2956).

#include <doctest/doctest.h>

#include "Ui/IssueWebAddress.h"

#include <string>

TEST_CASE("IssueWebAddress: the tracker's own address wins; without one it is made from the key") {
    CachedTicket ticket;
    ticket.id = "ENG-1";
    const auto build = [](const std::string& key) { return "https://built.example/" + key; };
    CHECK(IssueWebAddress(ticket, build) == "https://built.example/ENG-1");
    ticket.fieldValues["url"] = "https://linear.app/acme/issue/ENG-1";
    CHECK(IssueWebAddress(ticket, build) == "https://linear.app/acme/issue/ENG-1");
}
