E2-PAR1: seven places where engine 2 gave a daily user less than v5.2.1 (parity audit of 15 Dec 2026)

What works now
- Item 6: no table names a tool no engine registers. move_file and read_pdf (and the dead rows selftest,
  ledger_write, ledger_target, rename_file) are gone from the group line every request carries, the group table, the
  unattended policy, the transcript rules and the docs the model reads. Class test:
  tools/release_gate/test_tool_tables_registered.py. Ledger PC-0593.
- Item 1: a long turn shows one progress line, in plain words ("Still working (45 s, step 3)."), and only on a turn
  a person started; a wake-up's, reminder's or report's turn shows no line and no typing. test_plain_chat_binding
  test_e2par1_one_plain_progress_line_and_only_on_a_persons_turn. Ledger PC-0594.
- Item 2: a routine or ask-first wake-up the assistant creates, or an edit that puts a routine back to waiting, makes
  the device send the owner engine 1's line with /loop approve <id> (or deny), once, after the table's lock.
  test_schedule_tool test_e2par1_the_owner_is_told_when_a_record_waits_for_him.
- Item 4: a plain text is held 6 s on engine 2 too (was 2 s): a text and the photo after it get one reply.
  test_tg_settle test_the_text_window_is_the_released_6000_ms_on_both_engines.
- Item 7: /help says what /clear and /compact do on engine 2. test_plain_surface.
- Item 5: a routine fire runs under the owner's rounds setting (default 8) and loop deadline (default 600 s), never
  under 6 rounds and 180 s, time guard at half the deadline, 0.25 USD a fire (the coordinator's ruling).
  test_unattended (rounds, time, spend lines; test_e2par1_the_routine_ceiling_follows_the_owners_settings).
- Item 3: a reply part that fails gets close tries: up to 6, 400 ms apart, none after 20 s, by TgSend and status
  (a 4xx refusal not retried, a lost answer at most twice, a 429 by retry_after inside the bound; a bad_alloc goes
  to the memory end). test_tg_reply_drain test_e2par1_*.

Image (base 1afcf836e and the tip built in this worktree)
- esp32s3-cyd-e2 6,239,712 -> 6,240,272 B (+560 B); esp32s3-cyd 6,332,560 -> 6,332,480 B (-80 B).
  tools/release_gate/image_budget.d/E2-PAR1.json: 2,048 B.

Cross-lane edits
- lib/harness/include/nimbus/harness/plain/chat_binding.h (turn: personTurn_ and the reporter's quiet; progress
  lambda; routineDeps' loopDeadlineS; ChatBindingDeps::loopDeadlineS)
- lib/harness/src/plain_deliver.cpp (ProgressReporter text/tick/close), plain/deliver.h (ProgressEvent.person,
  kProgressMaxLines 1)
- lib/harness/include/nimbus/harness/plain/engine.h (TurnCeiling::ownTime, applyCeiling), plain_engine.cpp
  clampLimits, plain/unattended.h and plain_unattended.cpp (routineCeiling)
- lib/core/include/nimbus/net/tg_reply_drain.h (sendTgPartTried, tgRetryAfterS), tg_settle.h (one text window)
- lib/core/src/orch_schedule_tool.cpp, orch/schedule_tool.h (Host::waitsForOwner)
- src/agent/telegram.cpp (sendPartImpl, doSendMessageRaw/Impl's TgTry), orchestrator_plain.cpp (progressHooks),
  loops_subsystem.cpp/.h (alertWaiting), schedule_device.cpp, commands_plain.cpp (kHelpLines)
- nimbusd/src/engine2_host.h (typing), hosted_loops.h (alertWaiting)

Found, not fixed
- A reply cut by a send failure past the 20 s bound is stored whole, nothing marks it as cut, the owner is not told,
  and the assistant believes he read it (follow-up issue text in lanes/E2-PAR1/PROGRESS.md).
- Engine 1's own group words for files_admin still say "moves" (engine 2 shows its own words instead).
- The hosted daemon's web page says the loop deadline is not used by the new engine (nimbusd/src/web_api.h:1134);
  its routines take the 600 s default.
- tests/hil has no leg for the progress line, the approval line, the resend or /help; L48
  (tests/hil/test_l48_coalesce_window.py, TEXT_WINDOW_MS = 6000) now holds on engine 2 images unchanged.
