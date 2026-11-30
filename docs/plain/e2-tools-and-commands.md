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
- After outside content (a web search, a file someone sent, an agent's report) a change to notes,
  skills or routines waits for the owner's approval.
- A wake-up runs as a turn in its own chat with that chat's conversation: it reads, may switch the
  light or speak, and may set its next wake-up (at most 3 in a row). A reminder sends its text, or
  runs as a short turn when the owner set it.

## Commands people use every day

- `/clear` asks first; `/clear yes` starts a new conversation. The earlier one stays stored, and a
  "Conversation cleared." line marks where it ended.
- `/compact` says it started at once, then writes the summary and says when it is done.
- `/prefs` lists the standing rules, the owner's notes and the held notes. Notes can also be edited
  or removed on the web page's Rules list.
- `/budget profile` sets how much history each request carries; the new engine honours it.
- `/remind <when> <what>`, `/loops` and `/loop approve|deny|off|on <id>` manage reminders and
  routines.
