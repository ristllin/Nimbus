# Web-app test harness (lane N1)

Host-side sim-e2e (T4) harness + Playwright suite for the embedded web app
(`include/web/ui_*.h`). It serves the bytes an engine-2 device sends: the packed page
of `include/web/page_gz.h`, with `Content-Encoding: gzip`, after checking that it
unpacks to the fragments as they are (`concat.mjs`, byte-identical to
`tools/webui_page.snapshot`). Mock `/api/*` responses come beside it
(`server.mjs` + `fixtures.mjs`), and Chromium drives it.

Edited a fragment? Run `python3 tools/gen_web_page.py` first, or the server refuses to
start and says so.

The suite proves the web app renders and behaves without a device. Every spec is
written so it also runs unchanged against a real device over LAN (T5/HIL).

## Run (T4, host)

```bash
cd tools/webui_harness
npm install
npx playwright install chromium     # one-time
npm test                            # desktop + phone projects
```

Positive marker: Playwright prints `N passed`. The HTML report lands in
`playwright-report/` and screenshots in `screenshots/`.

## Run against a real device (T5/HIL)

The device must be reachable over LAN and you need a valid access token.

```bash
BASE_URL=http://<device-ip> TARGET=device NIMBUS_TOKEN=<token> npx playwright test
```

`TARGET=device` skips the local mock server (the device serves the real page and
real `/api`), and `NIMBUS_TOKEN` is seeded into `localStorage` so the sign-in
gate does not block. Mask the token in any pasted output. This tier needs bench
hardware (Freenove CYD or Nimbus-4) per the lane device-lock protocol; it is not
run in headless CI.

## Files

- `concat.mjs`   - rebuild the page from `include/web_pages.h` fragment order, and read the
                   packed one an image sends.
- `fixtures.mjs` - default `/api/*` JSON (contracts from N2/N3/N5 are stubs here).
- `server.mjs`   - the mock server (`PORT`, default 8790; serves `/`, `/logo.svg`,
                   `/api/qr`, and default JSON for the `/api/*` surface).
- `tests/`       - the Playwright specs; `_helpers.mjs` has the shared setup. Take `test` and `expect` from
                   `_test.mjs`, never from Playwright: a mistake in the page's own script then fails the
                   spec that ran into it, also when a catch of the page hides it. `_states.mjs` is the
                   device in six real states and the walk over every screen; `_press.mjs` presses a
                   screen's controls one by one.
- `run_qa.sh`    - the lane QA entry point (concat check + full suite).

## Spec coverage (every pane, every feedback state, desktop + phone)

- `00_smoke`            - page loads clean; every destination switches with no JS errors.
- `10_robustness`       - the white-screen floor: the concatenated page raises no thrown
                          error (a syntax error in any fragment fails here), and every pane
                          renders under sparse and empty `/api` payloads (a page must never
                          die on one absent optional field, and never REQUIRE a field the
                          fixtures do not serve - the fixture-drift guard).
- `122_state_applied_whole` - every screen in every state draws without a mistake in the script; one step of a
                          drawing that fails stops no other and is told in the console.
- `123_controls_act`    - every control of every screen, in every state, is pressed and sends exactly one
                          write, or does what the spec lists for it; a new silent control fails.
- `132_nothing_typed_is_lost` - what was typed or pressed stays until the device has it (Next, Save Changes, chat).
- `133_refused`         - every control that writes, answered 503, 507, 400 or not at all: no word of success, a word
                          of refusal, the typed text still there.
- `134_one_cumulo_key`  - with one Cumulo key and no other, the page promises only what that key does.
- `135_asks_first`      - every control that deletes, cuts off or hands over asks first and names the thing.
- `136_says_what_is_true` - sentences and buttons that promised something else than what happens.
- `137_phone_bottom`    - no text of any screen behind the bottom bar, upright and on its side; Chat opens with its box.
- `138_headings_and_tables` - a heading and a table in an answer are drawn, their words set as text.
- `139_whose_voices`    - the list of voices is the one of the provider that speaks.
- `140_pictures_in_turn` - six pictures in the chat over a relay that holds four: all arrive, fetched one by one.
- `141_upload_has_ended` - an answer about an upload's progress that comes after its end does not write over the result.
- `142_first_setup_next` - first setup: Next while a step's save worked, was refused, still runs or got no answer: nothing is
                          sent twice or lost, and "Saving" stands there only while something is saved. Words that were not true.
- `143_directive_typed_early` - first setup: a directive typed before the device has told its own is not overwritten.
- `144_first_setup_presses` - first setup: a button pressed early, twice, or while a key is still checked: nothing stored is
                          erased, nothing typed is lost, nothing is sent twice.
- `25_ia`              - five destinations, content per destination, Home sessions, no sideways scroll.
- `31_feedback`        - the feedback helper state machine + button gating + upload success/error.
- `31_sweep`           - acceptance: no async action ends without a visible result state.
- `33_mcp_approval`    - MCP device-server approval card (per CUM-33).
- `45_token_out_of_url`- header-only downloads, legacy ?t= migration hint, ?c= exchange, naming.
- `51_pairing`         - cloud pairing card: high-contrast code, QR from /api/qr, copy, steps.
- `57_chat`            - chat drag-and-drop + attach upload with progress/result.
- `62_search`          - global search palette over all sources, keyboard reachable, grouped.
- `66_onboarding`      - onboarding v2: flip step, Cumulo Nimbus + Z.ai, no e-ink, what-next card.
- `68_updates_storage` - OTA result states + battery gate, files quota caption, typed erase confirm.
- `72_wakeups_safety`  - wake-ups policy + single approval card; Safety subtab downloads policy + guest moderation gates (the retired dead gates are gone).
- `79_setup_network_signin` - Publish Setup Network states the next step (LAN vs setup network, pending, error); the gate's code field is not autocapitalized and a typed code is normalized; while the gate is up the app is hidden and the page does not scroll, and sign-in restores it.
- `90_screenshots`     - archives {desktop,phone}-{home,chat,memory,assistant,device}.png.
- `95_audit_shots`     - render-audit capture of every pane / subtab / state (CUM-214).
- `98_connectivity_states` - the CUM-207 Connectivity + Cloud-access render matrix.

Every capture spec (`90`, `95`, `98`) asserts a pane-distinctive element is VISIBLE before
it screenshots (`assertPane` in `_helpers.mjs`, `#subpane-*` for subtabs, the expanded
group body for `98`). A shot of the wrong pane - the white-screen symptom, where dead page
JS leaves Home showing under a highlighted tab - FAILS instead of being archived as if it
were correct. A screenshot that asserts nothing about its content is not evidence.
