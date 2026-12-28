# What the assistant keeps on the new engine

## The conversation

Every message, reply and tool result is stored in the chat's transcript on the memory card. A
request carries the newest part whole and a summary of the older part; `search` finds anything said
before and `view` opens it in full. The summary is written by the device when the conversation
grows, or at once with `/compact`. The owner's history profile (`/budget profile`) and the recent
part and summary budget (Assistant > Abilities > Tool use) set the sizes.

With no card fitted, the conversation is kept in the device's internal memory, up to 384 KB. When
that is full the oldest part a summary already covers is removed first, and the person is told.

What the device itself sends the person in a chat (a spending warning, a refusal or a paused-service
line, the update notice, a battery or download notice, a turn's status line) is kept in that chat's
conversation as the person got it, marked `[device sent <time>]`. Words from outside the device in
such a line (a site, a file name, a service's own reason) are fenced as outside content. Its
progress line ("Still working on it...") is not kept.

## Notes

`note` keeps short facts and rules. A pinned note rides every request; an unpinned one is found with
`search` scope notes. The owner sees, edits and removes them on the Rules page and with `/prefs`.
A note written after outside content, by a routine, or from the LAN `/mcp` endpoint waits for the
owner's approval.

## Open questions

The owner's open follow-ups ride every turn of his chats. `openq.edit` (behind `more`) adds, removes and
lists them; one already raised is not raised again until he mentions it.

## The earlier engine's material

Its memories stay on the device: `search` scope memories finds them by meaning, and `memory.edit`
deletes, pins, unpins, replaces or restores one by id. Its standing rules became pinned rule notes
that only `/prefs` or the Rules page changes; when a rule goes, its note goes too. Its conversation was imported into the transcript once. The new engine
keeps no scratchpad.
