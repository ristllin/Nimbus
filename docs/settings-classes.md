# Which settings the assistant can change

Each web page setting has a class:

- **Open**: looks and comfort, also from a reminder or a wake-up.
- **Your message**: only when you ask in a message you write.
- **You confirm**: money; only your typed `/budget confirm` applies it.
- **Not from the chat**: keys, people, safety, updates, erasing, routing.

A group or anyone else changes nothing. Changes are told to you and listed on the Usage page.

This is a device's assistant. On a Virtual Nimbus it has no tool for a setting: you change it on the page.

## Every setting
<!-- pack: exclude -->

The classes in full. **Open**: the owner's chat changes it at once, also a reminder or a wake-up (never a routine) and
a turn that read a web page or a file. **Your message**: at once, only in a message the owner writes (no routine, reminder, sub-agent
report or turn after outside content); a spending figure never from a voice note or without the owner's chat. **You
confirm**: money; a tightening (a new or lower cap, a shorter turn limit) applies at once, anything else (a raise, a
removal, every price change) is the device's own proposal in the owner's chat, applied only by his typed `/budget
confirm` within 2 minutes, re-planned on the value in force (a change made meanwhile on the page refuses it). **Not
from the chat**: the web page only, or (no page control) the device's API only. A group chat, a member, a guest and
the LAN change nothing. Every applied change goes to E2-SPD1's change record and one device line to the owner.

