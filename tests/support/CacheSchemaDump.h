#pragma once
// CacheSchemaDump — a normalized text form of a cache database's schema, for the schema snapshot
// (tests/Core/CacheSchemaSnapshot.test.cpp) and the release-fixture compatibility test.
//
// One line per table, column and index, built from PRAGMA table_info / index_list / index_xinfo rather than from
// sqlite_master.sql: a column added later by ALTER TABLE and the same column in a fresh CREATE TABLE produce the same
// lines, so a database upgraded from an old release and a new one compare equal when their shapes are equal. Columns
// are listed by name, not by position, for the same reason. SQLite's own objects (sqlite_*) are left out.
//
// What a line holds: a column's declared type, NOT NULL, default and primary-key position; a table's AUTOINCREMENT;
// an index's columns with their order and any non-default collation, whether it is unique and whether it is partial.
// Not covered: CHECK and foreign-key constraints, triggers and views (the cache has none; a trigger or a view is
// refused on import, Persistence AGENTS.md).
//
// Header-only, C++14; needs SQLiteCpp (linked by every test target that opens the cache).

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace smatchet_tests {

namespace cache_schema_detail {

inline std::string QuoteIdent(const std::string& name) {
    std::string out = "\"";
    for (const char c : name) {
        out += c;
        if (c == '"') {
            out += '"';
        }
    }
    out += '"';
    return out;
}

/// True when the table was declared with AUTOINCREMENT (ids are then never reused, which the queues rely on).
/// PRAGMA table_info does not report it; the declaration does.
inline bool IsAutoincrement(SQLite::Database& db, const std::string& table) {
    SQLite::Statement q(db, "SELECT instr(upper(sql), 'AUTOINCREMENT') FROM sqlite_master WHERE type = 'table' "
                            "AND name = ?");
    q.bind(1, table);
    return q.executeStep() && q.getColumn(0).getInt() > 0;
}

inline std::vector<std::string> TableNames(SQLite::Database& db) {
    std::vector<std::string> names;
    SQLite::Statement q(db, "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite\\_%' "
                            "ESCAPE '\\' ORDER BY name");
    while (q.executeStep()) {
        names.push_back(q.getColumn(0).getString());
    }
    return names;
}

inline std::vector<std::string> ColumnLines(SQLite::Database& db, const std::string& table) {
    std::vector<std::string> lines;
    SQLite::Statement q(db, "PRAGMA table_info(" + QuoteIdent(table) + ")");
    while (q.executeStep()) {
        const std::string name = q.getColumn(1).getString();
        const std::string type = q.getColumn(2).getString();
        const int notNull = q.getColumn(3).getInt();
        const std::string dflt = q.getColumn(4).isNull() ? std::string("-") : q.getColumn(4).getString();
        const int pk = q.getColumn(5).getInt();
        lines.push_back("  column " + table + "." + name + " " + (type.empty() ? std::string("-") : type) +
                        " notnull=" + std::to_string(notNull) + " default=" + dflt + " pk=" + std::to_string(pk));
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

inline std::vector<std::string> IndexLines(SQLite::Database& db, const std::string& table) {
    struct Index {
        std::string Name;
        int Unique = 0;
        std::string Origin;
        int Partial = 0;
    };
    std::vector<Index> indexes;
    {
        SQLite::Statement q(db, "PRAGMA index_list(" + QuoteIdent(table) + ")");
        while (q.executeStep()) {
            Index index;
            index.Name = q.getColumn(1).getString();
            index.Unique = q.getColumn(2).getInt();
            index.Origin = q.getColumn(3).getString();
            index.Partial = q.getColumn(4).getInt();
            indexes.push_back(index);
        }
    }
    std::vector<std::string> lines;
    for (const Index& index : indexes) {
        std::string columns;
        SQLite::Statement q(db, "PRAGMA index_xinfo(" + QuoteIdent(index.Name) + ")");
        while (q.executeStep()) {
            if (q.getColumn(5).getInt() == 0) {
                continue; // an auxiliary (rowid) column, not a key column
            }
            if (!columns.empty()) {
                columns += ",";
            }
            columns += q.getColumn(2).isNull() ? std::string("<expr>") : q.getColumn(2).getString();
            if (q.getColumn(3).getInt() != 0) {
                columns += " DESC";
            }
            const std::string collation = q.getColumn(4).isNull() ? std::string() : q.getColumn(4).getString();
            if (!collation.empty() && collation != "BINARY") {
                columns += " COLLATE " + collation;
            }
        }
        // An automatic index has a name SQLite numbers by creation order; its origin and columns name it. The primary
        // key's index is listed too: the column lines (pk=N) carry neither its sort order nor its collation.
        const std::string name = index.Origin == "c"    ? index.Name
                                 : index.Origin == "pk" ? std::string("<primary key>")
                                                        : std::string("<constraint>");
        lines.push_back("  index " + table + " " + name + " unique=" + std::to_string(index.Unique) + " (" + columns +
                        ")" + (index.Partial != 0 ? " partial" : ""));
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

} // namespace cache_schema_detail

/// Every table, column and index of `db`, one per line, in a stable order.
inline std::vector<std::string> DumpCacheSchema(SQLite::Database& db) {
    std::vector<std::string> lines;
    for (const std::string& table : cache_schema_detail::TableNames(db)) {
        lines.push_back("table " + table);
        if (cache_schema_detail::IsAutoincrement(db, table)) {
            lines.push_back("  autoincrement " + table);
        }
        for (const std::string& line : cache_schema_detail::ColumnLines(db, table)) {
            lines.push_back(line);
        }
        for (const std::string& line : cache_schema_detail::IndexLines(db, table)) {
            lines.push_back(line);
        }
    }
    return lines;
}

/// `lines` without the block of each table in `tables` (its `table` line and the indented lines under it).
inline std::vector<std::string> WithoutTables(const std::vector<std::string>& lines,
                                              const std::set<std::string>& tables) {
    std::vector<std::string> out;
    bool skipping = false;
    for (const std::string& line : lines) {
        if (line.compare(0, 6, "table ") == 0) {
            skipping = tables.count(line.substr(6)) != 0;
        }
        if (!skipping) {
            out.push_back(line);
        }
    }
    return out;
}

/// The lines of `expected` that `actual` does not hold.
inline std::vector<std::string> MissingLines(const std::vector<std::string>& expected,
                                             const std::vector<std::string>& actual) {
    const std::set<std::string> have(actual.begin(), actual.end());
    std::vector<std::string> missing;
    for (const std::string& line : expected) {
        if (have.count(line) == 0) {
            missing.push_back(line);
        }
    }
    return missing;
}

inline std::string JoinLines(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& line : lines) {
        out += line;
        out += '\n';
    }
    return out;
}

} // namespace smatchet_tests
