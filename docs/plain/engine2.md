# The assistant on the new engine

This page describes the assistant as the new engine (engine 2) runs it: its tools, what it
keeps, the owner's commands and the way back to the earlier engine (the v5.2.x line; since v6.0.0
the new engine is the stable release). It is the reference the
assistant itself reads with `docs.read` on an engine-2 image, so every tool is named as the
model calls it.

## Tools that are always on

Every request carries these tools:

| Tool | What it does |
|---|---|
| `read_file` | Reads a file by path (`project/name`) with exact paging: size, lines, sha8 and the bytes shown; `next_offset` when more remains. On a CSV, `column` keeps the rows equal to `from`, or between `from` and `to`. |
| `write_file` | Creates or replaces a file. `if_exists` is `fail` (the default) or `replace`. |
| `append_file` | Adds text to the end of a file, creating it if missing. |
| `edit_file` | Exact find and replace. No match, or several matches without `all` or `line`, is an error that lists the match lines. |
| `list_files` | Files newest first under a prefix (a project, or `project/` and the start of a name), up to 40, with a true count of the rest. |
| `note` | Sets or removes one note (`key: value`). `kind` is `rule` or `fact`; `pin` true keeps it in every request, false keeps it for search. |
| `search` | Searches by words: this chat's history (the default), the unpinned notes (`notes`), stored files (`files`, each to its end; one that holds no readable text is named) or the earlier engine's memories (`memories`, by meaning). |
| `web_search` | Searches the web. Results are outside content. |
| `view` | Opens one stored item in full by id: `r...` (a message or a result), `m...` (the earlier engine's message), `p...` (a photo, shown again). |
| `send` | Sends to this chat, or an allowed chat by id: `text`, `file` (the file itself, a picture too) or `photo` (by path), or `voice`. Several files go out in order; a caption over 1,024 characters goes on as a text message. |
| `schedule` | Reminders, routines and wake-ups: create, update, delete and list. |
| `calc` | Exact decimal arithmetic on one expression. |
| `agent_start` | Starts a sub-agent job; its report arrives later as its own message. |
| `more` | Lists a group's tools with their arguments, or calls one. |

## Tools behind more

`more` with a `group` lists that group's tools; `more` with `name` and `args` calls one.

| Group | Tools |
|---|---|
| device | `device.status`, `device.control`, `ota.status`, `device.selftest`, `system.health`, `device.log` |
| agents | `agent_list`, `agent_stop` |
| files_admin | `delete_file`, `fetch_url`, `share_file`, `file_stat`, `pdf_write` |
| media | `image_generate`, `speak`, `media_play`, `media_pause`, `media_stop`, `media_list` |
| code | `run_code` (a hosted Nimbus only: Python in a sandbox, with stored files) |
| people | `tenant.list`, `tenant.set_role`, `tenant.set_quota` (admins only) |
| models | `models.list` |
| docs | `docs.list`, `docs.search`, `docs.read` (this documentation), `docs.online` (the newest copy from the public repository) |
| skills | `skill_list`, `skill_save`, `skill_delete` |
| connectors | the tools of the connected tool servers |

A tool server's tool runs as on the earlier engine: access, the server's approval and its
breaker decide. `device.status` holds the live state (versions, clock, battery, Wi-Fi,
storage, usage and spend against the ceilings, settings) and `system.health` the health of the
ring, display, microphone, speaker, card, memory, Wi-Fi and Telegram.

## What the assistant keeps

- **The conversation.** Every message, reply and tool result is stored on the card in the
  chat's transcript. Long results from earlier turns show as stubs in a request; `view` brings
  one back in full, and `search` finds what was said. When the conversation grows, the device
  writes a summary of the older part by itself; `/compact` asks for one now.
- **Notes.** `note` keeps short facts and rules. A pinned note rides every request; an
  unpinned one is found with `search` scope `notes`. The owner's notes live on the device's
  internal flash (`/data/notes`), a member's on the card. The owner sees them with `/prefs` and
  on the web page's Rules list, and removes one there or with `/prefs remove note <key>`. A
  note written after outside content, or by a routine, waits for the owner's approval
  (the buttons under its message, `/ok <number>` or `/prefs approve note <number>`).
- **Files.** Files are kept by project on the card (`project/name`). A sub-agent's report is
  saved as `agents/<id>-<name>.md`.
- **Skills.** A skill is a how-to in `skills/<id>.md`. `skill_save` saves or edits one; the
  owner approves it first (on a device he may let the assistant approve its own with `/skill auto on`). The
  skills index rides every request; a skill marked `inject: context` rides every request in its own
  room of 4,096 B after the pinned notes, whole, while the room holds it; one that does not fit is
  listed in the index and read when needed. The Skills page shows which of the two each skill is.
- **The earlier engine's material.** Its standing rules are copied into pinned rule notes: the
  assistant changes no copy, only `/prefs` or the Rules page changes a rule, and its copy follows. A copy
  that the assistant changed under an earlier version keeps those words while its rule stays; when the rule
  goes, the copy goes with it and the owner is told the words. Its conversation is imported into the transcript once. Its memories
  are searched with `search` scope `memories` and changed with `memory.edit`. Its open questions
  stay the owner's open questions (`openq.edit`, behind `more`). Its scratchpad is not used; it
  stays on the device for the way back.

The new engine keeps no vector memory, no scratchpad and no nightly upkeep routine.

## Routines, reminders and sub-agents

- `schedule` makes a reminder (its text is sent as written at the time), a routine (a task
  that runs on a cadence) or a wake-up (a turn that runs once in its chat, with that chat's
  conversation, and answers there). A routine the assistant creates waits for the owner's approval.
- A reminder always arrives at its time: no standing rule stops it and it uses up no run of the day.
- A routine reads, sets its follow-up and replies. It sees none of the chat. With `/loop grants on`
  (off by default) it may also search the web, make pictures, start sub-agents and use the owner's connectors at the
  AI provider. Its answer waits for the end of quiet hours (22:00 until the time you set, 09:00 by default).
  When a standing rule stops a routine for good, you are told once, with the command that removes the rule; one that
  stops it on some days only is named in the answer to its creation, and it runs on the others. A wake-up or a reminder in his own chat has the connectors his own message has there.
  An entry set for another person's chat after outside content has none.
- `agent_start` takes a `name`, a `task`, up to 8 `files` (texts, photos and PDFs, whole), and
  optionally a `provider`, a `model`, a `skill` or a `connector`. The brief carries the task and
  the files, and after a person's message up to 12 of the chat's last messages as background;
  `fresh` leaves those out. What cannot go along starts nothing, and the answer says why. Each report
  arrives as its own turn. In quiet hours it arrives at once when you asked for it and wrote in that chat within
  the last hour; otherwise it waits for their end. A run started from report turns may start at most 2 further waves,
  16 sub-agents in all, and lasts at most 2 hours.

## Setting suggestions

Once a day, in daytime, the device compares the last 14 days of the owner's messages on an Anthropic head under
each cache lifetime. When the other would save at least $1 and 10 percent a month, it sends one message, at most once in
30 days. It never changes the setting: the owner does, or asks the assistant (`cacheMin`). The switch is
`suggest`; `device.status` shows `dailyCheck`.

## Owner commands

Every command except `/help` and `/start` is owner-only and runs before any model call. A **Virtual Nimbus** has fewer
commands than a device: the last column says which.

| Command | What it does | Virtual Nimbus |
|---|---|---|
| `/help` | Lists the commands. | yes |
| `/start` | What the assistant can do here. | yes |
| `/ok <number>`, `/no <number>` | Answers anything that waits for you, by the number in its message: the same as its buttons. What you have not seen yet is shown first, in quiet hours too. | yes |
| `/loops`, `/loop approve\|deny <id>` | Lists routines and reminders; answers one that waits. They take the number too. `/routine` is the same as `/loop`. | yes |
| `/loop delete\|off\|on <id>` | Stops, pauses or resumes one. | no: on the page under **Routines**, or ask the assistant |
| `/loop grants on\|off` | Lets routines search the web, make pictures, start sub-agents and use your connectors, or not. | yes |
| `/remind <when> <what>` | A one-time reminder, 2 minutes to 7 days ahead (`30m`, `2h`, `1d`). Cancel with `/loop delete <id>`. | no: ask the assistant |
| `/compact` | Summarizes this conversation now. | yes |
| `/clear`, `/clear yes` | Starts a new conversation; the earlier one stays stored and `search` still finds it. | yes |
| `/skill list\|show <id>`, `/skill approve\|deny\|delete <id>` | Skills and the assistant's skill changes. `approve` and `deny` take the number too. | yes |
| `/skill auto on\|off` | Lets the assistant approve its own skills, or not. | no |
| `/prefs` | Lists your standing rules and your notes. `/prefs add <rule>`, `/prefs remove note <key>`, `/prefs approve\|deny note <number>`. | yes |
| `/mcp approve\|deny <number or name>` | A tool server. | yes |
| `/fetch approve\|deny <number>` | A queued download. | no |
| `/voice on\|off` | Every reply to you in Telegram also as a voice note, or only when you ask. | only there |
| `/budget` | How large this conversation is, in tokens, and what is spent against the limits. | the size only; the money is on the page under **Spending** |
| `/usage`, `/budget <provider\|all> <USD>`, `/model` | Spending, a new limit, the model in use. | no: on the page under **Spending** and **AI** |
| `/play [track\|stop\|pause]` | Music from the card's `/music` folder. | no |
| `/update`, `/update back`, `/update back yes` | Checks for a new version and installs it; `back` goes to the stable release when it is older than this firmware (there is none now: see [The way back](#the-way-back)). | no: Cumulo updates it |
| `/ota candidate\|stable` | Chooses the update channel (`/ota test` is `candidate`); `/ota` shows it. | no |

## The way back

Since v6.0.0 the new engine is the stable release, and v5.2.1 is the earlier engine's last
over-the-air release. `/update back` (after its check) answers that there is no earlier version to
go back to over Wi-Fi. The way back is a cable: turn automatic updates off, then install the
v5.2.1 image of the device's type over USB (`tools/push_firmware.py`); the web flasher installs the
latest version, not v5.2.1. Files, the standing rules and the conversation stay on the device; the
earlier engine shows the last 30 days of messages and replies. Notes saved on the new engine stay
on the device too, but the earlier engine does not read them.
