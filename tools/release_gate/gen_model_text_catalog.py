#!/usr/bin/env python3
"""Extract every model-facing string of the built engines into a catalog golden.

The catalog is the input of the no-prompt-patch gate (check_no_prompt_patch.py,
PRD section 11): growth in any class of model-facing text fails the build unless
equal bytes are removed and the parity rates before and after are logged in
coverage/PROMPT-CHANGES.md.

Two catalogs:
- e1, the old engine (test/golden/model_text_catalog_e1.txt): the string literals of
  the source files listed in E1_SOURCES, by class. A literal counts when a model could
  read it as words (letters and a space) and it is not written by a log call. Files
  that build a tool result or register a tool must be listed (the coverage check fails
  on one that is not), so a new tool cannot hide its text outside the catalog.
- e2, the plain engine (test/golden/model_text_catalog.txt): every literal of
  lib/harness/include/nimbus/harness/plain/texts.h, classed by the namespace that holds
  it (core, device_notes, stubs, tool_results, probe, summarizer, tool_descriptions),
  plus the sources RB-E2 lists in E2_EXTRA_SOURCES. The catalog is live once texts.h
  exists; from then on a prose literal in a plain engine file (lib/harness/src/plain_*,
  providers/plain_wire_*) outside texts.h is an error.

Usage (from the repo root):
  python3 tools/release_gate/gen_model_text_catalog.py            # check the goldens are fresh
  python3 tools/release_gate/gen_model_text_catalog.py --write    # regenerate them
  python3 tools/release_gate/gen_model_text_catalog.py --summary  # bytes per class
Exit 0: every golden matches the sources (last line MODEL TEXT CATALOG GREEN); 1: drift
or a source error (MODEL TEXT CATALOG RED).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
from dataclasses import dataclass

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# ---------------------------------------------------------------------------
# Engine 1: the source files whose prose literals reach a model, by class.
# ---------------------------------------------------------------------------

E1_CLASSES = ("system", "device_notes", "tool_descriptions", "tool_results", "side_prompts", "skills")

# Every prose literal of these files is in the class, except in any file: the description
# and schema of a registered tool go to tool_descriptions, and the text of a ToolResult::ok
# or fail call goes to tool_results.
E1_SOURCES = {
    "system": (
        "lib/core/include/nimbus/orch/orch_schema.h",
        "lib/core/src/orch_connectors_wire.cpp",
        "lib/core/src/orch_day_start.cpp",
        "lib/core/src/orch_world.cpp",
        "lib/harness/include/nimbus/harness/board_identity.h",
        "lib/harness/include/nimbus/harness/prompt_layout.h",
        "lib/harness/src/compose.cpp",
        "lib/harness/src/day_context.cpp",
        "lib/harness/src/prompt_layout.cpp",
        "lib/harness/src/skill_attach.cpp",
        "lib/harness/src/skill_md.cpp",
    ),
    "device_notes": (
        "lib/core/include/nimbus/orch/billing_refusal.h",
        "lib/core/src/orch_degraded.cpp",
        "lib/core/src/orch_gradient.cpp",
        "lib/core/src/orch_head_loop.cpp",
        "lib/core/src/orch_provider_caps.cpp",
        "lib/core/src/orch_provider_park.cpp",
        "lib/core/src/orch_spend_ceiling.cpp",
        "lib/core/src/orch_transcript.cpp",
        "lib/core/src/orch_truth.cpp",
        "lib/core/src/orch_turn.cpp",
        "lib/harness/include/nimbus/harness/jobs.h",
        "lib/harness/include/nimbus/harness/router_refusal.h",
        "lib/harness/src/apply.cpp",
        "lib/harness/include/nimbus/harness/device_apply.h",  # E2-P-TOOLS: lifted out of apply.cpp
        "lib/harness/src/device_apply.cpp",  # E2-P-TOOLS: lifted out of apply.cpp, byte-identical
        "lib/harness/src/conversation.cpp",
        "lib/harness/src/engine.cpp",
        "lib/harness/src/engine_fold.cpp",
        "lib/harness/src/jobs.cpp",
        "lib/harness/src/providers/anthropic.cpp",
        "lib/harness/src/providers/custom.cpp",
        "lib/harness/src/providers/loop_common.cpp",
        "lib/harness/src/providers/mistral.cpp",
        "lib/harness/src/providers/openai.cpp",
        "lib/harness/src/turn_contract.cpp",
        "lib/harness/src/turn_memory.cpp",
        "nimbusd/src/rig.h",
        "src/agent/orchestrator_common.cpp",  # RB-SEAM1b: the engine-neutral half of the device seam
        "src/agent/orchestrator_e1.cpp",
        "src/main.cpp",
    ),
    "tool_results": (
        "lib/core/include/nimbus/orch/result_envelope.h",
        "lib/core/include/nimbus/orch/tool_gates.h",
        "lib/core/src/orch_calc.cpp",  # RB-REC8: calc's result and error lines
        "lib/core/src/orch_calc_tool.cpp",  # RB-REC8: calc's registration
        "lib/core/src/orch_file_append.cpp",
        "lib/core/src/orch_file_edit.cpp",
        "lib/core/src/orch_file_aids_e1.cpp",  # RB-REC4: files.read and files.edit on the shared aids
        "lib/core/src/orch_loops.cpp",
        "lib/core/src/orch_memory_tools.cpp",
        "lib/core/src/orch_models_tool.cpp",
        "lib/core/src/orch_openq_tools.cpp",
        "lib/core/src/orch_prefs_tools.cpp",
        "lib/core/src/orch_result_store.cpp",
        "lib/core/src/orch_session_tools.cpp",
        "lib/core/src/orch_tool_groups.cpp",
        "lib/core/src/orch_tool_registry.cpp",
        "lib/core/src/orch_unattended_policy.cpp",
        "lib/harness/src/skill_store.cpp",
        "lib/harness/src/websearch.cpp",
        "nimbusd/src/hosted_file_tools.h",  # E2-HOST: the reserved-name refusal of the hosted file tools (ruling 112)
        "nimbusd/src/hosted_loops.h",
        "nimbusd/src/hosted_photos.h",
        "nimbusd/src/hosted_skills.h",
        "nimbusd/src/posix_files.h",
        "src/agent/connectors.cpp",
        "src/agent/device_log_tool.cpp",
        "src/agent/files_subsystem.cpp",
        "src/agent/loops_subsystem.cpp",
        "src/agent/memory_subsystem.cpp",
        "src/agent/pdf_tool.cpp",
        "src/sfx/music.cpp",
    ),
    "side_prompts": (
        "lib/core/include/nimbus/orch/truth.h",
        "lib/core/src/orch_compact.cpp",
        "lib/harness/src/dream.cpp",
        "lib/harness/src/fold_driver.cpp",
        "lib/harness/src/vision_caption.cpp",
        "src/agent/dream_subsystem.cpp",
    ),
    "skills": ("lib/harness/src/builtin_skills.cpp",),
}

# Files a new file's prose may sit in without being model text, each with its reason. A file
# added under SCAN_DIRS with prose literals outside a log call must be in a catalog or here
# (check_no_prompt_patch.py, with a git base).
NON_MODEL_FILES: dict = {
    "lib/core/include/nimbus/orch/ability_route.h": "E2-ABL1: the ability table's types; no text of its own",
    "lib/core/src/orch_ability_route.cpp": "E2-ABL1: who does a search, a picture or a voice note: the wire words, the "
    "providers' paths, the page's price line, a refused choice on the page and the one notice that names a price before "
    "anything new costs, all for the owner (the notice goes out as a device notice); never system text, a tool description "
    "or a tool result (those are plain/texts.h and plain/image_tool.h)",
    "lib/core/include/nimbus/orch/place_words.h": "E2-ABL1: the words for a place in lines to the owner (\"the device's web "
    "page\", \"your Nimbus page\"); one result line of image_tool.h ends in them, no text of its own",
    "src/net/abilities_routes.cpp": "E2-ABL1: GET /api/abilities: the page's sign-in refusal, as every route's",
    "lib/core/src/orch_place_text.cpp": "E2-FIX650: the owner's lines as a Virtual Nimbus says them (no device, no Wi-Fi, "
    "its own page), kept in the conversation as what the device sent, as every device notice; no instruction, no tool or "
    "system text",
    "lib/core/src/orch_tg_not_read.cpp": "E2-IN1: the sentence a person reads in the chat when what they sent can't be read "
    "(kept in the conversation as what the device sent, as every device notice); no instruction, no tool or system text. "
    "What the assistant reads of it is orch_tg_kinds.cpp, catalogued",
    "lib/core/src/orch_chat_attach.cpp": "E2-IN1: the page's own refusal of a message over the web chat's limit, shown "
    "under the box; no model reads it (what the assistant reads of an attached file is the media label's, catalogued)",
    "lib/core/src/voice_note.cpp": "E2-IN1: the line a person reads in the chat when nobody could hear a voice note (kept "
    "in the conversation as what the device sent, as every device notice); no instruction, no tool or system text",
    "src/agent/ability_device.cpp": "E2-ABL1: the device's part of the ability table: the HTTP lines that fetch Cumulo's "
    "list, and log lines; no text a model is told",
    "nimbusd/src/hosted_abilities.h": "E2-HST1: the ability settings of a hosted Nimbus: log lines, the seed of a hash and "
    "two refusals the page shows the person who posts a choice (a voice, a service); no tool sets these fields",
    "nimbusd/src/move_in.h": "E2-MOV1: rows of an earlier daemon: log lines and the reasons why engine 2 did not start, for "
    "the log and /api/state's engine2Refused; no text a model is told",
    # Named before they exist (design v6.5.0, step 0b): lane E2-HST1 writes them and does not own this file.
    "nimbusd/src/hosted_image.h": "E2-HST1: pictures on a hosted Nimbus: the request, the answer and the store; the "
    "tool's words are plain/image_tool.h",
    "lib/core/src/orch_doc_text.cpp": "E2-HAB1: the words of a Word, Excel or PowerPoint file: names of parts, tags, styles and "
    "date formats it compares, and the marks between the file's own words; no instruction, no tool or system text",
    "nimbusd/src/hosted_can.h": "E2-HAB1: code in Cumulo's sandbox on a hosted Nimbus: its state, the one message that names "
    "its price to the owner and its card on the page; what a model reads of it is hosted_code.h and hosted_closed.h",
    "nimbusd/src/hosted_hello.h": "E2-DAY1: what a person reads first on a hosted Nimbus (/start, a chat that was let in, "
    "/voice and its line in /help), sent to the chat; what a model reads of spoken replies is hosted_closed.h",
    "nimbusd/src/hosted_paid.h": "E2-HST1: the one door every paid request beside the chat leaves by: the HTTP method, "
    "header names and auth scheme, never sent to a model",
    "nimbusd/src/hosted_voice.h": "E2-HST1: voice notes on a hosted Nimbus: the request pieces and the lines to the person "
    "who sent one (not heard, too long, switched off), sent to the chat; never system text or a tool result (those are "
    "plain/texts.h)",
    "lib/harness/include/nimbus/harness/plain/no_answer.h": "E2-FBK1: the person's sentences behind the line of a turn "
    "that nobody answered (why each service gave nothing, what the turn had done), kept in the conversation as what the "
    "device sent, as the lines of deliver.h (ledger PC-0771); no instruction, no tool or system text",
    "lib/harness/include/nimbus/harness/plain/connector_watch.h": "E2-CON1: the device's two lines to the owner (a "
    "connector is left out for now, or works again); what the model is told of it is texts.h kConnOut",
    "lib/core/include/nimbus/orch/people.h": "E2-SML2 H: the web page's sentence when the list of chats cannot be read",
    "lib/core/src/orch_people.cpp": "E2-SML2 H: the web page's sentences for the person who changes who may use the "
    "device (a refusal, who the owner is now); a tool's refusal is in texts.h",
    "lib/core/src/tg_link.cpp": "E2-LAT3: the HTTP lines of the Telegram session (request, range) and the reasons a "
    "download failed, which the archive's index keeps for the owner; no text a model is told",
    "src/agent/cache_tips_device.cpp": "E2-DRM1: the daily check's device glue: its file paths, its device.status "
    "JSON and the test console's CACHETIPS DRILL reply (test builds); no text a model is told",
    "lib/core/src/orch_cache_tips.cpp": "E2-DRM1: the daily check's line to the owner (a device notice: NTC1 keeps it "
    "in the owner's conversation as what the device sent, as every device notice in device code) and its record "
    "file's magic; no instruction, no tool or system text",
    "lib/core/src/orch_price_file.cpp": "E2-PRC2: the signed price file's wire header and signed-message prefix, "
    "the owner's Prices status line (the update panel; device.status carries it as data) and machine reasons; "
    "no text a model is told",
    "lib/core/include/nimbus/sys/card_format.h": "E2-F1: Format card's lines for the device's screen and the web "
    "route's refusals (text for the person at the device) and the machine tags /api/state serves the page; the "
    "tags and the log line reach a model only inside durable log lines, which the device log tool hands out as data",
    "lib/core/src/orch_key_owner.cpp": "E2-Z74: the provider header names it reads and the 'Bearer ' auth scheme it "
    "matches on a request, wire tokens for the Models page's key facts, never sent to a model",
    "lib/core/src/orch_connector_discovery.cpp": "E2-C1: the discovered connector registry's JSON for the "
    "Connectors pane and its stored file (field names and the account state words), text for the person at the "
    "page, never sent to a model",
    "src/agent/connector_discovery_dev.cpp": "E2-C1: the device's connector registry file and its log lines, "
    "never sent to a model",
    "lib/core/include/nimbus/orch/connector_registry.h": "E2-C2: the discovery job's stop word for a refused key, "
    "a machine word stored in the registry file, never sent to a model",
    "nimbusd/src/signin_flow.h": "E2-SIGN1: signing in at a service in the person's browser: the lines his page shows, the words "
    "of the protocol and a few field names, never sent to a model",
    "nimbusd/src/hosted_connectors.h": "E2-C2: the daemon's connector tools over its own client; its literals are "
    "the HTTP request's header names and auth scheme, never sent to a model (the tools' text is texts.h)",
    "src/agent/connector_tools_dev.cpp": "E2-C2: the device binding of connector_tools and connector_call; its "
    "literals are the two tool names it registers, the provider's host and the HTTP request's header lines, never "
    "sent to a model (the tools' text is texts.h)",
    "src/sys/lat_trace.cpp": "E2-LAT1: the turn profile of test images (LAT on, off, FLASH, FILL): console lines only",
    "src/sys/lat_tls.cpp": "E2-LAT4: the parts of a TLS handshake on test images (LAT TLS, LAT CURVE): console lines only",
    "src/sys/tls_resume.cpp": "E2-TLS1: the test images' count of whole and short TLS handshakes (TLSRESUME): console lines only",
    "src/sys/card_diag.cpp": "E2-Z57: the memory card's diagnostic console ops of test images (CARDRING?, CARDID?, "
    "...): lines printed on the serial console for the bench, never sent to a model",
    "lib/core/include/nimbus/orch/e2_settings_rows.h": "E2-Z16: the four engine-2 settings' field labels of the "
    "Assistant page (moved unchanged out of src/net/webui.cpp so nimbusd sends the same rows), text for the person "
    "at the page, never sent to a model",
    "lib/core/include/nimbus/docs_pack_e2_data.h": "E2-Z3 (PC-0345, PC-0346): the engine-2 docs pack, GENERATED by "
    "tools/gen_docs_pack.py from docs/ as the engine-1 pack docs_pack_data.h is; a model reads a section only when it "
    "calls docs.read, and its text is reviewed in docs/ (gen_docs_pack.py --check keeps it fresh)",
    "lib/core/include/nimbus/docs_pack_gz.h": "E2-SIZE1: the docs pack an engine-1 image carries, GENERATED beside "
    "docs_pack_data.h from the same docs/: its prose is the section titles, the bodies are gzip",
    "lib/core/include/nimbus/docs_pack_e2_gz.h": "E2-SIZE1: the docs pack an engine-2 image carries, GENERATED beside "
    "docs_pack_e2_data.h from the same docs/: its prose is the section titles, the bodies are gzip",
    "lib/core/include/nimbus/orch/tx/export_pre_v2.h": "E2-Z3 (PC-0343): the headings of two files written once into the "
    "owner's project export-pre-v2 (the earlier engine's scratchpad and open questions), file content, never system "
    "text, a tool description or a tool result",
    "lib/harness/include/nimbus/harness/plain/surface.h": "E2-P-SURF: the summary card's note and the busy lines of "
    "the engine-2 web pages, text for the person at the page, never sent to a model",
    "src/net/web_page.cpp": "E2-SIZE1: the page routes' answers (moved out of src/net/webui.cpp); its literals are "
    "content types and header lines for the browser, never sent to a model",
    "src/net/web_engine2.cpp": "E2-P-SURF: the one busy line of the engine-2 web pages, for the person at the page, "
    "never sent to a model",
    "lib/harness/src/plain_surface.cpp": "E2-P-SURF (PC-0250, PC-0251): the web pages of an engine-2 chat (the turn "
    "inspector, the turn log, the summary card): text and JSON for the person at the page, never sent to a model",
    "lib/harness/src/plain_asks.cpp": "E2-ASK2: the cards that wait for the owner, the answers to his taps and commands, sent to "
    "his chat as device copy; a model reads only that one waits and its number (plain/texts.h kAskWaits)",
    "lib/harness/src/plain_ask_words.cpp": "E2-ASK2: the words of those cards for a skill, a routine, a note, a download and a tool "
    "server, device copy, never sent to a model",
    "lib/harness/src/plain_kept_calls.cpp": "E2-ASK2: the card of a call that waits and the lines after the tap, device copy; what the "
    "conversation keeps of it is built from plain/texts.h (kKept, kKeptResult, kKeptAnswer)",
    "lib/core/include/nimbus/net/tg_buttons.h": "E2-ASK2: the buttons under a message and the answer to a tap, as Telegram's server "
    "takes them; for the person who taps, never sent to a model",
    "src/agent/asks_device.cpp": "E2-ASK2: the device's side of the cards that wait for the owner: file names, the log and the kinds' "
    "stores; its words are plain_asks.cpp's, device copy",
    "nimbusd/src/hosted_apps.h": "E2-SIGN1: what a hosted instance knows of the owner's tool servers for those cards, and the answer to "
    "his /mcp without a name, device copy",
    "nimbusd/src/hosted_asks.h": "E2-ASK2: a hosted instance's side of the same cards, and the log",
    "src/agent/tools_plain_device.cpp": "E2-P-TOOLS: the device binding of the bound groups; its literals are the "
    "provider slug a head switch is held to and the registry name models.list is reached by, never prose",
    "nimbusd/src/engine2_host.h": "E2-HOST: the startup switch's refusal line (the daemon log) and two owner-facing "
    "lines of the hosted engine-2 chat (a non-Claude model picked, a chat that could not start), sent to the owner's "
    "chat, never to a model",
    "lib/core/include/nimbus/orch/day_start.h": "RB-REC5: the day start setting's error sentence for the web page and "
    "/api/config, never sent to a model (the stamp's own words are in lib/core/src/orch_day_start.cpp, catalogued)",
    "lib/core/src/ota_channel.cpp": "RB-OTA2: the owner's /ota answers and the /api/ota/channel JSON lines, sent to the "
    "owner's chat or a web client as device copy, never to a model",
    "src/net/ota_channel_routes.cpp": "RB-OTA2: the route's 401 body for a web client (the same literal every owner "
    "route sends), never sent to a model",
    "lib/core/include/nimbus/ota/way_back.h": "E2-P-REL: the owner's /update back answers (the way back to the "
    "stable release), sent to the owner's chat as device copy, never to a model",
    # RB-Q1c: the send seam. Its one literal is the owner-facing overflow line of a reply over
    # kTelegramMaxParts parts (moved byte for byte from src/agent/telegram.cpp send()); it goes
    # to the chat, never into a request (history keeps the engine's reply, not the parts).
    "lib/core/src/orch_deliver_text.cpp": "owner-facing send seam: the overflow line only, never sent to a model",
    # RB-BG: the history profile's governor and the /budget profile store. Their literals are the
    # owner's /usage and /budget replies, the governor's one-line notice (sent to the owner's chat
    # and kept in the web chat's history like the spend ceiling's notices) and the Usage page's
    # change record; none is system text, a tool description or a tool result.
    "lib/core/src/orch_budget_governor.cpp": "RB-BG: owner-facing /usage and /budget profile replies and the "
    "governor's owner notice, never system text, a tool or a tool result",
    "src/agent/budget_profile_store.cpp": "RB-BG: the /budget profile reply when the file does not store, owner "
    "copy, never sent to a model",
    # E2-DEV: the engine-2 device seam. Every model-facing byte is the engine's (plain/texts.h); the seam's
    # own literals are owner-facing device copy delivered with system provenance before any model turn
    # (a head that is not Claude, no key, the monthly limit, a chat that could not start), its fold status
    # line, a routine's refusal reason and log lines.
    "lib/harness/include/nimbus/harness/plain/chat_binding.h": "E2-DEV: the device chat binding's log lines (through "
    "its log callback), never sent to a model or an owner; E2-STORE: kNotLoadedLine, the owner's line on each turn while "
    "the stored conversation could not be loaded, sent to the owner's chat after the turn, never stored or shown to a "
    "model",
    "src/agent/orchestrator_plain.cpp": "E2-DEV: the engine-2 seam's owner-facing refusal lines (not Claude, no key, "
    "monthly limit, could not start, still reading the earlier conversation), its fold status line and its "
    "no-routines reason, device copy; the model's text is the engine's. E2-CHAT: the too-large skill line and the /budget view (coverage/PROMPT-CHANGES.md PC-0177, "
    "PC-0178), owner-facing device copy",
    # RB-U1b, E2-SCHED: the schedule tool's storage words (the loops2 keys, the state file's extensions, the
    # outside event slug and a routine's lastErr "no card" shown on /loops), never sent to a model; the tool's
    # model text is lib/core/src/orch_schedule_tool.cpp (E2_EXTRA_SOURCES).
    "lib/core/include/nimbus/orch/schedule_tool.h": "RB-U1b, E2-SCHED: the schedule tool's storage words (loops2 "
    "keys, state file extensions, the outside event slug, the no-card lastErr on /loops), never sent to a model",
    # E2-CHAT: the owner's slash commands on engine 2 answer with device copy before any model turn.
    "src/agent/commands_plain.cpp": "E2-CHAT: the owner's command replies on engine 2 (engine 1's own replies reused, "
    "the not-yet line and /clear's question and answer: PC-0177), delivered with system provenance, never sent to a "
    "model",
    # E2-P-CONN1: the owner's /mcp approve and deny replies, moved unchanged out of engine 1's dispatcher.
    "src/agent/connectors_approval.cpp": "E2-P-CONN1: the owner's /mcp approve and deny replies (CUM-33), shared by "
    "both engines' /mcp, delivered as device copy, never sent to a model (PC-0252)",
    # E2-R1: the router's table of wire-shape facts (generated by tools/model_caps/gen_caps.py).
    "lib/core/include/nimbus/orch/model_caps_data.h": "E2-R1: the router's wire-shape table: model ids, hosts, base "
    "paths, the anthropic-version value and error-marker words matched against provider answers, never sent to a "
    "model; its one wire placeholder, Mistral's '(empty)' for an empty history text, is engine 1's existing byte "
    "(mistral.cpp) and nothing reads it until the Chat codec (lane E2-R6), which catalogues it then",
    "lib/harness/include/nimbus/harness/plain/head_gate.h": "E2-FIX14: engine 1's own lines for a turn its gates "
    "stop (the provider's monthly limit, a parked or paused provider), sent to the person's chat with system "
    "provenance by the engine-2 device seam before any turn, never stored in a transcript or shown to a model",
    "src/agent/tools_plain_skills.cpp": "E2-P-SKILL: the Rules page's rows for the held notes and their answers, "
    "owner copy on the web page and the owner's chat, and log lines; the skill tools' model text is "
    "plain/chat_skill_tools.h (E2_EXTRA_SOURCES)",
    "lib/core/src/orch_settings_table.cpp": "E2-SET1: the settings table's keys, choices and checks (machine words: web "
    "field names, choice slugs), and the owner's copy of a setting the assistant changed or asked to change (the "
    "proposal's 'the price of ...', the change record's '... set to ... by the assistant'), device copy sent to the owner's "
    "chat through E2-SPD1's proposal and noteAssistantChange (recorded there as the device's own notice, E2-NTC1), never "
    "system text, a tool description or a tool result; device_control's words are plain/texts.h",
    "lib/core/src/orch_app_log.cpp": "E2-ASK1: the record of connected apps' tools: the row formats of its file, which the "
    "web page reads; no model reads it",
    "src/agent/app_log_store.cpp": "E2-ASK1: that record's lock and file; its literals are the write's name in the log and "
    "a log line",
    "src/agent/settings_apply.cpp": "E2-SET1: the settings writer's refusals of a value its store or the device's own "
    "check will not take, shown on the owner's web page (a 400 with the sentence); device_control names only the key "
    "(plain/texts.h), never these words; and the routine rebase's machine action",
    "lib/core/src/orch_spend_figures.cpp": "E2-SPD1: the daily cap's and the monthly warning's owner notices and "
    "the screen's daily-cap line, device copy sent to the owner's chat (on engine 2 recorded in that conversation as "
    "the device's own notice, E2-NTC1, as the spend ceiling's notices are), never system text, a tool description or "
    "a tool result; engine-1 images never call them",
    "src/agent/migrate_device.cpp": "E2-MIG: the earlier engine's import; its literals are log lines and the test "
    "console's TXASIDE answers (test builds), never sent to a model",
    "nimbusd/src/waiting_messages.h": "E2-MOV1: the messages that wait behind a turn, kept on the volume; its two lines "
    "go to the person who sent one, in the chat; never system text or a tool result",
    "nimbusd/src/engine2_parity.h": "E2-P-HOST2: the hosted daemon's engine-2 parts: the owner-facing binding lines "
    "in the instance's words (sent to the owner's chat, never stored or shown to a model) and the JobEngine's "
    "persist outcome markers '[saved: ...]' and '[persist FAILED: ...]', byte for byte the device's "
    "(src/agent/orchestrator_plain.cpp jobFileDeps), parsed by jobs.cpp savedPathOf",
    "nimbusd/src/hosted_helper_files.h": "E2-SUB1: a file that a helper made, fetched into the hosted store: the outcome "
    "markers '[saved: ...]' and '[file FAILED: ...]', byte for byte the device's (src/agent/adapters/"
    "provider_file_fetch.cpp), parsed by jobs.cpp savedPathOf",
    "lib/harness/src/providers/helper_parts.cpp": "E2-SUB1: the files of a helper's start in each provider's request; its one "
    "prose literal is the log's name of a brief that was too long, never sent to a model (the words are plain/texts.h)",
    "lib/harness/src/providers/helper_parts.h": "E2-SUB1: as helper_parts.cpp; its other literals are JSON field names",
    "src/agent/tools_plain_send.cpp": "E2-P-OUT1: the device binding of send and speak; its literals are the local "
    "chat ids, the stored photo folder and extensions and the media kind, never sent to a model (the tool's text is "
    "texts.h and tools_plain_send.h)",
    "lib/core/src/orch_wire_errors.cpp": "E2-R5: the engine-2 error classifier; its literals are field names and "
    "refusal words matched against provider error bodies, never sent to a model or a person",
    "src/sys/log_console.cpp": "E2-STACK2: the ESP-IDF log's console writer; its one literal is the marker on a log "
    "line cut for want of memory, written to the serial console, never sent to a model",
}

# The engine-1 baseline: each class's bytes and sha8 when the gate was introduced. It is the
# baseline table of coverage/PROMPT-CHANGES.md too (check_no_prompt_patch.py fails when they
# differ), and the byte ceilings of engine 1: it only shrinks, a ceiling is never raised.
E1_BASELINE = {
    "system": (47989, "faa8207c"),
    "device_notes": (54203, "c415e340"),
    "tool_descriptions": (23131, "542ad7ca"),
    "tool_results": (41962, "63debd41"),
    "side_prompts": (9795, "fada0e91"),
    "skills": (23264, "cef6121d"),
}
E1_CEILINGS = {cls: size for cls, (size, _sha) in E1_BASELINE.items()}

# ---------------------------------------------------------------------------
# Engine 2: texts.h by namespace (PRD section 4 ceilings).
# ---------------------------------------------------------------------------

E2_TEXTS = "lib/harness/include/nimbus/harness/plain/texts.h"
E2_CLASSES = ("core", "device_notes", "stubs", "tool_results", "probe", "summarizer", "tool_descriptions")
E2_CEILINGS = {
    # Ruling 144 (E2-Z59): 3,104 B so the measured kOlderDays wording stays beside the "[no words]" placeholder.
    # Rulings 500 and 501 (lane E2-ALB1, 22 Dec 2026): 3,204 B, the class's size with PC-0702 (every kind of setting
    # named in the device group's line, and a hosted instance's own words for it).
    # Lane E2-ABL1 (27 Dec 2026, design v6.5.0 step 0b, ordered by the coordinator): moved by exactly the words added,
    # PC-0775, a hosted Nimbus that can send voice notes and make pictures (76 B; only there).
    # Lane E2-HAB1 (1 Jan 2027, order of v6.6.0, a hosted Nimbus alone): moved by exactly the words added, PC-0890, the line that
    # says what is not there now and how the owner gets it, and the words of run_code's group (a device shows neither).
    # PC-0895: two reasons more in that line, a price that was not told yet and a list that was not read yet.
    # Lane E2-DAY1 (1 Jan 2027, order of v6.6.0, a hosted Nimbus alone): moved by exactly the words added, PC-0930, when a spoken
    # reply is sent and who pays, and that every reply is spoken; and PC-0931, the time zone that nobody chose (41 B net).
    # Lane E2-KNOW1 (1 Jan 2027): PC-0900, where the version and the guides are, one sentence of a request.
    # Rulings 742 and 744 (1 Jan 2027, lane E2-REL660, the join of v6.6.0): what the joined text measures, 4,265 B, rounded up to the next 64 B.
    "core": 4288,
    # Ruling 132 item 1: 64 B more (2,112 B) so a timed-out request says "did not answer in time" (lane E2-Z8).
    # Ruling 139 item 4: up to 2,240 B for the truth line (lane E2-Z43: "only this was done this turn: ", "; and ",
    # " more"; 2,144 B used).
    # Rulings 500 and 501 (lane E2-ALB1, 22 Dec 2026): both moved by exactly the words added: PC-0701, one import line
    # (37 B); PC-0700, the label before each picture (7 B) and the refused picture's line (340 B).
    # Lane E2-EVP2 (23 Dec 2026, asked for by the coordinator): moved by exactly the words added, PC-0709, the line of
    # a report turn that runs again after a restart (117 B; shown only then).
    # Lane E2-CCH2 (23 Dec 2026, ordered by the coordinator): moved by exactly the words added, PC-0710, the start of
    # the note that tells of files changed outside the conversation (39 B; shown only then), and PC-0711, what is closed in
    # a turn nobody wrote (117 B; in such turns only).
    # Lane E2-BIG1 (24 Dec 2026, ordered by the coordinator): moved by exactly the words added, PC-0740, the note behind a
    # message whose answer was longer than the device can take (91 B; shown only then), and PC-0742, that connector calls in
    # that answer may have run (40 B).
    # Lane E2-RPT2 (24 Dec 2026, ordered by the coordinator): the line of a report's second try allows one sentence that nothing is new (PC-0752).
    # Lane E2-CUM1 (28 Dec 2026, tests-page-7 of the Cumulo sweep, ordered by the coordinator): by exactly the 55 B of PC-0826, in
    # the system text of a helper without tools.
    # Lane E2-ASK2 (1 Jan 2027, design E2-ASK1 section 9): by exactly the 327 B of PC-0880, what the conversation keeps of a
    # card that waited for the owner.
    # Ruling 742 (1 Jan 2027, lane E2-REL660, the join of v6.6.0): what the joined text measures, 3,201 B, rounded up to the next 64 B.
    "device_notes": 3264,
    # Lane E2-RPT2: moved by exactly the 6 B of PC-0753, " file " in the first line of a report's note.
    # Lane E2-SML5 (24 Dec 2026, list item 95, ordered by the coordinator): moved by exactly the words added, PC-0760, the
    # stub of a connector's result whose end the device never held (97 B; shown only then).
    # Lane E2-IN1 (27 Dec 2026, step 1, ordered by the coordinator): moved by exactly the words added, PC-0806, what a chat
    # message that is no plain text brings (710 B; each shown only in its case).
    # Lane E2-IN1 (27 Dec 2026, step 3, ordered by the coordinator): moved by exactly the words added, PC-0807, the name a
    # document's sender gave it (11 B; shown only when the stored name is another), less 2 B for PC-0806's, now in pieces.
    # Lane E2-IN1 (27 Dec 2026, ordered by the coordinator): by exactly the 7 B of PC-0808, that a sub-agent reads a PDF.
    # The same in read_file's answer (PC-0809, tool_results) has the length of the words before it.
    # Lane E2-IN1 (28 Dec 2026, ruling 710, ordered by the coordinator): by exactly the 62 B of PC-0820, that a hosted instance
    # does not read a photo later (shown only when nobody could read one).
    # Lane E2-SAY1 (27 Dec 2026, ruling 705): by exactly the 18 B of PC-0804, that a later line of a photo's reading is cut.
    # Lane E2-HAB1 (1 Jan 2027, order of v6.6.0, a hosted Nimbus alone): moved by exactly the words added, PC-0891, a file
    # over the limit of one file (shown only then).
    # Ruling 742 (1 Jan 2027, lane E2-REL660, the join of v6.6.0): what the joined text measures, 1,810 B, rounded up to the next 64 B.
    "stubs": 1856,
    # Ruling 111 item 2: raised from 6,144 B to 6,656 B for the schedule tool's own result and error
    # lines only (lanes RB-U1b and E2-SCHED: 510 B of schedule text on 6,142 B, 6,652 B used).
    # Ruling 117: 7,168 B from lane E2-SRCH on, for search's and view's own result and error lines only
    # (PC-0195; the class had 4 B left). No other lane may use the room.
    # Ruling 124: 9,216 B from lanes E2-P-MEM and E2-P-SUB on, for the parity tools' result lines (read only
    # when their tool runs, never part of a request's cached start). device_notes stays 2,048 B.
    # Ruling 131: 10,240 B (tool results) and 12,288 B (tool descriptions) for the parity tools. Ruling 138
    # (E2-Z35): tool results 10,752 B for the photo lines (seen, k of n, the four states of a view, the bound).
    # Ruling 142 item 4 (E2-Z59): 10,880 B for one true line, a view of an item whose words left the flash tier.
    # Rulings 153 and 158 (E2-C2): 12,032 B for the connector tools. Ruling 195 (E2-P1): 12,288 B for the photo lines
    # (which of a message's photos ride in the request, PC-0590), on top of the connector refusal (E2-C8, PC-0586);
    # each is shown only when its case occurs.
    # Ruling of 21 Dec 2026 (lane E2-SET1, within the +1,000 B it allowed): moved by exactly the words device_control's
    # settings add (the refusal of each class and reason, the list's words, the two risk notes, PC-0690; the money text
    # rows' forms and the clr_ row's number, PC-0692).
    # Lane E2-BRF1 (23 Dec 2026, ordered by the coordinator): to exactly the size with PC-0714, the words over the chat
    # lines in a sub-agent's brief (182 B more; only in a brief, never in the head's request).
    # Lane E2-MCT1 (23 Dec 2026, ordered by the coordinator): moved by exactly the words added, PC-0721, what stands in
    # place of the result of a connector call the provider ran (335 B on 13,340 B; each shown only when its case occurs).
    # Lane E2-SML4 (24 Dec 2026, ordered by the coordinator): by exactly who may approve a kept note (64 B, PC-0730) and
    # what helps after a refusal of the guard (46 B, PC-0731; 1 B, PC-0732); 4 B less with PC-0733.
    # Lane E2-RPT2 (24 Dec 2026, ordered by the coordinator): by exactly what a start says of a helper that runs without its files (PC-0750).
    # Lane E2-FBK1 (24 Dec 2026, its words ordered by the coordinator): by exactly PC-0774, a connector's answer that was dropped
    # because the owner's switch went off meanwhile (110 B; shown only then), less the 2 B PC-0772 had left.
    # Lane E2-ABL1 (27 Dec 2026, design v6.5.0 step 0b, ordered by the coordinator): by exactly PC-0776, the results and
    # refusals of a search and a picture over the ability table and of a hosted voice note (each shown only in its case),
    # and PC-0792, the four lines the order of the review names (147 B; each shown only in its case).
    # Lane E2-HST1 (27 Dec 2026, ordered by the coordinator): by exactly PC-0782, nimbusd/src/hosted_speech.h, why a hosted
    # reply could not be spoken (each reason shown only in its case; the request's field names count too), and PC-0784, a
    # reply sent as text on the page, how far a spoken reply went, and an upload Telegram did not confirm (107 B).
    # Lane E2-SUB1 (27 Dec 2026, the owner's order that helpers get files, steps ordered by the coordinator): by exactly PC-0793
    # and PC-0794, what a start gave its helper, who runs it, and why a file, a skill or a connector cannot go (1,473 B; each
    # reason shown only in its case), and PC-0797 and PC-0798 (4 B and 95 B, ruling 704): a provider that is closed for
    # now, and the true reasons of the review.
    # Lane E2-CUM1 (28 Dec 2026, tests-page 6, 7 and +2 of the Cumulo sweep, ordered by the coordinator): by exactly the
    # 182 B of PC-0825, a file goes to the model on Cumulo that takes it, and no search is promised where a helper has none.
    # Lane E2-SAY1 (27 Dec 2026, rulings 693, 695 and 705, ordered by the coordinator): by exactly PC-0800, what the answer to
    # a schedule entry and to a sub-agent's start says about its time; PC-0801, why a file did not go out, and what became of
    # a caption over Telegram's limit; PC-0802, what a search, a PDF, a picture, a setting and a light really did (each
    # shown only where it holds); and PC-0810 and PC-0811 (ruling 708), what changes a standing rule and that a rule held an
    # entry last; PC-0812 (ruling 712), the same words with and without such a rule.
    # Lane E2-IN1 (28 Dec 2026, ruling 719, ordered by the coordinator): by exactly the 17 B of PC-0850, a file for a helper
    # whose card gives no answer.
    # Lane E2-FIX651 (28 Dec 2026, round 3 point f, ordered by the coordinator): by exactly the 30 B of PC-0860, an update
    # that is done while the device still checks it.
    # Lane E2-HAB1 (1 Jan 2027, order of v6.6.0, a hosted Nimbus alone): moved by exactly the words added, PC-0892, what
    # run_code, pdf_write and read_file on a document say (each shown only in its case; 956 B of it are the sandbox program
    # that takes the text out of a PDF, and the field names of Cumulo's request count too).
    # PC-0896: why a PDF is not read now, what a run that ended early says, and where a file with a taken name went.
    # Lane E2-SIGN1 (1 Jan 2027): PC-0920, why a call of a connected service's tool did not run on a Virtual Nimbus (473 B of
    # words, each shown only in its case; the rest are that file's header names and log lines).
    # Lane E2-KNOW1 (1 Jan 2027): PC-0901 and PC-0902, docs_online and the page names of docs_search.
    # Ruling 742 (1 Jan 2027, lane E2-REL660, the join of v6.6.0): what the joined text measures, 23,810 B, rounded up to the next 64 B.
    "tool_results": 23872,
    # Ruling 33: the qualified probe prompt (1,296 B) is used byte for byte. Lane E2-VOX651 (ruling 738): by exactly the 640 B of
    # PC-0862, what the model that reads a text aloud is told (its words are the coordinator's) and the field names of that
    # request and answer.
    "probe": 2176,
    "summarizer": 1024,
    # Lane E2-HAB1 (1 Jan 2027, order of v6.6.0, a hosted Nimbus alone): moved by exactly the words added, PC-0893, run_code
    # and pdf_write with their schemas (read only through more, never in the fixed part of a request); PC-0897, the limits of
    # pdf_write and its if_exists.
    # Lane E2-KNOW1 (1 Jan 2027): PC-0901 and PC-0902, docs_online and the page names of docs_search.
    # Ruling 742 (1 Jan 2027, lane E2-REL660, the join of v6.6.0): what the joined text measures, 14,689 B, rounded up to the next 64 B.
    "tool_descriptions": 14720,
}
# RB-E2: a manifest file outside texts.h whose literals are model text, as
# (path, class); every literal of it counts (not only prose), like texts.h.
E2_EXTRA_SOURCES: tuple = (
    # RB-N2a: the plain file tools keep their texts in one block until texts.h exists; RB-E2 moves them.
    ("lib/core/src/orch_file_tools.cpp", "tool_results"),
    # RB-C1: the device-written pieces of the digest block and the recent-files list.
    ("lib/core/include/nimbus/orch/tx/digest.h", "core"),
    # RB-REC8: the calc tool's result and error lines (phase 2 moves them into texts.h).
    ("lib/core/src/orch_calc.cpp", "tool_results"),
    # RB-REC4: the general file aids (CSV totals, the line pick, the append facts); their
    # results and errors stay in these files until phase 2 binds them to the plain tools.
    ("lib/core/include/nimbus/orch/file_aids.h", "tool_results"),
    ("lib/core/src/orch_csv_sum.cpp", "tool_results"),
    ("lib/core/src/orch_file_aids.cpp", "tool_results"),
    # RB-MG1a: the device notes a migration and a re-entry store (the anchor and the import note).
    ("lib/core/include/nimbus/orch/tx/migrate.h", "device_notes"),
    # RB-G1: the truth probe engine 2 sends (RB-G0's measured prompt and its model), shared with engine 1.
    ("lib/core/include/nimbus/orch/truth.h", "probe"),
    # RB-N1: the note tool's results and errors (lib/core, beside its rules, as the file tools').
    ("lib/core/src/orch_notes.cpp", "tool_results"),
    # RB-U1b: the schedule tool's results and errors, its argument words and the loops2 sidecar keys.
    ("lib/core/src/orch_schedule_tool.cpp", "tool_results"),
    # RB-TG1: what a stored PDF's line in the owner message says after its inbox path.
    ("lib/core/include/nimbus/net/tg_inbox.h", "stubs"),
    # E2-IN1: what a chat message that is no plain text brings: a place, a contact, a poll, the links; the line of what was
    # not read, and of what a reply replies to. The sentence the person reads is orch_tg_not_read.cpp.
    ("lib/core/src/orch_tg_kinds.cpp", "stubs"),
    # E2-FIX4: the words of a photo's line when it is not attached to a request (tx::photoStub).
    ("lib/core/include/nimbus/orch/tx/photo_text.h", "stubs"),
    # E2-FIX9: the words that end an internal result's stub (tx::stubText): shown earlier, not attached, the way back.
    ("lib/core/include/nimbus/orch/tx/result_text.h", "stubs"),
    # E2-TOOLS: the engine-2 device registrations (web_search over the old web.search: its names and argument).
    ("src/agent/tools_plain.cpp", "tool_results"),
    # E2-P-HOST1: the hosted engine-2 registration of the same web_search over the old web.search (names, argument).
    ("nimbusd/src/hosted_web_search.h", "tool_results"),
    # E2-REP3: the hosted docs group and device_status on engine 2 (registry names, JSON keys; no prose).
    ("nimbusd/src/hosted_e2_device.h", "tool_results"),
    # E2-KNOW1: docs.online's argument names and result lines (device and hosted).
    ("lib/core/src/docs_online.cpp", "tool_results"),
    # E2-KNOW1: the device registers docs.online here (its name and argument only).
    ("src/agent/tools_plain_device.cpp", "tool_results"),
    # E2-P-OUT1: send and speak (their argument and kind words; the result lines are texts.h).
    ("src/agent/tools_plain_send.h", "tool_results"),
    # E2-HST1: why a reply could not be spoken, read behind "voice note not delivered: " (the device's twin is
    # src/agent/adapters/audio_tts.cpp), and the request's field names.
    ("nimbusd/src/hosted_speech.h", "tool_results"),
    # E2-VOX651: what OpenAI's audio model is told so that it reads a text aloud, and the request's field names. Never in
    # a request of the head.
    ("lib/core/src/orch_chat_speech.cpp", "probe"),
    # E2-HAB1: run_code and pdf_write on a hosted Nimbus (description, schema, results; the request's field names count
    # too), read_file's own words on a document, and the line of the owner's request that names what is not there now.
    ("nimbusd/src/hosted_code.h", "tool_results"),
    ("nimbusd/src/hosted_pdf.h", "tool_results"),
    ("nimbusd/src/hosted_docs.h", "tool_results"),
    ("nimbusd/src/hosted_closed.h", "core"),
    # E2-SIGN1: why a call of a connected service's tool did not run on a Virtual Nimbus, in the device's words
    # (src/agent/connectors.cpp), and the file's other literals (header names, log lines).
    ("nimbusd/src/tool_servers.h", "tool_results"),
    # E2-ABL1: image_generate's description, schema, results and refusals, one copy for the device and a hosted Nimbus.
    ("lib/harness/include/nimbus/harness/plain/image_tool.h", "tool_results"),
    # E2-P-OUT2: the files_admin and media tools over engine 1's handlers: their descriptions (namespace
    # tool_descriptions), their path lines and engine-2 tool names, and the argument names they map.
    ("src/agent/tools_plain_files.cpp", "tool_results"),
    # E2-P-SKILL: skill_list, skill_save, skill_delete over the shared skill store (PC-0247 to PC-0249).
    ("lib/harness/include/nimbus/harness/plain/chat_skill_tools.h", "tool_results"),
    # E2-P-TOOLS: the device, people, models and docs groups on engine 2 (registry names, argument keys).
    ("src/agent/tools_plain_device.h", "tool_results"),
)
# The engine-2 files that may hold no model text of their own once texts.h exists.
E2_ENGINE_GLOBS = (r"lib/harness/src/plain_[^/]*\.(cpp|h)$", r"lib/harness/src/providers/plain_wire_[^/]*\.(cpp|h)$")
# Calls in engine-2 files whose literals are not model text (stub markers).
E2_NON_MODEL_CALLS = frozenset({"pending"})

# phase "build": the engine is being written to its spec, and a PROMPT-CHANGES entry of
# kind build may grow a class inside its ceiling. phase "frozen": growth always fails.
# e2 flips to frozen at the engine-2 candidate gate (PRD stage S2).
CATALOGS = {
    "e1": {"golden": "test/golden/model_text_catalog_e1.txt", "phase": "frozen", "classes": E1_CLASSES},
    "e2": {"golden": "test/golden/model_text_catalog.txt", "phase": "build", "classes": E2_CLASSES},
}

LOG_CALLS = frozenset(
    {
        "logf",
        "log",
        "logLine",
        "alog",
        "alogf",
        "alogLevelf",  # src/sys/agent_log.h: alogf with the durable log's level (Info, Warn), a log call too
        "beat",
        "printf",
        "fprintf",
        "log_e",
        "log_w",
        "log_i",
        "log_d",
        "ESP_LOGE",
        "ESP_LOGW",
        "ESP_LOGI",
        "ESP_LOGD",
        "ESP_LOGV",
        "Serial.printf",
        "Serial.println",
        "Serial.print",
        "static_assert",
    }
)
RESULT_CALLS = frozenset({"ok", "fail"})  # ToolResult::ok / ToolResult::fail
ADD_CALLS = frozenset({"add", "addOwnerOnly"})  # tool registration: (reg,) name, description, handler, schema
TOOL_FILE = re.compile(
    r'\bToolResult::(?:ok|fail)\s*\(|(?<!struct )\bToolResult\s*\{|registry\(\)\s*\.add\s*\(|'
    r'\.add\(\s*"[a-z][a-z0-9_]*\.[a-z0-9_.]+"'
)
SCAN_DIRS = ("lib", "src", "nimbusd/src")
SCAN_SKIP = ("lib/core/include/nimbus/orch/tool_registry.h",)


@dataclass
class Literal:
    text: str
    line: int
    calls: tuple = ()  # enclosing call names, outermost first
    arg_index: int = -1  # argument position in the innermost call (-1: not in a call)
    namespaces: tuple = ()  # enclosing namespace names, outermost first
    names: tuple = ()  # identifiers of the statement before the literal (kAppendDesc, ...)
    in_add: bool = False  # a direct argument of a tool registration call, outside a lambda body

    @property
    def logged(self) -> bool:
        return any(c in LOG_CALLS for c in self.calls)


_ESC = {
    "n": "\n",
    "t": "\t",
    "r": "\r",
    "\\": "\\",
    "'": "'",
    '"': '"',
    "?": "?",
    "a": "\a",
    "b": "\b",
    "f": "\f",
    "v": "\v",
}


def _unescape(body: str) -> str:
    """C escapes to text. Byte escapes (\\xNN, octal) are gathered as bytes and decoded as UTF-8."""
    out = bytearray()
    i = 0
    while i < len(body):
        c = body[i]
        if c != "\\":
            out += c.encode("utf-8")
            i += 1
            continue
        n = body[i + 1] if i + 1 < len(body) else ""
        if n in "\r\n" and n:  # a backslash-newline inside a literal: the compiler drops both
            i += 2 + (body[i + 1 : i + 3] == "\r\n")
        elif n == "x":
            m = re.match(r"[0-9A-Fa-f]{1,2}", body[i + 2 :])
            out.append(int(m.group(0), 16) if m else ord("x"))
            i += 2 + (len(m.group(0)) if m else 0)
        elif n in "01234567" and n:
            m = re.match(r"[0-7]{1,3}", body[i + 1 :])
            out.append(int(m.group(0), 8) & 0xFF)
            i += 1 + len(m.group(0))
        elif n in ("u", "U"):
            k = 4 if n == "u" else 8
            out += chr(int(body[i + 2 : i + 2 + k], 16)).encode("utf-8")
            i += 2 + k
        else:
            out += _ESC.get(n, n).encode("utf-8")
            i += 2
    return out.decode("utf-8", errors="replace")


_STR_START = re.compile(r'(?:u8|u|U|L)?(R)?"')
_DIRECTIVE_SKIP = re.compile(r"#\s*(include|pragma|error|warning)\b")


class _Lexer:
    """One pass over a C/C++ source: string literals with the calls, namespaces and
    statement names around them. Adjacent literals are joined as the compiler joins them."""

    def __init__(self, src: str):
        self.src, self.n = src, len(src)
        self.i, self.line = 0, 1
        self.stack: list = []  # [kind, name, arg_index], kind: call | paren | brace | ns
        self.stmt: list = []  # identifiers since the last ; { or }
        self.out: list = []
        self.pending_ns = None  # "" after the keyword namespace, then its name
        self.last_ident = ""
        self.cur = None  # the literal being joined: [text, first line]

    def run(self) -> list:
        while self.i < self.n:
            if self._skip() or self._string():
                continue
            self._flush()
            if self._char_literal() or self._ident():
                continue
            self._punct(self.src[self.i])
            self.i += 1
        self._flush()
        return self.out

    # -- what does not end a literal run --------------------------------------------------
    def _skip(self) -> bool:
        src, i = self.src, self.i
        c = src[i]
        if c in " \t\r\f\v\n":
            self.line += c == "\n"
            self.i += 1
        elif c == "\\" and src.startswith("\n", i + 1 + (src[i + 1 : i + 2] == "\r")):  # macro line continuation
            self.i += 1
        elif src.startswith("//", i):
            self.i = self._eol(i)
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = self.n if j < 0 else j + 2
            self.line += src.count("\n", i, j)
            self.i = j
        elif c == "#" and src[src.rfind("\n", 0, i) + 1 : i].strip() == "" and _DIRECTIVE_SKIP.match(src, i):
            self.i = self._eol(i)
        else:
            return False
        return True

    def _eol(self, i: int) -> int:
        j = self.src.find("\n", i)
        return self.n if j < 0 else j

    def _string(self) -> bool:
        src, i = self.src, self.i
        m = _STR_START.match(src, i) if src[i] in 'uULR"' else None
        if not m or (i > 0 and (src[i - 1].isalnum() or src[i - 1] == "_")):
            return False
        if m.group(1):  # raw string R"delim( ... )delim"
            k = src.index("(", m.end())
            delim = src[m.end() : k]
            end = src.index(")" + delim + '"', k)
            body, text = src[k + 1 : end], src[k + 1 : end]
            self.i = end + len(delim) + 2
        else:
            j = m.end()
            while src[j] != '"':
                j += 2 if src[j] == "\\" else 1
            body = src[m.end() : j]
            text = _unescape(body)
            self.i = j + 1
        if self.cur is None:
            self.cur = ["", self.line]
        self.cur[0] += text
        self.line += body.count("\n")
        return True

    def _flush(self) -> None:
        if self.cur is None:
            return
        stack = self.stack
        inner = next((e for e in reversed(stack) if e[0] in ("call", "paren")), None)
        in_add = False
        for e in reversed(stack):
            if e[0] in ("brace", "ns"):
                break
            if e[0] == "call" and e[1] in ADD_CALLS:
                in_add = True
                break
        self.out.append(
            Literal(
                text=self.cur[0],
                line=self.cur[1],
                calls=tuple(e[1] for e in stack if e[0] == "call"),
                arg_index=inner[2] if inner is not None and inner[0] == "call" else -1,
                namespaces=tuple(e[1] for e in stack if e[0] == "ns"),
                names=tuple(self.stmt),
                in_add=in_add,
            )
        )
        self.cur = None

    # -- tokens between literals ----------------------------------------------------------
    def _char_literal(self) -> bool:
        if self.src[self.i] != "'":
            return False
        k = self.i
        while k > 0 and (self.src[k - 1].isalnum() or self.src[k - 1] == "_"):
            k -= 1
        if k < self.i and self.src[k].isdigit():  # a digit separator (1'000, 0xFF'FF), not a char literal
            self.i += 1
            return True
        j = self.i + 1
        while j < self.n and self.src[j] != "'":
            j += 2 if self.src[j] == "\\" else 1
        self.i = j + 1
        return True

    def _ident(self) -> bool:
        src, i = self.src, self.i
        if not (src[i].isalpha() or src[i] == "_"):
            return False
        j = i
        while j < self.n and (src[j].isalnum() or src[j] == "_"):
            j += 1
        word = src[i:j]
        if i > 0 and src[i - 1] == "." and self.last_ident:  # Serial.printf: keep the owner for log detection
            k = i - 2
            while k >= 0 and (src[k].isalnum() or src[k] == "_"):
                k -= 1
            if src[k + 1 : i - 1]:
                word = src[k + 1 : i - 1] + "." + word
        if word == "namespace":
            self.pending_ns = ""
        elif self.pending_ns == "":
            self.pending_ns = word
        self.last_ident = word
        self.stmt.append(word)
        self.i = j
        return True

    def _punct(self, c: str) -> None:
        if c in ":<>":
            return  # keep the name across nimbus::hlog::logf and template arguments
        if c == "(":
            self.stack.append(["call", self.last_ident, 0] if self.last_ident else ["paren", "", 0])
        elif c == "{":
            self.stmt.clear()
            self.stack.append(
                ["ns", self.pending_ns or "<anon>", 0] if self.pending_ns is not None else ["brace", "", 0]
            )
            self.pending_ns = None
        elif c in ")}":
            self._close(("brace", "ns") if c == "}" else ("call", "paren"))
            if c == "}":
                self.stmt.clear()
        elif c == "," and self.stack and self.stack[-1][0] == "call":
            self.stack[-1][2] += 1
        elif c == ";":
            self.stmt.clear()
            self.pending_ns = None
        self.last_ident = ""

    def _close(self, kinds: tuple) -> None:
        while self.stack:
            if self.stack.pop()[0] in kinds:
                return


def extract_literals(src: str) -> list:
    """Every string literal of a C/C++ source, adjacent literals joined, with the calls,
    namespaces and statement names that enclose it. Comments, char literals and
    #include / #pragma lines are skipped."""
    return _Lexer(src).run()


