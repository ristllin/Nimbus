E2-Z78: the whole files listing answers in bounded pages (row P2 of the hardware selection; both engines; ruling 171)

What works now
- GET /api/files/list without a project, on the classic with a 600-entry archive day: first byte 0.23 to 0.42 s for
  the three requests; whole walks 0.47 to 0.75 s at most per page (L19 leg: median 0.34 s, max 0.53 s against the
  brief's 1 s; the leg allows 1.5 s for Wi-Fi). Before: 6.5 s on the card as it was, and with the big day no byte
  in 65 s and a task-watchdog restart per request. /api/state during a listing at most 0.74 s (before: 5.5 s and
  20 s timeouts). Host: test_tg_archive test_e2z78_*; board: test_l19_file_viewer
  test_the_whole_listing_answers_in_bounded_pages (seeds 300 files in its own chat, drops it with TGARCDROP).
- The walk: newest day first across chats ("undated" last), chats by name inside a day, each day in its folder's
  own order; cursor "<day>/<chat>/<entries read>". Each page reads the root and every chat's folder of days whole
  (names only, about 0.37 ms an entry), then day steps of at most 64 entries; the card lock per step (a 20 ms try,
  kWebFillerWaitMs), a tick's yield between steps, no step started after 400 ms. A page carries at most 50 archive
  rows across chats, 200 for one chat's folder. Test: test_e2z78_the_first_row_is_of_the_newest_day_across_chats.
- archive:{state, cursor}; ?arc=<cursor>; busy and error said, never a short list that looks whole.
- The Files page: a listing sequence (a stale answer touches nothing), follows the cursor to 50 rows for at most
  5 s, asks a busy archive again 0.5 s later up to three times, keeps its rows on a failed hop and offers the same
  cursor, "Show more" removed before its fetch; the count line says "stored files". Browser: 103_files_paging.
- tools/backup_device.py follows the store pages and the archive cursor (busy asked again, error in the manifest);
  a released device without "archive" reads as before. Host: tools/test_backup_listing.py.
- A turn during a listing 12.8 s and a listing during a turn (pages 0.47 s at most) against a turn alone 7.9 s.

Image sizes (firmware.bin; base figures from the brief; allowance 4,096 B, ruling 171)
- esp32s3-cyd-e2: 6,221,280 B, 332,320 B free (base 335,280): +2,960 B.
- esp32s3-cyd: 6,321,248 B, 232,352 B free (base 234,160): +1,808 B.

Cross-lane edits
- src/net/web_files.cpp: the /api/files/list route; src/net/web_tg_archive.cpp/.h: tgArchiveAppendFiles.
- src/agent/tg_archive.cpp: CardFs::listSome; lib/core tg_archive.h/engine: Fs::listSome, mediaPage (newestMedia
  removed, listDays shares dayFirst); lib/core/include/nimbus/sys/web_guard.h: one comment line.
- include/web/ui_js.h: the Files page's listing and the search box's Files group; tools/webui_page.snapshot and
  nimbusd/src/webui_page.h regenerated. src/test_console.cpp: TGARCDROP. tools/backup_device.py.

Found, not fixed
- files::listJson stops counting at a full page, so listCount is wrong then (limit=5 on 49 files reads 6).
- Stated limits: a day step first re-reads the entries earlier pages read in that day (0.37 ms each: a day of about
  2,500 entries brings a step near 1 s); every chat's day list is read whole on every page; a file removed or
  renamed before the cursor in the day being read skips or doubles one row in that walk.
- tools/test_device_http_auth.py test_every_tool_that_calls_the_device_api_sends_the_token_header fails on
  tools/release_gate/test_e2_gate.py (not touched by this lane).
