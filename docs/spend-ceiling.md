<!-- audience: user -->
# Monthly spend ceiling and default models

Nimbus spends money on your provider accounts every time it calls an AI model. Out of
the box it keeps that spend small and bounded: it starts on cost-conscious models, and
it stops making paid calls once a month's estimated spend reaches a ceiling you
control. This page explains both, in plain words.

## The ceiling at a glance

- **Default: 20 USD per calendar month**, across **all** providers combined
  (Anthropic, OpenAI, Mistral, Z.ai, Cumulo Nimbus, a custom endpoint and web search).
- **Counted on the device**, from the usage each provider reports with every answer,
  priced with the same per-model prices the **Spending** page shows. Every paid call
  counts, not only replies: see [What counts](#what-counts). A model with no known
  price is counted at its provider's highest price, so the estimate never reads lower
  than the bill. A custom endpoint is counted too: see
  [A custom endpoint](#a-custom-endpoint).
- **From the first paid call**, even on a new device whose clock is not set yet: the
  count starts at once, the ceiling applies at once, and the count joins the month
  as soon as the clock is set. Until the clock is set the count cannot start a new
  month either. On a network that blocks the time service, the date in Telegram's or a
  provider's answers stands in for the clock (never a custom endpoint's, and never a
  date years ahead), so the month still changes on time.
- **Calendar month in the device's time zone** (set it under **Device**; UTC when it
  is not set). The count starts again on the 1st.
- **At the ceiling, paid calls pause.** The device's side stops them before any
  request leaves: it never relies on the provider to stop, so a provider account on
  auto-recharge cannot run away.
- **You change it** on the web page under **Spending** (on a computer under Assistant,
  on a phone under Settings), in the
  **Monthly spend ceiling** row of Budgets. Any amount from 1 USD to 100,000 USD.
- **Kept on the device's flash**, not in its settings store, so a restart or a full
  settings store changes nothing. After a restart the count is never lower than this
  month's estimate on the **Spending** page.

## What pauses

Everything that calls a paid model:

| Feature | While paused |
|---|---|
| Replies to your messages (Telegram, the web chat, voice, the device) | No reply is generated. The web chat's send button answers at once that paid calls are paused. |
| Helpers (sub-agents) | Not started. A helper still running on a provider's side (OpenAI, Anthropic) is stopped, what it uses until it stops counts, and its result is not delivered; one message names the helpers being stopped. Raising the ceiling does not restart them. A helper that ran inside its one request (Mistral, Z.ai, Cumulo Nimbus, a custom endpoint) had already finished and keeps its result. Stopping a helper yourself always works. |
| Photos and images | Not described or generated. |
| Voice | Dictation and spoken replies are off. |
| Routines | Skipped for as long as the pause lasts. They are not counted as runs and they are not switched off; the Routines list shows them as skipped. One that reaches the limit while it runs stops there and is not finished later: you get one line that names it and the reason, and the list shows that run as skipped. |
| Reminders and wakeups | A wakeup is kept and runs a few minutes after paid calls resume. A wakeup that reaches the limit while it runs stops there and is not finished later; the chat says that the limit was reached. A reminder arrives at its time, as its plain text (on the earlier engine it is kept like a wakeup). |
| Web search, memory search by meaning | Off. Memory is kept, and searching it by keyword still works. |
| Screening of messages from guests and users | Off. Their message gets a short line that it could not be processed. |

Things that cost nothing keep working: the ring, the screen, the web page, your files,
your memory and settings.

Checking a provider key also keeps working. A full check ends with one tiny paid test
request that confirms your chosen models run (a fraction of a cent, counted). The
device's own scheduled checks skip it while paid calls are paused or that provider is
paused; pressing **Verify** yourself still sends it.

## What counts

Everything that calls a paid model or service counts toward the ceiling:

- replies to your messages, routines, reminders and wakeups;
- on a Claude model with an Anthropic key, the small check after a reply that it says only what was done (well under
  0.001 USD each; one that got no answer in time is not counted);
