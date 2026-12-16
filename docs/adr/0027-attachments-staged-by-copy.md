# Attachments are staged by copy

**Status:** accepted (2026-12-11)

A file a user drops, pastes or picks onto an issue draft or a comment is copied into the app's own staging store (`<user data>/staged_attachments/<staged id>/`) the moment it is attached. Drafts and offline-queue rows refer to the copy by its staged id, never to the user's original path. Plan: `docs/plans/active/input-ux-w3-attachments-drop-paste.md` (contracts 13 and 14).

Evidence:
- Audit findings #54 and #137: an attachment staged on a draft, or queued while the tracker was unreachable, was a bare path. A file moved, renamed or deleted before the upload ran (a screenshot in a temp folder, a download that was cleaned up) failed the upload with no way to recover it.
- A pasted image has no path at all: it has to be written somewhere before it can be uploaded.

**Decision:**
1. **Copy at attach time.** The worker copies the file, with the per-file cap (`attachment_upload_max_mib`) and the store cap (`attachment_staging_store_max_mib`) checked before a byte is read, the cap re-checked while copying, and a cancel checked between chunks. A symbolic link or junction, a directory and the Windows device namespaces are refused; a UNC path is allowed only from the file picker (the user chose it; a dropped or pasted network path could come from another process and would send the user's credentials to that host), and the copy runs on a worker.
2. **Refer by id.** A staged id is 128 random bits in lowercase hex. It carries no user data, so it can sit in the SQLite queue and the draft JSON without exposing a path.
3. **Delete only what is provably unused.** Only id-shaped directories under the store root are ever removed: an entry no queue row references once it is older than a 7-day grace (a saved comment draft's files are protected by this grace alone), or, when the store is full, unreferenced entries staged before this session, oldest first.

## Considered options

- **Keep the path, upload from it later.** *Rejected*: the bug this ADR fixes; a path is not the file.
- **Hard link instead of copy.** *Rejected*: fails across volumes and on network shares, and a later in-place edit of the original would change what is uploaded.
- **Store the bytes in SQLite.** *Rejected*: blobs up to 100 MiB bloat the cache file and its backups, and the uploader already streams from a file.

## Consequences

- Attaching a large file costs a local copy (about 2 s per 100 MiB on a local disk; unbounded on a slow share, hence the worker and the cancel).
- The store can hold up to `attachment_staging_store_max_mib` (default 2 GiB) of the user's data until the uploads finish or the grace runs out.
- Removing the store later means migrating every queue row and draft that carries a staged id, which is why this is an ADR.
