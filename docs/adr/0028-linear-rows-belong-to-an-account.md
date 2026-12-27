# Linear rows and queued writes belong to a workspace and a user

**Status:** accepted (2026-12-27)

Two Linear workspaces can use the same team key and the same issue keys, and nothing in an API key says which workspace it opens. Smatchet therefore asks Linear once per key, remembers the workspace and the user, and names the workspace in the cache key and both in every queued write (the hash of the key while the account is not known). Plan: `docs/plans/linear-account-identity.md`.

Evidence:
- GitHub Issue #3421: after a change to a key of another workspace with the same team key, rows of the first workspace stayed in the grid, and an edit of one could be sent to an issue of the other.
- Comparing API keys instead of accounts was safe but too strict: a renewed key of the same user left every queued write waiting for a key that no longer exists.

**Decision:**
1. **Remember the account, not the key.** The settings list `linear_accounts` holds, per key hash and host, hashes of the workspace and user ids, and the workspace's name and URL name. It holds no id, key, user name or email address, and the account code logs none.
2. **The workspace is part of the cache key** (`Linear@<host>/<team>#<workspace hash>`, or `#k<key hash>` while it is not known), so rows of two workspaces never mix. The user is not: rows belong to the workspace and are shown to every user of it on the computer. (Decided in autonomous mode; the product owner still has to confirm this point.)
3. **A write is sent only by the workspace and user that wrote it.** `cache_keys::ClassifyQueuedWrite` decides, for live and queued writes alike. A new key of the same user sends them; another user or workspace never does. One gap is accepted: the user changes, within the same workspace, in the moment between the last check and the request.
4. **Unknown is never a match.** A queued write of an unknown account waits until the user confirms it with "Send with the current key", which shows the issue, the whole change and the workspace. If one value cannot be shown, it cannot be sent.

## Considered options

- **Keep comparing key hashes.** *Rejected*: renewing a key strands the queue, and rows of two workspaces still mix.
- **Ask Linear before each send.** *Rejected*: one more request per write, and nothing can be decided offline.
- **The user in the cache key too.** *Rejected*: a second user of the workspace would start with an empty offline cache. The price is that rows of private teams stay visible to other users of the same computer and workspace.
- **Assume that older rows belong to the current key.** *Rejected*: that is the bug. Of the older rows, only a field edit whose cached issue address names the workspace moves by itself.

## Consequences

- The first sync with a new key needs an answer from Linear. Until then the older rows stay visible with a notice, and writes wait. After an offline restart the grid of a new, still unknown key is empty and says why.
- When Linear accepts a key and does not name its account, new writes of that key are sent, but writes of an unknown account can only be discarded.
- Downgrading is safe: an older version does not recognise the new cache keys or account marks, so it holds the queued writes and fetches the rows again.
