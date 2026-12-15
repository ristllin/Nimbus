E2-OWN1: four things the owner hit on v5.9.0 (lights, music, a skill notice, the page); esp32s3-cyd-e2 grows by 12,720 B (over 8 KB; allowance request E2-OWN1.json: 16,384 B, the coordinator rules)

What works now
- B1 lights. A group listing shows each non-string argument's type and its declared description
  (orch_tool_groups.cpp argDetails); every engine-2 registry refuses an argument of another JSON type before the
  tool runs, with the argument, the type and its description (ToolRegistry::setArgTypeText, plain/arg_types.h);
  device_control refuses a led or lights field it would coerce and answers what it applied (mode, colour,
  brightness; "on the status screen's drawn ring (no LED ring)" from the board table). Tests:
  test_tool_groups (listing, registry), test_plain_device_tools (wrong type, never coerced). Bench: first call
  applied in 10 of 10 fresh chats (5 per board), was 0 of 11.
- B2 fetch and play. media_play takes a stored file's path when its head sniffs as WAV or MP3, refuses a missing or
  undecodable file and an unknown /music name with the reason and the formats; media_list lists the store's audio
  files. Every fetched file is outside content (downloadToStore marks it; was scan only). A download's outcome
  reaches the chat whose turn asked as a device note at its next turn ("[device] download 1 saved as
  audio/horse.mp3 (28915 B)"). Tests: test_plain_files_tools, test_orch_media, test_fetch_policy,
  test_plain_chat_binding (the note). Bench on the classic: asked, approved on the page, played, 133,632 B of PCM.
- B3 skills. Context skills ride in their own 4,096 B room (system ceiling 8,192 -> 12,288 B); one that does not fit
  is listed with no chat line; the Skills page says "rides every message" or "listed, read when needed" with the
  size. Tests: test_plain_chat_binding (the owner's case: full notes and a 3,487 B skill), test_plain_ceilings.py,
  browser spec 108.
- B4 the page. Every built body over 4,096 B goes out through a filler, never in one piece
  (admission::bodyResponse/sendBody; test_web_body_senders.py); the page reads the device one answer at a time
  (the chat's own reads excepted), fetches /api/models only with Models shown and says so when it fails (spec 109).
  Bench: two real pages for ten minutes on the Freenove: 2,892 reads, none corrupt (51 /api/models at
  56,872 B), no failed request, no refused allocation.

Image sizes (base 6068e55fc and tip built in this worktree)
- esp32s3-cyd-e2 6,244,432 -> 6,257,152 B (+12,720); esp32s3-e2 6,211,024 -> 6,223,632 B (+12,608);
  esp32s3-cyd 6,335,296 -> 6,333,280 B (-2,016). Tip only: test-e2 6,405,040; test-cyd-e2 6,437,200; esp32s3 6,299,392;
  esp32s3-cyd-35-e2 6,257,216; esp32s3-cyd-40-e2 6,257,200.

Ledger: PC-0611 (tool_results), PC-0612 (tool_results), PC-0613 (tool_descriptions), PC-0614 (device_notes),
PC-0615 (tool_results; the system ceiling move).

Cross-lane edits
- lib/core/src/orch_tool_registry.cpp dispatch (the type check), lib/core/src/orch_tool_groups.cpp groupListing.
- lib/harness/include/nimbus/harness/plain/request.h, plain_request.cpp composeBody, chat_binding.h skillFacts.
- src/agent/orchestrator_plain.cpp (the skill notice removed, the fetch notes), files_subsystem.cpp (fetch, files list).
- src/net/*.cpp: every one-piece send of a built body now goes through web_admission.h's sender.
- include/web/ui_js.h: the fetch wrapper (a GET queue) and the Assistant pane's loads; ui_agent.h #mdlFail.

Engine parity: the gaps of this lane are in coverage/ENGINE-PARITY-REGISTER.md.

Found, not fixed
- The pinned AsyncTCP (9f03d11) AsyncClient::write answers 0 when tcp_output fails after tcp_write queued the bytes,
  so a one-piece response queues the same window twice. AsyncTCP 3.6.x (AsyncClientImpl::write returns the queued
  bytes) cures it upstream; this lane routes large bodies around it and changes no pin.
