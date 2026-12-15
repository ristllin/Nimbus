Page +4,589 B (392,049 -> 396,638) after the review rework: over the 2,816 B per-env allowance granted; device images not rebuilt (last measured at 6068e55fc: esp32s3-cyd-e2 +2,104 B, esp32s3-cyd +2,580 B for a +2,523 B page).

# E2-UI1: the Skills page searches, cards open skills, refreshes keep unsaved edits, moderation words

## What works now
- The Skill field is a search: focus or click drops down every skill (id, then its description or title), typing filters by id, title or description in any case, a click or arrows and Enter load it as Load does, Escape or a press elsewhere closes it; an unknown id still loads as "Not found - Save creates it"; with no skills it is a plain field. `105_skill_search` (red on 51eb80a2c).
- Skill cards are `<button class=skcard>`: a press (mouse, touch, Enter) puts the id in the field, loads it, and scrolls the field and editor into view. `105_skill_search`.
- Every skill id, title and description goes into the list and the cards by `textContent`. `70_xss_escaping` (E2-UI1 case).
- A list near the window's bottom scrolls the page up; the list's max height is min(320px, 50vh) and it scrolls inside itself. `105_skill_search` (twelve skills, 520 px window).
- No page refresh overwrites a control the person changed and has not saved (the Guest moderation tick that vanished in 5 s). An edit marks the control; every poller write goes through `_put` (leaves a marked or focused control alone; clears the mark when the device reports the same value); a successful save clears the marks of what it posted; a failed moderation or Downloads save says so and keeps the edit. `106_poll_keeps_edits` on the harness clock (red on 5cd3c0075).
- The /api/orch route reads the three moderation write verdicts (a refused write answers 507 through the route's SaveScope, as before; nothing is dropped now). `test_nvs_full` discard ratchet webui.cpp 91 -> 88.
- Safety > Moderation says who is screened (people approved on Telegram who are not admins: guests and users), that unapproved people get no answer, that the owner, the web page and voice are never screened, that with no one else approved the two checks cost nothing, and that the third switch covers downloads under Scan, then keep in anyone's chat. `107_moderation_words` (red on 89c9b7712).
- The self-approve checkbox sits left of its label at phone width; the spec asserts that for it and the three moderation boxes.

## Review rework (f0d78cabb review)
- A (61b22311e): one mechanism. SAVES lists the polled controls that have a Save, its message line and fields; only those are marked; an edit clears the Save's line; a successful Save clears every mark it posted, whichever function posted it; a failed Save keeps them and says so. Controls that apply on change are never marked: no refresh lands while a settings write is in flight, a refresh started before one is dropped, and a failed write shows the device value on the next refresh (Open access re-reads at once). Models Save Changes posts only Models fields. `108_save_rules`. The full control table is in PROGRESS.md.
- B (65ded2acc): opening another skill over unsaved text asks first; Save writes to the loaded skill ("Saving to: <id>"); Enter picks the first option; stale replies dropped; list re-read on focus after 5 s; listbox named Skills. `109_skill_editor`.
- C (f564d9d0a): each moderation sentence true for its switch; the notice a refused guest gets; docs/spend-ceiling.md says guests and users (both packs regenerated, PC-0608). `107_moderation_words`.

## Routes per engine
/api/skills/list and /api/skills/get: engine 1 and engine 2 on the device (web_skills.cpp), the hosted daemon (web_api.h skillsList, same body). /api/tools cards: the device lists one `skill:<id>` row per stored skill on both engines; the daemon lists none, so its page says "No skills installed" under the search, which still lists the daemon's stored skills. A built-in skill (engine 1) loads read-only as before. No new route.

## Gates (final tip f564d9d0a)
Browser suite: 839 passed, 5 skipped, 6 failed, the same six as the base (12_render_fidelity memory x2 and 83_code_sandbox:134, each at both widths). Snapshot check OK. pre-commit over 51eb80a2c..HEAD passed. `python3 -m pytest tools/release_gate tools/release`: 1392 passed, 5 skipped. `make -C nimbusd test`: ALL NIMBUSD TESTS PASSED. Native (at 6068e55fc): test_nvs_full, test_orch_moderation passed. Builds (at 6068e55fc) SUCCESS; not rebuilt after the rework (bytes over the allowance).

## Cross-lane edits
include/web/ui_js.h 18-62 (SAVES, _mark, _put, the write generation), loadOrch, loadState, loadTelegram, loadMemStats, every Save handler named in PROGRESS.md, _orchSavePayload/_toolUsePayload, 5440-5560 (skill editor and search), loadTools skill cards; include/web/ui_shell.h 128-134; include/web/ui_agent.h 202-204; include/web/ui_loops.h 93-101; src/net/webui.cpp 2016-2025; test/test_nvs_full/main.cpp 1653; regenerated tools/webui_page.snapshot and nimbusd/src/webui_page.h.

## Found, not fixed
- The provider priority lists (renderPrio) save on each change and are redrawn from the device on every refresh, so a change whose save failed is drawn back to the stored order (the failure toast shows); this matches the apply-on-change rule.
