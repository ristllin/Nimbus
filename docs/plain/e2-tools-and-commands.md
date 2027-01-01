# Tools and commands on the new engine

The assistant works with tools (it calls them while it answers) and the owner works with slash
commands (the device answers them itself, with no model call). The tools and their arguments are in
the [tool catalog](e2-tool-catalog.md); the full command table is in [The assistant on the new
engine](engine2.md#owner-commands).

## How a turn uses its tools

- The tools that ride every request are always there; a group behind `more` is listed first, then
  called by name.
- A turn runs up to the owner's max rounds (64 by default) and hard time limit (1,200 s by default),
  both set under Abilities > Tool use.
- After outside content (a web search, a file someone sent, a forwarded message) a change to notes
  or skills waits for the owner's approval. A routine is not made in such a turn: the owner asks for
  it in a message of his own.
- A turn nobody wrote (an agent's report, a wake-up, a reminder) says in one line what is closed in it.
- A forwarded message is read as another person's words, with the name of who wrote it.
- A wake-up runs as a turn in its own chat with that chat's conversation: it reads, may switch the
  light or speak, and may set its next wake-up (at most 3 in a row). A reminder sends its text, or
  runs as a short turn when the owner set it.

## Photos and messages sent one after the other (Telegram)

- The device waits a moment for what belongs together: about 1.5 seconds after a text, a single
  photo, a file or a voice note, and about 3 seconds after the last photo of an album. What
  arrives in that time gets one reply.
- So a single photo sent more than 1.5 seconds after the last one is not part of that reply. What
  arrives while the assistant is answering is taken together in the next reply. Sent as one album
  (up to 10 photos) they get one. A text for a photo is best sent as its caption.
- A photo or file may be at most 512 KB. Telegram makes a picture sent as a photo smaller by
  itself; sent as a file it keeps its size and may be too large.

## Commands people use every day

- `/clear` asks first; `/clear yes` starts a new conversation. The earlier one stays stored, and a
  "Conversation cleared." line marks where it ended.
- `/compact` says it started at once, then writes the summary and says when it is done.
- `/prefs` lists the standing rules, the owner's notes and the held notes. A rule is in every reply also when the notes
  are full: other notes then make room, and the answer names them. Notes can also be edited
  or removed on the web page's Rules list.
- `/budget profile` (a device) sets how much history each request carries; the new engine honours it.
- What waits for the owner (a skill, a routine, a note, a tool server, a download, an action written after
  outside text) comes as one message with a number, with **Approve** and **Decline** under it in Telegram. `/ok <number>` and `/no <number>`
  answer it by words, in every chat of his; after something changed, the old number approves nothing.
- `/loops` lists reminders and routines, and `/loop approve|deny <id>` answers one that waits. On a device also
  `/remind <when> <what>` and `/loop off|on|delete <id>`; on a Virtual Nimbus the page does that, under **Routines**.
- A Virtual Nimbus has no `/model`, `/usage`, `/update` or `/play`, and its `/budget` shows only how large the
  conversation is. It alone has `/voice`.
  The whole list: [Owner commands](engine2.md#owner-commands).
