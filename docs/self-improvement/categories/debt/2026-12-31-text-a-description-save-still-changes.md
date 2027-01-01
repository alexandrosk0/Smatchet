# Text that saving a description still changes

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-31
- **Status**: open
- **Last-reviewed**: 2026-12-31

## What happened

A Jira or Plane description is turned into Markdown to edit it, and back to save it (`Source/Core/src/AdfToMarkdown.cpp`). #3441, #3522, #3540, #3550, #3560, #3579 and the change that adds this entry fixed the losses found so far. These are known and left:

- **Backslashes** go missing before `|`, `&` or `<`, in a run at the end of a text, and in text that also has a link.
- **Inline code that starts inside the brackets of a line like `[label]: text`** (Plane, `<p>[label<code>]: text</code></p>`) still makes that line disappear.
- **A link whose text has a later line starting with `[label]:`** is no link any more. Its text stays, and its address shows as text.
- **Headings, tables and rules inside a list item** (Plane) come out after the list.
- **A nested list whose first item is empty or starts with code** (Plane), or holds only a line break (Jira), right under text, makes that text a heading.
- **Struck text or inline code with a line break in it** (Plane) can still open a code block that takes the following text with it, when backticks or tildes stand around it.
- **Two lists of the same kind in a row** become one list.
- **Plain text that looks like Markdown** (`*x*`, `# h`, `- x`) becomes formatting. The editor leaves typed Markdown alone on purpose, so this needs the decision that slice 1-J of `docs/plans/active/first-party-quality-campaign.md` makes (finding COR-14).

## Proposed change

Take the last point with slice 1-J: one escape function for plain text would also settle the backslash cases. Two lists in a row need a separator that Markdown reads as nothing, or a second list marker (`*`), which starts a new list. Headings and tables in an item need the item's indent, as code blocks have it. Each case gets a save test in `tests/Core/MarkdownConvertAdf.test.cpp`.