The table is `lib/core/src/orch_settings_table.cpp` (`nimbus/orch/settings_table.h`): the page's handlers and the
assistant's `device.control` store each row through one writer (`src/agent/settings_apply.cpp`), and
`tools/release_gate/test_settings_table_lint.py` fails a page field with no row, or a row the page does not take. A
key in no row is refused. Keys are the web field names; where the assistant's older name differs it follows the
slash: the assistant may use either, the page posts only the first. The assistant's `device.control` takes `{"type":"config","key":K,"value":V}` (or several keys as
fields); a key alone reads it, and the key `list` lists every setting with its values (`*` your message, `$` you
confirm). A value outside its range or of the wrong kind, or a key this caller may not change, refuses the whole
action: nothing in it is stored. The money text rows take `budget` `provider:cents`, `rates` `provider:in:out:calls`
(USD cents per million tokens and per 1,000 calls), `mrate` `provider:in:out:model` and `mrate2`
`provider:in:out:cacheRead:cacheWrite5m:cacheWrite1h:model` (micro-USD per million tokens; a cache price 0 is the
provider's usual share); the proposal states every figure it stores. The four spending figures keep E2-SPD1's path (docs/spend-ceiling.md).

| Class | Settings | Why |
|---|---|---|
| Open | `profile` (battery mode), `clockSync`, `scrFlip`, `lbRing` | comfort |
| Open | `p_0`/`posture`, `p_1`/`ledBrightness`, `p_7`, `p_8`, `p_11`/`attnHoldMs`, `clr_<n>` (of those) | ring and attention tuning on the page (the heat cap holds) |
| Open | `sfxVol`, `sfxLvlN`, `sfxLvlO`, `sfxTheme`, `theme` | sound and colors |
| Your message | `devName`, `devTz`, `day_starts`/`dayStart` | the device's name (after a restart), routine times, where a day starts |
| Your message | `quiet_end`/`quietEnd` | when quiet hours end (they start at 22:00; 22:00 means none). The page sets it under Assistant > Routines, "Quiet hours end at" |
| Your message | `p_9` (status refresh, 0 = off), `p_10` (the low-battery Telegram alert), `clr_9`, `clr_10`, `revert_overrides` (lifts every pin) | protection the device keeps for you: never changed after outside content or by a routine |
| Your message | `saverMin`, `lbSaver` | 0 stops the screen resting; off keeps the battery mode on low battery (battery) |
| Your message | `sleepOvr`, `brightOvr` | lift a battery or heat protection until the next restart; the reply says the risk |
| Your message | `ttsOn`, `ttsVoice`, `ttsProv`, `sttProv` | speaking aloud, the voice, where voice goes (a provider with a key) |
| Your message | `searchOn`, `searchBy`, `imageOn`, `imageBy`, `voiceInOn` | the Abilities page: web search, making pictures and listening on or off, and who does the first two (a provider with a key; Cumulo only where it offers that to your key). The web search switch covers the assistant's own searches: a helper that runs on OpenAI keeps the search OpenAI gives it |
| Your message | `orchM_<provider>`, `subM_<provider>`, `subPrio`/`priority`, `custModel` | models and the sub-agent order (spend) |
| Your message | `midFail`, `orchTrace`, `loopRounds`, `capProbe`, `capProbeH` | turn behavior (spend) |
| Your message | `e2_recent_tokens`, `e2_summary_tokens` | how much conversation a request carries: a smaller figure is your choice only, and you are told |
| Your message | `e2_max_rounds`, `e2_hard_time_s`, `e2_cache_min`/`cacheMin`, `e2_photos_in_view`/`photosInView`, `e2_suggest`/`suggest` | turn limits (the defaults are the maxima), the cache, photos, the daily check's suggestions |
| Your message | `dailyWarn`, `monthWarn` | a warning blocks nothing; not by voice |
| You confirm | `spendCeil`, `dailyCap` | a new or lower cap applies at once; raising or removing it waits for you |
| You confirm | `budget` (a provider's dollar limit, as `provider:cents`) | through `/budget <provider>`; tokens, calls and the reset day stay on the page |
| You confirm | `rates`, `mrate2` (and the older `mrate`) | every price change, up or down |
| You confirm | `loopDeadline` | a shorter limit applies at once |
| Web page only | provider keys and their clears, `tgToken`, `clr_tgToken` | keys |
| Web page only | `tgAllow`, Telegram add, remove, approve, deny, public, rename | who may talk to the device |
| Web page only | `sysPrompt` | the directive |
| Web page only | `orchHost`, `provPrio`, `custBase`, `custConv`, `cumuloBase` | routing (the head moves through `orch_model`) |
| Web page only | `orchLoop`, `codeSbx`, `tlsSlots`, `tlsVerify`, `fetchPol` | security |
| Web page only | `modInbound`, `modOutbound`, `modInjection` | moderation |
| Web page only | `autoUpd`, `usbCfm`, the update channel, installing | updates |
| Web page only | `convReset`, `clearConv`, `clearMem`, factory reset, erase storage, format card, the embedding provider | erasing |
| Web page only | `sleepMv`, `wakeMv`, `battRtop`, `battRbot`, `battCapMah`, `battChem`, `battCells`, `battCurve`, `battMon` | battery protection |
| Web page only | `tchCal`, `scrModel` (the fitted display panel) | the hardware setup |
| Web page only | `mode` (Notifier or Orchestrator) | Notifier turns the assistant off |
| Web page only | `compactKB`, `loopRescap`, `loopTotcap`, the memory settings (`max_vectors`, `retrieval_count`, `relevance_threshold`, `mmr_lambda`, `decay_factor`, `recency_half_life_hours`, `max_context_bytes`) | no effect on the new engine (engine 1's `memory.config` has no counterpart: the new engine does not read them) |
| Not from the chat: no page control | routine caps `loopMaxCnt`, `loopMinIvl`, `loopFires`, `loopTokens`, `loopDevTok`, `loopDevFir` | only the device's API takes them: `POST /api/orch` with the field name |
| Not from the chat: no page control | the fallback rule set | only the device's API takes it: `POST /api/fallbacks` with `rules=<v1 JSON>` |
| Not from the chat: no page control | `p_2` to `p_6` (ring rate, the attention light's position, hue, motion and period) | the device menu's Tune rows only |
| Web page only | automatic skills, safety approvals, connectors, the device token, the cloud link, Wi-Fi and Bluetooth, power off | approvals, credentials, network |

Roles and storage quotas stay the `tenant.set_role` and `tenant.set_quota` tools (admin, you writing now).