- helpers (sub-agents) on every provider, including the web searches they run;
- memory: saving a memory and searching it by meaning;
- photo descriptions, speech to text, spoken replies, generated images;
- on a Virtual Nimbus, each run of code in the sandbox, reading a PDF included;
- the safety check on downloaded files, screening of messages from guests and users, and web search;
- a custom endpoint (see below), and the tiny test request a key check sends to confirm
  your chosen models work (a fraction of a cent).

Where the provider reports the usage of a call, that usage is counted at the model's
price. Where it reports none, the device estimates on the high side, so the count
does not normally read lower than the bill:

| Call | Estimate when the provider reports no usage |
|---|---|
| Text (memory, photo descriptions, file checks, screening, helpers) | one token per two characters sent, and the whole answer allowance |
| Speech to text | the recording's length at the model's per-minute price: 0.006 USD a minute unless the model is listed below |
| `gpt-4o-mini-transcribe` / `gpt-transcribe` / Voxtral Mini | 0.003 / 0.0045 / 0.0035 USD a minute |
| Spoken replies | per million characters 16 USD on `voxtral-mini-tts`, 25 USD on `gpt-4o-mini-tts`, 200 USD on any other voice model, `gpt-audio-1.5` with your own OpenAI key too (too low for a text of digits; a Virtual Nimbus counts what OpenAI reports). Earlier engine: 25 USD on `gpt-4o-mini-tts`, 30 USD on any other |
| Generated images | on `gpt-image-2.5` models 0.013 USD (low, medium), on `gpt-image-2.6` 0.025 (low) or 0.044 (medium), on both 0.053 USD for high, and 0.25 USD for any other model |
| A web search on a provider, the assistant's own or a helper's | 0.01 USD each at OpenAI, Anthropic and Z.ai, 0.03 USD at Mistral, over Cumulo Nimbus the price its list names. The words it reads and writes count as well. A search that was sent and gave no usable answer counts every search it was allowed to run |
| An OpenAI helper's code interpreter | 0.03 USD a run |
| A reply, a routine's run or a conversation summary (new engine) whose request was sent and got no whole answer | what the conversation's last answer shows: what the provider then kept in its cache at the cache price while that cache lives (with Anthropic 5 minutes, or the hour you chose), everything else at the full or cache-write price, one token per two characters for what is new, 3,000 for a new photo. With no earlier answer on that model since the device started: one token per two characters of the whole request. On Claude and on the OpenAI models whose cache the device marks, the next such requests of that conversation then count as reading the cache the first one wrote; on other providers each counts whole until one is answered. Each also counts an answer of 740 tokens, or as long as the last one; a longer answer that never arrived costs more than this. Where one of two requests in a row carries the provider's own connectors and the other does not, a lost one can count too low by one storing of the conversation |
| A reply (new engine) from a service that reports no usage | one token per 3.5 characters, for what was sent and for the answer |
| Any other request that was sent and got no answer (it timed out, or the answer was cut): replies on the earlier engine, helpers, photo descriptions, the download scan, memory, moderation and web searches | one token per two characters sent (a photo counts 16,000 tokens), on the provider and model it named: the provider may well have run it. A reply or helper request also counts the answer a model could have written while it waited, 200 tokens a second up to the request's own limit, and a helper start (an OpenAI background run, a Mistral run) at least 50,000 input tokens. Generated images count their per-image price, voice its usual price, a web search one call |
| A helper whose stop is not confirmed 15 minutes after it was asked, or that cannot be followed at all | 50,000 input tokens at its model's price, at once (its real bill, once the provider reports it, counts only for the part that costs more than that; web searches it ran are extra) |

On a device, a picture made with your own OpenAI key always counts as in the table: OpenAI sends more than 1 MB of other data
before the usage, and the device stops reading once it has the picture. The words of the description, normally well under
0.1 cents, are then not counted. A Virtual Nimbus reads on and counts the usage.

