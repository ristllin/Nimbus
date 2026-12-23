# Tools and commands on the new engine

The assistant works with tools (it calls them while it answers) and the owner works with slash
commands (the device answers them itself, with no model call). The tools and their arguments are in
the [tool catalog](e2-tool-catalog.md); the full command table is in [The assistant on the new
engine](engine2.md#owner-commands).

## How a turn uses its tools

- The tools that ride every request are always there; a group behind `more` is listed first, then
  called by name.
- A turn runs up to the owner's max rounds (64 by default) and hard time limit (1,200 s by default),
  both set under Assistant > Tools > Tool use.
- After outside content (a web search, a file someone sent, a forwarded message) a change to notes
  or skills waits for the owner's approval. A routine is not made in such a turn: the owner asks for
  it in a message of his own. In a turn nobody wrote (an agent's report, a wake-up, a reminder) such
  a change is refused at once.
- A forwarded message is read as another person's words, with the name of who wrote it.
- A wake-up runs as a turn in its own chat with that chat's conversation: it reads, may switch the
  light or speak, and may set its next wake-up (at most 3 in a row). A reminder sends its text, or
  runs as a short turn when the owner set it. Both use connected services that run at the AI provider
  (mail, a calendar) only after the owner's `/loop grants on`, and never when their text was written
  after outside content.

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
- `/prefs` lists the standing rules, the owner's notes and the held notes. Notes can also be edited
  or removed on the web page's Rules list.
- `/budget profile` sets how much history each request carries; the new engine honours it.
- `/remind <when> <what>`, `/loops` and `/loop approve|deny|off|on <id>` manage reminders and
  routines.
