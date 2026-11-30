# What the assistant keeps on the new engine

## The conversation

Every message, reply and tool result is stored in the chat's transcript on the memory card. A
request carries the newest part whole and a summary of the older part; `search` finds anything said
before and `view` opens it in full. The summary is written by the device when the conversation
grows, or at once with `/compact`. The owner's history profile (`/budget profile`) and the recent
part and summary budget (Assistant > Tools > Tool use) set the sizes.

With no card fitted, the conversation is kept in the device's internal memory, up to 384 KB. When
that is full the oldest part a summary already covers is removed first, and the person is told.

## Notes

`note` keeps short facts and rules. A pinned note rides every request; an unpinned one is found with
`search` scope notes. The owner sees, edits and removes them on the Rules page and with `/prefs`.
A note written after outside content, by a routine, or from the LAN `/mcp` endpoint waits for the
owner's approval.

## Open questions

The owner's open follow-ups ride his own turns. `openq.edit` (behind `more`) adds, removes and
lists them; one already raised is not raised again until he mentions it.

## The earlier engine's material

Its memories stay on the device: `search` scope memories finds them by meaning, and `memory.edit`
deletes, pins, unpins, replaces or restores one by id. Its standing rules became pinned rule notes
that follow the Rules page. Its conversation was imported into the transcript once. The new engine
keeps no scratchpad.
