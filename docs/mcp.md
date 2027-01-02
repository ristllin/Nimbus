<!-- audience: user -->
# MCP - the device as client and server

[MCP](https://modelcontextprotocol.io) (the Model Context Protocol) is a common
language for tools. Nimbus speaks it both ways:

- **As a server.** The device exposes its own tools (memory, sessions, docs, and
  more) over MCP, so another app on your network can drive it.
- **As a client.** The device can dial a remote MCP server itself, discover the
  tools it offers, and use them on your turns - so "create a Linear issue" or
  "read that file from my file server" works from Telegram or voice.

This page covers both. For the provider-attached connectors (Gmail, GitHub, and
the rest, run in the AI provider's cloud), see [Connectors](connectors.md).

## The device as a server

The device serves MCP over your LAN at `POST /mcp` (JSON-RPC 2.0), behind the
device sign-in code sent as the `X-Nimbus-Token` request header (the body is
raw JSON-RPC, so the header is the only place the token goes). `tools/list`
returns the device's tool catalog; `tools/call` runs one. This is the same
registry the Orchestrator uses on its own turns, checked against the same rule
table of who may call each tool. The LAN endpoint carries one sign-in code and no
per-caller identity, so it acts with user rights in its own namespace: the tools
that need a conversation or the owner (the speaker, device settings, routines,
people, the owner's connected tool servers, network-bound tools) answer with a
refusal there. See [Who may run each action](security.md#who-may-run-each-action).

On the new engine the tools have new names: `read_file`, `write_file`, `append_file`, `edit_file`,
`list_files`, `delete_file`, `file_stat`, `note`, `skill_list` and the rest. For one release the old names an
existing client knows stay as aliases and run the new tool with the same rules: `files.read` (`project`,
`name`, `offset`), `files.list` (`project`), `files.append`, `files.edit` (`find` and `replace` become `old` and
`new`; `all`, `count`, `line`), `files.delete`, `files.stat`, `files.share`, `files.fetch`, `files.pdf` and
`skill.list`. `memory.search` (`query`) searches the memories this connection saved, as before. The device
answers the other old names itself, for this connection's own namespace: `files.search` (`query`, `project`)
searches the text of saved files, `skill.get` (`id`) returns an approved skill's text, and `memory.episodic` and
`memory.archive` (`search` or `list`, engine 1's arguments: `text`, `since_hours` and the rest) read the history and the archived memories as before. Changes are never
made by the LAN client on its own: `memory.write` (`content`) becomes a note held for the owner's approval, and so
do `memory.update` (`id`, `content`), `memory.pin` (`id`, `action` pin, unpin or delete) and a `memory.archive`
restore, each held as a note that names the change. Held notes show on the Rules page and in `/prefs`, and take
effect only once he approves them. The LAN endpoint loses some things
on the new engine: notes are kept per person and the LAN connection is none, so a direct `note` call is refused
with the note tool's own line, and `session.*`, `results.*` and the conversation search (`search`, `view`) are
not offered to it.

## The device as a client

A device-dialed MCP server is a connector entry with a URL that the device
connects to directly, rather than handing to a provider. It speaks **Streamable
HTTP**: each request is a JSON-RPC POST, and the device reads the reply whether
the server answers with a single JSON body or a streamed one. A server that
needs a session is followed across requests automatically.

What happens once you add and approve one:

1. The device performs the MCP handshake and asks the server for its tools.
2. Each tool is added to the assistant's toolset, named `mcp.<server>.<tool>`
   (for example `mcp.linear.create_issue`), with its description and input shape.
3. On a turn, the assistant can call those tools like any other. The result
   comes back and is used in the reply.

The device reads the tool list across pages, so a server with a long catalog is
discovered in full up to the tool budget (see [Limits and safety](#limits-and-safety)).
Resources and prompts that a server publishes are not surfaced in this release.

Two parts of the MCP spec are left out: **sampling** (a server asking the device
to run its own model mid-call) and **elicitation** (a server asking you for input
mid-call). The device runs one request at a time and has no way to put a form in
front of you during a tool call, so it tells servers up front that it offers
neither, and a compliant server does not ask.

### Setting one up

Services the page knows have a card of their own under **Assistant → Connected apps**
(on a phone: **Settings → Connected apps**) with the address filled in: Notion, Linear, Jira and Confluence, Sentry, Stripe,
Airtable, Todoist, Calendly, and Fastmail need only **Sign in**, and Zapier and GitHub
take a key. Any other server is added in the raw editor:

1. In the web UI, open **Assistant → Connected apps** and expand
   **Advanced - edit raw JSON** below the cards.
2. Enter the server as one entry (several go in a list, in square brackets):

   ```json
   {"name":"linear","kind":"mcp","url":"https://mcp.linear.app/mcp","dev":1,"en":1}
   ```

   - `name`: a short name (for example `linear`). Each connector needs its own: a list
     with the same name twice is not saved.
   - `url`: the server's MCP endpoint (for example `https://mcp.linear.app/mcp`,
     or a server on your own network like `http://192.168.1.20:3111/mcp`).
   - `tok`: a token, if the server needs a fixed one (sent as
     `Authorization: Bearer`).
   - `"dev":1` makes it device-dialed (the client path, not provider-attach);
     `"en":1` turns it on. In both, `true` means the same as `1`. Any other
     value in `dev` but `0`, `false` or `null`, for example `"1"` in quotes, also keeps
     the server from every provider, unless `prov` names one.
3. Choose **Save JSON**. It adds the server, or replaces the one with the same name. Your other
   connectors stay as they are, with their tokens. To take one out, press **Remove** on its card.
4. The server's card now says **Waiting for your approval**. Open it and choose **Approve** or **Decline** (see
   [Approval](#approval---you-decide-before-it-connects)).

The assistant is told, every turn, which device MCP servers are ready, which are
waiting for your approval, and which are temporarily unreachable.

### Signing in to a hosted server (OAuth)

Some hosted servers, such as `https://mcp.notion.com/mcp`, do not take a pasted
token at all, and others, such as `https://mcp.linear.app/mcp`, also accept one:
either way, they offer a sign-in you complete in your browser. The device has no
browser of its own, so it borrows one you already have. It shows a link under
Connected apps; you open that link on a phone or laptop on the same network,
approve access there, and the browser hands the result back to the device. The
device keeps the resulting access on its own from then on. Your login and password
never touch the device.

#### On a Virtual Nimbus

On a Virtual Nimbus that Cumulo runs, **Sign in** opens the service's own page in the
same browser tab. Approve access there, and the browser comes back to Connected
apps, whose card says **Connected** and, when the service names it, the account or workspace.
There is no link or code to carry over. Pressing **Sign in** on a service's card and
allowing it there is also your approval of the service, so its card does not ask for one.
A service you add with a key, or one without a sign-in, is approved on its card as on the
device. What the assistant may then do with the tools by itself is the same either way: see
[Approval](#approval---you-decide-before-it-connects).

For a server you added by its address, the card first says where you will sign in and
for which server, for example "You sign in at login.example.com for tools.example.com".
Choose **Continue** only if you know both. A server whose sign-in page is on another host
than the address that gives out the access is refused, unless the service names itself in
its answer: otherwise a hostile server could send you to a well-known service's page and
take the access itself.

The way back leads through one page of Cumulo, `https://app.cumulo-nimbus.ai/connect/return`.
It checks that the account signed in there may open that Virtual Nimbus and stores
nothing. A sign-in has to be finished within 10 minutes and its answer counts once.
Some company accounts let their admin decide which addresses may come back: an
Atlassian admin adds `https://app.cumulo-nimbus.ai/**` to the allowed domains first.

**Remove** on the card deletes the sign-in from the Virtual Nimbus. It does not end it at
the service: to do that, also remove Nimbus in the service's own settings, where it lists
connected apps. `/clear` keeps the sign-in. It lives in the Virtual Nimbus's own storage
only, so it goes when that is deleted. If the service ends the sign-in, the card says
**sign in again**, and the assistant says so when you ask for something that needs it.

#### Connecting Linear, step by step

Linear's hosted server (`https://mcp.linear.app/mcp`) is the worked example; Notion,
Sentry, and Atlassian connect the same way. This is the way on a device.

1. Open **Assistant → Connected apps** and find the Linear card. Its address is filled in.
   (A Linear API key also works and skips the steps below: add the server in the raw
   editor as in [Setting one up](#setting-one-up), with the key in `tok`.)
2. On the card, choose **Sign in**. The device shows a link, a short code, and a
   QR code under Connected apps. The code only helps you match the link to this
   device; nothing asks you to type it.
3. On your phone or laptop, open the link (or scan the QR). It takes you to Linear's
   own sign-in page. Sign in and approve access for the device.
4. Linear sends the browser back to the device, which finishes the exchange and
   stores a lasting sign-in.
5. Choose **Approve** on the card. Linear's tools appear on your next turn.

To disconnect, remove the connector.

#### What is headless, and the one step that is not

Everything except step 3 happens on the device:

- **On the device:** finding the server's sign-in details, registering itself as a
  client, minting the sign-in link and code, completing the exchange when the
  browser returns, storing the result, and refreshing access before it expires.
- **In your browser, once:** approving access at the server's sign-in page in
  step 3. This is a deliberate consent, so it is your call, not the model's.

The stored sign-in lives only on the device, is never shown or logged, and is used
the same way a token is: sent as `Authorization: Bearer` on each call.

#### What has to be true for it to work

- The phone or laptop you approve on must be able to reach the device by the address
  shown (a home network address or `nimbus.local`). The device registers that same
  address as where the server should return the browser, so a server that cannot be
  handed a private-network return address, or that only registers clients by hand
  rather than automatically, is not supported this way. Use a fixed token instead if
  that server offers one.
- The device must be on your Wi-Fi with a reachable address before you start; the
  sign-in link points at the device itself.

### A local server stays on the device

A server on your own network (a `192.168.x.x`, `10.x`, `172.16-31.x`, `.local`,
or `localhost` address) is reachable from the device but not from a provider's
cloud. Marking it device-dialed (`"dev":1`, see [Setting one up](#setting-one-up))
keeps that server on the device's own client, where it belongs: the device
connects to it directly and never hands the URL to a provider. A device-dialed
server with no provider chosen (no `prov` in its entry) stays device-side only, so
you do not have to pick one.

A provider only ever receives a connector whose URL its cloud can actually dial.
If a local URL is pointed at a provider by mistake, the device leaves it off that
provider's request rather than letting one bad entry fail the whole turn: that one
tool is simply skipped, and the fix is to mark it device-dialed (`"dev":1`), or to
use a public `https` address.

### Approval - you decide before it connects

A device-dialed server is **never contacted until you approve it**. An
unapproved server is listed as pending and none of its tools exist yet: nothing
is dialed, nothing is registered. This is deliberate - approving a server lets
the device send it your requests, so it is your call, not the model's. Once approved,
the assistant uses the tools that only read by itself. A tool that changes something
also runs by itself when nothing from outside was read before it. When the assistant
had already read something from outside, a page, a mail or an answer of this or another
service, the call waits and you are asked first, in Telegram with the buttons **Approve** and **Decline**, or by typing `/ok 2` or `/no 2` with the number on
the card. Two ticks on the card change that: **Runs without asking** for one tool,
and **Only I write in this app** for the whole service. See
[Security](security.md) for what exactly counts.

**Revoke** on the card takes the approval back. The closed card says **On** once the server is approved, and
**Waiting for your approval** or **Not in use** before. The model
can never approve a server or change a connector; that rail is enforced in
firmware.

Approval and use are also role-aware: only you, and people you gave the role Admin,
manage connectors and can use a remote tool,
and remote tools are turned off entirely during automated (routine or
background) turns, so untrusted automated text can never reach an outside server.

### What a server says about its tools

The MCP standard lets a server mark each tool as one that only reads. Once you have
approved a server that the device calls itself, its card lists its tools under what the server says: **Only reads**,
**Changes something**, or **Does not say**. This is the server's own word. Nothing on
the device checks it, and a tool's name is never taken for an answer.

The device reads the list soon after you approve, and again after each restart: one server
every 5 seconds, while it has nothing else to do. A server that did not answer then is asked
again when you write to the assistant, one server per message, the one asked longest ago
first, and when the assistant wants to use it. So a server that does not answer does not keep
the others waiting. A Virtual Nimbus reads the lists before it answers your next message. Open
Connected apps again to see the list. If **No tools known yet** stays, that server could
not be reached: see [Troubleshooting](#troubleshooting). A server that was read and has none
says **This connector offers no tools**.

The device also keeps a checksum of the tool list it read first after your approval. If a
server later comes with another list, you get a card about it, and until you answer it every
call that changes something there asks first, also one you had set to run without asking. Your
yes takes the new list and ends those ticks. The checksum goes with the approval, so a server
you block or remove and then approve again starts with the list it has at that time.

Under **Assistant → Safety**, **Connector actions after outside content** counts how often a
connector's tool ran after the assistant had already read something from outside for the
same reply: a web page, a mail, a file from someone else, or a connector's answer, also an
earlier one of the same connector. A tool its server marks as one that only reads is not
counted, and neither is what a sub-agent used. A connector your AI provider runs itself is
always counted, a pure search too, because the device does not learn what its tools do; its
line says "not known if it changes something". The device keeps the day, the connector, the
tool and the number for up to 30 days, and nothing of what was read or sent. Counting stops
nothing and asks nothing.

A Virtual Nimbus calls such servers itself too, with the same names, limits, approval and questions. It
reaches only public addresses that start with `https://`, so a server on your home network needs a
device. It keeps the same counts, but has no Safety page that shows them.

### Limits and safety

- **One request at a time.** Like every network call on the device, an MCP call
  takes the single shared connection slot, in turn with provider calls. There is
  no on-device parallelism by design.
- **A slow or dead server cannot wedge a turn.** Discovery allows 8 seconds per
  request and a tool call 20 seconds. A server that keeps failing is put on a
  brief cooldown (a circuit breaker) and skipped until it recovers, so one bad
  server does not stall your requests. A Virtual Nimbus also gives all the requests for
  one server's tool list 10 seconds together, as your message waits for them. When a call
  fails, the message says what happened and the one next step.
- **A call without an answer may have gone through.** If a tool call was sent and no
  usable answer came back, the assistant is told exactly that, because the mail may be
  out or the booking made. Look at the service before you ask for the same thing again.
- **Bounded size.** A response larger than 160 KB is refused with a message that
  says so, never a crash.
- **Tool budget.** Every server you can store is asked for its tools, and up to 48 tools
  of each are known. A server that offers more has the rest left off.

## Servers worth connecting

A starter set of remote MCP servers, grouped by how you sign in, which is the
three paths the device supports. The endpoint is what you paste into the card's
**MCP server URL**; check it on the server's own page first, since hosted
endpoints move.

### Works now with a token or no sign-in

These take a fixed token (pasted into the connector) or no sign-in at all, so they
connect the moment you approve them.

| Server | What it does for you | Endpoint | Connect with |
|---|---|---|---|
| GitHub | Read and triage issues, pull requests, and code across your repositories. | `https://api.githubcopilot.com/mcp/` | A personal access token in the token field. |
| Hugging Face | Search models, datasets, and papers, and run small hosted apps from a turn. | `https://huggingface.co/mcp` | A Hugging Face access token in the token field. |
| Context7 | Pull current, version-specific library and framework docs into an answer. | `https://mcp.context7.com/mcp` | No token needed; an optional free key raises the rate limit. |
| DeepWiki | Ask questions about any public GitHub project's documentation. | `https://mcp.deepwiki.com/mcp` | No sign-in; public repositories only. |

### On your own network (the best fit for a desk device)

A server on your own network is reachable from the device but not from a provider's
cloud, so add it device-dialed with `"dev":1` (see [Setting one up](#setting-one-up))
and give it a fixed token. Your data stays on your network.

| Server | What it does for you | Endpoint | Connect with |
|---|---|---|---|
| Home Assistant | Control lights, scenes, and climate, and read sensors, by voice, on your own network. | `http://homeassistant.local:8123/api/mcp` | A long-lived access token from Home Assistant. |
| Your own server | Reach files, notes, or a database on a machine at home without sending anything to a provider. | `http://192.168.1.20:3111/mcp` (your address) | A fixed token you set on that server. |

### Hosted servers that sign in through the browser

These connect with the **Sign in** button (see [Signing in to a hosted server](#signing-in-to-a-hosted-server-oauth)),
on a device by approving on a phone or laptop on the same network. Sign-in works with a server that
offers automatic client registration; a server that needs a hand-registered client is
not supported this way.

| Server | What it does for you | Endpoint | Connect with |
|---|---|---|---|
| Linear | Create and update issues and projects. | `https://mcp.linear.app/mcp` | Sign in (browser), or a Linear API key in the token field. |
| Notion | Search and update your pages and databases. | `https://mcp.notion.com/mcp` | Sign in (browser). |
| Sentry | Look up errors and issues from your projects. | `https://mcp.sentry.dev/mcp` | Sign in (browser). |
| Atlassian | Read and update Jira issues and Confluence pages. | `https://mcp.atlassian.com/v1/mcp/authv2` | Sign in (browser). |
| Stripe | Look up and manage customers, payments, and invoices. | `https://mcp.stripe.com` | Sign in (browser). |
| Airtable | Read and change the records of your bases. | `https://mcp.airtable.com/mcp` | Sign in (browser). |
| Todoist | Find, add, and complete tasks. | `https://ai.todoist.net/mcp` | Sign in (browser). |
| Calendly | See event types and meetings, and book them. | `https://mcp.calendly.com` | Sign in (browser). |
| Fastmail | Read and write email, contacts, and calendar events. | `https://api.fastmail.com/mcp` | Sign in (browser). |

## Using MCP with a Cumulo key

You do not need a public address to reach the device's MCP server from outside
your home. Pair the device for [cloud access](cloud-relay.md) and reach `/mcp`
through the tunnel; the device stamps its own sign-in code onto the forwarded
request, so the code never leaves the device. See
[Cloud access](cloud-relay.md) for pairing and the security model.

## Troubleshooting

- **"Waiting for your approval"** or **"Not in use"** - approve the server under Connected apps.
- **"cooling down"** - the server failed repeatedly; the device retries after a
  short wait. Check the URL is the MCP endpoint and the server is up.
- **"rejected the credential"** - update the server's token on its card under Connected
  apps.
- **No tools appear after approval** - wait a minute: the device reads them while it has
  nothing else to do, a Virtual Nimbus with your next message. After that, confirm the URL is reachable *from the
  device* (a server on `localhost` of another machine is not), and that it is a
  Streamable HTTP MCP endpoint.
- **Sign-in does not finish** - open the link on a phone or laptop on the same
  network as the device and finish approving promptly. If it still stalls, choose
  **Sign in** on the card again.
