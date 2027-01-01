#include "LocalCacheManager.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Whether the tables of a file from elsewhere are the ones this app creates. The reference is a cache the app has just
// made in memory, so a new table or column needs no change here, except a column that is added to an existing queue
// table: kLaterColumns.

namespace {

struct ColumnShape {
    std::string Type;
    bool NotNull = false;
    bool HasDefault = false;
    std::string Default;
    int KeyPosition = 0;
};

struct TableShape {
    std::map<std::string, ColumnShape> Columns;
    bool KeyIsIndex = false; ///< the primary key is not the row number itself
    bool AutoIncrement = false;
};

/// What `AddColumnIfMissing` adds to the queue tables: a file of an older version may lack it.
const char* const kLaterColumns[] = {"archived_at",        "backend_key",           "claimed_at",
                                     "claimed_by",         "conflict_context_json", "has_merge_conflict",
                                     "has_original_value", "original_rich_value",   "original_value",
                                     "queued_account",     "sent_display_value"};

/// True when the statement uses AUTOINCREMENT, not when a quoted text or a comment only says so.
bool SaysAutoIncrement(const std::string& sql) {
    std::string word;
    for (std::size_t i = 0; i <= sql.size(); ++i) {
        const char c = i < sql.size() ? sql[i] : ' ';
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || (c & 0x80) != 0) { // as SQLite does
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            continue;
        }
        if (word == "autoincrement") {
            return true;
        }
        word.clear();
        if (sql.compare((std::min)(i, sql.size()), 2, "/*") == 0 ||
            sql.compare((std::min)(i, sql.size()), 2, "--") == 0) {
            return false; // no version of the app writes a comment
        }
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            i = sql.find(c == '[' ? ']' : c, i + 1);
            if (i == std::string::npos) {
                return false;
            }
        }
    }
    return false;
}

TableShape ShapeOf(SQLite::Database& other, const std::string& table) { // `table`: letters, digits and _ only
    TableShape shape;
    SQLite::Statement columns(other, "PRAGMA main.table_info(" + table + ")");
    while (columns.executeStep()) {
        ColumnShape& column = shape.Columns[columns.getColumn(1).getString()];
        column.Type = columns.getColumn(2).getString();
        std::transform(column.Type.begin(), column.Type.end(), column.Type.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        column.NotNull = columns.getColumn(3).getInt() != 0;
        column.HasDefault = !columns.getColumn(4).isNull();
        column.Default = columns.getColumn(4).getString();
        column.KeyPosition = columns.getColumn(5).getInt();
    }
    SQLite::Statement indexes(other, "PRAGMA main.index_list(" + table + ")");
    while (indexes.executeStep()) {
        shape.KeyIsIndex = shape.KeyIsIndex || indexes.getColumn(3).getString() == "pk";
    }
    SQLite::Statement sql(other, "SELECT sql FROM main.sqlite_master WHERE type = 'table' AND name = ?");
    sql.bind(1, table);
    shape.AutoIncrement = sql.executeStep() && SaysAutoIncrement(sql.getColumn(0).getString());
    return shape;
}

/// Tables and indexes share their names: one of the other kind makes `CREATE ... IF NOT EXISTS` fail.
std::map<std::string, std::string> KindsByName(SQLite::Database& other) {
    std::map<std::string, std::string> kinds;
    SQLite::Statement q(other, "SELECT name, type FROM main.sqlite_master WHERE 1");
    while (q.executeStep()) {
        kinds[q.getColumn(0).getString()] = q.getColumn(1).getString();
    }
    return kinds;
}

std::vector<std::string> TableNames(SQLite::Database& other) {
    std::vector<std::string> names;
    SQLite::Statement q(other, "SELECT name FROM main.sqlite_master WHERE type = 'table'");
    while (q.executeStep()) {
        names.push_back(q.getColumn(0).getString());
    }
    return names;
}

bool IsLowerCase(const std::string& name) {
    return std::none_of(name.begin(), name.end(), [](unsigned char c) { return std::isupper(c) != 0; });
}

bool MayBeMissing(const std::string& table, const std::string& column) {
    return table.compare(0, 8, "pending_") == 0 &&
           std::find(std::begin(kLaterColumns), std::end(kLaterColumns), column) != std::end(kLaterColumns);
}

/// True when a write of this app to `there` would be stored as in `ours`.
bool SameColumn(const ColumnShape& ours, const ColumnShape& there) {
    if (there.Type != ours.Type || there.KeyPosition != ours.KeyPosition || (there.NotNull && !ours.NotNull)) {
        return false;
    }
    if (ours.HasDefault) {
        return there.HasDefault && there.Default == ours.Default;
    }
    return !there.HasDefault || ours.NotNull; // one that every write names: an added column needs a default
}

bool SameTable(const std::string& table, const TableShape& ours, const TableShape& there) {
    if (there.KeyIsIndex != ours.KeyIsIndex || there.AutoIncrement != ours.AutoIncrement) {
        return false;
    }
    for (const std::pair<const std::string, ColumnShape>& column : ours.Columns) {
        const std::map<std::string, ColumnShape>::const_iterator found = there.Columns.find(column.first);
        if (found == there.Columns.end() ? !MayBeMissing(table, column.first)
                                         : !SameColumn(column.second, found->second)) {
            return false;
        }
    }
    return std::all_of(there.Columns.begin(), there.Columns.end(),
                       [&ours, &table](const std::pair<const std::string, ColumnShape>& column) {
                           return ours.Columns.count(column.first) != 0 ||
                                  // of a newer version, perhaps; SQLite takes `Backend_Key` for `backend_key`
                                  (table != "sqlite_sequence" && IsLowerCase(column.first) &&
                                   (!column.second.NotNull || column.second.HasDefault) &&
                                   column.second.KeyPosition == 0);
                       });
}

} // namespace

bool LocalCacheManager::HasOtherTableShapes(SQLite::Database& other) {
    struct Reference {
        std::map<std::string, TableShape> Tables;
        std::map<std::string, std::string> Kinds;
    };
    static const Reference kOurs = []() {
        LocalCacheManager fresh(":memory:");
        const ConnGuard guard(fresh, "HasOtherTableShapes");
        Reference reference;
        for (const std::string& table : TableNames(fresh.conn(guard))) {
            reference.Tables[table] = ShapeOf(fresh.conn(guard), table);
        }
        reference.Kinds = KindsByName(fresh.conn(guard));
        return reference;
    }();
    for (const std::pair<const std::string, std::string>& entry : KindsByName(other)) {
        const std::map<std::string, std::string>::const_iterator ours = kOurs.Kinds.find(entry.first);
        if (ours == kOurs.Kinds.end()) {
            continue;
        }
        if (entry.second != ours->second ||
            (entry.second == "table" &&
             !SameTable(entry.first, kOurs.Tables.at(entry.first), ShapeOf(other, entry.first)))) {
            return true;
        }
    }
    return false;
}
