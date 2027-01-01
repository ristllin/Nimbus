<!-- audience: user -->
# Connectors - external tools, per provider

Connectors let the Orchestrator (and the sub-agents it spawns) reach the
outside world. With a connector enabled you can ask, over Telegram or voice,
things like:

- "Any new issues on my repo?" - GitHub returns the live list.
- "How many unread emails do I have?" - Gmail answers.
- "Publish that summary to my Notion workspace." - a page appears.

**How it works:** Nimbus does not call Gmail, Notion or GitHub itself. It
attaches a small connector descriptor to the model request, and the provider
runs the tool in its own cloud. What you can do is whatever your provider
hosts; the credential either lives with the provider (Mistral Studio) or is
pasted once into the device web UI.

> **Scope note.** This page is the *provider-attach* model - the AI lab executes
> the tool in its own cloud. Nimbus can *also* dial a remote MCP server itself
> (the device as an MCP client): see [MCP](mcp.md) for that path, its approval
> model, and limits. Google **Sheets/Slides** have no hosted MCP anywhere, so
> they are not reachable either way today (they need direct REST - a future
> pass). Gmail, Calendar, and Drive *are* reachable.

## Setting up a connector

Every connector is a card under **Assistant → Connectors** in the web UI.
Paste the credential once; the device stores it write-only and never shows it
again. A credential with a space or a hidden character inside it (a line break,
say), or one that is only spaces, is refused with a message saying so, because it
would break every request that carries it. Google connectors (Gmail, Calendar, Drive) on OpenAI are the one
exception: their card has no credential field, because they need an OAuth block
rather than a single token (see [Gmail](#gmail)). For every other connector:

1. Create the credential once in a browser: for example a GitHub personal access
   token or a Linear API key, or connect the service in Mistral Studio.
2. Open the device web UI → **Assistant → Connectors**.
3. Pick the provider on the connector's card, paste the credential (or, for
   Mistral, just enable it), toggle **enabled**, **Save**.
4. The card's badge shows what applies right now: **live on your turns**,
   **via sessions** (reachable through a sub-agent on that provider), or a
   **key missing** badge naming the provider (for example **mistral key missing**). A Mistral
   Studio connector can also show **checking your Mistral workspace**,
   **Mistral workspace not checked**, or **connect it in Mistral** (see below).
   An unsaved card reads **not set** and a disabled one **off**.

The model can never set a connector or read a secret - that rail is enforced
in firmware ([Security](#security)).

## What each provider runs, and where

| | On the Orchestrator's **own turns** | On **sub-agents** it spawns |
|---|---|---|
| **OpenAI** | ✅ remote MCP (`server_url` + token) and first-party connectors (Gmail, Calendar, Drive…) | ✅ same |
| **Anthropic** | - (the head turn is a single forced tool; MCP cannot run mid-turn) | ✅ remote MCP by URL (`mcp_servers`), for a server that needs no token. One with a pasted token or a Sign in cannot go: the provider takes no token with the request, so the new engine starts nothing and says so, and the earlier engine leaves the server off |
| **Mistral** | ✅ Studio built-ins + Studio-named connectors - **single-shot turns**; ✗ when the Orchestrator's model is in the mistral-large-4 family (it refuses Mistral's built-in connectors, so those runs move to a sub-agent) | ✅ sub-agents run over the Conversations API; built-ins *and* Studio connectors attach to the spawn dispatch (server-side) |

**When nobody writes** (the new engine): a routine has the connectors that run at
the provider only after `/loop grants on`. A wake-up or a reminder in your own
chat has the ones your own message there has, whatever that switch says. Two
turns never have them: a sub-agent's report, and an entry that was set for
another person's chat after outside content (a forwarded message, a web page).

Two consequences:

- **The current provider matters.** A Mistral connector is only live when
  Mistral is the Orchestrator's host. An Anthropic connector only runs on
  sub-agents. Assistant → Connectors badges each card with what applies
  *right now*, and the model is told the same thing every turn.
- **Mistral requires the least setup.** Its connectors are authenticated in
  **Mistral Studio** and referenced by name - Nimbus stores *no secret* for
  them.
- **The head model can refuse them.** The mistral-large-4 family (currently
  mistral-large-4-0) answers any request that carries Mistral's built-in
  connectors with an error, so with such a model as the Orchestrator's head no
  Mistral connector runs on its own turns: the card shows **via sessions**, and
  a task that needs one runs on a sub-agent, which Nimbus moves to a model that
  accepts the connectors and says so in its reply.

## How Nimbus knows a connector is available

Nimbus does not blindly trust that a pasted key works. **Capability validation**
(Assistant → Abilities → Tool use) controls how it confirms provider access
before it tells the assistant a connector is available:

- **Off** - trust the key as-is, and make no "verified" claim.
- **Passive** (default) - mark a provider verified once a real call, or a manual
  **Verify**, succeeds; the result is cached.
- **Active** - passive, plus a periodic re-verify on a slow schedule so a revoked
  key or changed access is caught. The re-check reads the provider's list of
  models, which is free, and at OpenAI, Anthropic and Mistral also sends one word
  to each model you chose, which costs a few tokens. One provider per wake, spread
  so each keyed provider refreshes about every *re-check* interval (default 24
  hours, range 1–168).

Active mode runs only in Orchestrator mode (the re-check needs the TLS heap)
and shares the single verify worker with the web **Verify** button.

**Per-connector credential state.** Enabling a connector is a checkbox, not
proof it works. The catalog the assistant reads marks the two states that need
you: a connector whose OAuth sign-in failed on its last refresh ("sign-in
FAILED - tell the owner") and a remote MCP or first-party connector with no
credential at all ("NO credential - not usable until the owner adds one"),
which is skipped rather than sent a request that cannot succeed. A bare name
means no known problem; a successful OAuth refresh since the last restart is
positive proof the credential works.

**Mistral Studio connectors: the workspace listing decides.** A Studio connector
(Google Calendar, Notion, Slack, ...) has no credential on the device, so its
state comes from Mistral. The device asks Mistral which connectors the key's
workspace offers (`GET /v1/connectors`) on each Mistral **Verify**, and on its own
when you **Save** a connector card and after a restart, whenever a Studio
connector is not listed yet. That check needs no click from you:

- **Listed and active:** usable. The assistant is told it can use it, and the
  Connectors tab shows where it runs.
- **Not listed, or listed as inactive:** not usable, and it is no longer sent to
  Mistral at all (Mistral ignores a connector its workspace does not offer, so a
  sub-agent would answer without it). The Connectors tab shows **connect it in
  Mistral** with a line that says the workspace does not offer it yet, and a
  **Check Now** button for after you connect it in Mistral Studio.
- **Being checked** (right after a save or a restart, including a re-check of a
  connector Mistral did not list before): the card shows **checking your Mistral
  workspace** and updates by itself when the check lands. Only the status
  updates, so a token you are typing or a provider you are picking on another
  card stays as it is. The check also steps aside for the assistant: if you send
  a message while it runs, it stops and tries again two minutes later.
- **Not checked** (no Mistral key yet, or the check could not run): the card
  shows **Mistral workspace not checked**, says why the last check did not
  finish (the device was low on memory, the assistant was busy, the connection
  was busy, or Mistral did not answer) and when the next automatic check runs,
  with a **Check Now** button that runs the check alone, without a full Verify.
  The connector still rides Mistral sub-agents, and the assistant is told it is
  **unconfirmed**: it may try it through a Mistral sub-agent, and if the result
  says the connector was not called, it tells you it is not connected yet.

The last good answer is kept on the device (a small file in internal storage,
tied to the Mistral key it was learned with, never the key itself), so a restart
or a check that cannot finish never drops a confirmed connector back to "not
checked". While a Studio connector is unconfirmed, the device checks again every
30 minutes on its own. With more than two Mistral connectors and built-ins on at
once, the Connectors tab warns that Mistral answers slowly: each one rides the same
Mistral call, which the device stops waiting for after about a minute. When you
pick Mistral on a card, the connector-id field fills in Mistral's own name for it
(Google Calendar is `google_calendar`, GitHub `github_app`).

Mistral's own "signed in" flag (`is_authenticated`) is a hint, not the rule: it
can read false for connectors that work. So a listed connector is used for your own
data in it, and only a reply asking to sign in is taken to mean the account still
needs connecting in Mistral. The assistant and its Mistral sub-agents are told to
use web search, never a connector, for facts from the public web (weather, travel,
news, prices), and a Mistral sub-agent spawned for a web search carries only the
connector its task names. A Virtual Nimbus runs the same check at
startup, after a Mistral key is saved, and when its first Studio connector is
added (the hosted page has no Verify button).

**When a connector did not run, the result says so.** A sub-agent can answer a
calendar request from its own guess without ever calling the calendar connector.
For a Mistral sub-agent the device reads Mistral's own record of the run (one
entry per tool that ran). If the task asked for an attached connector (by its
name, its id, or a phrase such as "my calendar" or "calendar events") and that
connector never ran, the result opens with:

*"The Google Calendar connector was NOT called. The text below is the model's own
guess, not your calendar."*

That note rides into the saved document, the assistant's summary, the activity
record and the raw results, and the assistant saves nothing to long-term memory
in the turn that reads it, so the guess is not stored as a fact on its own. A
result where the connector ran is delivered unchanged. The check matches words,
so a task that never names the connector (say, "is Friday free?") is not marked;
the sub-agent is also told never to invent records when a tool does not run.
Linear, Notion and Slack are also everyday words, so for them only a phrase
counts ("my Linear issues", "a Notion page", "the #eng Slack channel", "in
Linear"): research on "linear regression" or "the notion of" is never marked. A
custom Studio connector is matched by the name it has on the device, even
though it is sent to Mistral by its id.

> **What validation does not do.** It confirms the *provider key* works, not each
> connector's individual tools. Per-connector *functional* probing - actually
> calling a connector, which would spend tokens - is not implemented. A connector
> can be attached and still fail on a specific call (a private repo, a missing
> scope); the assistant is guided to verify writes by reading them back.

Whatever the mode, the model is told the truth every turn: its
`[PROVIDERS & CONNECTORS]` block marks each provider **available, verified** /
**key present, not yet verified** / **key present but rejected on last check** /
**no key** - and with validation off, **key present (validation off - trusting
key presence)**. A provider that is paused right now is marked **paused**, with the
reason and when it returns (its own monthly limit or the overall spending limit
lifts, you resume it, credit is added, its key is replaced, its monthly budget
resets, or a refused request is checked again); its tools are not listed, its
connectors are named as waiting for it, and no sub-agent or PDF runs on it until
then. A sub-agent that names it moves to an open provider or is refused with the
same reason.

**The Telegram bot token is watched live, not just at save time.** The token is
verified once (a `getMe` call) when you save it, and that verdict is cached. If
the token is later revoked - a key rotation, say - the device keeps long-polling
and Telegram answers every request with an authorization failure. Rather than
keep reporting the bot as verified and live, Nimbus watches the poll: a short run
of consecutive auth failures flips the token to rejected on the Home tab health
panel ("Telegram token rejected - set a new bot token") and in the status the web
app reads, and the next successful poll clears it. A one-off blip does not trip
it, and a conflict with another device using the same token (a different
condition) is not treated as a rejected token.

---

## GitHub {#github}

- **Providers:** OpenAI / Anthropic (remote MCP by URL), Mistral (Studio).
- **Credential:** a **Personal Access Token** (`ghp_…`) - GitHub → Settings →
  Developer settings → Personal access tokens. A PAT avoids the OAuth flow
  entirely: paste it once and the connector works.
- **MCP URL (OpenAI/Anthropic):** `https://api.githubcopilot.com/mcp/`
- **Mistral:** connect GitHub in Studio, then enable it by name here (no token
  on device).
- **Unlocks:** issues, PRs and reviews, code and commit search, **creating
  repositories**, and pushing file contents through the GitHub API (releases are
  read-only; there are no Actions or Gists tools). Verified against the
  OpenAI/Anthropic MCP endpoint; the Mistral Studio connector's toolset may
  differ. For repo creation and file pushes the token needs the `repo` scope
  (or a fine-grained token with Administration and Contents read/write).
- **Try it:** once the card is saved, ask the assistant to *"create a private
  repo named test-repo and add a README"* - it should come back with the new
  repo's URL.

## Gmail {#gmail}

- **Providers:** OpenAI (first-party connector `connector_gmail`), Mistral (Studio).
- **Credential:** an **OAuth refresh token** created off-device (Google's
  device flow excludes Gmail scopes, so do the one-time auth-code consent in a
  browser to get a refresh token, then enter it as an OAuth block, below). For
  Mistral, connect Google in Studio instead.
- **Unlocks:** read, search, draft, and label email.

**Entering the OAuth block (OpenAI).** Open **Advanced - edit raw JSON** below the
cards and add one entry per Google connector, for example:

```json
{"name":"gmail","prov":"openai","kind":"connector","cid":"connector_gmail","oauth":{"rurl":"https://oauth2.googleapis.com/token","cid":"<client id>","sec":"<client secret>","rtok":"<refresh token>"},"en":1}
```

For Calendar use `"name":"gcal"` and `"cid":"connector_googlecalendar"`; for Drive
use `"name":"gdrive"` and `"cid":"connector_googledrive"`. **Save JSON** replaces
the whole connector list and keeps no stored tokens, so include every connector
you want to keep, with its credential.

## Google Calendar {#google-calendar}

- **Providers:** OpenAI (first-party `connector_googlecalendar`), Mistral (Studio).
- **Credential:** OAuth refresh token (as Gmail), or Studio-side for Mistral.
- **Unlocks:** read and manage events; calendar digests.

## Google Drive {#google-drive}

- **Providers:** OpenAI (first-party `connector_googledrive`), Mistral (Studio).
- **Credential:** OAuth refresh token (as Gmail), or Studio-side for Mistral.
- **Unlocks:** read and write Drive files - report and research-corpus storage.
- **Note:** Google **Sheets/Slides** are *not* covered by the hosted connector;
  they need direct REST (out of scope today).

## Notion {#notion}

- **Providers:** Mistral (Studio) requires the least setup; OpenAI/Anthropic
  via a remote MCP URL work too.
- **Credential:** for OpenAI/Anthropic, nothing to paste for Notion's hosted MCP
  server: enter `https://mcp.notion.com/mcp` as the card's MCP server URL, select
  **Save**, then use the card's **Sign in** button and approve on a phone or
  laptop on the same network (see
  [Signing in to a hosted server](mcp.md#signing-in-to-a-hosted-server-oauth)). A
  Notion **Internal Integration** token (Notion → Settings → Connections →
  Develop integrations) goes in the token field only for a Notion MCP server that
  accepts a fixed token; share each target page with the integration once. For
  Mistral, connect Notion in Studio instead.
- **Unlocks:** create and query pages and databases - report publishing,
  research corpora.

## Slack {#slack}

- **Providers:** Mistral (Studio); elsewhere needs a small REST adapter (future).
- **Credential:** none on the device: connect Slack in Mistral Studio, then enable
  it by name here.
- **Unlocks:** read channel/DM history, search, post messages, reactions.

## Linear {#linear}

- **Providers:** OpenAI / Anthropic (remote MCP `https://mcp.linear.app/mcp`), Mistral (Studio).
- **Credential:** either a **Linear API key** (Linear → Settings → API) pasted
  into the card's token field, or none: save the card with the URL, then use its
  **Sign in** button and approve on a phone or laptop on the same network (see
  [Signing in to a hosted server](mcp.md#signing-in-to-a-hosted-server-oauth)).
- **Unlocks:** find, create, and update issues, projects, and comments.

## Mistral built-ins {#mistral-builtins}

Hosted tools that run inside Mistral with **no device secret** - just toggle
them on here (provider = Mistral). They attach as `{type:"<name>"}` to the
Orchestrator's own single-shot Mistral turns.

- **web_search** - hosted web search with citations.
- **image_generation** - hosted image generation.
- **document_library** - RAG over the Libraries you make in Mistral Studio.

Hosted Python (**code_interpreter**) is not a card here: the **Code sandbox**
switch under Assistant > Abilities > Tool use is its one control, for OpenAI and
Mistral together. A Code Interpreter card saved by an older version is moved into
that switch once, on the first start after the update (an enabled card turns the
switch on). See [Make a PDF and get it on Telegram](#pdf).

## Make a PDF and get it on Telegram {#pdf}

The assistant can hand you a PDF (or another generated file) as a Telegram
document. It picks the first route your device has:

1. **OpenAI's sandbox** - with your own OpenAI API key and **Code sandbox** on
   (Assistant > Abilities > Tool use). An OpenAI sub-agent writes the file in Python;
   it can hold charts and images.
2. **Anthropic's sandbox** - with your own Anthropic API key. An Anthropic
   sub-agent saves the file in its sandbox and the device collects it.
3. **The device's own PDF writer** - with no OpenAI or Anthropic key. The device
   writes the PDF itself: headings, text and simple tables, no charts or images.

Every route needs an SD card: the file is kept under **Files** (Memory) and sent
from there. A paused provider is skipped: the next route is used, and with none
left the assistant says a PDF is not possible until the pause lifts. The Code
sandbox switch shows which route is ready right now (for example "Ready. PDFs go
through OpenAI.", "Your PDF provider is paused, so PDFs are made on the device for
now: text and tables only." or "Insert an SD card to keep files.").
A Cumulo Nimbus key on its own cannot bring a sub-agent's file back, and
Mistral's sandbox cannot make PDF or CSV files (images and text only).

To try it, ask on Telegram: "Make a one-page PDF about X and send it here." The
assistant's reply names the saved file; if Telegram cannot take the document, the
file stays under Files.

### On a Virtual Nimbus {#virtual-nimbus-files}

No key of your own is needed. The assistant writes a PDF of text and tables itself, at no
cost: Latin letters only, at most 40 pages. A name that is taken gets a number, and the older
file stays. For charts, pictures in a document, other alphabets, Word, Excel, PowerPoint and
zip files it runs Python in a sandbox that Cumulo starts for that one run: about 5 credits a
run with your Cumulo key. You are told the price once, before the first run, and
**Assistant > Abilities > Code in a sandbox** turns it off. The sandbox has no internet and
sees only the files the assistant hands it: up to 10 files and 2.9 MB together, for at most
60 seconds. Cumulo runs it at OpenAI: the code and those files go there for the run and are
deleted after it. What it makes is stored under **Files** (pictures in `images`, everything
else in `documents`) and can be sent to you on Telegram.

## Mistral Studio connectors {#mistral-studio}

Third-party connectors (GitHub, Gmail, Notion, and custom MCP servers) are
**authenticated in Mistral Studio**
([console.mistral.ai/build/connectors](https://console.mistral.ai/build/connectors)),
not on the device - no secret is stored here. Two kinds:

- **Built-in connectors** (GitHub, Gmail/Calendar/Outlook): pre-registered -
  you authorize the account in Studio, then reference the connector by its
  **name** here.
- **Custom MCP** (e.g. Notion, DeepWiki): register the MCP server once via
  `client.beta.connectors.create(...)` in the Mistral SDK → you get a
  **connector name/UUID** → reference it here.

Either way, on the device: add the connector with **provider = Mistral**, and
put the Studio connector **name or UUID** in the connector-id field. It
attaches as `{type:"connector", connector_id:"<name-or-uuid>"}` on single-shot
Mistral turns.

> The agentic **tool-loop** turns cannot carry Mistral built-ins or Studio
> connectors: the loop forces tool-choice (the model must call a tool every
> round), which Mistral rejects alongside built-in connectors - a documented
> provider limitation. Those attach on the single-shot Conversations turn and on
> sub-agent dispatch instead. So on loop turns the Orchestrator has only its
> registry tools (`web.search` runs on Tavily when configured, else on Mistral's
> own search as a separate request) and should delegate connector work to a
> Mistral sub-agent.

---

## Found from your keys (the new engine) {#found-from-keys}
<!-- pack: exclude -->

On the new engine the device finds what your **Mistral key** reaches by itself:
nothing is typed in. A search runs when the key is saved or checked, once a
minute and a half after a restart, and from **Refresh** under Assistant >
Connectors. It lists every connector the key can see and the accounts connected
to each (your personal Gmail, a work calendar), one small request at a time, and
keeps the result on the device's own flash, tied to that key: change or remove
the key and the list, and everything below, is gone with it. The same search
first asks Mistral for the key's organization and workspace names, shown beside
the key on the Models page.

OpenAI, Anthropic and Z.ai keys tell nothing about connectors; their connectors
stay the cards you set up by hand.

**What the assistant knows.** In your chats (never a member's or a guest's, nor
in a routine's own run) the assistant reads one line
naming every connector the device knows: the ones found from the key with the
labels you gave their accounts in Mistral, and the working hand-set-up cards with
their provider. On your own messages it can then use two tools: one lists a found
connector's accounts and tools, the other runs one tool for one account and
reads the answer in the same turn. A connector with several accounts needs the
account named; the assistant is told the names when it leaves it out.

**Read-only only.** The device runs a tool only when Mistral marks it read-only,
and only by its exact name: it keeps the names of the read-only tools alone.
Tools that change something (send a mail, create or delete an event, label a
message) are counted on the page and refused: the device does not run tools
that change data yet.

**Answers on another provider's model.** An answer from a Mistral connector goes
into the conversation, and so to the assistant's model. When that model runs on
Mistral, nothing else is needed. When it runs on another provider (Anthropic,
OpenAI, Z.ai, or through the Cumulo router), the call is refused until you turn
on **Let answers from Mistral connectors go to the assistant's model when it
runs on another provider** under Assistant > Connectors. It is off by default,
kept with the found list (so it goes with the key), and cleared by a factory
reset. A turn that already holds such an answer never moves to another
provider's model on a failure while the switch is off, and an answer stored on
an earlier turn is not shown again (by view or search) to another provider's
model while the switch is off.
The switch holds from the moment you use it. The device stores it a little later when it is busy with checks or an
answer, and the page shows it as you left it meanwhile. An answer that was still on its way when you turned the switch off
is not shown to another provider's model. If the request itself fails, the page says so and shows the switch as the device
has it.

What the assistant writes about these answers stays in the conversation, and
any model it runs on later reads it, whatever the switch says.

**Connectors that Anthropic or OpenAI runs itself.** Each call, its arguments
and its result are written to the SD card as part of the conversation. Any
model the assistant later runs on reads the call and its arguments, as it reads
what the assistant wrote. Only the provider that ran the call is ever sent the
result again.

**Checking an account.** Each account shows "not checked" until you press
**Check** beside it, and "checking" while the device has that check queued or
running. The device then calls one of that connector's read-only
tools that needs no input and reads only whether it answered: "answers", or
"tool error" with Mistral's own words (only the Check keeps those words; a
tool error from the assistant's own call keeps only the state). Under the
account the page then says, on two lines, what happened (Mistral's own words;
a refused sign-in; Mistral not finding the connector, its tool or the account;
a busy or failing Mistral; an answer with no result in it; or no answer within
30 s) and what you can do (reconnect the account in Mistral Studio:
Connectors, the connector, Credentials; reconnect the connector there when
Mistral refuses to list its tools; or try again later). The result stays with
the account across a restart and a new search, until the next Check or the
assistant's own call to that account; a changed key starts over. A connector
with no such tool has no Check button. Nothing is checked at a restart or by
itself.

A card in the Connectors list below for a connector the key already reaches
says so: "Already reached" only when every account answered its last check,
otherwise how many failed or are not checked yet.

**The Models page.** Before the first Verify, a Mistral key the connector
search got an answer with reads "key accepted, models not checked"; a Verify
result replaces it. A changed or removed key clears it, and so does Mistral
refusing the key on the connector list, the credentials or whoami.

**Where answers go.** An answer is part of the conversation: stored with it on
the card (or the device's own storage when there is no card), found by search,
and shown in the turn log to you. /clear starts a new conversation and keeps
the earlier one stored, answers included: `view` and search still reach them,
under the same switch as a new call. Erase Storage deletes them, and so does a
factory reset that erases storage. On the card nothing else removes them;
without a card, the device's own storage holds about 384 KB of conversations,
and when it fills, the closed conversations leave first, oldest first. It is not
written to the device log or a crash record. A long answer is cut to about
12,000 bytes; the assistant is told how much was left out.

The product plan once listed "no calendar connector" among its non-goals; your
order of 12 Dec 2026 overrides it for connectors reached through a provider key.

---

## Operational notes

- **Mistral connectors attach on single-shot turns** (tool loop off) **and on
  sub-agent dispatch** - not on the agentic tool-loop, which forces tool-choice
  (rejected alongside built-in connectors). Set the Orchestrator host to Mistral
  and the tool loop off to use them on your own turns, or spawn a Mistral
  sub-agent for connector work while the loop is on.
- **Studio connectors are most reliable on a Mistral sub-agent.** A single-shot
  turn that carries a Studio connector together with the structured reply
  format tends to time out, while the same request without the structured
  format (which is what a sub-agent sends) answers in seconds. A Virtual Nimbus
  therefore attaches Studio connectors only to Mistral sub-agents, and its
  assistant is told to spawn one for connector work.
  On the device, a single-shot Mistral turn that carries a Studio connector
  leaves the structured format off (the model gets the same reply format in
  its instructions instead), so it answers rather than timing out. When the
  model answers in plain text, that text is the whole reply: no device action,
  memory write or sub-agent rides that turn. Built-in connectors alone keep the
  structured format.
- **A Mistral key's Studio connectors have their own quota.** Mistral reports
  it in the `x-ratelimit-limit-custom-minute` / `-custom-day` headers (one
  individual plan allowed 5 connector requests per minute and 50 per day, with
  the daily count resetting at midnight UTC). Past it, every connector call
  answers HTTP 429.
- **A refused turn says which limit it hit.** When a provider answers HTTP 429,
  the device's reply names the window from the provider's rate-limit headers
  or error text: a per-minute limit ("wait a minute and ask again"), a daily
  limit (for Mistral Studio connectors, "it resets at midnight UTC"), a plan
  that allows no requests of that kind ("waiting won't help"), or a spent
  quota ("check the plan and billing"). When the provider does not say, the
  reply makes no promise about when. A Virtual Nimbus reads the same headers.
  A sub-agent the provider refuses at start says it couldn't start on that
  provider and names the window the same way, so a Mistral sub refused by a
  spent connector day says it resets at midnight UTC.
- **Keep it to about 2 enabled Mistral connectors at a time.** One or two work
  reliably. With around 4 enabled at once the Conversations response can come
  back with no message output and the turn fails over to another provider: no
  crash, but the connector call does not run.
- **Changing a connector takes effect on the next turn** - the device resets
  the Mistral conversation whenever you add, toggle, or remove a connector
  (connectors are pinned at conversation creation, so this is required for a
  change to apply).
- **A connector that can't be reached is left out for a while (the new engine).** Claude
  refuses every request that names a server it can't use. The device then asks once more
  without your connectors, so you get your answer, and it reads from what happens which one
  was the cause, never from the refusal's words. A refused request costs nothing. It does the
  same on OpenAI.
  - It tries the connector again at your next message, so a short hiccup costs one message.
    If it still can't be reached, you read it once: *The connector "name" can't be reached, so
    answers go on without it.* Check its address and sign-in under **Assistant > Connectors**,
    or switch it off there. Only your own chats read of it.
  - Then it rests for about 30 minutes and is tried at your next message after that. When it
    works again, you read that too. After a restart the first message tries it.
  - One that comes and goes is one piece of news: you hear of the same connector at most every
    two hours and three times a day, and only when it is not as you last heard. After you
    changed its address or token you hear at once.
  - With several connectors, all are left out for the one message. From the next message on
    the device tries one at a time, so the good ones are back after a few messages. If one
    fails again within a day, the device looks for it in that same message.
  - A new address or a new pasted token is tried at your next message. To have it tried at once
    after a repair or a new sign-in: switch it off, send a message, switch it on.
  - Each time a connector goes or comes back, the provider stores the conversation anew: about
    0.25 USD for 100,000 tokens on Claude Sonnet 5.5.
- **Private repos:** a Studio GitHub connector only sees repos its authorized
  account or org can access - a private repo returns "not accessible" even
  though the connector itself is working.
- **Heavy connector writes are streamed, not buffered.** The device parses
  every provider response *off the socket* (only the filter-retained fields
  are stored), so a large connector-write response no longer exhausts the
  board's memory - the Notion page-create that used to restart it now
  completes. For heavy writes and large fetches, prefer **spawning a
  sub-agent** (the Orchestrator is guided to): the work runs on the provider's
  compute and only a short result returns.

## Security

- Secrets are **write-only**: the web UI never echoes a token back (it shows a
  "saved" state); editing a card and leaving the credential blank keeps the
  stored secret.
- The model **cannot** configure connectors or read their secrets - the
  `connector` config key is a protected key, refused at the wire.
- Everything is behind the device sign-in (once per browser).

## Finance connectors

Any broker or finance connector (e.g. Alpaca) must stay **read-only** - Nimbus
never places trades or moves money on its own. Keep write scopes off.
