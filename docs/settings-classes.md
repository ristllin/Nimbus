# Which settings the assistant can change

Every setting on the device's web page has one of four classes. The class decides whether the assistant may
change it when you ask in the chat (new engine).

- **Open**: the assistant changes it at once, also from a routine you set up ("dim the ring at night"). Only
  looks and comfort: the ring, sound, the screen.
- **Your message**: the assistant changes it at once, but only when you ask in a message you write yourself. A
  routine, a reminder, a sub-agent, or text from a web page or a file cannot make it. A spending setting does not
  change from a voice message.
- **You confirm**: money. The device sends you its own message with the change, and it happens only when you reply
  `/budget confirm` within 2 minutes, typed in your own chat. A lower limit applies at once. Never by voice.
- **Web page only**: keys, who may talk to the device, safety switches, updates, erasing, routing and battery
  protection. Change them on the web page.
- **Not from the chat: no page control**: a few settings the web page has no control for. The assistant does not
  change them either.

A group chat, and anyone but you, changes no setting. When the assistant changes a setting, the device tells you in
the chat and the Usage page lists the change. A setting the assistant can change is always on the web page too. Ask
the assistant for the list of settings, or for one setting's value.

## Every setting
<!-- pack: exclude -->

The table is `lib/core/src/orch_settings_table.cpp` (`nimbus/orch/settings_table.h`): the page's handlers and the
assistant's `device.control` store each row through one writer (`src/agent/settings_apply.cpp`), and
`tools/release_gate/test_settings_table_lint.py` fails a page field with no row, or a row the page does not take. A
key in no row is refused. Keys are the web field names; where the assistant's older name differs it follows the
slash, and both work. The assistant's `device.control` takes `{"type":"config","key":K,"value":V}` (or several keys as
fields); a key alone reads it, and the key `list` lists every setting with its values (`*` your message, `$` you
confirm). A value outside its range or of the wrong kind is refused, never clamped, and nothing in the action is
stored. The four spending figures keep E2-SPD1's path (docs/spend-ceiling.md).

| Class | Settings | Why |
|---|---|---|
| Open | `profile` (battery mode), `clockSync`, `scrFlip`, `saverMin`, `lbRing`, `lbSaver` | comfort |
| Open | `p_0`/`posture`, `p_1`/`ledBrightness`, `p_7` to `p_10`, `p_11`/`attnHoldMs`, `clr_<n>` (of those), `revert_overrides` | ring and attention tuning on the page (the heat cap holds) |
| Open | `sfxVol`, `sfxLvlN`, `sfxLvlO`, `sfxTheme`, `theme` | sound and colors |
| Your message | `devName`, `devTz`, `day_starts`/`dayStart` | the device's name (after a restart), routine times, where a day starts |
| Your message | `sleepOvr`, `brightOvr` | lift a battery or heat protection until the next restart; the reply says the risk |
| Your message | `ttsOn`, `ttsVoice`, `ttsProv`, `sttProv` | speaking aloud, the voice, where voice goes (a provider with a key) |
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
