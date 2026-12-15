# Troubleshooting: short references

Some messages from the device end with a short reference, for example "(ref S07)". It is there for
support: the person does not need it, and it is never spoken aloud. This page lists every reference,
what the person saw, what it means, what to do, and which device log lines to look for (the device log
is on the web page under Health, or in `/data/log` on the device).

A reference is a letter for the area and two digits for the cause. A number is fixed for life and never
reused. When the cause came from an AI service or a crash, a short suffix follows a dash, for example
"(ref A03-503)" (the service's HTTP status) or "(ref R02-2419)" (the start of the crash fingerprint).
A13 and M03 are retired and never used.

Areas: **A** AI service; **M** device overloaded by its own work; **S** storage and memory card; **E** assistant start; **U** updates; **R** restarts; **L** routines and reminders; **N** rules, notes and skills; **B** spending settings; **T** Telegram; **W** web page; **V** voice; **D** delivery and downloads; **K** connected services sign-in; **C** content.

## A: AI service

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| A01 | Couldn't reach the AI service ([name]). Check the device's Wi-Fi, then send your message again. (ref A01) (after something was already done: "... Some of it was done before it stopped: ask "what changed?" before you send it again.") | Unreachable. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A02 | No answer came from the AI service ([name]) in time. Send your message again. (ref A02) | No answer in time. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A03 | There's a problem at the AI service ([name]) right now. Try again in a minute. (ref A03-[status]) | Service problem (5xx). | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A04 | Couldn't answer: the AI service ([name]) is busy right now. Try again in a minute. (ref A04-[status]) | Service busy (429, not a billing refusal). | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A05 | Couldn't answer: that was too much to send at once. Try a shorter message or a smaller file. If it keeps happening, /clear starts a new conversation (the assistant forgets this one). (ref A05) | The request was refused for its size after the device made room. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A06 | Couldn't answer: the access key for the AI service ([name]) stopped working. Paste a new one on the device's web page under Assistant > Models. (ref A06-401), or at 403: "... is refusing this access key or the AI model picked for it. Check both on the device's web page under Assistant > Models." (ref A06-403) In a member's chat (not the owner's): "Couldn't answer: [name] isn't accepting this device's requests right now. Please let the person who set up this device know." (no service words, no owner-only step). | Access key not accepted (401), or a key or a model refused (403: the device cannot tell which after a restart). | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A07 | Something went wrong with the answer. Send your message again. (ref A07) | Answer could not be read. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A08 | Couldn't get an answer from the AI service ([name]). Send your message again. If it keeps happening, check the AI model on the device's web page under Assistant > Models. The service said: "[its own words]" (ref A08-[status]) (in a member's chat: no service words, no model step) | Request refused for a cause the device does not know; the service's own words follow when it gave any. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A09 | Couldn't answer: the AI service ([name]) refused the AI model picked on this device, or this account. Pick another model on the device's web page under Assistant > Models. If that doesn't help, check the account on their website. The service said: "[its own words]" (ref A09-[status]) In a member's chat (not the owner's): "Couldn't answer: [name] isn't accepting this device's requests right now. Please let the person who set up this device know." (no service words, no owner-only step). | The model or the account refused (the account check was refused too). | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A10 | Couldn't answer: the AI model picked on this device is no longer offered by the AI service ([name]). Pick another on the device's web page under Assistant > Models. (ref A10) In a member's chat (not the owner's): "Couldn't answer: [name] isn't accepting this device's requests right now. Please let the person who set up this device know." (no service words, no owner-only step). | Model no longer offered. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `e2:` (the turn), `park:` (an AI service set aside), `provider:` |
| A11 | Couldn't answer: your account at the AI service ([name]) is out of credit. Add credit on their website. (ref A11-402), or for any other billing refusal: "... is refusing this access key, usually for the account's credit or a limit set on it. Check the account on their website. The service said: "[its own words]"" (ref A11-[status]) In a member's chat (not the owner's): "Couldn't answer: [name] isn't accepting this device's requests right now. Please let the person who set up this device know." (no service words, no owner-only step). | Account out of credit (HTTP 402 only), or refused for its credit or a limit set on it (any other billing refusal: a usage limit, a quota). | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `park:`, `memory:` (the memory service) |
| A12 | Couldn't answer: your Cumulo credit has run out. Add credits on the Cumulo website. (ref A12-[status]); or the account needs credits or a plan, this device reached the monthly limit set in your Cumulo account, the account is on hold, or the credit is too low for this request In a member's chat (not the owner's): "Couldn't answer: [name] isn't accepting this device's requests right now. Please let the person who set up this device know." (no service words, no owner-only step). | Cumulo account problem, by the router's typed reason (credit, plan, device limit, on hold, the per-call credit clamp). | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `park:`, `router:` |
| A14 | Something the assistant started for you ("[name]") stopped responding, so its result won't arrive. Ask again if you still need it. (ref A14) | A started task stopped responding. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `orchestrator:` (the helper job) |
| A15 | The assistant may not recall things right now unless you use the same words as before. N new memories are kept and saved once this works again. [fix] (ref A15) | Memory recall limited. | Check the AI service named on the Providers page (key, credit, status page). The device retries by itself where it can; repeated refs for one service point at that service. | `degraded:`, `memory:` |

## M: device overloaded by its own work

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| M01 | The device was overloaded and stopped. Send your message again. (ref M01) (after something was already done: no "send again"; a heads-up asks what changed) | Ran out of working memory mid-answer. | One-off: nothing. Repeated: look for a large attachment or a long chat; /compact or /clear helps. | `e2:` |
| M02 | That answer got too long for the device to keep, so it stopped partway. Reply "continue" for the rest. (ref M02), or for a step: "That step was too big for the device to keep, so it stopped. Ask for it in smaller parts." (ref M02) | Answer, or one step's arguments, too long to keep. | One-off: nothing. Repeated: look for a large attachment or a long chat; /compact or /clear helps. | `e2:` |
| M04 | Something went wrong while handling your last message, so the device skipped it to keep working. Try sending it again in smaller parts or as plain text. (ref M04) | Message skipped after two restarts. | One-off: nothing. Repeated: look for a large attachment or a long chat; /compact or /clear helps. | `telegram:` |

## S: storage and memory card

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| S01 | Couldn't save your last few messages, so the assistant may forget them. If this keeps happening, unplug the power and battery for ten seconds, then plug it back in. (ref S01) | Part of conversation not saved. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S02 | The assistant is still starting up and couldn't keep this message. Send it again in a few minutes. (ref S02) | Waiting list unreadable at start-up. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S03 | The assistant can't open its saved conversation right now, so it may forget new messages after a restart. If this lasts, unplug the power and battery for ten seconds, then plug it back in. (ref S03) | Saved conversation can't be opened. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S04 | After the update, the assistant couldn't load your earlier conversation, so this chat won't be kept after a restart. Send /clear to start a new one that is saved. The old one stays on the device, but the assistant won't ... | Earlier conversation not brought over after an update. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S05 | The assistant couldn't open your saved conversation. Send /clear to start a new one. Earlier conversations stay saved on the device. (ref S05) | Conversation number unreadable. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S06 | Can't take photos or files right now: the device's memory card isn't working. Describe it in words instead. (ref S06) | Memory card not working (photos refused). | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `telegram:`, `files:` |
| S07 | The device can't read its memory card right now, so older memories, history and files are out of reach, but not lost. New messages are kept and saved to the card once it works again. If this lasts, unplug the power and battery for ten seconds (turning it off from the menu isn't enough), then plug it back in. (ref S07) | Memory card stopped mid-run. | Unplug the power and battery for ten seconds (the menu's Power off is not enough), then plug it back in; if that doesn't help, take the card out and push it back in, or replace it. | `memory:` (the card) |
| S08 | The device couldn't read its memory card when it started, so older memories and files are out of reach ... Unplug the power and battery for a few seconds (turning it off from the menu isn't enough), then plug it back in. If that doesn't help, take the card out and push it back in, or replace it. (ref S08) | Memory card not read at start-up. | Unplug the power and battery for ten seconds (the menu's Power off is not enough), then plug it back in; if that doesn't help, take the card out and push it back in, or replace it. | `memory:` (the card at start-up) |
| S09 | The device's memory card is acting up. Everything is still being saved, but replace the card when you can. (ref S09) | Memory card unreliable. | Replace the card when you can; nothing is lost meanwhile. | `memory:` (the card) |
| S10 | The device isn't using a memory card, so it remembers less of your conversations. If there's a card in it, unplug the device (and its battery) for ten seconds, then take the card out and push it back in. What it keeps moves to the card once the card works. (ref S10) | No memory card (kept on device). | Unplug the power and battery for ten seconds (the menu's Power off is not enough), then plug it back in; if that doesn't help, take the card out and push it back in, or replace it. | `memory:` (the card) |
| S11 | The device restarted before it saved your last message and its reply, so the assistant won't remember them. Repeat anything important. (ref S11) | Restart lost the last exchange. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S12 | The device's settings space is full, so some changes may not be saved. On the device's web page, remove connected services or AI services you no longer use (Assistant > Connectors and Assistant > Models). (ref S12) | Settings space full. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `orchboot:` (settings space) |
| S13 | Not shown in any message yet (reserved for this cause). | Move to card failed 3 starts. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `memory:` (the move to the card) |
| S14 | Couldn't start a new conversation because the memory card didn't respond. You can keep chatting here; try /clear again later. (ref S14) | /clear could not store. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |
| S15 | Couldn't switch the AI model. Try again, or change it on the device's web page under Assistant > Models. (ref S15) | AI model choice not saved. | Reseat or replace the memory card (power off, battery out for ten seconds). Repeated: replace the card. | `e2:`, `memory:` |

## E: assistant start

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| E01 | The assistant couldn't start this conversation. Restart the device (unplug it and plug it back in), then try again. (ref E01) | Could not start this conversation. | Restart the device (unplug and plug back in). If it repeats, collect the log and the Health page. | `e2:` |
| E02 | The assistant isn't running. Restart the device (unplug it and plug it back in), then send your message again. (ref E02) | Assistant not running. | Restart the device (unplug and plug back in). If it repeats, collect the log and the Health page. | `e2:` |

## U: updates

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| U01 | Couldn't check for updates right now. Try again in a minute. (ref U01) / on the screen: Couldn't check right now. Try again. (ref U01) | Check could not start. | Wait and retry; check Wi-Fi and free memory on the Health page. A device that cannot go back over Wi-Fi needs the USB installer. | `[ota]` and `ota:` |
| U02 | The device is too busy to update right now. Try again in a few minutes. (ref U02) / on the screen: The device is busy. Try again later. (ref U02) | Device busy. | Wait and retry; check Wi-Fi and free memory on the Health page. A device that cannot go back over Wi-Fi needs the USB installer. | `[ota]` and `ota:` |
| U03 | Couldn't start the update. Try again in a few minutes. (ref U03) (only an install refusal with no cause of its own; the others name theirs) / on the way back: Couldn't start going back. Send /update back yes again in a few minutes. (ref U03) | Install could not start. | Wait and retry; check Wi-Fi and free memory on the Health page. A device that cannot go back over Wi-Fi needs the USB installer. | `[ota] /update install refused:` or `[ota] menu install refused:` with the code; on the way back `ota: way back not started:` with the code |
| U04 | Couldn't check for updates. Try again in a few minutes. (ref U04) / on the screen and the page: Check failed. It tries again later. (ref U04) / on the way back: Couldn't check for the previous version. Send /update back to try again. (ref U04) | Check failed. | Wait and retry; check Wi-Fi and free memory on the Health page. A device that cannot go back over Wi-Fi needs the USB installer. | `[ota]` and `ota:` (the check's cause, also `otaErr` in /api/state) |
| U05 | This device can't go back over Wi-Fi. Connect it to a computer with a USB cable and open docs.cumulo-nimbus.ai/flash in Chrome or Edge to go back. That install starts the device's settings over. (ref U05) | Can't go back over Wi-Fi for this device. | The device can't do it over Wi-Fi: connect it to a computer with a USB cable and open docs.cumulo-nimbus.ai/flash in Chrome or Edge (a browser install starts the device's settings over). | `[ota]` and `ota:` |
| U06 | Couldn't save that setting, so you stay on regular versions. Try again in a minute. (ref U06) | Update setting not saved. | Wait and retry; check Wi-Fi and free memory on the Health page. A device that cannot go back over Wi-Fi needs the USB installer. | `ota:` |
| U07 | The update to version [version] didn't install. The current version keeps running. (ref U07) / on the screen and the page: The update didn't install. (ref U07) | Update did not install. | Send /update or press Install Update again; the cause is in the log. | `[ota]` and `ota:` (`[ota] install failed: <cause>`) |

## R: restarts

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| R01 | In chat: "The device had a problem and restarted by itself. Nothing was in progress, so no reply was lost. (ref R01)". On the timeline: Started on version [version] after a problem it recovered from (ref R01-[first 4 of the fingerprint]); plain (ref R01) when no crash report of this restart was saved. | Restarted by itself after a problem it recovered from; nothing was being answered. | Read the crash report on the Health page; send its fingerprint (the part after the dash) with the log. | the durable log's `boot:` and `crash:` lines, `journal:`, the crash report on the Health page |
| R02 | The device had a problem and restarted while answering your message from [name], so the reply was lost. Part of what you asked may already be done, so check before you send it again. (ref R02-[fingerprint]) | Reply lost in a restart. | Read the crash report on the Health page; send its fingerprint (the part after the dash) with the log. | `journal:`, the crash report on the Health page |
| R03 | The device had a problem and restarted during your routine "[name]", so this run didn't finish. It runs again at its next scheduled time. (ref R03-[fingerprint]) | Routine or task cut by a restart. | Read the crash report on the Health page; send its fingerprint (the part after the dash) with the log. | `journal:`, the crash report on the Health page |
| R04 | The device was stuck for a few minutes and restarted. It's answering what you sent here meanwhile. Anything you typed on the web page or said aloud in that time was lost; please repeat it. (ref R04) | Stuck and restarted. | Read the crash report on the Health page; send its fingerprint (the part after the dash) with the log. | `journal:`, the crash report on the Health page |
| R05 | Not shown in any message yet (reserved for this cause). | Several restarts in one day. | Read the crash report on the Health page; send its fingerprint (the part after the dash) with the log. | `journal:`, the crash report on the Health page |

## L: routines and reminders

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| L01 | Your routine "Morning weather" didn't work several times in a row, so it's paused. Reply /loop on lp1a2b3c to try again. (ref L01) | Routine failed several times. | Open Assistant > Routines: the routine shows why it stopped. /loops lists it in chat. | `loops: ... paused after repeated failures (ref L01)` |
| L02 | The assistant's follow-up: The assistant planned to get back to you about "[what]" but couldn't, so that was cancelled. If you still need it, just ask again. (ref L02) \| Your own reminder: Your reminder "[name]" couldn't be delivered, so it was cancelled. If you still need it, set it again. (ref L02) | Reminder or follow-up cancelled. | Nothing to open: the one-shot (a reminder or the assistant's follow-up) failed twice before reaching anyone and was removed. The person sets it or asks again; the log line names it. | `loops: one-shot ... failed twice and was dropped (ref L02)` |
| L03 | Couldn't save that reminder. Try again in a minute; if it keeps happening, unplug the power and any battery for ten seconds, then plug it back in; if it still fails, send /loops or check the memory card on the Health page. (ref L03) | Reminder not saved. | Retry once. If it keeps happening, unplug the power and any battery for ten seconds, then plug it back in; if it still fails, send /loops or check the memory card on the Health page. The log line gives the schedule tool's own reason (an unreadable routines file or a refused write keeps failing until it is fixed). | `remind: not saved (ref L03)` |

## N: rules, notes and skills

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| N01 | Couldn't save that setting. Try again in a minute. (ref N01) | Skill auto setting not saved. | Retry once. If it repeats, the device storage may be full or the card may be failing (see the S refs). | `skills:` (the switch file) |
| N02 | Couldn't remove the suggested change to weather. Try again in a minute. (ref N02) | Suggested skill change not removed. | Retry once. If it repeats, the device storage may be full or the card may be failing (see the S refs). | `skills:` |
| N03 | Couldn't save your rules right now, so nothing changed. Try again in a minute. (ref N03) | Rules not saved. | Retry once. If it repeats, the device storage may be full or the card may be failing (see the S refs). | `prefs:` |
| N04 | Your rules can't be read right now. Send /prefs again in a minute. (ref N04) | Rules unreadable. | Retry once. If it repeats, the device storage may be full or the card may be failing (see the S refs). | `prefs:` |
| N05 | Couldn't change that. Try again in a minute. (ref N05) | Note change failed. | Retry once. If it repeats, the device storage may be full or failing (see the S refs). A full notebook is told apart without a reference: the person removes a note with /prefs remove note to make room. | `e2: a held note answer` |
| N06 | Couldn't delete skill weather. Try again in a minute. (ref N06) | Skill save or delete failed. | Retry once. If it repeats, the device storage may be full or the card may be failing (see the S refs). | `skills:` |
| N07 | Couldn't change skill weather. Try again in a minute. (ref N07) | Skill approve or deny failed. | Retry once. If it repeats, the device storage may be full or the card may be failing (see the S refs). | `skills:` |

## B: spending settings

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| B01 | Couldn't save the change, so nothing changed. To try again, send /budget anthropic 30. (ref B01) | Limit change not saved. | Retry once. Repeated: the device storage is full or failing; check the Health page. | `budget: a confirmed change did not store` |
| B02 | Your conversation memory setting couldn't be read, so medium is in use. Send /budget profile with your choice to set it again. (ref B02) | Conversation memory setting unreadable. | Retry once. Repeated: the device storage is full or failing; check the Health page. | `budget:` (the profile file) |
| B03 | Couldn't save that setting, so nothing changed. Try again in a minute. (ref B03) | Conversation memory setting not saved. | Retry once. Repeated: the device storage is full or failing; check the Health page. | `budget:` (the profile file) |

## T: Telegram

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| T01 | The assistant isn't receiving Telegram messages. Restart the device (unplug it and plug it back in) to fix it. (ref T01) | Telegram stopped. | Check the bot token on the Telegram page and that the bot was not stopped or replaced in Telegram. | `telegram:` |
| T02 | Telegram stopped accepting the device's connection code (bot token), so your messages can't reach it. Enter a new one on the device's web page under Assistant > Connectors > Telegram. (ref T02) | Telegram connection code not accepted. | Check the bot token on the Telegram page and that the bot was not stopped or replaced in Telegram. | `telegram:` |
| T03 | Telegram messages may be delayed: the device hasn't heard from Telegram for [name]. This usually fixes itself; if it lasts, restart the device (unplug it and plug it back in). (ref T03) | Telegram messages delayed. | Check the bot token on the Telegram page and that the bot was not stopped or replaced in Telegram. | `telegram:` |

## W: web page

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| W01 | Chat can't start on this device right now. Restart the device, then try again. (ref W01) | Chat not available. | Restart the device; repeated: send the log. | `web:` |
| W02 | Couldn't send your message. Check your connection and try again. (ref W02-[status]) | Couldn't send. | Reload the page. Repeated: check the device is on the same network and that the sign-in is current. | the browser's console (no device line), then `web:` |
| W03 | Lost contact with the device. Reload the page to see the answer. (ref W03) | Lost contact. | Reload the page. Repeated: check the device is on the same network and that the sign-in is current. | the browser's console (no device line), then `web:` |
| W04 | Didn't finish (ref W04) | Answer did not finish. | Reload the page. Repeated: check the device is on the same network and that the sign-in is current. | the browser's console (no device line), then `web:` |
| W05 | Couldn't attach [file]. Try again, or try a smaller file. (ref W05-[status]) | Couldn't attach. | Reload the page. Repeated: check the device is on the same network and that the sign-in is current. | the browser's console (no device line), then `web:` |
| W06 | Couldn't start the check. Reload the page and try again. (ref W06-[status]) | Key check couldn't start. | Reload the page. Repeated: check the device is on the same network and that the sign-in is current. | the browser's console (no device line), then `web:` |
| W07 | Couldn't load the summary. Try again. (ref W07) | Summary couldn't load. | Reload the page. Repeated: check the device is on the same network and that the sign-in is current. | `fold:` |

## V: voice

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| V01 | The voice service didn't answer. Try again. (ref V01) | No answer from voice service. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V02 | Key refused. See Assistant > Models > Voice. (ref V02-[status]) | Voice sign-in refused. | Check the voice key under Assistant > Models > Voice. | `voice:`, `stt:`, `tts:` |
| V03 | Voice is busy right now. Wait a minute and try again. (ref V03) | Voice busy. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V04 | The voice service had a problem. Try again. (ref V04-[code]) | Voice service problem. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V05 | Something went wrong with voice. Try again. (ref V05) | Voice reply unreadable. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V06 | Hold the button while you speak, then try again. (ref V06) | Nothing recorded. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V07 | Something went wrong with that answer. Try again. (ref V07) | Voice answer failed. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V08 | No answer came back. Try asking again. (ref V08) | Empty answer. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |
| V09 | Voice is unavailable for now. Try again later. (ref V09) | Voice unavailable (router). | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `router:` |
| V10 | Voice couldn't process that recording. Try again. (ref V10) | Recording unreadable. | Check the voice service and its key under Assistant > Voice. Repeated: the service may be down. | `voice:`, `stt:`, `tts:` |

## D: delivery and downloads

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| D01 | Couldn't send [name] here. It's saved under Files on the device's web page. (ref D01) | File couldn't be sent to Telegram. | Use the Files page on the device to fetch the file; for a blocked download, the site or file was refused by the safety check. | `telegram:` (the file send) |
| D02 | The assistant couldn't check "[name]" from [site] for safety, so it didn't save it. If you trust it, you can download it yourself and add it on the Files page. (ref D02) | Download couldn't be safety-checked. | Use the Files page on the device to fetch the file; for a blocked download, the site or file was refused by the safety check. | `fetch:`, `safety:` |

## K: connected services sign-in

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| K01 | This service doesn't offer signing in from the device. If it gives you an access token (found in the service's settings), paste it in the Credential / token box instead. (ref K01) | No sign-in offered. | The service has no sign-in the device can use (or answered 4xx at its sign-in address: the status is in the log). An access token pasted in the Credential / token box is the way. | `mcp oauth: <service> sign-in failed (status <n>): ...` |
| K02 | This service's sign-in doesn't meet the device's security rules. Your account is safe. If it gives you an access token, paste it in the Credential / token box instead. (ref K02) | Sign-in not secure. | The service's sign-in lacks PKCE or is not at a public https address. An access token pasted in the Credential / token box is the way. | `mcp oauth: <service> sign-in failed (status <n>): ...` |
| K03 | This service only allows short sign-ins, so the device can't stay connected. If it gives you an access token, paste it in the Credential / token box instead. (ref K03) | Won't stay signed in. | The service gave no refresh token (no lasting sign-in). An access token pasted in the Credential / token box is the way. | `mcp oauth: <service> sign-in failed (status <n>): ...` |
| K04 | Signed in, but the device has no room for another service. To make room, remove one you no longer use. (ref K04) | No room for another service. | The connectors list is at its size cap. Remove a connector not in use, then sign in again. | `mcp oauth: <service> sign-in failed (status <n>): ...` |
| K05 | Couldn't reach this service's sign-in; a later try may work. (ref K05) | Couldn't reach sign-in. | The sign-in address did not answer, or answered 5xx (the status is in the log). Retry later; check the service's status page. | `mcp oauth: <service> sign-in failed (status <n>): ...` |
| K06 | This service doesn't let the device register itself for sign-in. If it gives you an access token (found in the service's settings), paste it in the Credential / token box instead. (ref K06) | Needs manual setup. | The service refused to register the device for sign-in (4xx, the status is in the log) or returned no client id. An access token pasted in the Credential / token box is the way. | `mcp oauth: <service> sign-in failed (status <n>): ...` |

## C: content

| Reference | What the person saw | What it means | What to do | Log to look for |
|---|---|---|---|---|
| C01 | Sorry, the assistant can't help with that kind of request. If you meant something else, try asking another way. (ref C01) | Message refused by the inbound screen. | The inbound safety screen refused the message. Read it on the Safety page; adjust the screen there if it was wrong. | `moderation:` |
