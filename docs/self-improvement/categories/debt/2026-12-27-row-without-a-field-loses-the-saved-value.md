# A synced row that leaves a field out replaces the saved value

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-27
- **Status**: open

## What happened

A row without a `parent` field means that the parent is not known, for example because Plane's list of projects could not be read. The sync still replaces the saved row, so the saved parent is gone until the next good reload. Only board fields keep their saved value today. Until then the grid can also leave out a parent of another project, although its saved row stays.

Reads by key have the same gap: `PlaneClient::FetchRowByKey` and `FetchKeysOfProject` do not tell the parent walk of a sync that the list of projects failed. No way was found for this to delete a saved row.

## Concrete next action

In `TicketSyncService`, keep the saved value of each field that a new row leaves out, as for board fields, with a test for a row without `parent`. Then let a read by key report that it is not complete, and let the parent walk count that.
