---
title: "Web UI Reference"
sidebar_label: "Web UI Reference"
description: "Every destination of the Nimbus web app: Home, Chat, Library, Assistant, and Device, the Settings list on a phone, plus global search and sign-in."
---
<!-- audience: user -->

# Web UI Reference

This page maps every destination of the web app so you can find a setting
without hunting through tabs. The device serves the app itself at
`http://nimbus.local` (or its LAN IP); open it in any browser, nothing to
install. Five destinations sit in a left sidebar on desktop, collapse to icons
in a narrow window, and dock as a bottom bar on a phone or a small tablet, upright
and on its side.

| Destination | What it's for |
|---|---|
| [Home](#home) | Status tiles, quick actions, active sessions, alerts |
| [Chat](#chat) | Message the assistant, drop files into the conversation |
| [Library](#library) | Directive, long-term memory, scratchpad, and files |
| [Assistant](#assistant) | Abilities, AI, connected apps, skills, routines, spending, safety (seven exclusive subtabs) |
| [Device](#device) | Display, sound, battery, network, updates, cloud, danger zone |

**On a phone** the bar has Home, Chat, Library and **Settings**. Settings is one list
of plain lines (AI, Abilities, Connected apps, Routines, Skills, Spending, People and
safety, and what this Nimbus is set to) that holds everything Assistant and Device hold
on a computer. Each line says what is set now and opens one screen; the back button
returns to the list. **Search** at the top finds a setting by name.

Controls that sit outside the destinations:

- **Search** - a command palette over everything (see [Global search](#global-search)).
- **Mode switch** - **Notifier** / **Orchestrator**, at the top of the sidebar.
  Switching modes restarts the device.
- **? buttons** - many fields carry a small **?** next to their label. Click it
  to expand a short explanation inline; click again to hide it.

Every action shows its progress: a pending state, then a result (success,
nothing found, or an error that names the next step). What deletes something, cuts
a connection or gives somebody more rights asks first, and names it.

On a fresh or factory-reset device started in **Orchestrator**, a **First-time
setup** wizard opens over the setup network and walks through the display, Wi-Fi,
one provider key, and a few optional steps, then finishes into Home with a "what
next" card. Notifier intentionally keeps Wi-Fi and this web UI off. See
**[First-time setup](first-time-setup.md)**.

## Signing in

The page shows nothing until the browser is signed in. Normally you scan the
device's **Sign-in QR** (on the device: **Settings > Connectivity > Sign-in QR**): it signs the
browser in with a one-time code, nothing to copy or type. Once per browser; the
credential is stored locally and sent as a request header, never in the URL.

If a QR cannot be scanned, the full-screen **Sign in to Nimbus** gate also
accepts the **Device sign-in code**, shown on the device screen. Generating a new
code (**Device > Connectivity > Generate New Code**) signs out every browser
except the one that requested it. The model behind all this is in
**[Security posture](../guides/security.md)**.

## Global search

Press **Ctrl/Cmd+K** or **/** (or click **Search** in the sidebar) to open one
search over everything: destinations and actions, files, long-term memory, active
sessions, and the device's embedded documentation. Results are grouped by source;
Up/Down move the selection, Enter opens it, Esc closes.

---

## Home

Health, activity, and anything that needs your attention. The panel refreshes
every few seconds. When the device stops answering, one line at the top of every
screen says so and from when the figures are, until it answers again.

- **Tiles** - live figures with their scale and thresholds: free RAM, PSRAM,
  battery (corrected voltage and time-left estimate), die temperature, and the
  current mode with its active-session count.
- **Device name** - sets the setup Wi-Fi network name, the network address, the
  Bluetooth name, and what the assistant calls itself. Takes effect after a
  restart.
- **Quick actions** - one-click jumps to the things people do most: open Chat,
  add a file, providers and models, check for updates (it opens the update card
  and checks at once), **Help** (this documentation), **Restart**, and
  **Power off**. Restart confirms first, then reconnects on its own in about a
  minute; Power off puts the device to sleep (the same flow as **Device > Power**).
- **Active sessions** - the live table of what the assistant is running right
  now, each row named by its session with its provider, model, category, and
  state.
- **Health** - a component roster from `/api/health`, each row colored by state
  (**ok / degraded / absent / unknown**) with a one-line detail. Four probe
  buttons exercise hardware on demand: **Mic Test**, **Speaker Tone**,
  **Loopback Test** (plays a tone and checks the mic hears it), and **Probe SD**
  (re-checks the card and upgrades the storage tier live).

For how background sessions work from start to finish, see
**[Sub-sessions](../guides/sub-sessions.md)**.

---

## Chat

Message the assistant from the browser and see its replies there. History re-syncs from the device's canonical store
and reaches back months, so the assistant can recall something you told it long
ago. Headings, lists, links and tables in a reply are drawn as such; a wide table
scrolls sideways in its own box.

**Attach files** by dropping them onto the conversation or with the **Attach**
button - images, text, Markdown, CSV, logs, JSON, and PDF. The upload shows a
progress bar and then lands as a message in the log, saved to Files under the
`chat` project, so the assistant can work with it. On a hosted Virtual Nimbus a
photo goes with your next message and the assistant looks at it; a large photo is
made smaller first. Pressing **Send** while files are still uploading is fine: the
message goes by itself when they are done. If a file could not be attached, the page
names it and leaves your words in the box.

**A message that could not be sent is not lost.** Its words are back in the box, its
photos and files stay with it, and its bubble says why and has a **Send again**
button.

---

## Library

What the device knows and the files it has made - stored on its SD card, not in a
cloud. Three groups:

- **Memory** - the **Directive** (your standing instructions to the assistant,
  up to 1,500 characters; only you can change it), **Standing rules**, and **This
  conversation**: **New Conversation** starts fresh, and the assistant can still
  look the earlier conversation up. What the assistant remembers is deleted under
  Long-term memory, below.
- **Long-term memory** - the associative store the assistant searches by meaning:
  **Recall** (search, **Deduplicate**, **Delete Temporary**), the **Scratchpad**
  (the assistant's working notes), **Recall tuning** (memories per turn, relevance
  threshold, storage limit - at the limit, the least valuable memory is dropped),
  and the **Embedding model**, which is verified with a real embedding call on
  save and locks once vectors are stored: changing it then erases the stored
  memories (they are not re-embedded), and the UI warns first. The device picks
  one of your keys for it on its own before the first memory, and a line at the
  top says which provider memory embeds through, or that memory needs a Cumulo
  Nimbus, OpenAI or Mistral key.
- **Files** - files persist across restarts and are never deleted automatically.
  The caption shows the real card size and free space plus the file quota. The
  assistant saves reports here with `artifact.save`; you can filter by project,
  view, download (the token rides a header, never a link), delete, or upload your
  own.

Internals: **[Orchestrator World](../guides/orchestrator-world.md)** and
**[Storage tiering](../guides/orchestrator-storage.md)**.

---

## Assistant

One page, seven exclusive subtabs - **Abilities**, **AI**, **Connected apps**,
**Skills**, **Routines**, **Spending**, and **Safety**. Everything the assistant can
reach and run, plus what it costs and how it is governed. Keys are set by you,
never by the model.

### Abilities

What the assistant can do, one card each. A card shows a switch, **Who does it**,
what it costs, and what is missing:

- **Web search** - looks things up on the web when a question needs it. Your
  Cumulo Nimbus, OpenAI, Anthropic, Mistral or Z.ai key does it, or a Tavily key,
  which goes behind **Tavily key** on the same card.
- **Pictures** - makes a picture when you ask for one (Cumulo Nimbus or OpenAI).
- **Voice notes and hold to talk** - turns your voice into text (Cumulo Nimbus,
  OpenAI or Mistral).
- **Spoken replies** - sends a voice note or speaks aloud when that helps.
  **Choose the voice** opens the list of voices.
- **Photos you send** and **Memory** - who looks at your photos and who searches
  the memory. The memory's own settings are in the Library.

**Automatic** picks the service from the keys you saved and names it. The cost
never moves to another key by itself: when that service is held off, the card says
"Paused" and why. A service without a key is listed and cannot be chosen. With a
Cumulo Nimbus key the price is in credits, or "Included with your Cumulo key".

Under **Advanced**, **All tools** lists the live on-device tool surface - each tool
with a status badge. External MCP clients can call the same surface over
`POST /mcp`.

**Tool use** governs that tool surface: when **Enabled**, the assistant uses its
tools mid-turn and iterates before answering; when off, it answers in a single
step. Controls: **Switch providers mid-task if one fails**, **Code sandbox**
(run code in a provider sandbox to build files, which land under Files),
**Record tool calls & thinking** (a per-turn record viewable in the chat),
**Tool rounds** (1-32), **Time limit, seconds** (30-3600), **Compact
conversations after, KB** (8-512; 0 turns automatic compaction off),
**Concurrent connections**, **Validate provider TLS certificates**, and
**Capability validation**. See the
**[Turn contract](../reference/turn-contract.md)**.

### AI

- **Providers & keys** - Cumulo Nimbus, Anthropic, OpenAI, Mistral, Z.ai. Keys
  are write-only (a saved key shows as "set" and is never displayed again); model
  choices unlock after the key verifies.
- **Custom endpoint** - point the assistant at any OpenAI-, Anthropic-, or
  Mistral-compatible server: base URL, wire convention, and model ID.
- **Routing** - the **Primary provider** (or Automatic), the **Fallback order**,
  and a separate **Session fallback order** for spawned sessions.

### Connected apps

External tools that run in your AI provider's cloud, on the assistant's own turns
and on the sessions it starts. Each app is one line with what it does; it opens to
its fields: create the credential once, paste it in, enable it - secrets are write-only. An
**Advanced - edit raw JSON** section edits the raw JSON directly. A device-dialed
**MCP** server (an entry with `"dev":1`, added in the raw JSON editor) shows
**pending approval** with **Approve / Deny** on its saved card; nothing is dialed
until you approve it. Setup details per service:
**[Connectors](../guides/connectors.md)**.

The **Telegram** group also lives here: the bot token (from @BotFather) with a
**Save** of its own, who can message this device (new senders appear for one-tap
approval; access is enforced by chat ID), each person's role (click the badge to
choose **Admin**, **User** or **Guest**, with a line on what each may do), and the
**Open access** switch. While nobody is on the list, the request says that the first
person you approve becomes the owner.

### Skills

Saved instruction sets the assistant applies when it starts a matching session,
on the SD card at `/mem/skills/<id>/SKILL.md`. You create, edit, and delete them
here; a skill the assistant drafts arrives **pending your approval** and does
nothing until you approve it (here, or `/skill approve <id>` in Telegram).
Pressing into the **Skill** field lists your skills; typing narrows the list by
id, title or description, and choosing one (click, tap, or arrow keys and Enter)
opens it in the editor, as **Load** does with a typed id. Pressing a skill's card at
the bottom of the page opens it too. The editor works on one skill, named beside
the buttons ("Editing"): **Save** and **Delete** act on it alone, whatever the field
holds. **New** asks for a name (letters, digits, - and _, up to 23) and whether to
start from the template or from the text in the editor. Opening another skill
while the editor holds unsaved changes asks first.

### Routines

- **Routines** - tasks that run on a schedule (a morning digest, a reminder,
  nightly upkeep). Create one with a name, a prompt, and a schedule (**On an
  interval**, **Daily**, or **Weekly**). The page says **Created** once the
  routine is in the list; until then your text stays in the form. Routines the
  assistant creates for itself wait for your approval, with their whole text and
  their days; a long text of any other one opens with **Show All**. Spending limits
  pause anything that misbehaves. Until the device clock syncs, wall-clock routines
  wait and the card offers **Sync now**.
- **Wake-ups** - a wake-up is a turn the assistant schedules for itself to follow
  up later. The policy is **Allow silently** by default; **Ask me first** holds
  each new wake-up for a single yes/no approval card - never a repeating prompt.

### Spending

Token usage reported by your providers, tracked since the device last restarted.
Token counts are actual billed usage; dollar figures are estimates, and **~**
marks a built-in price estimate.

- **This period by model** - every model you used this billing period, grouped by
  provider, with its tokens and estimated cost; usage from before model tracking
  shows as its own row. Usage the device cannot name a model for (more models than
  it keeps, or a model lost when the device could not save its usage) shows as the
  provider's other models, priced at the provider's highest known price. The rows
  add up to the provider's total.
- **Spend over time** - a 7/30/60-day chart in tokens or dollars, **By model** (the
  default; the top 8 models are drawn and the rest fold into Other models) or **By
  provider**. Tap a legend entry to hide or show it.
- **Prices** - pick a provider, then set dollars per million input and output
  tokens for each of its models. The last row, **Default for** the provider's
  models, replaces the ~ estimates and prices models with no price at all; your
  per-model prices (and, for Cumulo, the prices Cumulo bills) still win over it.
  **Clear** on a model goes back to the Cumulo price, the default, or the
  built-in estimate, in that order. Tavily takes dollars per thousand searches.
- **Budgets** - a monthly cap per provider by tokens, dollars, or calls (0 =
  unlimited). The dollar cap counts every model at its price, built-in estimates
  included; at the cap that provider is refused until the reset day and the
  assistant fails over when it can. The form shows the limits the chosen provider
  has now. A first dollar limit asks whether to keep the monthly ceiling for all
  providers as well.

A hosted Virtual Nimbus shows the **Monthly limit** here (the spend ceiling, raised or turned off in the same
place) and no Prices or Budgets: prices are built-in estimates there.

### Safety

What the scanner blocked or flagged, what you allowed, download trust, and guest
screening. Your own messages, the web page, and voice are always exempt.

- **Activity** - items the scanner blocked or flagged as suspected, newest first.
  Approve one to allow that sender, type, or exact content from now on, dismiss it
  to clear it, or report it to Cumulo if you subscribe. Approving is always
  scoped, never a blanket off switch.
- **Allowed items** - the senders, types, and content patterns you approved. The
  scanner lets these through; revoke any to screen it again.
- **Downloads** - how much trust the assistant gets to download a file from the
  web: **Off**, **Ask me per link**, **Scan, then keep**, or **Full trust**.
- **Moderation** - **Check messages from guests and users before answering** (a
  flagged or uncheckable message is not answered; the sender gets a short notice) and **Check replies sent to guests
  and users** (a flagged reply is held; if the check cannot run the reply still goes
  out) screen the people you approved on Telegram who are not admins. People you
  have not approved get no answer at all, and you, the web page, and voice are never
  screened, so with no one else approved these two checks do nothing and cost
  nothing. Each costs one moderation call per item checked, at Mistral: both need a
  Mistral key under AI, and cannot be switched on without one.
  **Flag suspicious
  downloaded files** covers files the assistant downloads with Downloads set to
  **Scan, then keep**, in anyone's chat, yours included: one that looks like a
  hidden instruction is marked untrusted, so it is treated as data. It marks, never
  blocks, and runs on the device at no extra cost.

---

## Device

Display, sound, power, network, updates, and cloud - all in one place, as
collapsible groups:

- **Mode & identity** - the operating mode (**Notifier** or **Orchestrator**;
  switching restarts the device), the **Timezone** (with **Use this computer's
  timezone**), the
  **Device clock** (set automatically from the internet; a badge shows **synced**
  or **waiting**, with **Sync now**), and the **Device sign-in code** (only needed
  when a QR cannot be scanned; tap to copy).
- **Display** - a 180-degree **Display flip** for upside-down mounts, **Screen
  rest** (minutes of no activity before the screen rests; 0 keeps it on), and
  **Touch calibration** for the touch screen (or the self-calibrating panel's
  swap/flip orientation toggles). Takes effect right away.
- **Ring** - **Theme** picks the color family (a session's status picks its
  color role and motion), **Preview** shows any status pattern for a chosen
  status and mode, and **Demo on Device** plays it on the physical ring for a
  few seconds without saving anything. Ring brightness and effects belong to the
  battery mode, set under **Battery**. The status language itself:
  **[LED experience](../guides/led-ux.md)**.
- **Sound** - audio checks (**Mic Meter**, **Speaker Tone**, **Loopback Test**)
  and the **Sound effects** engine (**[SFX map](../guides/sfx-map.md)**): a
  per-mode level, a sound theme, a **Volume** slider, and **Play**.
- **Battery** - the **Battery mode** (**Dark / Balanced / Full**: a behavior
  profile that sets the ring light and how much power it spends) and **Monitor
  the battery** (reads the pack for the charge readout, low-battery warnings,
  and sleep protection; takes effect after a restart). Once a pack is read it
  shows voltage, estimated time left, discharge rate, health, and power source,
  with **Calibrate Full Charge** (anchors 100% to a fully charged pack), the
  low-battery options (**Low-battery light**, **Save power when low**, sleep and
  wake voltages), and **Battery hardware** (pack capacity, chemistry, cells in
  series, sense resistors) so the readings match the pack fitted. Inside it,
  **Customize battery mode** starts every parameter at the selected battery
  mode's default; set a value to override it, or **Revert to Defaults**.
- **Software update** - installed and latest versions, the release's one-line
  **What's new**, **Check for Updates**
  (which reports whether an update was found, you are up to date, or the check
  failed), **Install Update**, **Automatic updates** (installs new firmware when
  the device is idle and charged, then restarts), and **Confirm USB updates**
  (requires a tap on the device, under Settings > Software update > Allow USB
  update, before a firmware update over the USB cable). When an
  update needs more charge than the pack has, a battery-gate message names the
  threshold and Install stays disabled. Updates are cryptographically signed and the device
  reverts on its own if a new version fails to start.
- **Connectivity** - the home-network address; the temporary setup hotspot and
  password; the **Device sign-in code** and **Generate New Code**; **Bluetooth**
  status and **Forget Paired Devices**; and **Wi-Fi**: **Saved Wi-Fi networks**
  (the device joins whichever one it can see; **Connect**, **Forget**, and arrows
  to set priority), **Scan Networks** (pick a network, type its password, and
  click **Save**), **Add a hidden network**, and **Recovery** (**Publish Setup
  Network** / **Resume Joining**). 2.4 GHz networks only.
- **Cloud access** - reach the device from anywhere through CumuloNimbus
  (Orchestrator mode only). **Pair with the cloud** shows the **Cloud link code**
  beside a QR: sign in at app.cumulo-nimbus.ai, then scan the QR or enter the
  code (**Copy code** copies it). The device appears in your account once it
  links. **Unpair** and **Turn off** reverse it.
- **Power** - **Restart…** restarts the device and brings it back on its own in
  about a minute (nothing is erased); use it to apply a setting that says it takes
  effect after a restart. **Power Off…** saves everything and puts the device to
  sleep. Both confirm first.
- **Danger zone** - **Erase Storage…** erases the SD card. **Factory Reset…**
  erases every setting (Wi-Fi, API keys, the Telegram list, Bluetooth pairings,
  themes, sound settings, the device name, and the device sign-in code) and
  restarts into first-time setup. Tick **Also erase storage** to also erase every
  memory, routine, and log, including the SD card. Both need the exact
  confirmation phrase typed. The device's internal storage is erased, not just its
  files deleted, but files on the SD card are deleted, not overwritten, and
  **Format Card** does not overwrite them either: before giving the device to
  someone else, remove the card, or erase it on a computer with a format that
  overwrites the whole card.
