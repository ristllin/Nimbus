<!-- audience: user -->
# Telegram on a Virtual Nimbus

A Virtual Nimbus (a hosted instance) answers on Telegram the same way the
device does: it answers nobody until you approve them. Use this page to connect
a bot, approve yourself, and decide who else may use it.

## Connect a bot

1. In Telegram, message **@BotFather**, create a bot, and copy its token.
2. When you create the instance at
   [app.cumulo-nimbus.ai](https://app.cumulo-nimbus.ai), choose **Connect
   Telegram (optional)** and paste the token.

The bot is now live, but it answers no one yet.

## Approve yourself

1. Message your bot once from your own Telegram account. It replies that it only
   answers people its owner has approved, and tells you your chat ID.
2. Open your instance's web app. On a phone go to **Settings**, **People and
   safety**; on a computer to **Assistant**, **Connected apps**, **Telegram**.
   Your message is waiting under **Who can message this instance**.
3. Click **This is me** and confirm. Your chat is an **admin** now: on Telegram
   the assistant knows the conversation, the memories and the files of your web
   chat. For another person, click **Someone else**: they get a conversation and
   memories of their own.
4. If you approved your own chat as a **user** before, tap the role on its chip and
   choose **Admin**. Until then it is apart from your web chat.

If you already know a chat ID, type it into **Chat ID** and click **Add** instead
of waiting for a message.

As soon as a chat is approved, the bot writes to it what the assistant can do there, with
three examples to tap and copy. `/start` shows that again at any time, and `/help` lists the
commands. A Virtual Nimbus has fewer commands than a device: ask the
assistant for a reminder or to stop a routine, and change the model and the limit on the page.

## What works from the first message

With a Cumulo key, everything Cumulo offers for that key is open from your first message:
searching the web, making pictures, listening to voice notes, answering with one, and running
code for charts, Word, Excel and PDF files. There is nothing to switch on. What costs extra is
told once, with its price in credits, in a message ahead of the first answer. Turn any of it
off under **Abilities**.

While the instance has no key for an AI service, every message is answered with the place on
the page where to add one. When your Cumulo credit has run out, or is too small for a picture, a
search or a code run, you read so and where to add some:
[app.cumulo-nimbus.ai](https://app.cumulo-nimbus.ai). Once you have added credits, your next
message is answered as usual.

A new instance counts in UTC. For reminders at a time of day, set your time zone in the web app
under **Device**, **Time and day**, on a phone under **Settings**, **Name and connection**
("Use this computer's timezone" does it in one click).

## Say yes or no to what waits for you

Some things wait for your yes: a skill or a routine the assistant made, a tool server, and an
action in one of your apps after the assistant has read something from outside. Each comes as
one message with a number and two buttons. Tap **Approve** or **Decline**, or type `/ok 2` or `/no 2` with the number in the message. Nothing runs before that.

## Let other people in

Anyone else who messages the bot gets the same refusal and waits in the same
list for you. They are not served until you approve them. Someone who keeps
writing is sent the refusal at most once every 10 minutes.

Everyone you approve starts as a **user**. Nobody becomes an admin unless you
make them one. Each person's role is shown on their chip; tap it to choose another:

| Role | What it means on a Virtual Nimbus |
|---|---|
| **Admin** | The owner: your memories, your files, and every tool. |
| **User** | Their own memories, files and history, kept apart from yours. Everything in "What works from the first message" works for them too. |
| **Guest** | Like a user, with tighter storage limits and memories that expire sooner. |

Text and photos are read. A photo, or a whole album, is one message: the assistant
looks at it if its model can, and otherwise says it could not. A location, a place, a
contact or a poll reaches the assistant as words, and a message you reply to is named
before your own words. A file of up to 2 MB is kept under **Files**, and the assistant can
read it (a PDF is one run of code, about 5 credits). A video or a sticker gets one line saying that it can't be read here. If it came with
words, the assistant answers those too, and knows what it could not open.

A voice note is written down first. The chat gets back what was heard, and the assistant
answers it like a typed message. A command such as `/clear` has to be typed: said aloud it is
just words. Writing it down needs a Cumulo, OpenAI or Mistral key; with another one alone
the bot answers "I can't listen to voice notes yet. Please type it." A note can be up to 4 MB, and
the recording is not kept. A larger one is not opened: the bot asks for shorter parts. When
a note cannot be written down, the bot says why. If the reason is a refused key or missing
credit, only an Admin reads that; anyone else reads that it cannot listen right now.
**Abilities** shows what listening costs and whose key pays, and turns it off.

The assistant can answer with a voice note of its own. With a Cumulo key it does so when you
ask for one, or have asked it to make that a habit; everything else it writes stays text,
because speech is paid by the minute. To have every reply to you in Telegram spoken, send `/voice on`:
each answer comes as text first and then as a voice note, except one too long to speak. Reminders
and what helpers bring stay text.
`/voice off` ends that, and `/voice` alone shows how it stands and what a minute costs. Only an
Admin can change this. Under **Abilities** you choose the voice, or turn spoken
replies off altogether. Without a Cumulo key they are off until you turn them on there or send
`/voice on`. When nothing can speak, the words come as text.

A reminder comes to the chat where you asked for it. Only an Admin can set one.

The assistant can also make a picture and send it to the chat. A picture takes up to 90 seconds;
the chat shows that the assistant is typing, and messages from other chats wait until it is
done. Each picture is kept under **Files**. Once your stored files come near 48 MB, no new one
is made until you delete some. **Abilities** shows what a picture costs and whose
key pays, and turns pictures off.

Things to know before you approve someone:

- **An approved person's conversations spend your keys and your Cumulo credit,** and they
  can start background agents that do the same. Approving someone is granting that.
- **Your connected apps stay yours.** Only you, and people you gave the role Admin, can use
  your calendar, Notion, Slack, and the rest. A user or a guest can't.
- **One person's background agents at a time.** While one person's background
  agents are working, a message from a different user or guest waits until that
  work is reported, so they never see someone else's results, and a background
  agent anyone else asks for, you included, is declined with a short note until
  that work is reported. Your own messages never wait, so if you write while
  someone else's agents are working, your turn can receive their results.
- **Stored files stay yours.** A user or guest has files of their own and doesn't see
  yours.
- **Removing someone** (the × on their chip) takes effect on their next message,
  and their role goes with them: if you approve them again later, they start as a
  user.
- **There is no open access.** A Virtual Nimbus never answers people you have not approved,
  because a public bot would spend your keys.

The list and the roles are stored on the instance, so they survive restarts and
updates. Roles, limits, and privacy work as described in
[People and privacy](../people-and-privacy.md).

## For operators: `NIMBUSD_TG_CHAT_ID`
<!-- pack: exclude -->

Older instances were locked to one chat with the `NIMBUSD_TG_CHAT_ID`
environment variable. It is now optional and treated as a legacy seed. When it is
set, it adds that chat to an empty allowlist once, as the admin, and is then used
up. It never changes a list the owner already manages, and a chat the owner
removes does not come back on restart. When it is unset, the instance starts with
nobody approved.