Over Cumulo Nimbus, a web search, a picture, a voice note, a spoken reply and a run of code each count at least what they
take from your credits: the usual number of credits its list names, at 0.01 USD a credit (for speech, that number for each minute), and
never less than one credit. A picture in high quality, a request that ran more than one search and a search that gave no
usable answer count the highest number the list names. Where your Cumulo key is not charged, they count at the provider's price. Replies and helpers
over Cumulo Nimbus are still counted at the provider's price, without what Cumulo adds to it, so your credits can go down
faster than the count goes up.

Not counted: a request that never went out or that the provider refused, a call that only sets a helper up on Claude (it runs no
model), and a reply's requests that a restart or a power cut ends (a turn is counted when it is over). When a later try of the
same message shows that it had to store the conversation itself, or the provider refuses it, the lost try is counted as one that
only read it. A message you send again after "Couldn't reach the AI service" counts as new, so the conversation can then be
counted as stored twice.

Replies, helpers, photo descriptions, the check and the words a web search reads and writes also show on the
**Spending** page under their provider. The rest of this list counts toward the limits only, the fee for each search included, the
assistant's own searches as well as a helper's.

### A custom endpoint

A custom endpoint is counted at the price you set for its model under **Prices** on
the **Spending** page (set both the input and the output price: a price left empty stays
at the estimate below). Until you set one:

- **On a paid service** (any other address, for example OpenRouter or Together, or any
  endpoint with a key): every token it reports is
  counted at the highest built-in price of any provider (10 USD per million input
  tokens and 50 USD per million output tokens), above what almost every model costs.
  The **Spending** page marks the figure as an estimate. A service that charges more than
  that for your model needs its real price set, or the estimate reads low.
- **On your own network with no key** (a private address: `10.x.x.x`,
  `172.16.x.x` to `172.31.x.x` or `192.168.x.x`, a loopback or link-local address,
  `localhost`, or a `.local` name; for example Ollama): a local model, counted as free.
  Other names (a bare name such as `nas`, `.lan`, `.home.arpa`), IPv6 addresses and
  VPN addresses count as paid, and so does a local endpoint with a key, which usually
  means a proxy in front of a paid service.

## How you hear about it

Once per pause, on each channel:

- **Telegram**: one message in your owner chat. A message of yours that the pause
  leaves unanswered also gets a short reply saying it was not answered and how to
  raise the ceiling (at most once every 30 minutes), so you hear about it even if that
  one message did not arrive. Any other chat gets one plain line per pause saying the
  assistant cannot answer right now, with no amounts.
- **The web chat**: one message in the conversation. A message you send while the
  pause lasts is answered at once with the reason instead of waiting.
- **The device screen**: a line in place of **Hold to talk** that says paid AI is
  paused.

The **Providers** row on the **Health** page also says paid requests to every provider
are paused while it lasts.

The message names the ceiling, this month's estimate, and how to raise it. The full
message is not repeated for every message you send while the pause lasts (each gets
only the short reply), and a restart does not send it again.

A heads-up goes out once a month when the estimate reaches **80%** of the ceiling.

## Lifting the pause

