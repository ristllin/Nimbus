# Tool catalog of the new engine

Every tool the new engine's assistant calls, by the name it calls it. The tools in the first table
ride every request; the rest are reached through `more` with a `group` (to list) or a `name` and
`args` (to call). What each one keeps is in [What the assistant keeps](e2-memory.md); the owner's
commands are in [Tools and commands](e2-tools-and-commands.md).

## Always on

| Tool | Arguments |
|---|---|
| `read_file` | `path`; `offset` and `limit` page; `tail` gives the last rows; `column` keeps the CSV rows equal to `from`, or between `from` and `to`. |
| `write_file` | `path`, `content`; `if_exists` is `fail` (default) or `replace`. |
| `append_file` | `path`, `text`. |
| `edit_file` | `path`, `old`, `new`; `all` or `line` when `old` is there more than once. Files up to 1 MB. |
| `list_files` | `prefix`, `after`. Up to 40 rows, then the count of the rest and the totals. |
| `note` | `op` set or remove, `key`, `value`, `kind` rule or fact, `pin`. |
| `search` | `query`; `scope` history (default), notes, files (`project` narrows) or memories; `from`, `to`, `before`. |
| `view` | `id`: `r...` a message or result, `m...` an earlier-engine message, `p...` a photo. |
| `web_search` | `query`. Hidden while nothing can search: no key that can, Cumulo does not offer it for this key, or it is switched off or paused. |
| `send` | `kind` text, file (the file itself, a picture too), photo (compressed by Telegram, with a preview) or voice; `chat` for another allowed chat; `ask` when it asks. |
| `schedule` | `op`, `kind` reminder, routine or wakeup, `id`, `when`, `every`, `text`; `chat` for another allowed chat (the owner's word only). |
| `calc` | `expression`. |
| `agent_start` | `name`, `task`, up to 8 `files` (texts, photos, PDFs), optionally `provider`, `model`, `skill`, `connector` or `fresh`. |
| `connector_tools` | `connector`, optionally `tool`. A found connector's accounts and tools (read-only or not, parameters); works on the owner's own messages while a key's connectors are known. |
| `connector_call` | `connector`, `tool`, `account` (needed when there are several), `arguments`. Runs one read-only tool; the answer comes back in the same turn, at most about 12,000 bytes. |
| `more` | `group`, or `name` with `args`. |

## Behind more

| Group | Tools |
|---|---|
| memory | `memory.edit` (delete, pin, unpin, replace or restore one earlier-engine memory by id), `openq.edit` (the owner's open follow-ups: add, remove, list) |
| device | `device.status`, `device.control`, `ota.status`, `device.selftest`, `system.health`, `device.log` |
| agents | `agent_list`, `agent_stop` |
| files_admin | `delete_file`, `fetch_url`, `share_file`, `file_stat`, `pdf_write` |
| media | `image_generate`, `speak`, `media_play`, `media_pause`, `media_stop`, `media_list` |
| code | `run_code` (a hosted Nimbus only: Python in a sandbox, with stored files) |
| people | `tenant.list`, `tenant.set_role`, `tenant.set_quota` |
| models | `models.list` |
| docs | `docs.list`, `docs.search`, `docs.read`, `docs.online` |
| skills | `skill_list`, `skill_save`, `skill_delete` |
| connectors | the tools of the connected tool servers |

## Guides in this pack

`docs.list` names every page the device carries: [The assistant on the new engine](engine2.md),
[Tools and commands](e2-tools-and-commands.md), [What the assistant keeps](e2-memory.md), [The
assistant's world](e2-world.md), this catalog, [Guides for longer work](guides.md),
[Tables in CSV files](tables.md), and the pages both engines share: the hardware, updates, signals,
the ring and the spend ceiling.
