#pragma once

// DraftStore.h — what the user typed and has not sent yet, kept across a close, a restart and a crash
// (docs/plans/input-ux-w2-drafts-undo.md). One store per process, keyed by (surface, scope); the bounds
// and the file format are in DraftStorePure.h.
//
// Any thread may call any function. The UI thread only takes a short lock around an in-memory map; the
// file is read and written on the store's own worker (Pillar 2). Start/Stop mirror ConfigSaveWorker.h:
// Start once the UI has a config, Stop at shutdown (writes what is pending, then joins). Without Start
// (unit tests, the CLI) drafts live in memory only.

#include "DraftStorePure.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace drafts {

/// `<user data directory>smatchet_drafts.json`, next to smatchet_views.json.
std::string DefaultPath();

/// Starts the worker: it reads `path`, merges it under any draft typed meanwhile, then writes the
/// store back each time it changes (after typing pauses, at least every couple of seconds). Another window may
/// use the same file: every write takes `<path>.lock`, reads the file again and merges what changed there. A file
/// that cannot be read is never written over. Idempotent — a second Start while running is logged and ignored.
void Start(const std::string& path);

/// Writes a pending change, then joins the worker. Idempotent; safe when never started. After Stop the
/// store keeps working in memory, without writing.
void Stop();

/// True once the file read at Start has finished (or failed), and always when the store was never
/// started. A surface that restores at app start waits for this before deciding there is no draft.
bool IsLoaded();

/// Stores `text` for (surface, scope); empty text erases. False when the draft is over a bound and
/// was not kept (DraftStorePure.h). `base` is what the field held when the draft started (optional).
bool Put(const std::string& surface, const std::string& scope, const std::string& text,
         const std::string& base = std::string());
bool Get(const std::string& surface, const std::string& scope, DraftEntry& out);
void Erase(const std::string& surface, const std::string& scope);
/// The texts kept for `surfaces` under `scope`, by surface, and the erase of them all: each one step, so another
/// writer's entries are seen, or go, together and never in part.
std::map<std::string, std::string> GetAll(const std::string& scope, const std::vector<std::string>& surfaces);
void EraseAll(const std::string& scope, const std::vector<std::string>& surfaces);
/// The user emptied fields that held the entries `shown`: drops those, and `notes` too once none of `texts` is left,
/// in one step. Entries the user never saw stay: the ones not in `shown`, and, unlike EraseAll, whatever a drafts file
/// holds that was not read yet.
void EraseShown(const std::string& scope, const std::vector<std::string>& shown, const std::vector<std::string>& texts,
                const std::vector<std::string>& notes);
/// Erases only while the stored text is `text` (see DraftMap::EraseIfText).
void EraseIfText(const std::string& surface, const std::string& scope, const std::string& text);
void EraseSurface(const std::string& surface);

enum class PutIfNoneResult : unsigned char {
    Stored,      ///< every text that is not empty was stored
    NotReady,    ///< the drafts file was not read yet, or no worker runs to write it
    AlreadyKept, ///< one of the texts' surfaces holds a draft: nothing changed
    Full,        ///< another draft would have to go to make room: nothing was stored
    Rejected     ///< a text is over a bound: nothing was stored
};

/// (surface, text) rows of one scope.
using DraftTexts = std::vector<std::pair<std::string, std::string>>;

/// For a writer other than the user: stores `texts` under `scope`, all or none, and only when no surface among them
/// holds a draft. Never replaces or drops a draft this process keeps; another process's draft for the same key is met
/// only when the files are merged, and there the later one stays (not under kQuickCreateScope: that one is per window).
/// `notes` are entries that describe the texts: each is replaced, an empty one is removed.
PutIfNoneResult PutIfNone(const std::string& scope, const DraftTexts& texts, const DraftTexts& notes);

/// A kept draft without its text.
struct DraftInfo {
    std::string Surface;
    std::string Scope;
    std::size_t TextBytes = 0;
    std::int64_t UpdatedUnixMs = 0;
};
/// Fills `out` with every kept draft, ordered by surface and scope. False, with `out` empty, in the states in which
/// PutIfNone answers NotReady: an empty list would then say that nothing is kept.
bool List(std::vector<DraftInfo>& out);
/// Fills `texts` with the text of every draft kept for `surface`. False, with `texts` empty, when List is.
bool ListTexts(const std::string& surface, std::vector<std::string>& texts);

/// The unsent new issue (kQuickCreateScope) belongs to one running window: another window's is never this one's. Asks
/// for one whose window has ended, and makes it this window's own once the worker found it: true in that call. Call it
/// in each frame in which the Create issue window waits, empty; the worker stops looking soon after the last call.
/// Always false while this window keeps a new issue itself.
bool TakeLeftBehindNewIssue();

/// Test hook: forget every draft (the next write empties the file). Any thread.
void ResetForTests();

} // namespace drafts
} // namespace smatchet