_PROSE = re.compile(r"[A-Za-z]{2,}")
_SPACE = re.compile(r"\s")


def is_prose(text: str) -> bool:
    """A literal a model could read as words: letters and any whitespace (a newline or NBSP counts)."""
    return _SPACE.search(text) is not None and _PROSE.search(text) is not None


# ---------------------------------------------------------------------------
# Catalog
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class Entry:
    cls: str
    path: str
    text: str

    @property
    def size(self) -> int:
        return len(self.text.encode("utf-8"))

    @property
    def sha8(self) -> str:
        return sha8(self.text)


def sha8(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()[:8]


def class_sha8(texts) -> str:
    """The identity of a class: its texts as a multiset, so a move between files is neutral."""
    return hashlib.sha256("\0".join(sorted(texts)).encode("utf-8")).hexdigest()[:8]


class CatalogError(Exception):
    pass


def _read(root: str, rel: str) -> "str | None":
    path = os.path.join(root, rel)
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


# A declared name that says it holds a description: kAppendDesc, desc, kListSchema, description.
_DESC_NAME = re.compile(r"^(k\w*(Desc|Description|Schema)\w*|\w*_?(desc|description|schema))$", re.I)


def _is_tool_description(lit: Literal) -> bool:
    """The description or schema of a tool: an add() argument, a JSON schema, or a named description."""
    return lit.in_add or _is_schema(lit.text) or any(_DESC_NAME.match(n) for n in lit.names)


def _is_schema(text: str) -> bool:
    t = text.lstrip()
    return t.startswith("{") and '"type"' in t


def literal_class(lit: Literal, file_cls: str) -> str:
    """A tool result's text is a tool result, a registration's text a description, the rest the file's class."""
    if RESULT_CALLS.intersection(lit.calls):
        return "tool_results"
    if _is_tool_description(lit):
        return "tool_descriptions"
    return file_cls


def model_literals(rel: str, src: str) -> list:
    """The prose literals of a source that are not written by a log call."""
    try:
        lits = extract_literals(src)
    except (ValueError, IndexError) as e:  # an unterminated literal: fail with the gate's marker, not a trace
        raise CatalogError(f"{rel}: its string literals cannot be read ({e})") from e
    return [lit for lit in lits if not lit.logged and is_prose(lit.text)]


def _e1_file_entries(cls: str, rel: str, src: str) -> list:
    return [Entry(literal_class(lit, cls), rel, lit.text) for lit in model_literals(rel, src)]


def e1_sources() -> list:
    """(class, path) for every engine-1 source."""
    return [(cls, p) for cls, paths in E1_SOURCES.items() for p in paths]


def catalogued_paths() -> set:
    return {p for _, p in e1_sources()} | {p for p, _ in E2_EXTRA_SOURCES} | {E2_TEXTS}


def _scan_files(root: str):
    for d in SCAN_DIRS:
        for dirpath, dirnames, files in os.walk(os.path.join(root, d)):
            dirnames.sort()
            for f in sorted(files):
                if f.endswith((".cpp", ".h", ".hpp", ".cc")):
                    yield os.path.relpath(os.path.join(dirpath, f), root).replace(os.sep, "/")


def _is_e2_engine_file(rel: str) -> bool:
    # A plain file that says in NON_MODEL_FILES that its prose is for a person, not a model, is not scanned.
    return rel not in NON_MODEL_FILES and any(re.match(g, rel) for g in E2_ENGINE_GLOBS)


def uncatalogued_tool_files(root: str) -> list:
    """Files that build a tool result or register a tool but are in no catalog."""
    listed = catalogued_paths()
    out = []
    for rel in _scan_files(root):
        if rel in listed or rel in SCAN_SKIP or _is_e2_engine_file(rel):
            continue
        src = _read(root, rel) or ""
        if TOOL_FILE.search(src):
            out.append(rel)
    return out


def build_e1(root: str) -> list:
    entries, missing = [], []
    for cls, rel in e1_sources():
        src = _read(root, rel)
        if src is None:
            missing.append(rel)
            continue
        entries += _e1_file_entries(cls, rel, src)
    if missing:
        # A deleted or moved engine-1 file leaves the list in the same change, so a rename cannot
        # drop its text from the catalog unseen.
        raise CatalogError(
            "E1_SOURCES names a file that does not exist (remove or rename it there): " + ", ".join(missing)
        )
    stray = uncatalogued_tool_files(root)
    if stray:
        raise CatalogError(
            "a file builds a tool result or registers a tool but is in no catalog class "
            "(add it to E1_SOURCES): " + ", ".join(stray)
        )
    return entries


def _e2_literal_entries(rel: str, src: str, default_cls: "str | None") -> list:
    out, bad = [], []
    try:
        lits = extract_literals(src)
    except (ValueError, IndexError) as e:
        raise CatalogError(f"{rel}: its string literals cannot be read ({e})") from e
    for lit in lits:
        cls = next((n for n in reversed(lit.namespaces) if n in E2_CLASSES), default_cls)
        if cls is None:
            bad.append(f"{rel}:{lit.line}")
            continue
        out.append(Entry(cls, rel, lit.text))
    if bad:
        raise CatalogError(
            "a literal in texts.h sits in no class namespace (" + ", ".join(E2_CLASSES) + "): " + ", ".join(bad)
        )
    return out


def e2_stray_literals(root: str) -> list:
    """Prose literals in plain engine files: model text belongs in texts.h."""
    out = []
    for rel in _scan_files(root):
        if not _is_e2_engine_file(rel):
            continue
        for lit in model_literals(rel, _read(root, rel) or ""):
            if E2_NON_MODEL_CALLS.intersection(lit.calls):
                continue
            out.append(f"{rel}:{lit.line} {lit.text[:60]!r}")
    return out


def build_e2(root: str) -> "list | None":
    """None while texts.h does not exist (RB-E2 creates it)."""
    src = _read(root, E2_TEXTS)
    if src is None:
        return None
    entries = _e2_literal_entries(E2_TEXTS, src, None)
    for rel, cls in E2_EXTRA_SOURCES:
        extra = _read(root, rel)
        if extra is None:
            raise CatalogError(f"E2_EXTRA_SOURCES names a missing file: {rel}")
        entries += _e2_literal_entries(rel, extra, cls)
    stray = e2_stray_literals(root)
    if stray:
        raise CatalogError("model text outside texts.h in a plain engine file: " + "; ".join(stray))
    return entries


BUILDERS = {"e1": build_e1, "e2": build_e2}


def ceilings(name: str) -> dict:
    return dict(E1_CEILINGS if name == "e1" else E2_CEILINGS)


def class_stats(name: str, entries: list) -> dict:
    """{class: {bytes, entries, sha8}} in the catalog's class order."""
    out = {}
    for cls in CATALOGS[name]["classes"]:
        texts = [e.text for e in entries if e.cls == cls]
        out[cls] = {
            "bytes": sum(len(t.encode("utf-8")) for t in texts),
            "entries": len(texts),
            "sha8": class_sha8(texts),
        }
    return out


def render(name: str, entries: list) -> str:
    stats = class_stats(name, entries)
    ceil = ceilings(name)
    lines = [
        f"# Model text catalog {name}: generated by tools/release_gate/gen_model_text_catalog.py; do not edit.",
        "# Regenerate with --write. Gate: tools/release_gate/check_no_prompt_patch.py (coverage/PROMPT-CHANGES.md).",
        "# One entry per line: class, source, sha8, bytes, the text as a JSON string.",
    ]
    for cls, st in stats.items():
        lines.append(
            f"# class {cls} bytes={st['bytes']} ceiling={ceil.get(cls, 0)} entries={st['entries']} sha8={st['sha8']}"
        )
    order = {c: i for i, c in enumerate(CATALOGS[name]["classes"])}
    for e in sorted(entries, key=lambda e: (order[e.cls], e.path)):  # stable: keeps source order in a file
        lines.append(f"{e.cls}\t{e.path}\t{e.sha8}\t{e.size}\t{json.dumps(e.text, ensure_ascii=True)}")
    return "\n".join(lines) + "\n"


_CLASS_LINE = re.compile(r"^# class (\w+) bytes=(\d+) ceiling=(\d+) entries=(\d+) sha8=([0-9a-f]{8})$")


def parse(text: str) -> dict:
    """A rendered catalog back to {"classes": {cls: {bytes, ceiling, entries, sha8}}, "entries": [Entry]}."""
    classes, entries = {}, []
    for line in text.splitlines():
        m = _CLASS_LINE.match(line)
        if m:
            classes[m.group(1)] = {
                "bytes": int(m.group(2)),
                "ceiling": int(m.group(3)),
                "entries": int(m.group(4)),
                "sha8": m.group(5),
            }
            continue
        if not line or line.startswith("#"):
            continue
        cls, path, _sha, _size, js = line.split("\t", 4)
        entries.append(Entry(cls, path, json.loads(js)))
    return {"classes": classes, "entries": entries}


def build_all(root: str) -> dict:
    """{catalog name: entries or None (not live yet)}."""
    return {name: BUILDERS[name](root) for name in CATALOGS}


# ---------------------------------------------------------------------------
# Re-baseline (the orchestrator's step when a release line is taken into the integration branch)
# ---------------------------------------------------------------------------

CHANGES = "coverage/PROMPT-CHANGES.md"
SELF = "tools/release_gate/gen_model_text_catalog.py"
_REBASE_HEAD = re.compile(r"^### (RBL-(\d{4}))\b", re.M)


def _git_short(root: str) -> str:
    import subprocess

    r = subprocess.run(["git", "-C", root, "rev-parse", "--short=8", "HEAD"], capture_output=True, text=True)
    return r.stdout.strip() or "unknown"


def _last_entry_id(changes: str) -> str:
    ids = re.findall(r"^### (PC-\d{4})\b", changes.split("\n## Changes", 1)[-1], re.M)
    return ids[-1] if ids else "none"


def rebaseline(root: str, why: str) -> str:
    """Re-measure engine 1 on this tree and record it as the new baseline.

    Rewrites the golden, E1_BASELINE in this file (the engine-1 ceilings) and the ledger's
    baseline table, and appends a re-baseline record (old -> new per class, the commit, the entries
    it supersedes, why). check_no_prompt_patch.py accepts a changed baseline only with such a
    record. Returns the record."""
    entries = build_e1(root)
    stats = class_stats("e1", entries)
    E1_BASELINE.clear()
    E1_BASELINE.update({c: (v["bytes"], v["sha8"]) for c, v in stats.items()})
    E1_CEILINGS.clear()
    E1_CEILINGS.update({c: v["bytes"] for c, v in stats.items()})
    with open(os.path.join(root, CATALOGS["e1"]["golden"]), "w", encoding="utf-8") as f:
        f.write(render("e1", entries))  # its class lines carry the new ceilings
    src = _read(root, SELF) or ""
    m = re.search(r"^E1_BASELINE = \{\n(?:    .*\n)*\}", src, re.M)
    if m is None:
        raise CatalogError(f"{SELF}: no E1_BASELINE block")
    old = {c: (int(b), sh) for c, b, sh in re.findall(r'"(\w+)": \((\d+), "([0-9a-f]{8})"\)', m.group(0))}
    block = (
        "E1_BASELINE = {\n" + "".join(f'    "{c}": ({v["bytes"]}, "{v["sha8"]}"),\n' for c, v in stats.items()) + "}"
    )
    with open(os.path.join(root, SELF), "w", encoding="utf-8") as f:
        f.write(src[: m.start()] + block + src[m.end() :])
    changes = _read(root, CHANGES) or ""
    head = _git_short(root)
    table = "".join(f"| e1 | {c} | {v['bytes']} | {v['sha8']} |\n" for c, v in stats.items())
    changes = re.sub(
        r"(\| Catalog \| Class \| Bytes \| sha8 \|\n\|---\|---\|---\|---\|\n)(?:\| e1 .*\n)*",
        lambda mm: mm.group(1) + table,
        changes,
        count=1,
    )
    changes = re.sub(
        r"^Measured on .*?\. The engine-1 ceilings in$",
        f"Measured on rb-main {head} (the latest re-baseline below). The engine-1 ceilings in",
        changes,
        count=1,
        flags=re.M,
    )
    n = max([int(x) for _, x in _REBASE_HEAD.findall(changes)] + [0]) + 1
    lines = [f"### RBL-{n:04d}: re-measured on {head}", f"- base: {head}", f"- supersedes: {_last_entry_id(changes)}"]
    for c, v in stats.items():
        b0, s0 = old.get(c, (0, "00000000"))
        lines.append(f"- e1 {c}: {b0} {s0} -> {v['bytes']} {v['sha8']} ({v['bytes'] - b0:+d} B)")
    lines.append(f"- why: {why}")
    record = "\n".join(lines) + "\n"
    if "\n## Re-baselines\n" not in changes:
        changes = changes.replace("\n## Changes\n", "\n## Re-baselines\n\n## Changes\n", 1)
    changes = changes.replace("\n## Changes\n", "\n" + record + "\n## Changes\n", 1)
    with open(os.path.join(root, CHANGES), "w", encoding="utf-8") as f:
        f.write(changes)
    return record


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", default=REPO)
    ap.add_argument("--write", action="store_true", help="regenerate the goldens")
    ap.add_argument("--summary", action="store_true", help="print bytes per class")
    ap.add_argument(
        "--rebaseline",
        metavar="WHY",
        help="orchestrator only: re-measure engine 1 here as the new baseline, with the reason",
    )
    args = ap.parse_args(argv)
    if args.rebaseline:
        try:
            print(rebaseline(args.root, args.rebaseline), end="")
        except CatalogError as e:
            print(f"model text catalog: {e}")
            print("MODEL TEXT CATALOG RED")
            return 1
        print("REBASELINE WRITTEN: review the diff, then run check_no_prompt_patch.py")
        return 0
    try:
        built = build_all(args.root)
    except CatalogError as e:
        print(f"model text catalog: {e}")
        print("MODEL TEXT CATALOG RED")
        return 1
    ok = True
    for name, entries in built.items():
        golden = os.path.join(args.root, CATALOGS[name]["golden"])
        if entries is None:
            if os.path.exists(golden):
                print(f"{name}: {CATALOGS[name]['golden']} exists but its sources do not")
                ok = False
            continue
        text = render(name, entries)
        if args.summary:
            for cls, st in class_stats(name, entries).items():
                print(
                    f"{name} {cls:18} {st['bytes']:7d} B  {st['entries']:4d} entries  ceiling "
                    f"{ceilings(name).get(cls, 0)}"
                )
        if args.write:
            with open(golden, "w", encoding="utf-8") as f:
                f.write(text)
            print(f"wrote {CATALOGS[name]['golden']} ({len(entries)} entries)")
            continue
        cur = _read(args.root, CATALOGS[name]["golden"])
        if cur != text:
            print(
                f"{name}: {CATALOGS[name]['golden']} is stale: model-facing text changed. Regenerate with "
                "--write, then log the change in coverage/PROMPT-CHANGES.md"
            )
            ok = False
    print("MODEL TEXT CATALOG GREEN" if ok else "MODEL TEXT CATALOG RED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
