// The command palette's ImGui-free row decisions: when a developer command is listed (#2851) and how a row
// shares its width so the id and the shortcut never overlap (#2850).

#include <doctest/doctest.h>

#include "Commands/PaletteRowsPure.h"

using smatchet::cmd::LayoutPaletteRow;
using smatchet::cmd::PaletteQueryNamesCommandId;
using smatchet::cmd::PaletteRowLayout;
using smatchet::cmd::PaletteRowWidths;

namespace {

PaletteRowWidths Widths(float summary, float combo) {
    PaletteRowWidths w;
    w.Row = 580.0f;
    w.Title = 120.0f;
    w.Summary = summary;
    w.Id = 140.0f;
    w.Combo = combo;
    w.TextGap = 8.0f;
    w.IdGap = 24.0f;
    return w;
}

} // namespace

TEST_CASE("palette — a developer command is listed only for the start of its dotted id") {
    CHECK(PaletteQueryNamesCommandId("debug.", "debug.log_tail"));
    CHECK(PaletteQueryNamesCommandId("  Debug.LOG ", "debug.log_tail"));
    CHECK(PaletteQueryNamesCommandId("debug.log_tail", "debug.log_tail"));

    CHECK_FALSE(PaletteQueryNamesCommandId("", "debug.log_tail"));
    CHECK_FALSE(PaletteQueryNamesCommandId("   ", "debug.log_tail"));
    CHECK_FALSE(PaletteQueryNamesCommandId("debug", "debug.log_tail")); // a plain word, no dot
    CHECK_FALSE(PaletteQueryNamesCommandId("log_tail", "debug.log_tail"));
    CHECK_FALSE(PaletteQueryNamesCommandId("scenario.", "debug.log_tail"));
    CHECK_FALSE(PaletteQueryNamesCommandId("debug.log_tail.more", "debug.log_tail"));
}

TEST_CASE("palette row — with room for everything each part keeps its natural width") {
    const PaletteRowLayout l = LayoutPaletteRow(Widths(100.0f, 90.0f));
    CHECK(l.TitleW == doctest::Approx(120.0f));
    CHECK(l.SummaryX == doctest::Approx(128.0f));
    CHECK(l.SummaryW == doctest::Approx(100.0f));
    CHECK(l.IdX == doctest::Approx(252.0f));
    CHECK(l.IdW == doctest::Approx(140.0f));
    CHECK(l.ComboX == doctest::Approx(490.0f));
}

TEST_CASE("palette row — a long summary is shortened, and the id ends before the shortcut") {
    const PaletteRowLayout l = LayoutPaletteRow(Widths(900.0f, 90.0f));
    CHECK(l.IdW == doctest::Approx(140.0f));
    CHECK(l.SummaryW > 0.0f);
    CHECK(l.SummaryW < 900.0f);
    CHECK(l.SummaryX + l.SummaryW < l.IdX);
    CHECK(l.IdX + l.IdW < l.ComboX);

    // Without a shortcut the id ends at the row's edge.
    const PaletteRowLayout noCombo = LayoutPaletteRow(Widths(900.0f, 0.0f));
    CHECK(noCombo.IdX + noCombo.IdW == doctest::Approx(580.0f));
}

TEST_CASE("palette row — a row too narrow for the parts never yields a negative width or an overlap") {
    for (float row = 0.0f; row <= 600.0f; row += 20.0f) {
        CAPTURE(row);
        PaletteRowWidths w = Widths(900.0f, 90.0f);
        w.Row = row;
        const PaletteRowLayout l = LayoutPaletteRow(w);
        CHECK(l.TitleW >= 0.0f);
        CHECK(l.SummaryW >= 0.0f);
        CHECK(l.IdW >= 0.0f);
        if (l.IdW > 0.0f) {
            CHECK(l.IdX + l.IdW <= l.ComboX);
        }
    }
}

TEST_CASE("palette row — a row without an id gives the summary the whole rest of the row") {
    PaletteRowWidths w = Widths(2000.0f, 0.0f);
    w.Id = 0.0f; // a view-switcher row
    const PaletteRowLayout l = LayoutPaletteRow(w);
    CHECK(l.SummaryX + l.SummaryW == doctest::Approx(w.Row));
}

TEST_CASE("palette — a command that needs one of its optional arguments opens the form (#2916)") {
    smatchet::cmd::ParamSpec id;
    id.Name = "id";
    smatchet::cmd::ParamSpec index;
    index.Name = "index";
    smatchet::cmd::Command c;
    c.Params = {id, index};
    CHECK_FALSE(smatchet::cmd::NeedsArgForm(c)); // all optional: picking it runs it
    CHECK(smatchet::cmd::MissingArgs(c, {false, false}).empty());

    c.NeedsAnyParam = true;
    CHECK(smatchet::cmd::NeedsArgForm(c));
    CHECK(smatchet::cmd::MissingArgs(c, {false, false}) == "id / index");
    CHECK(smatchet::cmd::MissingArgs(c, {false, true}).empty());

    c.Params[0].Required = true;
    CHECK(smatchet::cmd::MissingArgs(c, {false, true}) == "id");
    c.NeedsAnyParam = false;
    CHECK(smatchet::cmd::NeedsArgForm(c));
}
