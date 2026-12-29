# Linear rows and queued writes belong to a workspace and a user

**Status:** accepted (2026-12-27; point 2 changed 2026-12-28)

Two Linear workspaces can use the same team key and the same issue keys, and nothing in an API key says which workspace it opens. Smatchet therefore asks Linear once per key, remembers the workspace and the user, and names both in the cache key and in every queued write (the hash of the key while the account is not known). Plan: `docs/plans/shipped/linear-account-identity.md`.

Evidence:
- GitHub Issue #3421: after a change to a key of another workspace with the same team key, rows of the first workspace stayed in the grid, and an edit of one could be sent to an issue of the other.
- Comparing API keys instead of accounts was safe but too strict: a renewed key of the same user left every queued write waiting for a key that no longer exists.

**Decision:**
1. **Remember the account, not the key.** The settings list `linear_accounts` holds, per key hash and host, hashes of the workspace and user ids, and the workspace's name and URL name. It holds no id, key, user name or email address, and the account code logs none.
2. **The workspace and the user are part of the cache key** (`Linear@<host>/<team>#<workspace hash>.<user hash>`, or `#k<key hash>` while they are not known). Asked whether users of one workspace on one computer should share the saved issues, the product owner answered "Keep them separate" (2026-12-28). A second user starts with an empty list until their first sync, offline too. A renewed key of the same user finds the same rows. Nothing is deleted when the user changes, so switching back shows the first user's rows again. Only the general age limit applies to them: a saved row that no view has listed for 30 days is removed, as for every tracker. The window "Issues That Left Views", which lists every site, hides the Linear rows of other users, and its "clear" leaves them alone. The windows follow the settings at once: from the frame in which they name another key, no Linear rows but those of that key's user leave the controller, for grids, exports, the assistant, scripts and commands alike, and all notifications so far are removed, except one whose "Undo" can still be pressed. The "User Info" window closes and forgets the person it showed. When Linear names the user of the key in use, nobody changed: undo, redo and an open cell editor stay.
3. **A write is sent only by the workspace and user that wrote it.** `cache_keys::ClassifyQueuedWrite` decides, for live and queued writes alike. A new key of the same user sends them; another user or workspace never does. The Linear client belongs to one cache key and refuses any other, so a change of user between the last check and the request sends nothing either.
4. **Unknown is never a match.** A queued write of an unknown account waits until the user confirms it with "Send with the current key", which shows the issue, the whole change and the workspace. If one value cannot be shown, it cannot be sent.
5. **Rows of an older version name no user.** They are shown only to the user of the API key that version's settings held (the settings mark that key, `read_older_rows`), and only as long as every key known on this computer for that host is of that one user; once the account is known, only rows whose address names the workspace, until the first sync. If that key cannot be proven, because it came from the environment, was removed or could not be read, or as soon as a key of anybody else is known, nobody with a key sees them. The switch deletes none. Two cases cannot be told apart and are accepted: rows that several people read with that version show to the one whose key it held last, and a settings file without the account list always counts as an older version's, also when somebody copied it here.

## Considered options

- **Keep comparing key hashes.** *Rejected*: renewing a key strands the queue, and rows of two workspaces still mix.
- **Ask Linear before each send.** *Rejected*: one more request per write, and nothing can be decided offline.
- **One set of rows per workspace, shared by its users.** *Rejected by the product owner*: rows of private teams would be visible to other users of the same computer and workspace. The price is that a second user of the workspace starts with an empty offline cache.
- **Assume that older rows belong to the current key.** *Rejected*: that is the bug. Of the older queued writes, only a field edit that this user wrote and whose cached issue address names the workspace moves by itself.

## Consequences

- The first sync with a new key needs an answer from Linear. Until then the grid is empty and says why, also for a renewed key of the same user: nothing offline tells the two apart. So the grid of a renewed key is empty for the seconds Linear needs to answer. Their rows are back when it does. Writes wait.
- Without any API key the rows of the account used last, or those of an older version, stay visible, to anybody at that computer.
- Kept per user because they follow the cache key: issues, field lists, people, labels, projects, view rows, recent items, search suggestions and drafts of comments and new rows. Not kept per user: the offline queue window and the commands `offline.list_pending` and `offline.prune_dead` (they cover every queued write; the window says whose turn it is), the audit trail, the conversation with the assistant and its draft, the saved Linear views, the draft of the "create issue" window, and drafts of long texts that an older version left. The row limit of "Issues That Left Views" counts the rows of all users, so new rows of one can push out the oldest of another.
- When Linear accepts a key and does not name its account, new writes of that key are sent, but writes of an unknown account can only be discarded.
- Downgrading is safe: an older version does not recognise the new cache keys or account marks, so it holds the queued writes and fetches the rows again.
