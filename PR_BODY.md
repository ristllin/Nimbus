E2-Z78: the whole files listing answers in bounded pages (row P2 of the hardware selection; both engines)

What works now
- GET /api/files/list without a project answers in 0.14 to 0.52 s on the classic (before: 6.5 s on its card, and
  no byte in 65 s plus a task-watchdog restart with a 600-entry archive day). Host: test_tg_archive
  test_e2z78_the_whole_store_comes_in_bounded_pages_by_cursor; board: tests/hil/test_l19_file_viewer.py
  test_the_whole_listing_answers_in_bounded_pages.
- The card lock is held for the store part only (in RAM) and then per archive step (one folder read, at most 64
  entries); the web task yields a tick between steps; a page stops after 400 ms and carries at most 50 archive rows.
  /api/state stays under 1 s during a listing (before: 5.5 s to 20 s timeouts).
- archive:{state, cursor} in the payload; ?arc=<cursor> returns the next archive page; a busy card and a failed read
  are said, never a short list that looks whole. Host: test_e2z78_a_busy_or_failing_card_hands_back_its_cursor,
  test_e2z78_a_store_that_changes_between_pages_is_walked_on, test_e2z78_an_empty_store_is_one_done_page,
  test_e2z78_one_chat_and_the_cursor_forms.
- The Files page follows the cursor to a screenful, then "Show more"; busy and error lines; "No files" only when
  nothing more exists; the search box says "Not every file was searched". Browser: 103_files_paging.spec.mjs.
- Test console: TGARCDROP <chat> (test images only) drops a synthetic archive chat folder.

Image sizes (firmware.bin; base figures from the brief)
- esp32s3-cyd-e2: 6,220,208 B, 333,392 B free (base 335,280): +1,888 B (allowance 2,048).
- esp32s3-cyd: 6,320,000 B, 233,600 B free (base 234,160): +560 B (allowance 2,048).

Cross-lane edits
- src/net/web_files.cpp: the /api/files/list route (lines 130 to 200).
- src/net/web_tg_archive.cpp/.h: tgArchiveAppendFiles (new signature) and the page constants.
- src/agent/tg_archive.cpp: CardFs::listSome; lib/core tg_archive.h/engine: Fs::listSome, mediaPage (newestMedia removed).
- include/web/ui_js.h: _filesPage/_filesMore and the search box's Files group; tools/webui_page.snapshot and
  nimbusd/src/webui_page.h regenerated.
- src/test_console.cpp: TGARCDROP.

Found, not fixed
- files::listJson stops counting at the page's end, so listCount is wrong when a page is full (limit=5 on 49 files
  reads listCount 6); `more` is right.
- A day folder of about 2,500 entries brings one archive step near 1 s (each step re-reads the entries earlier pages
  read in that day, 0.37 ms each on the classic's card).
