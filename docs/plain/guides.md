# Guides for longer work

How-tos for work that takes more than one tool call, on the new engine. They are read with
`docs.read` when a task needs them. Where the device itself is described: the tools, what is
kept and the commands are in [The assistant on the new engine](engine2.md), the board and its
parts in [Hardware](../hardware.md), and the live state comes from `device.status` and
`system.health` (both behind `more`, group device).

## Deep research

A playbook for thorough, cited research with waves of sub-agents.

1. Plan orthogonal sub-questions that together cover the ask, not rephrasings of one
   question: 4 to 8 for a normal ask, more only for a broad brief.
2. Start one `agent_start` per sub-question, with a short `name` and a `task` that says what to
   find and what to ignore, asks for sources with their URLs and dates, prefers primary
   sources, and ends with a one-line summary. A sub-agent sees its task, up to 8 `files` and
   the chat's last messages, and nothing else; `fresh` leaves the messages out.
   A sub-agent on Cumulo, Z.ai or an own endpoint has no web access: search yourself there
   (`web_search`, and `fetch_url` behind `more`) and give it what you found, as files or in its
   task.
3. Each report arrives as its own turn and is saved as `agents/<id>-<name>.md`. A report turn
   reads, replies and may start the next wave, aimed at the gaps: unanswered questions,
   claims that need a second source, new angles. It writes no file and no note. A run may
   start at most 2 waves from report turns, 16 sub-agents in all, and lasts at most 2 hours.
4. Stop when a wave mostly repeats what earlier reports say.
5. Write the report from the saved reports (`list_files` with the prefix `agents/`, then
   `read_file` a page of the strongest ones, not every one in full): a short summary, the
   findings with inline [n] citations, the open or contested points, and a numbered list of
   sources (URL, date, what each one gave).
6. Deliver it the way the owner asked: the reply, a file (`write_file`, or a PDF as below)
   sent with `send`, in a turn of the owner's own.

Say only what a result shows: a report exists when its saved path or a `list_files` line shows
it. State partial progress as it is (waves run, reports saved, gaps left), and a failed wave as
failed.

## Delivering a PDF

1. With the built-in writer (a device and a Virtual Nimbus): `more` with `name` `pdf_write` and `args`
   `path` (`project/name.pdf`), `title` and `text` in light Markdown (`#` headings, `-` bullets,
   `| table | rows |`). Text and simple tables only, no charts and no images. Arrows, check marks,
   crosses and comparison signs print as plain ones (`->`, `[x]`, `[-]`, `<=`); any other character its
   font lacks prints as `?`, and the result counts and names them.
2. For a chart or a layout the writer cannot make: where `run_code` is offered (a Virtual Nimbus), run
   code that draws the file; on a device use a sub-agent on a provider whose sandbox renders files, and
   say in its task to render `<name>.pdf` and output the file. A report that names no saved file means no
   file landed.
3. Send the stored file with `send`, `kind` `file` and its `path`. Where Telegram is not the channel,
   give the owner the stored path: the file is in the Files list on the web page.

On a hosted Nimbus `pdf_write` is there without a memory card, and `run_code` (group `code`) makes
what it cannot: charts, pictures in a PDF, other alphabets, and Word, Excel, PowerPoint and zip
files, in Python in a sandbox. The tool is there only while it can be used.

Mistral's sandbox refuses PDF and CSV files, so a PDF never goes there. When no route can make
the PDF, tell the owner why; do not send Markdown in its place without saying so.