- **From your chat with a device** (a Virtual Nimbus: on the page, see below): the pause message ends with the command that
  lifts it, for example `/budget all 31`. Send it, then `/budget confirm` within 2
  minutes. This works on Telegram and in the web chat, even while every provider is
  paused: see [Commands](#commands).
- **Or on the web page**: go to **Spending** and set a higher
  **Monthly spend ceiling**. Paid calls resume at once.
- **Or wait for the month to end**: on the 1st (device time) the count starts again and
  paid calls resume, with no message.

## Commands

**A device only.** On a Virtual Nimbus you see and change the limit on the page, under **Spending**; `/budget` there shows
only how large the conversation is.

The owner can see and change the limits from Telegram (the owner's own chat with the
device, never a group) or from the web chat. The commands never call a model, so they
work while every provider is paused (while the overall ceiling holds, the web chat
answers these commands, `/model` and `/help`, and nothing else).

| Command | What it does |
|---|---|
| `/usage` (or `/budget` on its own) | This month's estimated spend per provider against its limit, the overall ceiling and whether it is on, today's spend and the daily warning, what is paused and why, and when the counts start again. |
| `/budget <provider> <USD>` | Proposes a new monthly limit for one provider: `anthropic`, `openai`, `mistral`, `zai`, `cumulo`, `custom` or `tavily`. Dollars and cents, for example `/budget anthropic 70` or `/budget mistral 12.50`. |
| `/budget all <USD>` | Proposes a new overall monthly ceiling, or turns one on. |
| `/budget <provider> off` | Proposes removing a provider's limit. The overall ceiling is turned off only on the web page. |
| `/budget confirm` | Applies the change just proposed. |
| `/budget cancel` | Drops it. |
| `/model` | Which AI service and model the assistant answers with, the one the last reply ran on, and what is paused. |

Every change asks first. The reply states the exact change and what it pauses or
resumes: a limit still under this month's spend says the pause stays, and removing your
last provider limit says the overall ceiling applies again. The change applies only
when you send `/budget confirm` from the same chat within 2 minutes, and only if it
would still do exactly what the reply said (a change made meanwhile on the web page
means you send it again); any other message cancels it, and a restart drops it.

No change runs while the device's clock is not set (just after it starts), or from a
message that reached the device more than 2 minutes after you sent it. On Telegram the
confirmation must also be sent after the change it confirms and within 2 minutes of it,
by Telegram's own times, so messages Telegram delivers again after a restart can never
re-apply an old change. A voice note can ask `/usage` or `/model`, but never change a
limit: speech can be misheard.

Guards stop a slip of the finger. A limit is between 1 USD and 100,000 USD, even with
`yes`. The word `yes` after the amount (or after `off`) is needed for (the earlier word
`force` is still accepted):

- a raise above 250 USD a month, or to more than 10 times the current limit, for
  example `/budget anthropic 500 yes`;
- a first provider limit while the default overall ceiling is on: provider limits
  replace that ceiling, so every provider without a limit of its own would have no
  monthly stop (send `/budget all 30`, with your amount, afterwards to keep a ceiling as well);
- removing a limit while the overall ceiling is off, which leaves that provider with
  no monthly stop at all (`/budget openai off yes`), or while an overall ceiling more
  than 10 times that limit, or above 250 USD, is what would stop it.

Lowering a limit, or a new limit while an overall ceiling you set stays on, never does.

Each applied change is written to the device log, listed on the web page under
**Spending** (the last few, with when and from where), and copied once into
the web chat when it was made on Telegram.

## Monthly limits per provider

You can also give each provider its own monthly limit, in dollars, under
**Spending > Budgets** (the **$ per month** field of **Set a budget**). Each
limit is a hard stop for that provider alone:

- **Counted the same way as the ceiling**: every paid call of that provider (replies,
  helpers, memory, photo descriptions, speech, images, file checks, screening), at the
  usage it reports or the high estimate in [What counts](#what-counts), over the
  budget's month (from its reset day, 1 for a calendar month, in the device's time
  zone).
- **At its limit, that provider pauses** for every paid call, and the others keep
  working: a reply that would have used it runs on the next provider in your order, a
  helper meant for it starts on another provider, a helper still running on it is
  stopped (one message names it; raising the limit does not restart it), and its memory,
  voice and photo calls stop. A provider with no limit is never paused by one.
- **One message per channel** (Telegram and the web chat) names the provider, the
  limit and how to raise it, ending with the command that raises it from your chat; a
  heads-up goes out at 80% of the limit. The Spending page
  lists each limit with this month's count and marks a paused one.
- **Raising the limit lifts the pause at once**; the next month starts a new count
  with no message.

**With provider limits set, the overall ceiling is off** unless you chose one: your
limits are the stops you picked, and a provider with no limit stays unlimited. The Spending page asks before your
first dollar limit whether to keep the overall ceiling too (**Keep Both**). To add
an overall ceiling later, set one under **Monthly spend ceiling**; to turn it off on
a device without provider limits, clear **Pause paid AI calls at an overall monthly
ceiling** and save.

## Daily spend warning

Under **Spending**, **Daily spend warning** sends one message a day once
today's spend across all providers passes the amount you set (device date, from
$0.01). It is a heads-up only: spending continues. Leave it empty for the built-in warning, which
tells you once a day when a provider's spend passes 5 USD or three times its usual day.

