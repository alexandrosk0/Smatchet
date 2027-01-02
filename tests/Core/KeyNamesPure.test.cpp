// Key names in brackets, left out on a device without a keyboard (Ui/KeyNamesPure.h).
#include "doctest/doctest.h"

#include "Ui/KeyNamesPure.h"

using smatchet::ui::WithoutKeyNames;

TEST_CASE("KeyNames: a bracket that starts with a key name goes, with the space before it") {
    CHECK(WithoutKeyNames("Paste (Ctrl+V)") == "Paste");
    CHECK(WithoutKeyNames("Save settings and sync issues (Ctrl+S).") == "Save settings and sync issues.");
    CHECK(WithoutKeyNames("Discard the draft (Esc in any field)") == "Discard the draft");
    CHECK(WithoutKeyNames("Remove this condition (Delete)") == "Remove this condition");
    CHECK(WithoutKeyNames("**bold** (Ctrl+B), *em* (Ctrl+I), # heading") == "**bold**, *em*, # heading");
}

TEST_CASE("KeyNames: the French names") {
    CHECK(WithoutKeyNames("Coller (Ctrl+V)") == "Coller");
    CHECK(WithoutKeyNames("Retirer cette condition (Suppr)") == "Retirer cette condition");
    CHECK(WithoutKeyNames("Vider la zone (\xC3\x89"
                          "chap dans la zone)") == "Vider la zone");
    CHECK(WithoutKeyNames("Valider (Entr\xC3\xA9"
                          "e)") == "Valider");
}

TEST_CASE("KeyNames: every other text stays as it is") {
    CHECK(WithoutKeyNames("") == "");
    CHECK(WithoutKeyNames("Revert last bulk edit (3 rows)") == "Revert last bulk edit (3 rows)");
    CHECK(WithoutKeyNames("Search: query (status = Done), or title (Ctrl+F)") ==
          "Search: query (status = Done), or title");
    CHECK(WithoutKeyNames("Undo Labels (Escalated) on SMX-1 (Ctrl+Z)") == "Undo Labels (Escalated) on SMX-1");
    CHECK(WithoutKeyNames("Not closed (Ctrl+V") == "Not closed (Ctrl+V");
    CHECK(WithoutKeyNames("Ends in (") == "Ends in (");
}

TEST_CASE("KeyNames: only the last brackets go from a text with a user's words in it") {
    using smatchet::ui::WithoutLastKeyName;
    CHECK(WithoutLastKeyName("Undo Time (Enter hours) on SMX-1 (Ctrl+Z)") == "Undo Time (Enter hours) on SMX-1");
    CHECK(WithoutLastKeyName("Undo Time (Enter hours) on SMX-1") == "Undo Time (Enter hours) on SMX-1");
    CHECK(WithoutLastKeyName("") == "");
    CHECK(WithoutLastKeyName("Undo Status on SMX-1") == "Undo Status on SMX-1");
    CHECK(WithoutLastKeyName("Undo Size (m2)") == "Undo Size (m2)");
}
