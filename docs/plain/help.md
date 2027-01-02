<!-- audience: user -->
# What you can do, and where things are

## Out of the box

**On a Virtual Nimbus with a Cumulo key** (nothing else to set up): chat on the web page and Telegram, long-term memory,
web search, making pictures, running code in a sandbox (charts, Excel, Word and PowerPoint files), writing PDFs, reading
PDF, Word, Excel, PowerPoint, CSV and text files you send, keeping and sending files, listening to voice notes and answering
with voice, reminders and routines, and background helpers. Web search, pictures, voice and the sandbox are there as far
as Cumulo offers them for your key. **Abilities** shows each with its price.

**On a device:** the same chat, memory, search, pictures, voice, reminders, files on the SD card and PDF writer, plus
talking by hold-to-talk, the light ring, the speaker and music. Code in a sandbox needs your own OpenAI or
Anthropic key.

**With your own keys:** any one key of Mistral, OpenAI, Anthropic, Z.ai or Cumulo runs the assistant. What each adds:
[Get your provider key](../quick-start/provider-keys.md).

Your mail, calendar, Notion and other accounts need connecting first: [all apps](../connectors.md).

## Try asking

"Search the web for the weather in Lisbon." "Make a picture of a lighthouse." "Write a one-page PDF about our trip and
send it here." "Remind me tomorrow at 9 to call the bank." "What is in the file I just sent?"

## Approve or decline what waits for you

Skills, routines, notes, tool servers and downloads wait for your approval. So does an action that changes something
in an app, or a message to somebody else, when the assistant has read something from outside before it. Each comes as one
message with a number. In Telegram and in the web chat, tap **Approve** or **Decline** under it. Or type `/ok 2` or
`/no 2` with the number in the message (also `/skill approve 2`, `/loop deny 3`). Home says how many things wait.

## Where settings and tabs are on a phone or computer

On a phone there are four tabs: **Home**, **Chat**, **Library** and **Settings**. On a computer: **Home**, **Chat**,
**Library**, **Assistant** and **Device**.

| You look for | On a phone | On a computer |
|---|---|---|
| Keys and models | **Settings > AI** | **Assistant > AI** |
| Search, pictures, voice on or off | **Settings > Abilities** | **Assistant > Abilities** |
| Mail, calendar, Notion and other apps | **Settings > Connected apps** | **Assistant > Connected apps** |
| People who may write to the bot | **Settings > People and safety** | **Assistant > Connected apps > Telegram** |
| Routines, reminders, quiet hours | **Settings > Routines** | **Assistant > Routines** |
| Skills | **Settings > Skills** | **Assistant > Skills** |
| What it cost, and the limit | **Settings > Spending** | **Assistant > Spending** |
| Memory and files | **Library** | **Library** |
| Name, time zone, connection | **Settings > Name and connection** | **Device** |
| Updates | **Settings > Updates** | **Device > Software update** |

## Change the model, voice or spending limit

- **Model:** **AI**, the list **Model that answers you**. On a device you can also ask the assistant.
- **Voice replies:** **Abilities > Spoken replies**: on or off, who speaks, and which voice.
- **Spending limit:** **Spending**. Paid calls pause at the monthly ceiling (20 USD by default).
- On a device these can also be typed: `/model` shows the model, `/budget all 10` sets the limit. A Virtual Nimbus does
  not have these two commands.

## What it costs, and why a search costs money

Connecting an app is free. Using the AI is not: each answer, web search, picture, spoken reply, voice note and run of code
is a paid call to an AI service. With a Cumulo key all of it is paid from one prepaid balance in credits, and 1 credit is
0.01 USD. With your own key, that provider bills you. **Abilities** shows the price of a search, a picture, a minute of
speech and a run of code; the first time one of them costs something, you are told once, with its price. When a service
refuses one of your keys, another key that can do the same takes over once you were told its price; what you set to a
service yourself stays there.

**Spending** shows an estimate for this month and today. With a Cumulo key your credits can go down faster than it shows,
because replies are counted without what Cumulo adds. More: [Monthly spend ceiling](../spend-ceiling.md).

## Files and PDFs: send one, or ask for one

- **Send one** in Telegram or in the chat on the page, and ask about it. On a Virtual Nimbus the assistant reads Word,
  Excel, PowerPoint, CSV and text files itself; reading a PDF is one run of code in the sandbox, about 5 credits. On a
  device, a helper reads a PDF, at its own cost.
- **Ask for one:** "Make a one-page PDF about our trip and send it here." A PDF of text and tables costs nothing extra.
  Charts, pictures in a document, and Word, Excel or PowerPoint files are a run of code.

## Reminders and routines: make, see or stop one

- **Make:** "Remind me tomorrow at 9 to call the bank." "Every morning at 8, tell me what is in the news." A routine waits
  for your approval first.
- **See:** open **Routines** on the page, or send `/loops`.
- **Stop or cancel:** say "Stop the reminder about the bank", or press **Pause** or **Delete** beside it under **Routines**. On a
  device also `/loop delete` and its ID from `/loops`.

Only you, and people you gave the role Admin, can set a reminder.

## Talk to it by voice

- **Telegram:** send a voice note. The chat shows what was heard, and the assistant answers it. Say "answer with a voice
  note" to get one back.
- **Virtual Nimbus:** `/voice on` sends every reply to you in Telegram as a voice note too, `/voice off` ends that.
- **Device:** press and hold **Hold to talk** on its screen. It can answer aloud when **Abilities > Spoken replies** is on.

## Add your wife, husband, family or a friend

1. They find your bot in Telegram and send it a message. It answers that they are not approved yet.
2. Open **Settings > People and safety** on a phone, or **Assistant > Connected apps > Telegram** on a computer. Their
   message waits there. Press **Approve** (**Someone else** while you have not added yourself yet).

They get a chat, memory and files of their own. They can't use your connected apps or see your files, unless you give them
the role **Admin**. What they ask is paid with your key or your credit. More: [People and privacy](../people-and-privacy.md).

## Turn pictures, web search, voice or code off

Open **Abilities** and clear **On** on its card: **Web search**, **Pictures**, **Code in a sandbox** (a Virtual Nimbus),
**Voice notes** or **Spoken replies**. The assistant then no longer does it, and it costs nothing. Tick it to have it back.

## Updates

**Virtual Nimbus:** Cumulo updates it; there is nothing to press. If a new feature is missing, **Pause** and **Start**
the instance at app.cumulo-nimbus.ai. **Device:** it updates itself; `/update` checks now.

## Using Telegram

A Virtual Nimbus: [Telegram on a Virtual Nimbus](../cloud/virtual-nimbus-telegram.md). A device: make a bot with
@BotFather, paste its token under **Connected apps > Telegram** (on a phone **Settings > People and safety**), write to the
bot once, and approve yourself there. The first person you approve is the owner.

*Checked with Nimbus v6.6.0.*