## Daily cap and monthly warning
<!-- pack: new engine -->

New engine, under **Spending > Budgets**, all providers together:

- **Daily spend cap**: paid calls pause until local midnight once today's spend reaches it. 0: none (the default).
- **Monthly spend warning**: one message a month past it. Empty or 0: the built-in one at 80% of the ceiling.

Warnings stop nothing. The assistant can set a warning, or a new or lower cap, when you ask; a higher or removed cap
waits for your typed `/budget confirm` of the device's own proposal. `/budget day <USD>` proposes a daily cap and
`/budget day off` its removal, confirmed like any other limit. A daily warning of 0 is the built-in one.

## Warnings and caps in detail
<!-- pack: exclude -->

"Today" is the device's calendar day in its time zone: a daily cap's pause lifts at local midnight (the next paid
call after it goes through), and **Day starts at** does not move it. A turn that runs across midnight counts toward
the day it ends in. A clock set back, however far, keeps today's count and today's date, so its return is never a
second allowance (a far-ahead clock corrected keeps the device on that date's count until the date comes). Spend made
while the clock is not set (even across a restart) counts toward the day the clock then reads, and no later day. The graph's days are UTC dates
(the usage history's own days), so near midnight its line and the daily cap can differ by the time zone's offset.

A cap stops the next paid call once the count plus the turn in flight reaches it, so it is passed by at most the one
request already sent. Free and local actions (the lights, the screen, timers, slash commands) go on. While the daily
cap holds, a message in the owner's own chats gets one short line saying today's cap is reached and replies start again
at midnight; anyone else is told only that the assistant is paused and to ask the owner. The owner gets one message a
day (Telegram and the web chat) with the command that raises it.

Only the owner, writing at that moment in his own chat, can change a figure through the assistant: never a routine, a
member, a group, hold-to-talk or a Telegram voice note. Each change the assistant makes is listed under
**Spending** and told to you in that chat; for a higher or removed cap the device sends you its own proposal (the change,
what it pauses or resumes, the 2-minute window). The monthly ceiling is turned off only on the web page. The assistant
reads the figures, today's and the month's totals and which rule stops paid calls in the device's status.

The assistant's own follow-ups in a chat pause by themselves when what it does there between your messages gets
expensive: more than 1 USD, or 10% of your monthly ceiling if that is more, or 15 average replies if that is more, in
an hour, or 20 starts within ten minutes. That chat gets one message saying why and for about how long (the amount
is named in your own chats only). Until they start again, a reminder arrives as its plain text and a helper's result without the assistant's summary; your own
messages are always answered, and routines keep to their own limits.

**This month** on the same page draws the month's spend added up day by day (each day at what it cost when it was used)
against the monthly warning and ceiling, like a phone's data screen, with today's and the month's totals above it.
**Spend over time** below splits it by provider and model.

If the spend file will not open, the device writes nothing over it, runs on the usage history's counts without the
daily cap and the monthly warning, tells you once, and tries the file again (every minute for the first hour, then
every ten minutes). A figure you set meanwhile applies at once and is saved when the file reads, where it wins over
the file's; a restart before that loses it. Once the file reads, your other figures apply again. A file whose first line is damaged is recounted from the usage history, with your figures kept and
today's count taken from the history, so a daily cap that had stopped paid calls still does.

The figures live in the spend file as one group an earlier release skips. Going back to an earlier release (or the
earlier engine) and saving drops them: after updating again there is no daily cap and the built-in monthly warning
applies until you set them again.

## Default models

A new setup uses each provider's standard model for the assistant and its cheapest
model for everything that runs in the background:

| Provider | The assistant | Helpers, photo captions and routines |
|---|---|---|
| Anthropic | Claude Sonnet 5.5 (`claude-sonnet-5-5`) | Claude Haiku 5.5 (`claude-haiku-5-5`) |
| OpenAI | the mini class (`gpt-5.6-luna`) | the nano class (`gpt-6-luna`) |
| Mistral | Mistral Large 4 (`mistral-large-4-0`) | Mistral Small (`mistral-small-latest`) |
| Z.ai | GLM-5.3 (`glm-5.3`) | GLM-5.3 Flash (`glm-5.3-flash`) |
| Cumulo Nimbus | the router's default (`gpt-5.6`) | the router's cheapest tier (`gpt-5.6-luna`) |

The stronger models stay one click away: **AI** lists every model a
provider offers, with its price, and you can pick any of them for the assistant or
for helpers. Routines, reminders and wakeups always run on the
cheapest model with light reasoning, whatever the assistant runs on: nobody waits on
them, and a routine that has nothing to say still pays for its thinking.

A default stays as long as the provider lists it: a newer model never replaces it by
itself. When a provider retires a default model, the device picks the cheapest model of
the same class that the provider still lists.

No default is priced above Claude Sonnet (2 USD per million input tokens plus 10 USD
per million output tokens), and no helper default costs more than its provider's
assistant default. The one exception is Cumulo Nimbus's assistant default, which is the
router's own choice and is billed by the hosted service. A device that already has a
model chosen keeps it.

## Bounded work

Other defaults keep a single request from turning into a long bill:

- a reply to your message runs at most 64 tool rounds and 20 minutes, and stops
  earlier when it makes no progress or reaches its cost limit (8 rounds and 10
  minutes on the earlier engine);
- the assistant can start at most 6 helpers per reply, with at most 4 running at
  once and 8 waiting;
- routines run at most 24 times a day each, and use at most 120,000 tokens a day
  each (400,000 for all routines together); a request that got no answer counts in
  money, not in these tokens;
- a message delivered twice is answered once, and the device answers at most 60
  messages an hour from Telegram, 12 of them always kept for your own chat.

## Devices that were set up before this update

- The models you picked stay as they are.
- The ceiling applies to you too, at the 20 USD default, counted from the start of
  this calendar month (the same estimate the **Spending** page showed).
- The first start after the update sends one message about the ceiling and where to
  change it. If this month's estimate is already over 20 USD, paid calls pause right
  away and that message says so; raise the ceiling to keep going.
- If the assistant runs on a premium model (for example Claude Opus 5), the message
  says how much sooner the ceiling is reached and how much a standard model saves.
- If you had set provider budgets with a **$ per month** amount, those become hard
  monthly limits, the overall ceiling stays off, and the first-start message lists the
  limits that apply (every other provider has none). A device already on the release
  with the overall ceiling gets that message once too, on its first start after this
  update.

## Virtual Nimbus

A Virtual Nimbus has the same ceiling of 20 USD a month, counted the same way: replies, helpers, memory,
web searches, pictures, voice and code in a sandbox. Its default models are set by the hosted service. If its saved
count ever cannot be read back, the instance pauses paid calls (it never starts again
from zero) until you raise the ceiling or the month ends. Raise it, or turn it off, under
**Spending > Monthly limit**. Router usage
is also limited by your Cumulo Nimbus balance; the ceiling is a second limit on top
of it.

## Questions

**Is the estimate exact?** No: it is the device's estimate from the usage each
provider reports, at the prices on the **Spending** page. Your provider's bill is the
final word. Set a provider's price under **Prices** on the **Spending** page if it
differs.

**Can I turn the ceiling off?** Yes: clear **Pause paid AI calls at an overall monthly
ceiling** and save. It is off already when you set provider limits and never chose a
ceiling.

**Do the per-provider budgets still work?** Yes. A **$ per month** budget is a hard
monthly limit for that provider (see [Monthly limits per provider](#monthly-limits-per-provider));
token and call limits keep working as before. They hold replies, web searches and pictures; voice notes and spoken replies
go on. Toward **Calls per month** counts each web search and each picture that was billed, for the provider whose key paid;
a reply is no call. Toward **Tokens per month** counts what replies, helpers and web searches read and write, and a picture
where the provider names its tokens. When you set an overall ceiling as well,
whichever is reached first applies.
