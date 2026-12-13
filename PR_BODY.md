E2-Z78: the whole files listing answers in bounded pages (row P2 of the hardware selection; both engines; rulings 171 to 173)

What works now
- GET /api/files/list without a project, on the classic with a 600-entry archive day (test-e2 of 18b637ca0): the
  three requests 0.24 to 0.25 s to the first byte; four whole walks (57 pages): median 0.29 s, at most 0.45 s but
  one page of 1.63 s (6 rows read: a card stall inside one step; the brief's rule is 1 s); the L19 leg: 31 pages,
  median 0.28 s, max 1.00 s. Before: 6.5 s on the card as it was, and with the big day no byte in 65 s and a
  task-watchdog restart per request. /api/state during a listing at most 1.17 s (before: 5.5 s and 20 s timeouts).
  A turn during a listing 7.3 s and a listing during a turn (pages at most 0.70 s) against a turn alone 6.9 s.
  Host: test_tg_archive test_e2z78_* (11); board: test_l19_file_viewer test_the_whole_listing_answers_in_bounded_pages
  (seeds 300 files in 156 s in its own chat 99999999999999999999, an id Telegram never issues, checked absent
  first; walks; a finalizer drops only that chat with TGARCDROP after the archive queue empties, once more after a
  "failed", and fails unless the answer says removed; one request pins the 400 of a malformed ?arc=).
- The walk: newest day first across chats ("undated" last), chats by name inside a day, each day in its folder's
  own order; cursor "<day>/<chat>/<entries read>" ("" = start, anything else malformed = 400). Each page always
  reads the root and every chat's folder of days whole (names only, about 0.37 ms an entry) and at least one day
  step, whatever the time; day steps hold at most 64 entries (each first re-reads the entries earlier pages read in
  that day); after that no new day step starts once 400 ms have passed (checked between day steps). The card lock
  per step (a 20 ms try, kWebFillerWaitMs), a tick's yield between steps. A page carries at most 50 archive rows
  across chats, 200 for one chat's folder; after a page the row cap ended "more" means a further row is there (a
  page the time budget ended says "more" while the walk is unfinished). The restored folder is left out; an
  unreadable day is passed and said ("unread"), and so is a chat folder whose read fails (the days read before the
  failure are walked); only an unreadable root ends the page with "error". The order list is (day, chat index) pairs, reserved once: no heap block per pair.
  Tests: test_e2z78_the_first_row_is_of_the_newest_day_across_chats, ..._the_order_list_takes_no_heap_block_per_pair,
  ..._an_unreadable_folder_is_passed_and_said, ..._the_restored_folder_never_fills_a_page,
  ..._a_page_that_fills_on_the_last_row_is_done.
- archive:{state, cursor}; ?arc=<cursor>; busy and error said, never a short list that looks whole.
- The Files page: a listing sequence (a stale answer touches nothing and sends nothing), follows the cursor to 50
  rows or for 5 s after the first ask, asks a busy archive again 0.5 s later up to three times within those 5 s,
  keeps its rows on a failed hop and offers the same cursor, "Show more" removed before its fetch; "The device was
  busy" when the card was not the reason; the "not complete" line for an unread page; "stored files" on the count
  line. Browser: 103_files_paging (12 cases x 2 widths).
- tools/backup_device.py follows the store pages and the archive cursor (a 503 waited out and a busy page asked
  again, both bounded; error, unread, a cursor that does not move and an unfinished listing go to MANIFEST.json,
  naming the phase: "artifact store" or "saved Telegram media");
  a released device without "archive" reads as before. The archive's media are saved only as the rows the paged
  listing names. Host: tools/test_backup_listing.py (8), run in checks.yml's gate-logic job.

Image sizes (firmware.bin; base figures from the brief; allowance 4,096 B, rulings 171 and 172)
- esp32s3-cyd-e2: 6,221,760 B, 331,840 B free (base 335,280): +3,440 B.
- esp32s3-cyd: 6,321,712 B, 231,888 B free (base 234,160): +2,272 B.

Cross-lane edits
- src/net/web_files.cpp: the /api/files/list route; src/net/web_tg_archive.cpp/.h: tgArchiveAppendFiles.
- src/agent/tg_archive.cpp: CardFs::listSome; lib/core tg_archive.h/engine: Fs::listSome, mediaPage (newestMedia
  removed, listDays shares dayFirst); lib/core/include/nimbus/sys/web_guard.h: one comment line.
- include/web/ui_js.h: the Files page's listing and the search box's Files group; tools/webui_page.snapshot and
  nimbusd/src/webui_page.h regenerated. src/test_console.cpp: TGARCDROP. tools/backup_device.py.

Found, not fixed
- files::listJson stops counting at a full page, so listCount is wrong then (limit=5 on 49 files reads 6).
- Stated limits: a day step first re-reads the entries earlier pages read in that day (0.37 ms each: a day of about
  2,500 entries brings a step near 1 s); every chat's day list is read whole on every page (about 0.37 ms an
  entry); a file removed or renamed before the cursor in the day being read skips or doubles one row in that walk.
- tools/test_device_http_auth.py test_every_tool_that_calls_the_device_api_sends_the_token_header fails on
  tools/release_gate/test_e2_gate.py (not touched by this lane).
