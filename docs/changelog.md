# Changelog

Release notes for recent Nimbus firmware releases, newest first. Every release
ships as a signed image on the public
[nimbus-fw-releases](https://github.com/ristllin/nimbus-fw-releases)
repository; a device in Orchestrator mode sees it on its daily check and
installs it when you approve ([how updates work](ota.md)).

## v6.6.0 - Approve with a tap, connect your apps, and a simpler page on the phone

The update line the device shows is docs/release-notes/v6.6.0.txt: "Approve with a tap, a guide for every app, safer app actions, and a simpler page on
the phone". This version runs on devices and on Virtual Nimbus. A Virtual Nimbus does not take it by itself: we move each one.

- **Approve with a tap.**
  - Everything that waits for your yes (a skill, a routine, a note, a tool server, a download, an action in one of your apps) comes as one message
    with a number. In Telegram, tap **Approve** or **Decline**, or **Show** for the whole text. Or type `/ok 2` or `/no 2`. The web chat shows the
    same card with the same buttons, and Home says how many things wait.
  - The message shows what will really happen: who gets it, which file with its size and time, or the routine's own text. If any of that changed
    before your tap, nothing runs and you are asked again.
  - The message for a routine names the person whose chat it writes to and shows its whole text. A text too long for one message comes whole first,
    then you can approve it. The buttons stand under its last part, also after **Show**.
  - Only your own tap counts, in your own chat with the bot. A person with the role Admin can type `/ok 2` or `/no 2` too. A second tap, or a tap on
    an old message, does nothing but say so.
  - On a Virtual Nimbus you can now approve skills, routines and notes in Telegram too. Before, that worked only on its page.
  - At night the message you ask for with `/ok 2` comes at once. One that nobody asked for waits until your quiet hours end. All of them go to the
    owner's chat: when another Admin sends `/ok 2` at night, it waits there too, and he is told so.
- **Your apps ask before they change something.**
  - When the assistant has read something from outside (a web page, a mail, somebody else's file) and then wants to change something in one of your
    apps, write to somebody else or share a file, it asks first: **Approve** or **Decline**. An action that only reads never asks, when the app
    marks it so. This keeps a harmful web page or mail from using your apps. There are ways around it: see Known limits.
  - What it wanted to change before it read something from outside and what it wants to change after that never share one question. Each question says
    why it asks.
  - On the app's card you can switch the question off, for one action ("Runs without asking") or for an app in which only you write.
  - When an app or Telegram gives no clear answer, or a restart cut an action you had approved, you read that it may have gone through. It is not
    repeated by itself.
  - When an app changes its tools, the message names the new ones, and your yes is for exactly the list you saw. When it isn't known which tools are
    different, the message says so.
  - An app that gets another address is approved again. The approval, your choices, the token and the sign-in for the old address are removed, and the
    old token is never sent to the new one.
- **A guide for every app.**
  - Ask "How do I connect Notion?" and the assistant gives the steps from its own guide. There is one page for each of 18 apps, one for your own
    tool server, and one that says [which key you need](plain/connect/which-key.md): [all apps](connectors.md).
  - It can also read the newest version of a page of this documentation online.
  - Each app on the page is one plain line that says what it does. Tap it to see what it needs.
  - Gmail, Google Calendar, Google Drive, Outlook and Slack have one way now: connect the account in Mistral Studio, add your Mistral key, press
    **Refresh**. Nimbus then only reads there. The assistant itself stays on Cumulo when it ran on Cumulo.
  - When an app refuses its token, its card says so in red, with what to do.
  - The box for raw JSON adds a connector, or replaces the one with the same name. Before, saving replaced your whole list.
- **Who answers you does not change by itself.** Adding, removing or losing the key of another AI service leaves the assistant where it runs, and the
  page says who answers. When the key it runs on is removed, another key you have takes over. When it is refused, the service whose key you save next
  does. You can now also choose Cumulo Nimbus as the **Primary provider**.
- **A refused key takes nothing from one that works.** When a service no longer accepts one of your keys, say Mistral's, another key that can do it
  takes over web search, pictures, voice notes and spoken replies, for example your Cumulo key, once you were told what it costs there. **Abilities**
  shows who does it now. Memory goes on over Cumulo too. What you set to one service yourself stays there, and its card says that the key was
  rejected. After the key has passed its check again (**Verify**), it is as before. A key with limited rights, which may not read the service's list
  of models, keeps its place.
- **Connect an app by signing in.**
  - **On a Virtual Nimbus, new:** press **Sign in** on Notion, Linear, Jira and Confluence, Sentry, Stripe, Airtable, Todoist, Calendly or Fastmail
    and sign in on the service's own page. There is nothing to copy, and it works with any key, a Cumulo key too. GitHub and Zapier connect with
    a key you paste; the address is filled in. Any other tool server on the public internet can be added by its address.
  - **On a device** the same services have a card with the address filled in.
  - Signing in on a Virtual Nimbus is your approval of that service. Only you, and people you gave the role Admin, can use it.
  - You can connect more than six tool servers. A slow app gets up to 20 seconds (before, 4), one that does not answer no longer keeps the others
    without tools, and one that was restarted works again without a restart of Nimbus.
- **The page on a phone.**
  - Four tabs: **Home**, **Chat**, **Library** (memory and files) and **Settings**. Settings is one list that says what is set now; open a line to
    see just that topic. The back gesture goes back one screen, and a reload stays where you were.
  - The page, the assistant and the guides now use the same words: **AI** (was Models), **Abilities**, **Connected apps** (was Connectors),
    **Spending** (was Usage) and **Library** (was Memory). Search still finds the old ones.
  - Button labels are no longer cut off on a small screen.
  - The first setup of a device asks one thing after the Wi-Fi: use Cumulo, paid from one balance, or your own keys.
- **Virtual Nimbus: everything works from your first message.**
  - With a Cumulo key, web search, pictures, voice notes, spoken answers, charts, Excel and PDF files need no switch, as far as Cumulo has opened them
    for your key. What costs extra is told once, with its price, before the first answer. At night that message waits for the morning, unless you
    write first, or somebody you let in asks the assistant something. The message about the monthly limit waits for you or the morning.
  - The assistant makes charts and Word, Excel, PowerPoint and PDF files. For that it runs code in a sandbox, for about 5 credits a run. A PDF of text
    and tables costs nothing.
  - Send it a Word, Excel, PowerPoint or PDF file on Telegram or on the page, and it reads it. Reading a PDF is one such run. People you let in can
    do that too, each with files of their own.
  - Ask for an answer by voice and you get a voice note. `/voice on` sends every reply in Telegram as one too; `/voice off` ends that.
  - A chat you approve is greeted with what the assistant can do there, with three examples to tap. `/start` shows it again, and the page has a
    welcome card.
  - When something can't be used, the assistant says why and where to change it. When your credit is used up, or too small for a picture, a search,
    a code run or a voice note, it says so with a link, and after you have added credits your next message is answered.
  - It knows when no time zone was set, and where you set it. Until then a Virtual Nimbus counts in UTC.
  - A reminder you ask for in Telegram arrives in Telegram. Before, it went to the page's chat.
  - A routine that finds no credit, or whose key was refused, tells you, at most about once a day, and its card on the page says why it did not run.
  - A PDF that can't be read is paid for at most twice in one message, a file that is no PDF not at all. When a voice note does not come although
    `/voice` is on, you are told why once.
  - Without a key, or with one that the service refused, each page says so and leads to the box for the key. A key you save is checked first, and then
    the page says who answers. What you wrote before a key was there stays in the chat, and so does the answer to a typed command.
  - **Spending** shows what was spent this month and today, and what a credit is worth.
  - Your choices stay when a Virtual Nimbus goes back to an earlier version for some days.
- **A conversation can no longer get stuck.**
  - On v6.0.0 to v6.5.1 a conversation could stop for good: every message, "Hello" too, was answered with "Couldn't answer: that was too much to
    send at once", and only `/clear` helped. It happened after a notice of the device, a reminder or a routine's result had come right after a
    summary for the second time. The simplest way there, since v6.1.0: `/compact`, a few messages, and `/compact` again.
  - After one such notice the assistant still answered, but the conversation was no longer summarized.
  - If you have such a conversation, just write in it after the update. That message is answered, and the summaries go on. You need no `/clear`, and
    everything you said is still on the card.
  - The first message of a new conversation could be refused in the same way when many long routine results stood before it. It is answered now.
  - Whatever else may be wrong with a stored conversation, a short message is now answered. Known limits names one rare exception. If there is no
    other way, the oldest messages are left out of what the AI is shown, and it is told so. They stay on the card. Notices and routine results go
    together with the message before them, even the newest ones. Then the AI may not know the routine result you are answering.
  - In a long conversation with many older results of tools, an answer could end with "That answer got too long for the device to keep" although it
    was short. That is cured too.
- **Long documents are read to the end with a Cumulo key.**
  - Before, a document of about 40 pages could end without an answer. It is also read to its end after a power cut in the middle.
  - A very long one can reach the cost limit of one message. Then you get an answer from what was read so far; reply "continue" for the rest.
  - **Spending** now counts the repeated part of a request at its lower price for OpenAI, Mistral and Z.ai models used with a Cumulo key.
- **Wi-Fi.**
  - When a device loses your Wi-Fi, its setup network is now easy to find and to join. Before, the device searched without a pause and the setup
    network hardly got through.
  - After a power cut, a phone that joins the setup network by itself no longer keeps the device off your Wi-Fi.
  - Some losses that needed a restart no longer do: with several saved networks, with a hidden one, and when your router came back late during the
    first setup.
  - While your Wi-Fi is away, the page on the setup network says when the device looks for it again.
- **Cured on the way.**
  - **A server could be sent another one's token.** When two connectors had the same name, the second could get the first one's token, and
    approving one approved the other. Two can no longer have the same name. If your list already has such a pair, the second gets no token
    until you rename or remove one.
  - **An AI provider could be handed a server meant for your device alone.** Saving the card of a service such as Linear or GitHub that you had added
    under Advanced with `"dev":1`, or writing `"dev":true` instead of `1`, gave its address and token to your AI provider. It no longer does.
    If you had such an entry, give it a new token. If its card names a provider you did not choose, remove it and add it again.
  - **Words of others could count as your own.** When a change to somebody else's file or table failed, the assistant was shown a line of it as if you
    had written it. It now counts as text from outside.
  - On a device, **Safety** shows how often an app's tool that may change something ran after the assistant had read something from outside, for up to
    30 days. What you approved with a tap counts too. A call that the app refused at its door (sign-in refused, not allowed, address not found, too
    many calls) does not count. One that it took and then answered with an error does.
  - After a restart the assistant knows the tools of all your apps from your first message on. Before, a device read their lists again one at a
    time, one with each message you sent. Only the first start with this version is different: see What changes for you.
- **The download of an update is smaller** than that of v6.5.1 by about 198,000 B (3 percent).

### What changes for you

- **Routines that change something in an app your AI provider runs** (`/loop grants on`) no longer do so by themselves. They can still read there. On
  a Virtual Nimbus you are told so once, if one of your routines could do that before.
- **Helpers** read in an app that you connected by sign-in, token or address, and change nothing there. A helper on Claude that uses an app has no open
  web access. A Mistral connector set up by hand is the exception: see Known limits.
- **After the update, each tool server is left out** of the request to your AI provider until its list of tools has been read once. A device reads one
  list every 5 seconds while it has nothing else to do. A Virtual Nimbus reads them all before it answers your first message or runs a routine, and
  tells you once when it can't read one. After a later restart nothing is left out again.
- **What was already waiting** before the update gets no new message. You find it with its number in
  `/skill list`, `/loops`, `/prefs` and, on a device, `/fetch`.
- **Who gets it by itself.** The same rule as v6.4.0: with automatic updates on, a device on v6.0.0 or later installs it by itself. Coming from
  v5.2.x or older, read the v6.4.0 and v6.0.0 entries first.

### Measured

- **Tests of the web page, on a computer:** 2,437 passed, 249 were skipped (tests for the other screen size), none failed.
- **Hosted service:** more than 9,600 checks, none failed.
- **Other computer tests:** of the firmware's 8,864 tests 8,863 passed and 1 was skipped; of the tools' tests 3,118 passed and 8 were skipped. None
  failed.
- **Moving a Virtual Nimbus:** instances made with v5.2.1, v4.5.13 and an older version, one of them with a Cumulo key alone, kept every message, key,
  chat and app, also when the first start was cut 20 times, and could go back. Each was moved once by day and once in its quiet hours. The first
  moves at night failed in our test, which had taken the wrong time zone, and not in Nimbus. This was with made-up data on a computer.
- **Free room for an update:** more than 581,000 B on the Freenove 2.8, 3.5 and 4.0 inch boards, more than 614,000 B on the Nimbus Classic. Our
  minimum is 300,000 B.
- **Internal memory the firmware takes for itself at the start:** 48 B less than v6.5.1 on the Freenove boards, 64 B less on the Nimbus Classic.

### Known limits

The limits listed for v6.5.1 still hold. New ones, or ones we found on the way:

- **Two ways around the question before a change.** A Mistral connector that you set up by hand on a card: Mistral runs all its tools, also those that
  change something, and nobody is asked. And OpenAI's own Gmail, Calendar and Drive connectors, which only older OpenAI models take. An account
  listed under **Found from your keys** is not affected: there Nimbus only reads.
- **Remove** on the card of an app you signed in to deletes the sign-in from your Nimbus. To end it at the service too, remove Nimbus in the
  service's own settings.
- Some services end a sign-in by themselves, Stripe after 14 days. The card then shows **Sign in again**. For Jira and Confluence an Atlassian
  administrator first allows our address once.
- Gmail, Google Calendar, Google Drive, Outlook and Slack need your own Mistral key. A Cumulo key alone does not reach them. Connected as the guides
  say, they are read only.
- Apps that Nimbus calls itself (the cards with Sign in, a token or an address) do not work in routines.
- On a Virtual Nimbus, a run of code takes at most 60 seconds and 2.9 MB of files. Old Word, Excel and PowerPoint files (.doc, .xls, .ppt) and scanned
  PDFs are not read by the assistant itself.
- A reminder you set in Telegram before the update still arrives in the page's chat. Only you and an Admin can set one.
- When a service refuses a key that worked until then, the search or voice note that finds it out fails. Your other key takes over as soon as you were
  told what it costs there. If you never were, you read that with your next message at the latest. On a Virtual Nimbus it waits at night until somebody
  writes, or for the morning, and a routine that searches at night finds no search until then. A device tells you the price at night too.
- If a service had refused a saved key before the update, Nimbus knows that again only after the next check of the key. Press **Verify** on it once.
- If the first message of a conversation stood behind many long routine results and a power cut stopped it before the update, it is refused once more
  after the update. Your next message is answered.
- A conversation of very many short messages is summarized late on a device. Until then your messages are all sent as they are, and each answer takes some
  seconds longer. `/compact` summarizes it at once.
- In a long conversation a device reads the stored conversation again for every answer, which can take a few seconds. It did so before this version too.
- When an app is only busy, the assistant may still say "Check the server URL". If the app worked before, its address is right: try again later.
- A page left open and signed in on the setup network keeps the device off your Wi-Fi until you close it.
- With a Cumulo key, **Spending** can show more for Claude models than Cumulo takes from your credit: it counts their repeated input at Anthropic's price.

### Going back to v6.5.1

- On a test board, v6.5.1 started on the files that v6.6.0 had written, and lost nothing we looked at. It does not show the two ticks on an app's card.
  They are still there after the next update.
- After going back, a helper on Anthropic may fail to start once. Ask again: the next one starts.

### Checked on a device

On two Freenove 2.8 inch boards (1 and 2 Jan 2027). Programs of ours stood in for the AI services, for Telegram and for the apps, with made-up keys.
In the Wi-Fi part the second board played the phone and your home network. Most of it ran on versions before the last corrections. The most
important of these were then checked on their own, all but the one named first under Not yet checked on a device. The Wi-Fi part has not changed since.

- **Start:** both modes start. One of 42 starts in Notifier mode ended in a crash, and the device started normally again by itself. That fault is known
  since v6.1.0; on v6.5.1 we saw none in 30.
- **An error inside the firmware** (memory refused in the middle of an answer) was caught each of four times: the chat got a line that says so, the
  device did not restart, and the next message was answered.
- **The update from v6.5.1 over Wi-Fi**, with one restart: settings, usage, rules, skills, reminder, quiet hours, people, networks, prices, routines and the
  chat were as before. It started from a test build of v6.5.1. The page said "Installed. The device checks it for about two minutes.", and after
  that "ok v6.6.0". A skill that waited had its number in `/skill list`.
- **Back to v6.5.1 by cable and forward again:** nothing we looked at was lost, and both ticks on an app's card were kept.
- **Approve with a tap:** a skill, a routine, a note, a download, a tool server and an action in an app each came as one message with a number, and were
  answered by tap, with `/ok` and with `/no`. A second tap, an old button, another person and a group got one line that says so, and nothing else
  happened. A tap made while the device was stopped was answered after its start. A routine and a file that had changed after their message were not run
  or sent, and you were asked again. 200 taps in a row did not stop the device.
- **Apps:** after a web page, a change in an app asked first, showed every value, and ran once after the yes. An app that was away did not keep the
  others from working, one that was restarted worked again with the next call, and seven apps worked side by side. An action of 5 seconds came
  back with its answer; for one of 25 seconds you read that it may have gone through. An approved action that a restart cut was named and not repeated.
  An app with a new address or new tools was approved again first, and the new address never got the old token.
- **Keys:** with a refused key as the only one, Home, Health, Settings and AI said so, and the box for the key was open. Adding and removing a Mistral key
  left Cumulo answering.
- **A conversation that was stuck** on one of the boards, with 209 messages since its last summary, was answered again at the first message, without
  `/clear`, and so were the 70 messages after it, with two `/compact` between them. A second one that was no longer summarized got its summary at the
  first message. The first one got none by itself until `/compact`: see Known limits.
- **At night** a message that nobody had asked for waited, `/ok` with its number brought it at once, and another Admin read that it goes to your chat and waits.
- **A Mistral key that was refused beside a Cumulo key that works:** the first search and the first voice note failed, the next ones went over Cumulo, and
  saving and finding a memory went over Cumulo at once. Abilities showed who does it. After a check with a good answer Mistral did it again.
- **Right after a restart** a tool of the app that stands last in the list worked in the first message, twice. **Safety** counted the action that was
  approved after a web page once, also after a restart. A skill of 4,300 bytes had its buttons under the last part.
- **A long text** of 200,000 bytes was read to its last part, with a stand-in for Cumulo.
- **The page:** eleven tabs without a script error, a search in this documentation, and a page of it read online in 3.8 seconds. In a browser on a
  computer, at the size of a phone, upright and on its side, each topic of Settings opened alone and led back, and no word was cut off. Two sounds
  were started at volume 0, so nobody heard them.
- **The setup network when your Wi-Fi goes away:** the phone first found it 18 to 20 seconds after the loss, later than on v6.5.0 (14 to 16 seconds). From
  then on it found it in 26 of 27 searches (v6.5.0: 7 to 11). The device was back on the Wi-Fi 13 to 24 seconds after the Wi-Fi returned.
- **A phone that stays on the setup network** and does nothing, or only checks by itself for internet as phones do, was never cut off. The device looked
  for your Wi-Fi 3 minutes after the phone had joined, then once a minute, and was back with its first look after the Wi-Fi had returned. The same
  after a restart without Wi-Fi.
- **Two saved networks, both away:** the setup network was found in 24 of 27 searches. With one of them on again, the device was back after 8 and 39 seconds.
- **A short loss of Wi-Fi:** after 4 seconds without it the device was back 9 seconds after the Wi-Fi returned, and its setup network showed for
  about 9 seconds. After 15 seconds in the middle of a long answer the whole answer still arrived; after 20 seconds too, 50 seconds after the loss.
- **After 12 minutes without Wi-Fi** the device looked once a minute and was back after 41 seconds.
- **Wi-Fi lost for 15 seconds while an update downloaded:** the update was not installed, the device ran on without a restart, and a later check offered it again.
- **The setup page in use** kept the device from looking for your Wi-Fi, as it should. It looked 3 minutes after the last use, and was back at once.
- **The first setup over that network:** the page loaded whole each time, a wrong Wi-Fi password was named after 30 seconds, and with the right one the
  page went on at the new address after 8.5 seconds. Then it offered both ways, Cumulo or your own keys.

### Not yet checked on a device

Computer tests cover these, but nobody has tried them on a device, on a running Virtual Nimbus or with a real service:

- an app's action with a dash, a dot or a capital letter in its name;
- the page while the Telegram bot is on, with the released build. A test build, which has less free memory, answered several times that the device was
  busy, and the page tried again by itself;
- an answer from a real AI service, and requests to OpenAI and Anthropic that offer only the reading tools of an app;
- the buttons with the real Telegram;
- the real apps, among them a sign-in to each of the nine services, on a device and on a Virtual Nimbus;
- an action of an app that takes about 20 seconds;
- a list in which two apps already have the same name;
- the page and the first setup on a real phone;
- the first setup to its end, which needs the key of an AI service;
- the loss of Wi-Fi with a hidden network;
- a long document with a real Cumulo key;
- on a Virtual Nimbus, the first messages with a real Cumulo key, and the move of one in use to this version.

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

## v6.5.1 - Spoken replies go on, and the Usage page shows what you spent

A small release. If your assistant speaks with your own OpenAI key, update before 6 January 2027. It also has two changes for your safety
(links in Telegram, lasting notes on a Virtual Nimbus) and cures faults of the web page that v6.4.2 and v6.5.0 have too. The update line the
device shows is docs/release-notes/v6.5.1.txt: "Spoken replies go on after 6 January, and links in Telegram no longer open by themselves".

- **Spoken replies go on after 6 January.**
  - **What was wrong:** on 6 January 2027 OpenAI ends the voices that every version up to v6.5.0 uses. The v6.5.0 entry below says that with
    your own OpenAI key the assistant then answers in text only. With this version that is no longer so.
  - **What is better:** with your own OpenAI key the assistant now speaks with a newer OpenAI model that stays. The voice you chose stays
    too. A Virtual Nimbus does the same once it runs this version.
  - **It costs more:** about $0.08 a minute with your own OpenAI key, where the old voices cost about $0.015. Mistral's voices cost about
    $0.016 a minute. You choose who speaks under Assistant > Abilities, which shows the prices.
  - **When a voice ends for good** and you have another key with a voice, that one takes over. You are told once who speaks now and what it
    costs, and the reply before that comes as text.
  - Over a Cumulo key the assistant asks Cumulo for its voice as before.
  - Voice notes you send are written down by a newer OpenAI model too (about $0.0045 a minute, before $0.003), when your own OpenAI key
    listens. The one used until now ends on 26 February 2027.
- **No link previews in Telegram.**
  - **What was wrong:** when a message from your assistant held a link, Telegram could open it by itself to show a preview. A harmful web
    page or mail the assistant had read could try to make it write private words into such a link, and they would then have reached a
    stranger without a tap from you. Every version up to v6.5.0 has this.
  - **What is better:** messages now ask Telegram for no preview, on a device and, once it runs this version, on a Virtual Nimbus. A link
    still works when you tap it, and whoever runs that address then reads what stands in it: look at a link you don't expect before you tap
    it. This closes one way out, not every one.
- **Lasting notes on a Virtual Nimbus.**
  - **What was wrong:** words from a web search, a download or another person's file could in some cases be taken for your own. The assistant
    could then keep them in a lasting note without asking you.
  - **What is better:** once your Virtual Nimbus runs this version, when the assistant reads such a text and writes a note in the same
    reply, the note waits for your yes. This closes one way in, not every one.
- **Costs on the Usage page.**
  - **What was wrong:** on a day with more than 12 models, some were counted together as "other models" at the price of the provider's most
    expensive one. The last 7 and 30 days, the cost chart and the curve under This month could show far more than was spent: in one test
    $14.69 instead of $0.90.
  - **What is better:** the device keeps with each day what its requests cost when they were made. A price you change later no longer changes
    those days.
  - **A model with no known price** counts at its provider's highest price, and one behind a paid custom endpoint at the highest of all. The
    page now says "up to" there. When the price becomes known, for example because you set it under Prices, the model's past days take that
    price, except where a day counted it among the "other models".
  - **Days from before the update** can still read too high, because on days with many models the device did not store which ones they were. The
    page then says "up to". These days also still follow a price you change. Both end when they are older than 30 days in the figures and 60 in
    the chart.
  - **A price you type right after opening Usage** stays in its field. Until now the device's answer could empty it.
- **The daily warning counts what was spent.** On a day with more than 12 models it now comes later than before, or not at all, because that
  day no longer reads too high. It can also come earlier than before: it waits for three times your usual day, and a usual day with many models
  no longer reads too high either. The limits that stop paid calls count as before.
- **First setup.**
  - The Directive step waits until the device has told the directive it has. Until now a quick tap on Save erased it, and "Revert to default"
    emptied the box.
  - A second key or Telegram token you type while the first is still checked stays in the box, and Next saves it once that check is over. Until
    now it disappeared when the check succeeded. A Next before that, on any step, says that the last save is still running and keeps what you
    typed.
  - When you choose another provider while a key is still being checked, and the first one rejects the key, Next sends it to the one you chose.
    Until now it sent nothing if you had already tapped Next during the check.
  - "Use this timezone" is sent once, and Next waits for its answer, so that you see it when the device refuses the timezone.
  - When you tap Back while a key is being saved, the page still checks the key. Until now it did not.
  - When you tap Back or Skip while a step is being saved, and the device then refuses it, the page says so on the step you are on, and
    the line stays there until you go on. Until now you did not learn of it. Next on the Voice step waits for the device's answer.
- **Fallback order lists** (Assistant > Models). The page drew both lists again every few seconds, and a tap in just that moment did nothing. They
  are drawn again only when something in them has changed.
- **Software update.** After an update over the USB cable the page still showed "installing usb" for about two minutes, although the new version
  was already running. It now says "Installed. The device checks it for about two minutes.", and "ok" with the version after that. For an
  update over Wi-Fi it says so since v6.5.0. When you ask the assistant in these two minutes, it is now told too that the new version runs and
  is still being checked, not that it is being installed.
- **Update over the USB cable.** When the device is busy for a moment, the update tool on your computer asks it again for up to 20 seconds. Until
  now it gave up at once.
- **Virtual Nimbus page.** An action on the page right after another one was sometimes refused as busy although nothing was running. That no
  longer happens. While a helper is still working, it can still be refused.
- **Who gets it by itself.** The same rule as v6.4.0: with automatic updates on, a device on v6.0.0 or later installs it by itself. Coming from
  v5.2.x or older, read the v6.4.0 and v6.0.0 entries first.

### Measured

- **Tests of the web page, on a computer:** 2,230 passed, 218 skipped (tests for the other screen size), none failed.
- **Other computer tests:** more than 8,600 passed, 1 skipped, none failed.
- **Free room for an update:** more than 383,000 B on the Freenove 2.8, 3.5 and 4.0 inch boards, more than 416,000 B on the Nimbus
  Classic. Our minimum is 300,000 B.
- **Internal memory the firmware takes for itself at the start:** unchanged in all four images.

### Known limits

The limits listed for v6.5.0 still hold, except the one about the cost of the last 30 days, cured here. New ones, or ones we found on the way:

- After a restart, "this month" can read higher than what was spent, and the monthly limit then stops too early, never too late: with more than
  8 models of one provider in a month, or, when a provider's month does not start on the 1st, with more than 12 models on a day. v6.5.0 does
  the same.
- This period and All time still count a provider's ninth and later models at its highest price.
- OpenAI's new voice model could say something else than the text it is given. It is told to read only, and it read all eight texts of our
  test word for word. A Virtual Nimbus compares what was said with the text, and sends the text when the two differ clearly. A device does
  not compare them: it only refuses a sound that broke off or is far too short for its text.
- Over your own OpenAI key a spoken reply comes only when all of its sound is made. On our board a reply of 1,200 letters, the longest one the
  speaker takes, was ready to play about 43 seconds after the device asked for it. One that needs more than 80 seconds, waiting and receiving
  together, is dropped. For a voice note the chat then says so.
- A device counts a spoken reply over your own OpenAI key by the length of its text, which comes out higher than the real cost, but lower for
  a text that is mostly digits. A Virtual Nimbus counts what OpenAI reports.

### Checked on a device

On one Freenove 2.8 inch board, on 1 January 2027. Programs on our computer stood in for the AI services and Telegram, with made-up keys and the
speaker at volume 0. Voice, the start in both modes and the updates were checked with the firmware of this release, voice in its test build. The
Usage page, the warning, Telegram and the setup steps were checked the same day with a test build made shortly before. Only the voice code and
the tool for the cable update have changed since.

- **Spoken replies with an own OpenAI key:** a short and a long reply arrived as voice notes. A text of 1,200 letters was ready about 43 seconds
  after the device asked for it, and played to its end without sound. A sound that broke off or was far too short was not sent, and the chat
  said so.
- **A voice that ends:** the first reply came as text, one message named Mistral's voice and its price, and the next reply was spoken by
  Mistral. Without another key the replies came as text.
- **Voice notes you send** were written down by the new model, and by the second one when the first was gone.
- **Usage page:** a day with more than 12 models cost what its answers cost, also after a restart. Days from before the update were kept, and
  the page said "up to" where it can read too high. A changed price left the days already counted as they were.
- **Daily warning:** none just below $5, one just above it, and no second one after three more messages and a restart.
- **Telegram:** every message asked for no link preview.
- **Setup page, opened on a board already set up:** the Directive step waited for the device's text, "Use this timezone" was sent once, and a
  refused voice setting was told on the next step.
- **Updates from v6.5.0:** once over Wi-Fi, from a test build of v6.5.0, and twice over the USB cable. Settings, chat and usage history were
  kept, and the page and the assistant's update status said that the new version was still being checked. Over the cable the device was busy
  at first. The tool asked again and went on.
- One start in Notifier mode, one in Orchestrator mode, and no crash in the whole round. The lowest free internal memory in the voice steps was
  11,028 B, while a long reply played.

### Not yet checked on a device

- The new voice with the real OpenAI service, and how it sounds on the speaker. From a computer, the real service made the sound of 1,200
  letters in about 18 seconds.
- A reply on the speaker that you ask the assistant for. The device refuses it at volume 0, so we played the sound through a test command.
- That the sound file an older version left behind is removed.
- A first setup on an empty device with this version, a second key typed while the first is still checked, and Back while a key is saved.
- The daily warning on a device whose usual day costs more than about $1.70.
- An update from the public release page, and one the device installs by itself.

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

## v6.5.0 - Pictures, web search and voice, and helpers that see your files

The update line the device shows is docs/release-notes/v6.5.0.txt: "Pictures, web search and voice, and helpers that see your files".
This version runs on devices and on Virtual Nimbus. A Virtual Nimbus does not take it by itself: we move each one, at a time its owner
agrees to.

- **Pictures, web search and voice.**
  - With only a Cumulo Nimbus key, the assistant now makes pictures, and voice works too. With an OpenAI key it also searches the web, with an
    Anthropic key it searches. Web search over a Cumulo key starts as soon as Cumulo opens it for your key; Assistant > Abilities shows whether
    it has.
  - Before a search over OpenAI, Anthropic or Cumulo, or a picture over Cumulo, costs something for the first time, the device tells you once: who
    does it and what it costs. It tells you again when somebody else starts to be paid, for example because you added a key.
  - A new page, **Assistant > Abilities**, shows web search, pictures, voice notes, spoken replies, photos and memory: who does it, what it
    costs, on or off. It takes the place of Tools. The voice settings moved there from Models.
  - The daily and monthly limits (on a Virtual Nimbus the monthly one) hold searches and pictures too.
  - What a helper costs over a Cumulo key is counted under the model that really ran it. Until now it could be counted 5 to 100 times too high
    and use up your monthly limit.
  - With a Cumulo, OpenAI, Anthropic or Mistral key, photos are read whichever model you pick, also one that can't see pictures.
  - Over a Cumulo key, a voice note, a spoken reply or a picture that takes too long is stopped in time, so that you don't pay for one nobody waits
    for any more.
- **Pictures work again.**
  - **What was wrong:** OpenAI ended the picture model that every version up to v6.4.2 uses, on 23 October 2026.
  - **What is better:** pictures are made with today's models. When a model ends, the device takes the next one. With your own OpenAI key they work
    again at once. One costs about $0.013, or about $0.05 in high quality, which the assistant can choose. Assistant > Abilities shows both prices.
- **Spoken replies after 6 January 2027.** OpenAI ends the voices Nimbus uses on that day. With your own OpenAI key the assistant
  then answers in text only; over a Cumulo key too, unless Cumulo offers another voice by then. To keep spoken replies, add a Mistral key and
  choose Mistral for them under Assistant > Abilities: it has voices of its own. Voice notes you send are heard as before.
- **Helpers get what the assistant hands them.**
  - **What was wrong:** a helper got only five kinds of text files. A photo, a PDF or a longer text did not reach it, and the assistant was
    told "started" all the same.
  - **What is better:** photos, PDFs and texts go along whole, up to 8 files at a time, when the service that runs the helper takes them. If the first
    service can't look at a photo or a PDF, the next one with a key that can gets the job. If something can't go along, the helper is not
    started, nothing is paid, and the assistant reads why.
  - A helper reads more of the chat, and one on Claude over a Cumulo key no longer stops after about 750 words.
- **What you send arrives.**
  - **Telegram:** a location, a contact or a poll reaches the assistant. It knows which message you reply to, a photo included, and the address
    behind a linked word. A video, a sticker or an audio file gets a clear answer that it can't be read; before, nothing came back.
  - **Web chat:** up to 10 pictures and files go with a message, and a long text arrives whole, up to 32 KB.
  - **Voice notes:** when one can't be heard, the reply says why. One sent while the device was off carries the time you sent it.
  - **Files:** any file name is taken. In the chat's folder a new file no longer replaces an older one of the same name.
- **A tool says what it did.**
  - When you set up a routine, the assistant says when its answer will really reach you, for example after quiet hours. No rule and no quiet
    hours hold a reminder back. On a device you can ask it to change quiet hours; on a Virtual Nimbus you do that on its page, under
    Assistant > Routines.
  - A helper's report you asked for arrives at once while you're there, also at night.
  - Several files in one answer all arrive, in order. When one can't be sent or fetched, the answer says why.
  - A search in your files reads each one to its end. What it could not read or did not get to, it names.
  - Pictures are made in the shape you ask for. In a PDF the device makes itself, arrows, check marks and comparison signs print.
  - On a device, a setting that isn't taken says why. A voice your provider doesn't have is refused, with the names it has.
  - A model that can't see photos gets the whole description of your photo, not only its first lines.
  - If one of your rules stops a routine, you're told once.
- **The web page.**
  - It fits a phone, upright and on its side: larger buttons and fields, no cut labels, no sideways scroll. The message box stays above the bar.
  - It says "saved", "approved" or "installed" only when the device has done it. When something is refused, it says why and keeps what you typed.
    A switch no longer shows "off" for a moment.
  - A chat message that could not be sent is back in the box with its photos, and has a "Send again" button. When only the answer got lost, the page
    says that too, so that you don't send and pay twice.
  - What deletes something, cuts a connection or makes somebody an Admin asks first and names it. "Clear conversation" is called
    "New Conversation" now, because the earlier one is kept.
  - When the device stops answering, one line on every screen says so and how old the figures are.
  - Headings and tables in an answer are drawn as such.
  - Safety no longer promises a check of messages with a Cumulo key alone. That check needs a Mistral key.
  - It opens faster after the first time: a browser keeps its program until the next update.
- **Your memory and photos.**
  - After an update from version 5, the assistant can look at photos from before the update again.
  - A conversation that was cleared before the update to version 6 could be back after it. It stays cleared. If your device already shows it again,
    clear it once more.
  - When a model takes only a few photos at a time, the assistant can look at an older photo again. It takes the place of an earlier one.
- **Virtual Nimbus.**
  - Once yours has been moved to this version, it runs version 6. Conversations, files, memories, keys and chats come along. Whoever had no model
    chosen keeps the one they had, with one exception: with your own Anthropic key the assistant now runs on Claude Sonnet 5.5 instead of Haiku
    5.5, which costs up to 20 times as much per token. To stay on Haiku, choose it under Assistant > Models. Helpers run on the provider's small
    model unless you chose one for them.
  - It makes pictures. One takes up to 90 seconds, and messages from other chats wait until it is done.
  - A person you approved no longer learns from the assistant whether a key is missing or what your account says; they read that the tool is not
    available right now.
  - It listens to voice notes of up to 4 MB and answers with voice if you want that. Pictures show in the chat, also many over a slow line.
  - Files of up to 2 MB can be sent from its page. A larger one is refused with a sentence that says so. One you attach while the assistant is
    answering waits for up to two minutes, and goes up when the answer is done. When only part of a message or a file arrives, nothing is done
    with it and the page says so; until now half of it could be taken for the whole.
  - At its monthly limit you can raise the limit under Usage. Until now there was nothing to raise it with.
  - Messages that wait behind a running answer are answered after a restart, once. If one can't be answered any more, its sender is told.
  - It can go back to its older version and forward again without losing part of the conversation.
- **What works differently, and you may not like:**
  - If you have an OpenAI or Anthropic key and never had web search, the assistant can search now (with a Cumulo key, once Cumulo opens it), and
    each search costs a little. You are told first, and you can switch it off under Assistant > Abilities.
  - With a model that takes a few photos at a time, an album can take more requests than before.
- **Who gets it by itself.** The same rule as v6.4.0: with automatic updates on, a device on v6.0.0 or later installs it by itself. Coming from
  v5.2.x or older, read the v6.4.0 and v6.0.0 entries first.

### Measured

- **Computer tests:** 8,615 passed, 1 skipped, none failed. The release tools' own tests: 2,743 passed, 4 skipped. The web page: 2,020 passed,
  218 skipped (tests for the other screen size). The hosted service: 7,279 checks in 80 programs. None failed.
- **Free room for an update:** more than 387,000 B on the Freenove 2.8, 3.5 and 4.0 inch boards, more than 420,000 B on the Nimbus
  Classic. Our minimum is 300,000 B.
- **Free internal memory,** on one Freenove 2.8 inch board: 32,768 to 32,880 B at rest in three readings (v6.4.1: 32,160 to 32,380 B). While three
  web pages load, the lowest was 11,188, 10,336 and 8,184 B in three runs (v6.4.1: 8,204 to 8,708 B).
- **Tried with real services:** from one board with its own keys, a web search ($0.016 at Anthropic, at most $0.027 at OpenAI) and, at OpenAI, a
  square picture in medium quality ($0.013), a wide one in high quality ($0.04), an 11-second voice note and a short spoken reply (under $0.01
  together). On a computer, a helper with a photo and one with a PDF ($0.002 for both, at each of the two). Nothing over a Cumulo key was tried
  with real services.
- **Cost after connector calls:** after an answer with ten or more connector calls, your next message no longer pays for the whole conversation
  again. Tried with Claude Haiku 5.5: it took 11,159 tokens from the service's memory, and 34 were new.

### Known limits

The limits listed for v6.4.1 and v6.4.2 still hold, except these, cured here: an older photo with a model that takes four photos at a time,
the notice that other AI services keep working when none can answer, the name field that is empty while the page loads, Refresh and Check on
the Connectors page that could take about three minutes, and the 3,400 B of memory that page kept.

New ones, or ones we found on the way:

- The assistant itself does not read PDFs yet. It says so, and a helper can read one (not at Mistral or your own endpoint).
- On a Virtual Nimbus, a file other than a picture sent over Telegram is not read. Attach it in the chat on its page instead.
- A call's very long text that was shortened in the conversation cannot be shown again word for word.
- A helper that runs on Cumulo, Z.ai or your own endpoint can't search the web. One that runs at OpenAI, Anthropic or Mistral can, also when web
  search is switched off under Assistant > Abilities.
- Your limits do not match your Cumulo credits exactly. Chat is counted at the provider's price, without Cumulo's surcharge, so credits fall
  faster than the limit says. A voice note is counted higher than it costs. A monthly limit in tokens or calls does not stop voice notes and
  spoken replies; a limit in dollars does.
- With only a Cumulo key and an OpenAI model, which is the default, nothing stands in when OpenAI can't answer. With a Claude, Mistral or Z.ai
  model, an OpenAI model stands in.
- When you correct a Telegram message after sending it, the assistant does not see the correction. Send it again.
- On a Virtual Nimbus, a daily or weekly routine that falls due while it restarts is left out that time, and nobody is told.
- On a Virtual Nimbus, a text and a photo sent one after the other always get two answers. A device waits about a second and a half for the
  second one and answers both at once.
- On the Usage page, the cost of the last 30 days can be too high, sometimes higher than the cost of all time: models that are counted together
  as "other models" are priced like the provider's most expensive one.

## v6.4.2 - Controls on the device's web page that did nothing work again

A small release for one fault of the web page. The update line the device shows is docs/release-notes/v6.4.2.txt: "Saving the device name,
timezone and day start on the web page works again". The earlier engine (v5.2.x) does not have this fault and gets no new release.

- **Controls that did nothing.**
  - **What was wrong:** since v6.0.0 an error in the page stopped it half way through setting itself up, and nothing told you. Everything
    after that point was dead, on every device:
    - Save for the device name (Home);
    - Save for the timezone, "Use this computer's timezone", Save for "Day starts at", and Sync now beside the device clock (Device >
      Mode & identity);
    - "Customize battery mode" opened an empty list (Device > Battery);
    - the Touch orientation switches (Device > Display) did not show on the screens they are for.
  - **What is better:** all of them work. If one part of the page fails, the others go on, and the error shows in the browser's console.
- **Copy buttons.** When you open the page by the device's address at home, "Copy code" for the Cloud link code and a tap on the device sign-in
  code copied nothing, and Copy beside the device's address was missing. They copy now. If the browser refuses, the page says so.
- **Right after the page opens.** About 20 switches, lists and buttons did nothing when you used them before the device's first answer, for
  example Display flip, Automatic updates and Voice replies. They are greyed out now until that answer is there. The two settings for wake-ups
  can be used at once.
- **After Restart, Power Off or a reset,** answers that still arrive no longer cause errors in the page.
- **Who gets it by itself.** The same rule as v6.4.1: with automatic updates on (they are off unless you turned them on), a device on v6.0.0
  up to v6.4.1 installs it by itself, whatever the model. `/update` or Install Update on the web page installs it too. Coming from v5.2.x or
  older, read the v6.4.0 and v6.0.0 entries first.

### Measured

- **Tests of the web page, on a computer:** two new tests open every screen in six states and press every control. All 109 cases passed. An
  earlier form of them, run on the page of v6.4.1, failed in 25 of 96 cases.
- **All tests of the web page:** 1,154 passed and 10 failed in one run on a very busy computer. Each of the 10 passed when it was run again.
- **Free room for an update:** 463,056 B on the Nimbus Classic, 429,808 B on the Freenove 2.8 inch board, 429,744 B on the 3.5 and 4.0 inch
  boards; our minimum is 300,000 B. The images are 112 to 128 B larger than those of v6.4.1.
- **Internal memory the firmware takes for itself at the start:** unchanged in all four images.

### Known limits

The limits listed for v6.4.1 still hold, except the one on hosted instances, which reads as below.

- **While the page loads,** about 7 seconds at home, the name field is empty and Save does nothing yet, because the page's script is still on its
  way. Wait until the name shows.
- **Hosted instances (Virtual Nimbus)** keep the version they run. New ones start with v5.2.1. The fault came with v6.0.0, so none of them has it.

### Checked on a device

On a Freenove 2.8 inch board (27 Dec), with the image of this release, written by cable over a test version of v6.4.1 without erasing:

- the settings, the routine and the safety entries were as before;
- the device name, the timezone and "Day starts at" were saved, and were still there after a reload and after a restart. Before the update,
  Save sent nothing for any of the three;
- Sync now was taken by the device, and the clock's badge says "synced". "Customize battery mode" showed its values: one was changed, was still
  there after a reload, and went back with Reset;
- the three Touch orientation switches show. We did not change them on the board;
- Copy beside the address and a tap on the device sign-in code copied;
- the page reported no error of its own. After Restart it filled in by itself, 7.9 seconds after the device answered again;
- three starts without a crash. The lowest free internal memory was 26,676 B.

### Not yet checked on a device

- a device with a key for an AI service;
- Notifier mode;
- the update over Wi-Fi to v6.4.2;
- pressing the Touch orientation switches, and "Copy code" for the Cloud link code.

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

## v6.4.1 - You read why no AI service could answer, and backups get your photos

A small release with fixes for what we found on 24 December. The update line the device shows is docs/release-notes/v6.4.1.txt: "When
no AI service can answer, you read why, and backups get your photos". The earlier engine (v5.2.x) gets no new release.

- **When no AI service can answer.**
  - **What was wrong:** the message named only the service that was asked last. It did not say why the others gave nothing, nor what
    was already done. After a refused key or an empty credit it came once, then a short line at most every ten minutes. Your messages
    in between got no reply at all.
  - **What is better:** one message says it for each of your services, and each message you send gets such an answer. For example:

    > There's a problem at the AI service (Z.ai) right now. Some of it was done before it stopped: ask "what changed?" before you send it
    > again. (ref A03-500)
    > No other service answered. Anthropic is at the monthly limit you set. Mistral gave no answer in time.
    > Already done: budget/week47.csv changed, a message sent.

  - What was done before a restart is named too, so you do not send the same thing twice.
  - A backup that cannot take a conversation of this length is named. Before, it was passed over without a word.
  - The device asks at most three services after the first one. Once it has waited three minutes for services that gave nothing, it asks no
    further one and says so.
  - The status card says when no other provider can answer either. It no longer says that a backup is answering while that backup is held
    off itself.
- **Photos.**
  - **What was wrong:** a model that takes images but has no entry of its own in the device got one line for each photo and no image, as
    your main model and as a backup. We saw it with GLM 5.4 at Mistral. The device goes by the provider's own list of models now.
  - When your message has photos, the backups that see photos are asked first.
  - If a backup answered without seeing every photo, the device says so itself: "Heads-up: a backup answered without seeing your photo.
    Ask again when the main AI service is back."
  - A photo that one service refused goes to the next one as an image. What a backup refused, your main model gets with your next message.
- **Answers while Telegram cannot be reached.**
  - **What was wrong:** the device tried for 5 to 20 seconds, then the answer was lost and nothing told you.
  - **What is better:** the answer waits and is sent once Telegram can be reached, in order and before the next one of that chat.
- **Connectors.**
  - **What was wrong:** the switch "Let answers from Mistral connectors go to the assistant's model when it runs on another provider" could
    jump back on the page while the device was busy.
  - **What is better:** it stays where you put it, and it holds at once, also for an answer that is just being written. If the device did not get
    your click, the page says so and shows the switch as the device has it.
  - Refresh and Check, pressed while the assistant writes, now show their result without a reload.
- **What works differently, and you may not like:** when a message has photos, a backup that sees them comes before one that you put higher in
  the order but that sees none. Messages without photos keep your order.
- **Who gets it by itself.** The same rule as v6.4.0: with automatic updates on, a device on v6.0.0 up to v6.4.0 installs it by itself,
  whatever the model. Coming from v5.2.x or older, read the v6.4.0 and v6.0.0 entries first.

### Measured

- **Computer tests:** 8,221 passed on our computer, 2 were skipped, none failed. The release tools' own tests and the hosted service's tests
  pass. The 1,055 tests of the web pages passed on the build before the last small fix, which changes no page.
- **Free room for an update:** about 430,000 B on the Freenove boards and 463,000 B on the Nimbus Classic; our minimum is 300,000 B.
- **Free internal memory at rest,** on one board: 32,160 to 32,380 B in three starts (v6.4.0: 32,076 to 32,508 B).
- **Lowest free internal memory while three web pages load,** on the same board: 8,204, 8,340 and 8,708 B in three runs (v6.4.0: 8,580 to
  9,792 B in ten runs, middle 9,200). So two of the three were a little under v6.4.0's lowest. Every page came up and nothing restarted. The board had
  more settings by then and stood about 1,100 B lower before the first page. Whether that explains all of it was not measured.

### Known limits

The limits listed for v6.4.0 still hold, except these, cured above: the answer lost while Telegram cannot be reached, the model without an
entry that gets no photos, and the message that names only the last service. Two are cured in part:

- **A backup that cannot hold the whole conversation is still passed over.** The message says so now.
- **A backup model that takes no images still does not see your photos.** It gets a line for each. The device tells you now.

New ones, or ones we found on the way:

- **An answer that waits for Telegram is lost when the device restarts.** The conversation has it, so ask for it again. The same happens in a long
  outage to the oldest ones, once more than twelve parts wait (a long answer has several).
- **While Telegram slows one chat down,** a helper's results for another chat still wait too. The assistant's answers there do not.
- **With a model that takes four photos at a time,** the assistant cannot look at an older photo again while four newer ones are in the
  conversation. It is told why. Send the photo again.
- **The message that no service answered can take minutes.** A service that stays silent is waited for up to two minutes. With a restart in
  the middle we saw the message about four minutes after it, almost one of them from our test set-up.
- **Refresh and Check on the Connectors page can take about three minutes.** The check needs more free memory than the device has while a page
  loads or an answer ends, and then it waits two minutes before it tries again. The result comes without a reload. Once the check did not start
  in the three minutes we watched, and a restart cured it. This release does not change that part, so v6.4.0 should do the same; we did not run it there.
- **The notice that a limit is reached** still says "The other AI services keep working." when none of them can answer. The status card has it right.
- **Opening the Connectors page keeps about 3,400 B of internal memory** until the next restart. More visits take no more. We do not know the cause yet.
- **Hosted instances (Virtual Nimbus)** stay on v5.2.1 and get none of this release.

### Checked on a device

On a Freenove 2.8 inch board (24 Dec), with the certificate check on, prepared answers in place of the AI services and a stand-in for Telegram. This
is the release without its last small fix, the one of the status card:

- an update by cable over v6.4.0: settings, limits, your own price, a routine and a switched-off connector kept; five starts in assistant
  mode and five in Notifier mode without a crash;
- the main service at its limit: a text went to the first backup in your order, a message with a photo to the backup that sees photos, as an
  image. The main service got the image too once it was free again;
- a backup that refused the image and answered without it: the line that says so came, and the main service got the image later;
- four services that failed in four ways: one message that named each. The same after a file was changed, and with a restart between the
  change and the failure: the message named the file;
- Telegram away for two minutes, once refusing and once silent, while parts of an answer waited: every part came once and in order, then the next
  answer. The device and its page answered all the time;
- the switch on the Connectors page, on and off three times, during a check and while an answer was written: it stayed where it was put. Refresh and
  Check during an answer showed their result without a reload, but late (see the known limits);
- three pages of the web app one after another, three times: every page came up, no restart.

With that last fix (25 Dec), on the same board:

- the update by cable from the build above: the routine and the conversation kept; three starts without a crash;
- the backup that had just answered held off, and every other service too: after 26 seconds the status card named all four and said that no
  other provider can answer. Until then the old line stood beside it;
- the same with one service still free, once OpenAI and once a custom endpoint: the card said that other providers answer, and the next
  message was answered by the free one;
- the message when all are held off named each of them, the custom endpoint as "Custom endpoint".

### Not yet checked on a device

- the update over Wi-Fi from v6.4.0 with the published files, and the way back to v6.4.0;
- anything with the real AI services, a real Mistral connector or a real Telegram chat;
- hold to talk with the microphone's own recording.

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

## v6.4.0 - Look-ups that stay in the conversation, and no more silence when a connector is down

The update line the device shows is docs/release-notes/v6.4.0.txt: "Look-ups stay in the conversation, and a connector that is
down no longer stops replies". Everything below is on the new engine (v6.x). The earlier engine (v5.2.x) gets no new release.

- **The assistant remembers what a connected service gave it.** When Claude or OpenAI looks something up through one of your
  connectors, the call and its result now stay in the conversation. Before, only the assistant's own words stayed, and when you asked
  "did you really look that up?" it took a true answer back. On a test board with Claude Haiku 5.5, v6.3.0 did that in 6 of 6
  follow-up questions, this version in 0 of 6. It is not gone altogether: see Known limits.
  - **A very long result no longer ends in "Something went wrong with the answer".** When an answer is longer than the device can
    hold (256 KB), the device shortens the connector's result and keeps the reply. The assistant is told how much is missing.
  - If the answer is too long even so, you read that, and that a connected service may already have done what you asked.
  - Your next message no longer makes the AI service fetch the same long text again. On a test board a greeting after a result of 284 KB
    cost 0.08 USD with a build from the day before, and less than a hundredth of a cent now.
  - **A long look-up no longer shortens the conversation.** Its size was counted as the size of your conversation, so the device summed up
    older messages too early. On a test board the next request held 9 of 16 earlier messages whole with v6.3.0, and all 16 now.
  - An answer that was cut off after a connector had worked goes on from what the connector found.
- **A connector that cannot be reached no longer takes the assistant away.** Up to v6.3.0, Claude refused every message while such a
  connector was switched on. Now the device asks again without it, and you get your answer.
  - It tries the connector again at your next message. If it still fails, you read once which one it is and where to check it. After
    that it is tried about every 30 minutes, and you read when it works again.
  - You hear of the same connector at most every two hours, and three times a day. After you change its address or token you hear at once.
- **Helpers.**
  - **The assistant reads much more of a helper's report:** up to 17 KB when one report comes alone and you use your own key for Claude,
    OpenAI, Z.ai or Mistral Large 4. Through a Cumulo key it is about 8 KB, whatever the model. Before, it was 3.5 KB. (With the
    default conversation size.) Reports that come together share the room. Several long reports no longer stop a conversation.
  - **Each helper's result is told once,** also when the device restarts while the assistant is working on the report. After two
    restarts in a row v6.3.0 never told it. Only a restart at the very moment of sending can bring a result twice.
  - **While Telegram cannot be reached, a finished helper's findings wait** and are sent once it is back, also after a restart, as the
    helper wrote them. On a test board with ten minutes without Telegram they came once, about a minute after it was back. With
    v6.3.0 they had not come 100 seconds after. The answer to your own message does not wait: see Known limits.
  - When the assistant has nothing to say about a report, you now get the findings as they are. Before, you could get nothing.
  - **A helper no longer takes your order to start it for its own task, or far less often.** Before, a helper could report "I can't start
    a helper" beside its result. On a test board with Claude Haiku 5.5: 0 of 8 helpers now, 4 of 4 with v6.3.0. With other orders it
    still came once in 14.
  - A connector you add, change or remove now reaches your next helper on Claude. A helper never runs with one you removed.
  - After a helper could not start, your next order runs at once. Before, it could be refused. You read about the failed start once.
  - After a restart, a report still names the files its helper made. The names have room for 199 characters; the last ones can be missing.
  - A helper on Claude whose set-up was archived in the Anthropic console starts at once. Before, the first one failed.
- **Cost.**
  - **A helper's report no longer makes the AI service store your whole conversation again,** when it comes within the few minutes that the
    service remembers it. On a test board with Claude Sonnet 5.5 the report took 7,607 tokens from the service's memory and stored 207.
    In an earlier round v6.3.0 took none and stored 9,648. The next message was as cheap. For a conversation of 74,000 tokens that
    is about 0.01 USD each time, not 0.20 (computed).
  - The same now holds for a wake-up or a reminder that the assistant answers in the chat, and for a file you upload in between.
  - **Requests that got no answer are now counted** in your usage and toward your limits, with an estimate on the high side. **You can
    therefore reach a limit a little earlier than before.** A bad connection no longer uses up a routine's daily tokens or switches it off.
  - A helper the device had to give up is counted once, not twice. When its real bill is lower than the estimate, the estimate stays.
  - A long request that got no answer is counted at the price of a long one.
- **Notes and approvals.**
  - When a note in another person's chat waits for your approval, you get one line about it, outside your quiet hours. The assistant there
    says that it is approved on your Rules page.
  - A note you save yourself no longer stays on the list of waiting notes.
  - When something is refused because text from outside is in the conversation, the assistant can say what helps: ask again in a new message.
- **Smaller fixes.**
  - A long chat with many long web or connector results could end in "The device was overloaded and stopped (ref M01)" at every message.
    We found this in tests, not on a device.
  - After a restart in the middle of an answer that had used a Mistral connector, the assistant could miss the results of its other tools.
  - A routine whose answer is too long for the device counts as failed, with its reason.
  - Words before and after a connector's look-up no longer run together.
  - After a long conversation is summed up, the assistant still knows that one of its answers stopped at a limit.
  - After a long conversation is summed up, the assistant finds what you told it earlier also when very many helper reports about the
    same thing came after it. Before, they could keep your own words from coming back.
  - While Telegram cannot be reached, the memory card's archive waits longer between tries and keeps more of the waiting photos.
  - Hold to talk no longer waits while the device asks after a running helper.
- **What works differently, and you may not like:**
  - **What a connector answered is now kept on the memory card** with the rest of the conversation. Only the AI service that ran the
    connector is sent the result again. If you switch to another company's model, it sees that there was a call and what was asked, not the result.
  - In a turn that nobody wrote (a helper's report, a wake-up, a reminder) a change to a note is refused at once. It no longer waits
    for your approval. Ask for it in a message.
  - A wake-up or a reminder in the chat now thinks as thoroughly as for your own message, which can cost about a third of a cent more with
    Sonnet 5.5 (an estimate). It can also set its next wake-up by itself, at most three in a row until you write.
  - A wake-up or a routine that was set for another person's chat after text from outside no longer uses your connectors.
- **Who gets it by itself.** Only with automatic updates on; they are off unless you turned them on. `/update` or the web
  page's Install Update installs it on any model.
  - **On v6.0.0 up to v6.3.0:** installs by itself, whatever the model.
  - **On v5.2.x:** installs by itself only when the model that answers, and the main model of every other provider with a key,
    is Claude Sonnet 5.5 on an Anthropic key. This step moves the device to the new engine, and the way back is a USB cable:
    read the v6.0.0 entry first.
  - **On the v5.9.0 test version:** held by the same rule. It already runs the new engine and stays on it. Install v6.4.0 by hand
    if it does not come.
  - **On v5.1.2 or older:** the device does not know that rule and installs it by itself.

### Measured

All with the device's certificate check on, on Freenove 2.8 inch test boards, on builds of single parts of this release (23 and 24 Dec),
unless a line says that it is this release put together.

- **Following up on a look-up,** Claude Haiku 5.5, three chats with two follow-up questions each: a true answer taken back in 6 of 6 with
  v6.3.0, in 0 of 6 now, and in 0 of 6 in a second round.
- **Long results,** prepared answers of about 300 KB in the form of Claude and of OpenAI: the reply arrived each time; v6.3.0 lost it each time. One
  real result of 284 KB with Haiku 5.5: the reply after 11.9 seconds, for 0.08 USD.
- **The provider's own token counts:** 20 report turns, 6 wake-ups and 19 messages after them, with Sonnet 5.5, Haiku 5.5 and gpt-5.6-luna.
  Every one took the earlier conversation from the service's memory, and none stored 1,500 tokens or more. On this release put
  together, with Sonnet 5.5: a report turn took all 7,900 tokens of the request before from there and stored 155. With OpenAI's real
  service this was not repeated on it.
- **Reply times,** this release put together, three texts on Telegram with Sonnet 5.5: 3.8 to 4.2 seconds, middle 4.1 (v6.3.0: 4.2 to
  4.9, middle 4.4). Nothing was changed on purpose to make replies faster. With gpt-5.6-luna: not measured.
- **Computer tests:** 8,174 passed on our computer, 2 were skipped, none failed. On GitHub's Linux 8,173 passed and 1 failed: the test
  itself was at fault there, not the device's code, and is corrected. The release tools' own tests and the hosted service's tests pass.
- **Free room for an update:** 441,584 B on the Freenove 3.5 and 4.0 inch boards, 441,648 B on the 2.8 inch, 474,864 B on the
  Nimbus Classic; our minimum is 300,000 B.
- **Lowest free internal memory while three web pages load,** this release put together, on one board with a filled memory card (so
  not to be compared with the figures of earlier entries): v6.3.0 went down to 5,132 B in ten runs, middle 9,168 B. This version stayed between 8,772 and 9,636 B in the
  first five runs under the same conditions. In earlier runs under other conditions it went down to 4,252 and 5,208 B, and once to 1,012 B.
  We have not seen a value that low on v6.3.0, and we do not know its cause. No restart in the first 30 runs of the two versions.
  At rest this version has about 430 B less free than v6.3.0.
- **Answer quality** was not measured for this release (last measured for v6.0.0).

### Known limits

The limits listed for v6.3.0 still hold, except four that are cured above: the connector that stops every reply, the connector that does not
reach helpers, the report that stores the conversation twice, and the cut after 3,500 characters.

- **An answer can be lost while Telegram cannot be reached.** The device tries to send it for 5 to 20 seconds and then gives up, and
  nothing tells you. The conversation has the answer, so ask for it again. This is older than this release; v6.3.0 does the same on a test board.
- **When the main AI services are unavailable, there may be no answer although a backup is set up.** A backup that cannot hold the whole
  conversation is passed over, and the message you get does not say so. This is older than this release and was seen on a device in use.
- **A backup model that takes no images does not see your photos.** The assistant gets only a line for each photo. The device does not
  tell you when a backup answered because a service was down for a moment; the Usage page shows it.
- **A model the device has no entry for gets no photos,** although its service says that it takes them, as your main model and as a backup. We
  saw it with GLM 5.4 at Mistral.
- **When every AI service fails, the message names only the last one.** It does not say what was already saved before.
- **Opening several pages of the web app at once can bring the device short of memory for a moment,** as in v6.3.0. A page may then load
  slowly or need a second try.
- **After an answer with ten or more connector calls,** Claude's service stores the whole conversation anew at your next message: about
  0.15 to 0.25 USD for 60,000 to 100,000 tokens with Sonnet 5.5 (computed), once for each such answer.
- **The assistant can still doubt a true answer.** With Haiku 5.5 it wrongly corrected itself in 2 of 18 follow-up questions, once
  after a restart and once after a long result.
- **What is cut from a very long result is gone.** Ask for a smaller part, such as one page. Reading a very long result also costs
  money: about 0.08 USD for 284 KB with Haiku 5.5, which is five times dearer above 100,000 tokens.
- **A connector that the AI service runs itself** (mail or a calendar on Claude or OpenAI) still makes a helper's report store the whole conversation
  once. Your next message after it no longer does.
- **When a connector goes or comes back,** the AI service stores the conversation anew: about 0.25 USD for 100,000 tokens with Sonnet 5.5 (computed).
- **With several connectors, the good ones can be missing** for one or a few messages after one fails. After a new sign-in it can
  take up to 30 minutes until a connector is tried again; docs/connectors.md says how to have it tried at once. The line that names the
  one that is down can come a message later than with a single connector.
- **A helper on OpenAI whose connector cannot be reached** may still fail.
- **After several long reports, the next ones are shown shorter,** down to 3.5 KB, until the conversation is summed up. The saved file has all of it.
- **Claude through a Cumulo key with a helper's report at every message:** the conversation is summed up at nearly every message, as before
  (found in a simulation).
- **The assistant can say that a helper's report "may have been cut off" although it is whole.** A file without a last line break
  is taken for a cut one. We saw that once with Haiku 5.5.
- **A routine that starts a helper may stay silent about its result.** That is meant for "tell me only when something changed". If the model
  says nothing by mistake, you do not hear of it. We saw that once in twelve reports with gpt-5.6-luna.
- **Findings longer than one message:** if the device restarts while the later parts wait for Telegram, those parts are not sent.
  The saved file and the conversation have them.
- **One photo alone, when Telegram goes away right after it for more than about 70 seconds,** is still not saved to the memory card.
- **A reminder or a message to another person, looked up in the same step,** is still refused. The assistant can now say what helps.
- **Going back to v6.3.0** lost nothing we know of on a test board: the chat went on, a helper's report was there whole, and older
  photos opened. A connector's result stands there as a line that says it was removed.
- **Hosted instances (Virtual Nimbus)** stay on v5.2.1 and get none of this release.

### Checked on a device

On two Freenove 2.8 inch boards (24 Dec), this release put together:

- a new board, and updates by cable over v6.3.0 and v6.0.1: settings, limits, your own price, a routine and conversations kept;
  fifteen starts in assistant mode and ten in Notifier mode without a crash. After one restart by cable the web page answered only after 155 seconds; we
  do not know why;
- back to v6.3.0 and forward again;
- a real helper with Haiku 5.5: its report of 11,849 B reached the assistant whole, and the total was right. The assistant stood by a
  real look-up when asked about it;
- with prepared answers: a long report beside a connector's result of 300 KB in one chat; a helper that ends while Telegram is away for two
  minutes; two restarts while the assistant works on the reports of two helpers. Each result was told once;
- a connector that cannot be reached, alone and beside a working one: every message was answered;
- three pages of the web app opened one after another, with a filled memory card, beside v6.3.0. Every page came
  up in the end; what the device cannot answer at that moment, the page asks for again. The lowest free internal memory was
  1,012 B, once, cause not known; with v6.3.0 it was 5,132 B. More under Measured.

On a build with every part but the last small fixes (24 Dec), beside v6.3.0, with prepared answers and a stand-in for Telegram:

- a helper's report of 16,000 B: the assistant got all of it, also of two that came together. In the size that goes through a Cumulo key it
  got about 8,000 B of one and 4,000 B of each of two. v6.3.0 gave it about 3,500 B each time;
- a long report at each of six messages: the first three whole, the next ones shorter, none lost, no summary;
- ten minutes without Telegram while a helper ends, also with a restart in the middle: the findings came once;
- one restart and two restarts while the assistant works on a report: told once;
- hold to talk while a helper runs, with a recorded clip in the place of the microphone: what was said reached
  the assistant before the device's next look at the helper;
- three photos and then five minutes without Telegram: all three were saved to the card. v6.3.0 gave up after 23 seconds;
- a connector's result of 300 KB, and what your next message says of the missing part.

On builds of single parts (23 and 24 Dec), with the certificate check on:

- a connector that cannot be reached, on Claude and on OpenAI, alone and beside a working one, after a restart and when it
  came back. The half hour was real; the two hours came from a test clock;
- a connector added, changed, switched off and removed, with nine helpers on Claude in turn;
- an answer of 300 KB, 40 results of 8 KB, 70 results of 4 KB, and an answer that broke off at 290 KB: no restart;
- Claude, OpenAI and Claude again in one chat after a look-up: OpenAI's model was sent none of the result;
- a helper that could not start and the same order again, three times;
- a note from another person's chat, a note saved while it waited, and a helper's two files after a restart (with prepared answers).

### Not yet checked on a device

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

- the first start over v6.1.0, v5.2.1 and v5.9.0;
- a connector that is tried again after a real half hour and works at that try;
- an answer that is cut off after a connector had worked;
- a Claude helper whose set-up was archived;
- hold to talk with the microphone's own recording;
- helpers and reports with OpenAI's real service on this release put together;
- anything through a real Telegram chat, a board without a memory card, and a light ring's brightness.

## v6.3.0 - Faster replies, better reports from helpers, and several safety fixes

The update line the device shows is docs/release-notes/v6.3.0.txt: "Faster replies, better reports from helpers, and
several safety fixes". Everything below is on the new engine (v6.x). No new release of the earlier engine (v5.2.x)
follows.

- **Replies come sooner.** On a test board, with the device's certificate check on:

  | From your message to the reply | v6.2.0 | v6.3.0 |
  |---|---|---|
  | Telegram, Claude Sonnet 5.5 | 5.7 s | 4.5 s |
  | Telegram, OpenAI's gpt-5.6-luna | 5.5 s | 3.7 s |
  | Web page, Claude Sonnet 5.5 | 4.0 s | 2.3 s |
  | Web page, gpt-5.6-luna | 3.7 s | 1.9 s |
  | One photo on Telegram, Sonnet 5.5 | 7.7 s | 6.1 s |
  | Three photos in an album, Sonnet 5.5 | 11.9 s | 10.7 s |

  The v6.2.0 column is the same build with the new way of connecting switched off, not v6.2.0 itself.

  - The device now remembers a checked connection to an AI service for up to an hour, and the next one starts from it. That
    saves about 1.5 seconds each time. The first message after a restart, and one about every hour, is as slow as before.
  - Telegram's own servers almost never allow this, so connections to Telegram take as long as before.
  - The web page asks for its reply every half second, not every 1.5 seconds. That comes on top of the figures above: you see a
    reply about half a second sooner still (computed).
  - After a reply from Claude, the device is ready for your next message about 1.5 seconds sooner (6.7 seconds after your message,
    not 8.2, on a test board). Counted from the reply it is 2.0 seconds, not 3.7. The check it
    makes after each reply now starts from the remembered connection too.
  - After a reply from gpt-5.6-luna, the device is ready for your next Telegram message a little sooner (4.8 seconds
    after your message, not 5.0). Counted from the reply it is 0.5 seconds, not 1.1.
  - About half of the photo albums on Telegram are answered up to half a second sooner. The others gain nothing.
- **Security: Telegram's certificate check comes back when you switch it on.** Up to v6.2.0, if you had switched off "Validate
  provider TLS certificates" and then on again, the connection that waits for Telegram messages stayed unchecked until the
  next restart. Somebody in control of your network could have read the bot's token and your messages, or sent the device
  false ones. Now it follows the setting within about half a minute. If you never switched the check off, you were not
  affected.
- **A helper's report usually comes within seconds of its end:** on a test board with prepared answers, about 3 to 7 seconds for
  one helper, and about 13 with four at once. When a report names a file that never arrives, it takes about 45 seconds. Before,
  the device noticed the end up to 20 seconds late (computed), and with four helpers up to two minutes after the first one was
  done (computed).
  - **Fixed: a report that was lost.** When a connector did not answer once, a helper on Claude was reported as failed and its
    answer was thrown away. Now the answer counts, and says that a tool server could not be used.
  - **Fixed: the notes instead of the report.** Of a long result the assistant often read only the helper's first notes. It now
    reads the report first, and the lines at the end, for example that a file is missing. It still reads about 3,500 characters
    of each result; the rest is in the saved file.
  - Files a helper makes are no longer missed when its last message does not name them, or when a second one comes a moment
    later.
  - A helper that was stopped at its provider no longer holds up the others. A very long run (over 1,000 steps) is seen to end.
  - When the device restarted while a helper's report was being answered, nobody heard of it until the next message. Now it
    is answered after the start.
  - After a restart, a helper's result that came together with an already reported one is no longer left out.
  - While a helper runs, a message you send right after a reply can be picked up a little sooner. At other moments it
    can be later: see Known limits.
- **What came from outside stays marked when it goes to another person's chat.** Say you forward a message, or the assistant
  has read a web page or your mail, and you then have it pass something on to somebody else. In that person's chat the
  assistant now treats it as information, not as orders.
  - **It counts for everything the assistant passes on from a chat that still holds such content,** your own words
    included. `/clear` ends that.
  - **This also holds you back a little:** a note asked for there right after it is not saved at once. It waits for your
    approval, or for that person's own plain yes in the next message. A routine you set up there from such a text runs under the same rules every
    time. Between your own chats nothing changes.
- **A routine stops at your spending limit.** Before, one that was already running went on to its own limit of 0.25 USD. Now it
  stops, and you are told which routine and which limit. That run is not finished later; the routine runs again at its next
  time.
- **Smaller fixes.**
  - A restart at the wrong moment could leave a chat that no longer started ("The assistant couldn't start this conversation").
    Such a chat starts again with this version. If the answer that the restart cut was empty, you read that the reply was
    lost.
  - When the model used a tool and then ended with line breaks alone, you got no reply. Now you get what it wrote before.
    The check of a reply now reads those words too.
  - A chat you remove while its voice message is being turned into text gets nothing more, not even its own words back.
  - In another person's chat the assistant is no longer told that making pictures needs an OpenAI key.
  - A helper that finished while the Wi-Fi was away for a quarter of an hour is no longer given up.
  - After 50 days without a restart, helpers start and end as before.
  - After a restart, the first replies are already priced with the last price list the device fetched, not only those
    after two minutes.
  - Photos and files of a chat you removed are no longer downloaded for the archive.
  - The assistant no longer takes another person's photo for one of yours, and finds a file again that a helper made for you.
- **Prepared, but not on: photo copies through a Cumulo key.** The device can now have a photo kept once at Cumulo instead of
  sending it with each reply. **Cumulo does not accept this yet, so nothing changes for you:** photos go with each reply as
  before.
  - Once a day, and after a restart or a new key, the device offers one photo after a reply to see whether Cumulo takes it. Cumulo
    turns it away.
  - When Cumulo switches it on for your account, the device starts by itself, with no new firmware. What such a copy is and when
    it is deleted is in docs/people-and-privacy.md.
- **Who gets it by itself.** Only with automatic updates on; they are off unless you turned them on. `/update` or the web
  page's Install Update installs it on any model.
  - **On v6.0.0 up to v6.2.0:** installs by itself, whatever the model.
  - **On v5.2.x:** installs by itself only when the model that answers, and the main model of every other provider with a key,
    is Claude Sonnet 5.5 on an Anthropic key. This step moves the device to the new engine, and the way back is a USB cable:
    read the v6.0.0 entry first.
  - **On the v5.9.0 test version:** held by the same rule. It already runs the new engine and stays on it. Install v6.3.0 by hand
    if it does not come.
  - **On v5.1.2 or older:** the device does not know that rule and installs it by itself.

### Measured

- **Reply times:** middle value of five short texts, five single photos (82 KB) and three albums, with the real AI services and
  Telegram's stand-in, so Telegram's own delay comes on top. For the web page a script asked every 0.4 seconds.
- **The release's own code, measured again (23 Dec, five short texts each):** Telegram 4.4 seconds with Sonnet 5.5 and 4.0 with
  gpt-5.6-luna, the web page 2.1 and 2.0. That is within about 0.3 seconds of the table. The times until the device is ready for your
  next message come from this round, on Telegram, and are compared with an earlier build of this release, not with v6.2.0. The times
  counted from the reply come from a second round for the new code (three texts with Sonnet, five with gpt-5.6-luna): in the first
  one our stand-in for Telegram had held the new code up by about 0.2 seconds.
- **One connection to Anthropic or OpenAI:** about 1.55 seconds with a full check, about 0.03 when it starts from the last one.
  To Telegram: about 0.65.
- **Computer tests (23 Dec, the release's code):** more than 7,800 tests, none failed. The release tools' own tests and the hosted
  service's tests pass.
- **Free room for an update:** 471,408 B on the Freenove 3.5 and 4.0 inch boards, 471,488 B on the 2.8 inch, 504,944 B on the
  Nimbus Classic; our minimum is 300,000 B.
- **Lowest free internal memory while three web pages load,** five runs: 9.4 to 14.3 KB, middle 12.3 (v6.2.0: 12.0), no crash.
- **Answer quality** was not measured for this release (last measured for v6.0.0).

### Known limits

The limits listed for v6.2.0 still hold, except three that are fixed above: the certificate check, the removed chat's voice
message, and the guess about a key.

- **Somebody who watches your network** can now tell for up to an hour that connections to one service come from the same
  device. They cannot read them. A restart or another Wi-Fi network ends it.
- **While a helper runs, the device asks for it much more often:** about 23 times a minute in the first two minutes, then 9, and 4
  after ten minutes (before: 3). It costs no money, but a Telegram message you send meanwhile may be read up to 1.5 seconds later (computed).
- **The device does not notice when a server's certificate is past its date,** in this and every earlier release. It still
  checks who issued the certificate, the server's name and the signatures, so a server that never had a valid certificate for
  that name is refused.
- **A connector is always connected to afresh.** So are updates, web pages the assistant opens, and hold to talk.
- **A helper's report makes the AI service store your whole conversation again, twice:** once for the report, and once for your
  next message after it. With Claude that is about 0.20 USD each time for a long conversation of 74,000 tokens, as before
  (measured in short conversations; the amount for a long one is computed).
- **A connector on Claude whose server cannot be reached stops every reply.** While it is switched on, Claude refuses each
  message, and the device does not tell you which connector it is. Switch the connector off or remove it.
- **A connector you add, change or remove does not reach helpers on Claude** that the device has set up before.
- **In Notifier mode the device can crash once at a start** and then starts normally by itself: 2 of 53 starts on a test board
  with this version, 1 of 50 with v6.0.0, none of 35 with v6.2.0. You see the screen start twice. The assistant's
  mode has not shown it.
- **When you ask for a reminder or a message to another person and the assistant looks something up in the same step,** the device
  refuses it, because that text came from outside, as before. Write the words for the other person yourself, or ask again without
  looking it up.
- **A long result is still cut** to about 3,500 characters for the assistant. When a report is spread over several messages, its
  beginning can be missing there; the saved file has it.
- **Files a helper made for you before this update** are not among your recent files. The assistant finds them when it lists your
  files.
- **Going back to v6.2.0** loses nothing we know of (not tried); replies are slower again.
- **Hosted instances (Virtual Nimbus)** stay on v5.2.1 and get none of this release.

### Checked on a device

On two Freenove 2.8 inch boards (23 Dec), this release put together:

- a new board, and updates by cable over v6.2.0 and v6.0.1: settings, limits, your own price and conversations kept, and fifteen
  starts in assistant mode without a crash;
- after publishing, the update over Wi-Fi from v6.2.0 to v6.3.0: up on the new version 80 seconds after the install was asked for,
  and marked good after 199. Settings, conversations, your own price and the price file were kept, five starts followed without a
  crash, a second check said "up-to-date", and the bytes in the flash are the published ones;
- the certificate check switched on while Telegram's connection is open, also right after a reply: a false server got nothing more;
- after a forwarded message and after a web page: your own next order went through at once. After you passed a forwarded message on, a
  note in the other person's chat waited; when that person asked for it again, it was saved;
- 340 messages to Telegram, each the first on its connection, so none can be sent twice that way;
- the power cut while a helper's report is answered, once and twice: one report at most, and no third try;
- a routine at your limit, a removed chat's photos, and the prices at the start;
- a Cumulo key with photo copies off: no copy before a reply, one refused offer, and each photo answered;
- helpers with prepared answers: long results, reports in several messages, and the open connection to Telegram after a reply;
- a real helper on Claude with a connector whose server could not be reached: its answer arrived, with a note about the tool server;
- a real helper's PDF, uploaded again after a restart when asked for;
- pictures in another person's chat while OpenAI refuses: no word of a key or a credit in three answers.

On builds of single parts (22 and 23 Dec), with the certificate check on:

- the times above; the connections to the real Anthropic, OpenAI and Telegram servers, also after an hour;
- a server that no longer knows the old connection: the reply came as always;
- a voice message of a chat removed meanwhile, six of six;
- a reply whose confirmation got lost arrived twice at most.

### Not yet checked on a device

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

- the first start over v6.1.0, v5.2.1 and v5.9.0;
- a chat that no longer started, and a reply of line breaks alone;
- photo copies through Cumulo when it accepts them, and what Cumulo's own servers answer today;
- anything through a real Telegram chat; Telegram's real servers only refused our made-up token;
- a board without a memory card, and a light ring's brightness.

## v6.2.0 - Faster replies, more photos with OpenAI, and forwarded messages that cannot give orders

The update line the device shows is docs/release-notes/v6.2.0.txt: "Faster replies, more photos with OpenAI, clearer
albums, and safer forwarded messages". Everything below is on the new engine (v6.x). No new release of the earlier
engine (v5.2.x) follows.

- **Replies come sooner.** A short text on Telegram is answered in about 5.7 seconds with Claude Sonnet 5.5 and in about 5.5
  with OpenAI's gpt-5.6-luna. On the web page the reply is ready after about 4 seconds and 3.7. Measured on a test board with
  the real AI services and a stand-in for Telegram, so Telegram's own delay comes on top.
  - **Correction (22 Dec):** this entry first gave 5.1 and 4.7 seconds, and 3 and 2.5 on the web page. Those were measured with
    the device's certificate check switched off. With it on, as on your device, each new connection to Anthropic or OpenAI
    takes about 0.9 seconds longer.
  - The comparison with v6.1.0 was measured with the check off on both sides: 14 seconds against 5.1 with Claude, 10 against
    4.7 with OpenAI, and on the web page 9 against 3 and 5 against 2.5. v6.1.0 was not measured with the check on. It connects
    to the AI service as often before a reply, or once more with a Claude model, so it is slowed at least as much.
  - The device now waits 1.5 seconds for more after a text, not 6. **A photo sent later than that gets a reply of its own.**
    That reply knows the text. For one reply, send the photo with the text as its caption.
  - The reply goes out before the device writes down its cost and, with a Claude model, before it checks the reply. If the
    check finds that the reply claims something the device did not do, a second message says so a few seconds later.
  - A helper's result, and "Turn anatomy" on the web page, no longer wait up to 30 seconds for Telegram.
  - Several messages sent while the assistant is busy get one "Got it", not one each.
  - After a restart the device no longer says a message was lost when its reply had already gone out.
- **Photos are answered much sooner.** On a test board one photo was answered in 6.6 to 6.9 seconds, three in 11.3
  to 11.8, and five large ones in 21 to 24. A build without this change took about 15, 32 and more than a minute (v6.1.0
  itself was not timed). Voice notes and files take the same quicker way. All of this was measured with the certificate check
  off. With it on, as it is unless you switched it off, one photo took 7.7 seconds and three took 11.9 with Claude Sonnet 5.5
  (measured later, on a build that connects the same way). gpt-5.6-luna and the five large ones were not measured with it on: add
  about a second, and about three for the five large ones (computed).
  - The device fetches a photo, file or voice note while it waits for more, and "typing" shows as soon as one arrives.
  - One on its own waits 1.5 seconds for more, not 3. **Single photos sent more than 1.5 seconds apart are no longer answered
    together:** the first gets its own reply, and what arrives while the assistant is answering is taken together in the
    next. The same goes for a text sent after a photo. For one reply, send an album, or write the text as the caption.
  - The Telegram archive saves its copy after the reply. Until then, a second or two, its line says "not saved yet".
  - If the device is short of memory, it says so and does not take the photo: try again in a minute.
- **With an Anthropic key, a photo's copy is uploaded after the reply.** Before, you waited for it: about 2 seconds for one
  photo and 4 for an album of four, measured on a test board. A message you send before the copies are made carries the
  photos again and is slower. Of new photos over 600 KB together, the part above that is still uploaded first.
- **More earlier photos with an OpenAI key.** The assistant now sees up to 20 earlier photos of a chat with each reply, and up
  to 30 while you keep chatting. v6.1.0 sent at most 6.
  - Up to 400 KB of photos go with each reply, as before. Above that, each photo is uploaded once to your own OpenAI project
    and only named after that.
  - The rules are those for Anthropic: a copy is kept until the photo leaves the conversation, at most 30 days, and
    `/clear` deletes it. OpenAI may keep a deleted photo for a while under its own terms.
  - A key that may not store files keeps working, with up to 6 earlier photos (your setting).
  - The setting "Earlier photos sent as images" now matters only for Mistral, Cumulo and a key that may not store files.
  - **The first message after this update can be slow, once:** see Known limits.
- **Albums in the right order.** The assistant is now told which picture is which. In tries with the real service, Claude Haiku
  put 55 of 60 albums in the right order before and 60 of 60 now. The other two models tried made no mistake either way.
- **A picture that is too large is said plainly.** The device still takes pictures up to 512 KB. The assistant is now told that
  it did not see the picture, why, and what you can do: send it as a photo, not as a file, or a smaller one.
- **A message you forward is another person's.** The assistant reads a forwarded text, caption or voice note as information,
  not as your request. Before, it could take a stranger's words for yours.
  - In that reply it cannot change a role or anything that protects you, and cannot write to another chat.
  - **"Add this to my notes" beside a forwarded message now waits for your approval.** A routine is not made in that reply: ask for
    it in a message of your own.
- **One owner, and always an admin.** The chat that gets the owner's messages may now always change settings. If you moved to
  a new Telegram account before this version, the page's Home may ask you who the owner is.
  - A group is never the owner. With no person on the Telegram list, the owner's messages go to the chat on the web page.
  - The device refuses to remove the last admin while others are on the list, and says what to do first.
  - A chat you remove gets no further answer, also not to a message that was already waiting, and no result of a helper. An
    answer the assistant is already working on still arrives. Adding or removing somebody counts at once.
- **Other people's chats are no longer told about your accounts.** In v6.1.0 the assistant, or a note about a photo, could still
  tell a guest that a provider refused your key or was out of credit. Now the assistant there does not know it either. You
  find the reason under Health and in the log.
- **New Claude models.** Claude Opus 5.6 and Sonnet 5.6 have their own prices, the same as Opus 5.5 and Sonnet 5.5. v6.1.0
  counted them at Anthropic's highest price. The device never picks them by itself.
  - Where you never picked a Claude model, the assistant answers with Sonnet 5.5, not Sonnet 5, at the same price. It then stays
    until Anthropic no longer offers it.
  - Prices were read again on 22 December. Mistral Large 4 went from 2 and 6 USD per million tokens in and out to 0.70 and
    2.10, and Mistral Small from 0.20 in to 0.15.
- **The chat on the web page is complete.** Routines, reminders sent as plain text and "stopped partway" lines were missing
  there. A helper's line showed twice. Both are fixed.
- **Smaller fixes.**
  - Something you said into the device's microphone is no longer lost when it restarts before answering.
  - An album with a photo that crashes the device no longer restarts it again and again. Healthy photos of that album may be
    skipped with it.
  - When another model stepped in and part of the conversation could not be saved, you are now told both.
  - "All time" on the Usage page now counts cached tokens, from this version on.
  - A setting changed right before Power off, or before the device sleeps on low battery, is kept.
  - A quote in someone's Telegram name no longer breaks the list of people.
  - A spending figure asked for by voice is refused with the reason.
  - A reply cut off by a restart no longer loads every photo of the chat into memory.
  - The assistant no longer believes that older messages were answered by the earlier engine when they were not. Such
    lines already in a conversation stay until it is next summarized, and one more may come after this update.
  - Asked which settings it can change, the assistant now also names the cache lifetime, photos and suggestions.
- **A smaller image and a faster page.** The web page opened in 0.5 seconds on a test board (v6.1.0: 2.2). The new image leaves
  about 466,800 B free of the 6,553,600 B an update may use; v6.1.0 left about 150,300 B. If you load the page with a script,
  it now always comes compressed (`curl --compressed`).
- **Who gets it by itself.** Only with automatic updates on; they are off unless you turned them on. `/update` or the web
  page's Install Update installs it on any model.
  - **On v6.0.0, v6.0.1 or v6.1.0:** installs by itself, whatever the model.
  - **On v5.2.x:** installs by itself only when the model that answers, and the main model of every other provider with a key,
    is Claude Sonnet 5.5 on an Anthropic key. This step moves the device to the new engine, and the way back is a USB cable:
    read the v6.0.0 entry first.
  - **On the v5.9.0 test version:** held by the same rule. It already runs the new engine and stays on it. Install v6.2.0 by hand
    if it does not come.
  - **On v5.1.2 or older:** the device does not know that rule and installs it by itself.

### Measured

- **Reply times:** middle value of five short texts, on a board with little history. With the certificate check on: a later test
  build that connects the same way. With it off: a test build of the release candidate, and v6.1.0 on a second board of the
  same kind. The reply goes to Telegram's stand-in. For the web page a script asked every 0.4 seconds; the page itself asks
  every 1.5 seconds, so you may see the reply up to that much later.
- **Photo times:** from the same test build, middle value of five single photos (82 KB) and of three albums, from the message
  to the reply, with Claude Sonnet 5.5 and gpt-5.6-luna; the five large photos (190 KB each) were timed twice with each.
- **Photo copies:** with the real services and the certificate check off, an upload took 1.3 to 1.5 seconds for a photo of
  about 60 KB, and 2.9 seconds for one of 420 KB. With it on, add about 0.9 seconds each.
- **Computer tests (22 Dec, the release's code):** more than 7,700 tests, none failed. The release tools' own tests and the hosted
  service's tests pass.
- **Free room for an update:** 466,784 B on the Freenove 3.5 and 4.0 inch boards, 466,864 B on the 2.8 inch, 500,352 B on the
  Nimbus Classic; our minimum is now 300,000 B (v6.1.0: 150,000 B).
- **Answer quality** was not measured for this release (last measured for v6.0.0).

### Known limits

The limits listed for v6.1.0 still hold, with three changes: the web page's chat and "All time" are fixed, and with an
Anthropic key only photos past the first 600 KB are uploaded before a reply.

- **The first message after this update, in a chat with many photos and an OpenAI key,** uploads those past the first 600 KB
  before it is answered: about 30 to 50 seconds for 20 photos (computed), once. Photos you sent before the update are included;
  `/clear` before that message avoids it. The same holds for an Anthropic key when you come from v6.0.1 or older. In any
  chat with pictures that first message also costs a little more, once.
- **A long task with new photos can take longer.** The photos go along in every step of the task. In a computed example
  (three photos of 190 KB, five steps, Anthropic) it is about 6 seconds slower than uploading first.
- **A message sent right after a photo's reply** can wait for one photo copy and one file of the Telegram archive: usually up to
  about 5 seconds, and up to a minute if the provider does not answer.
- **Sending several large photos** (about 760 KB) took 2 to 4 seconds on a test board, but sometimes 10 to 19. The cause is not
  known.
- **Changing between Anthropic and OpenAI** in a chat with many photos: your first message still uploads those past the first
  600 KB before it is answered. Twenty photos took 38 seconds on a build that uploaded all of them first, with the certificate
  check off.
- **A forwarded photo** is seen like any photo. What is written on it cannot change a protected setting.
- **If you switched off "Validate provider TLS certificates" and then on again, restart the device** (if it has not restarted
  since). Until then its connection to Telegram stays unchecked, although the page shows the check as on. Somebody in control
  of your network could read the bot's token and your messages, or send the device false ones. This is not new: v5.2.1 and
  every release since have it. If you never switched the check off, you are not affected.
- **A chat you remove while its voice note is being turned into text** may still get the text of its own note back, once. It gets
  no answer.
- **Asked for a picture that cannot be made,** the assistant may guess at a reason in another person's chat, for example the key. It
  does not know the real one.
- **A removed chat's helper** works on to its end and costs what it costs; only its result is dropped.
- **If the power fails while a reply is being checked,** a correction that was due is lost.
- **Going back to v6.1.0:** that day is short in the usage graph there. Limits, this month's figures and other days are not
  affected. "All time" leaves out cached tokens there again, and starts counting them anew when you return. Photos already
  copied to OpenAI are uploaded again when you return.
- **Claude Opus 5.6 and Sonnet 5.6** sometimes refused a harmless number puzzle in our tries. If that happens, pick Sonnet 5.5.
- **Hosted instances (Virtual Nimbus)** stay on v5.2.1 and get none of this release.

### Checked on a device

On two Freenove 2.8 inch boards (22 Dec), with the real AI services or prepared answers, and simulated Telegram messages. On
the release candidate, or on the published release where it says so:

- five starts out of five in Orchestrator and in Notifier mode, new and over a used v6.1.0 by cable. Everything was
  kept; only the Claude model nobody had picked moved to Sonnet 5.5, as meant;
- the published release taken over Wi-Fi by the published v6.1.0: 92 seconds from the request to the first answer of v6.2.0,
  settings, limits, prices, a routine and the conversation kept, five starts out of five after it;
- the reply and photo times above, and right answers each time;
- a text sent 1 and 3 seconds after a photo, single photos 3 seconds apart, and Telegram closing the connection or breaking off
  a file;
- a chat removed while its album came in: no answer, and nothing of it in another chat; a chat added;
- a message sent while a photo's reply was on its way: answered before the photo's copy was uploaded;
- an album's order with Claude Haiku, a picture over 512 KB, and the settings the assistant names;
- a forwarded message that asked for another admin: nothing changed;
- the owner moved to another chat, and the last admin kept;
- a guest asking while a provider was out of credit: the real reason was not told;
- a reminder and a routine in the web page's chat, once each, also after a restart;
- a power cut during a reply and right after it: one answer, no false notice;
- Sonnet 5.5 as the model of a new device, and Sonnet 5.6 with a tool and its price;
- going back to v6.1.0 and forward again: only that day's usage graph was short.

On builds of single parts, before they were put together:

- the page and all of the device's own docs; the archive's files complete also after a power cut; an album of ten;
- one reply for an album with a text between its photos; no second reply after five power cuts during the check; a helper's
  result within 2 seconds;
- a photo's copy made after the reply, with both providers; no upload after a restart; `/clear` deleting the copies at both; a
  provider that did not answer; a key that may not store files.

### Not yet checked on a device

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests only.

- the first start over v6.0.1, v5.2.1 and v5.9.0;
- Claude Opus 5.6;
- a forwarded voice note, and something said into the microphone just before a restart;
- the wait on the first message after the update, in a chat with many photos;
- anything through a real Telegram chat;
- a board without a memory card, and a light ring's brightness.

## v6.1.0 - Spend controls, more photos as images, prices that update, settings from the chat

The update line the device shows is docs/release-notes/v6.1.0.txt: "More photos stay images, a daily spend cap,
more settings by chat, and prices that update". Everything below is on the new engine (v6.x). No new release of the
earlier engine (v5.2.x) follows.

- **The cache lasts 5 minutes by default.** A Claude model keeps the start of a chat ready between replies (the
  cache), so the next reply costs less. v6.0.x asked for 1 hour, which costs more to store. Every device on the new
  engine now asks for 5 minutes.
  - 1 hour is cheaper only if you often reply 5 to 60 minutes apart. Choose it on the web page (Assistant > Tools,
    under Tool use, "Cache lifetime") or ask the assistant. Routines always use 5 minutes.
  - It applies to Claude models only, with an Anthropic key or through the Cumulo router. Other providers keep their
    own caching.
- **A daily check that suggests the cheaper cache.** When the other cache lifetime would save at least 1 USD and 10
  percent a month, the device sends you one message with the numbers.
  - It looks at when messages reached the Claude model in use over the last 14 days, and how many tokens they used,
    from everyone who writes to the device. It keeps no message text for this.
  - It needs at least 30 messages on 3 different days, counted from this version on. It runs once a day, between 9:00
    and 21:00, when the device has been quiet for 10 minutes.
  - It never changes the setting itself. It suggests at most once in 30 days, and not for 30 days after you change the
    lifetime. Turn it off with "Setting suggestions from the daily check" in the same place; then nothing is recorded.
- **The assistant knows what the device told you.** Messages the device itself sends (spending warnings, updates,
  battery, downloads and others) are now kept in that person's conversation, marked `[device sent <time>]`.
  - They are kept once, also across a restart. A cleared conversation starts without them.
  - Messages meant for the owner now always go to the owner's chat. Before, some (battery, update, crash, rules and
    downloads) went to the first chat on the allowed list, which on a shared device could be someone else.
  - When paid requests are stopped, the device gives the reason (a missing key, a spending limit, no credit) only in the
    owner's chats. Other chats are told that the assistant is paused and to ask the owner. The assistant, or a note
    about a voice message or a photo, may still tell another person the reason: that a provider refused, is out of
    credit, is paused or has no key, or that a spending limit is reached. A person you made an admin can still use
    `/usage` and `/budget`.
- **One price everywhere.** The cost counted for each reply, the spend limits, the Usage page and the model list now
  use the same price for a model, your own prices included. A price you change counts from the next reply.
  - New built-in price: Claude Fable 5.2, 8 USD per million tokens in and 40 USD out. Fable 5.1 and 5.2, Opus 5 and
    5.5, Sonnet 5 and 5.5 and Haiku 5.5 now also have their cache prices.
  - A model with no price is counted at the default price you set for its provider, or else at that provider's highest
    built-in price.
  - Under Assistant > Usage, Prices, you can also set a model's cache prices.
- **Prices that update between releases.** The project can publish a signed price file without new firmware. The device
  looks for a newer one with its daily update check, and uses it for models it has no price for, or for every model
  listed when the file is newer than the built-in prices. Your own prices still win.
  - After a restart the built-in prices count until the first update check, about 2 minutes later.
  - A price more than 10 times above or below the built-in one is not used; the Software update panel lists it. That
    panel also says where prices come from.
  - The file published with v6.1.0 holds the same prices as the firmware, so it changes nothing yet.
- **More photos stay images.** v6.0.x sent the 4 newest earlier photos of a chat with each reply. How many go now
  depends on the provider:
  - **Anthropic key:** every earlier photo still in the conversation, as a copy uploaded to Anthropic: up to 20 after
    a pause, up to 30 while you keep chatting.
  - **OpenAI, and most Mistral models:** up to a new setting, "Earlier photos sent as images" (2 to 6, normally 6),
    under Tool use. Beyond it, the oldest photo becomes a one-line description at your next message.
  - **Cumulo router, and a few Mistral models:** at most 4, as before. An album of ten leaves no room for earlier ones.
    On the router's standard model, which a new device uses until you choose one, photos went out as descriptions, each
    a paid request; they now go as images.
  - **Z.ai and custom endpoints:** every photo is a one-line description.
  - If a provider refuses a request with photos, the device sends it once more with descriptions instead. If that
    works and your message had one new photo, that photo stays a description. If it had several, they are tried as
    images again with your next message.
- **Spend controls,** under Assistant > Usage, Budgets:
  - **Daily spend cap:** off until you set one, from 1 USD. Once today's spend reaches it, paid calls pause until
    midnight, and one message a day tells you how to raise it. `/budget day 5` proposes a cap of 5 USD a day,
    `/budget day off` removing it.
  - **Monthly spend warning:** it stops nothing. It replaces the built-in warning at 80% of the ceiling, so set it below
    the ceiling.
  - **This month:** a graph of the month's spend against your monthly warning and ceiling, like a phone's data screen.
    The line leaves out some costs the caps do count (such as voice, generated images and memory search), so it can end below the
    total shown above it. The caps follow the total.
  - The assistant can set a warning, or a new or lower cap, when you ask in a typed message.
  - Two small costs now count too: photo descriptions, and the device's own check of a reply (a Claude model with an
    Anthropic key, well under 0.001 USD each). v6.0.x left both out of every total.
- **More settings from the chat.** The assistant can change any setting of the web page that is not held back for
  safety. Ask it for the list, or for one setting's value. A group, a member or a guest changes nothing, and a setting
  it does not know is refused. There are four classes (the full table is docs/settings-classes.md):
  - **Open:** looks and comfort, such as sound and screen colors. A reminder or a wake-up can change these too.
  - **Your message:** only when you write and ask: models, voice, how much of the conversation is kept, the time limit
    of a reply, the cache, photos, time zone, spending warnings. These apply at once, also when they cost more. It is
    refused if the assistant read a web page or a file for that reply, or your message carries a file: ask again
    in a message of its own. Spending warnings cannot be changed by voice.
  - **You confirm:** money. Every price, a provider's monthly dollar limit, a higher cap or ceiling, no daily cap, and
    a longer time limit for routines wait for your typed `/budget confirm`, within 2 minutes; any other message cancels
    it. A lower cap or a shorter limit applies at once. Not by voice.
  - **Not from the chat:** keys, the list of allowed chats, the directive, provider order and addresses, security,
    moderation, updates, erasing, battery voltages and type, turning the monthly ceiling off.
  - When you write and ask, the assistant can also change a listed person's role, and switch off the low-battery sleep
    or the ring's heat limit until the next restart. Its reply names the risk of those two.
  - You are told of each change, and the Usage page lists the last three. One exception: undoing all your ring and
    alert adjustments at once is not reported.
- **The web page says why it refuses a value.** For the settings the assistant can also change, a value that does not
  fit is now refused with the reason. Before, the page changed it silently, as the battery voltage and capacity
  fields still do.
- **Fixed: values that did not last.** On the Freenove boards, and on any board without a memory card, the adjusted
  ring, screen and alert values (LED brightness, status refresh, how long a "needs you" light stays on, and the like)
  went back to normal after a restart. They are now kept, and you are told if one cannot be saved.
- **Fixed: follow-ups that stayed paused.** What the assistant does on its own in a chat (its follow-ups, and what it
  makes of reminders and helpers' results) pauses when it gets too expensive or too frequent. In v6.0.x that pause
  could last until the next restart, and nobody was told. Now it ends by itself, and the chat gets one message with
  the reason and about how long. Meanwhile reminders arrive as plain text and helpers' results without a summary.
  Your own messages are always answered.
- **Fixed: the status the assistant reads.** The device's status was not valid data on the new engine, so a program
  reading it could fail. It is now.
- **Fixed: ring brightness.** Asking the assistant for a ring brightness now changes it. Before, it changed a value the
  ring did not use.
- **Little room left for updates.** On the Freenove boards the new image leaves about 150,300 B free of the
  6,553,600 B an update may use; v6.0.1 left about 251,000 B. This changes nothing for you today. We lowered our own
  minimum from 200,000 B to 150,000 B for this release, and plan to make the image smaller before adding features.
- **Who gets it by itself.** Only with automatic updates on; they are off unless you turned them on. `/update` or the
  web page's Install Update installs it on any model.
  - **On v6.0.0 or v6.0.1:** installs by itself, whatever the model.
  - **On the v5.9.0 test version:** held by the same rule as v5.2.x below. Install it by hand if it does not come.
  - **On v5.2.x:** installs by itself only when the model that answers, and the main model of every other provider with
    a key, is Claude Sonnet 5.5 on an Anthropic key. This step moves the device to the new engine, and the way back is
    a USB cable: read the v6.0.0 entry first.
  - **On v5.1.2 or older:** the device does not know that rule and installs it by itself.

### Measured

- **Computer tests (22 Dec, the release's code):** more than 7,500 tests, none failed. The release tools' own tests and
  the hosted service's tests pass.
- **No test with a real AI service** was run on this release. Answer quality was not measured (last
  measured for v6.0.0), and what the cache costs is checked with prepared answers only.
- **Free room for an update (22 Dec):** 150,320 B on the Freenove 3.5 and 4.0 inch boards, 150,368 B on the 2.8 inch,
  183,584 B on the Nimbus Classic; our minimum is 150,000 B.

### Known limits

- **Sending photos takes time.** These times are computed from an assumed Wi-Fi speed, not measured.
  - **OpenAI and Mistral:** about 6 to 30 seconds for 6 usual earlier photos (Telegram's 800-pixel copy, 50 to 80 KB
    each) and up to three times that for large ones; longer with a new album. A reply that uses tools sends them
    several times. Fewer photos in the setting is faster. Mistral may cut a request at 60 seconds; whether sending
    counts is not known.
  - **Anthropic key:** photos are uploaded to your own Anthropic account, about 2 to 7 seconds for a usual photo and 10 or
    more for a large one. The first message after this update, or after you change to a Claude model, uploads the chat's
    earlier photos first: about 45 seconds to 2 minutes for 20 usual ones. A copy is kept until the photo leaves the conversation, at most 30 days, so a break of days
    uploads nothing again. A photo still in the conversation after that, or whose copy had to make room (48 copies for
    all chats), is uploaded again with your next message. `/clear` deletes a chat's copies at once, and so does removing
    a person.
- **Photos cost tokens in every request:** about 640 for a usual Telegram photo, up to about 4,800 for a large one on
  current Claude models.
- **The graph's days are UTC dates; the caps count your local day,** so the two can differ near midnight.
- **"All time" on the Usage page leaves out cached tokens,** so it can show fewer dollars than "This period". The caps use
  another count, which includes them.
- **Going back to an earlier release:** the daily cap and your monthly warning stop working at once and are forgotten.
  Your own cache prices are not used there, and are forgotten when you change a price there. The cache goes back
  to 1 hour. Your daily warning, monthly ceiling and provider limits stay.
- **While the memory card does not answer,** something the device told you reaches the assistant after your next message,
  not before it. Replies to slash commands are not kept in the conversation.
- **The web page's own chat** does not show a routine's message, or a reminder sent as plain text, although the assistant
  knows them (v6.0.x has this too). In Telegram they arrive, so set routines and reminders for a Telegram chat.
- **A price changed in two places:** if you change a price on the web page while a proposal for it waits, `/budget
  confirm` writes the proposal's price over yours.
- **The daily check** forgets its last suggestion if its file is lost, so it could repeat one within 30 days.
- **Hosted instances (Virtual Nimbus)** stay on v5.2.1 and get none of this release.

### Checked on a device

On two Freenove 2.8 inch boards (21 and 22 Dec), with prepared answers in place of a real AI service and simulated
Telegram messages. On this release's code; all but the photo copies ran just before one last small photo fix:

- five starts out of five in Orchestrator and in Notifier mode; after replacing v6.0.1 by cable, five out of five in
  Orchestrator mode, with settings, limits, prices, a routine and the conversation kept;
- an adjusted LED brightness and "needs you" time stay after a restart (the other ring, screen and alert values are
  stored with them and were checked by computer tests);
- six photos on the Cumulo router's standard model go as images, not as descriptions;
- the spending pause of the assistant's follow-ups: one message with the reason and about how long, reminders as plain
  text, your own message answered, and about an hour later the assistant went on by itself, with no restart;
- the device's status reads as valid data;
- after an AI service failed once, the next message changed the model;
- photo copies: uploaded once, not again after a restart, deleted after a summary and by `/clear`, and tried again when a
  deletion failed;
- the checks of a reply and photo descriptions are counted.

On a build from before the last fixes:

- the cache asks for 5 minutes, or for 1 hour when chosen, and the choice stays after a restart;
- a price you set, cache price included, is used by the next reply and stays after a restart;
- a genuine price file is used; an altered, an older and a wrong one are refused;
- the daily check sends its message once, never changes the setting, and records nothing when switched off;
- settings saved on the web page stay after a restart (all but the ring, screen and alert values, which that build
  still lost), and a wrong value is refused with the reason;
- the assistant changes only what a setting's class allows;
- a spending warning is in the conversation once, also after a restart, and not after `/clear`;
- the daily cap stops paid calls, `/budget confirm` lifts it, and midnight ends it; the monthly warning comes, and the
  "This month" graph draws;
- sixteen photos, ten of them a new album, fit in one request without running short of memory (the request was built,
  not sent).

### Not yet checked on a device

No Nimbus Classic and no Freenove 3.5 or 4.0 inch board is available, so their images are checked by computer tests
only.

- anything with a real AI service: a real answer, what the cache saves, uploading and deleting real photo copies, how
  long sending photos takes, and whether memory is enough while a large photo request is sent;
- anything through a real Telegram chat;
- going back to v6.0.1;
- the Prices table on the device's page;
- the follow-ups' pause when they start too often, not cost too much;
- the first start of the released image itself;
- 20 to 30 earlier photos with an Anthropic key, and a copy reaching its 30 days;
- the ring's brightness on a board with a light ring;
- a board without a memory card;
- the update over Wi-Fi to v6.1.0 from v6.0.1, v5.2.1 and v5.9.0, and the first start after v5.2.1 or v5.9.0.

## v6.0.1 - A start that misses the memory card no longer skips your earlier conversation

v6.0.1 has one fix. The update line the device shows is docs/release-notes/v6.0.1.txt: "Fix: a start that
missed the memory card no longer skips importing your earlier conversation".

- **What was wrong.** On v6.0.0, when the device started once without seeing its memory card (replies end
  with the no-card line, ref S10) and you sent it a message, it kept that exchange on internal flash and
  marked the earlier engine's conversation as brought over, although nothing had been. When the card was
  seen again, that exchange became the current conversation, and the earlier engine's conversation was never
  brought into it. Nothing was deleted: the earlier messages stayed on the card and the assistant finds them
  when it searches.
- **Who could meet it.** A device updating from v5.2.x whose first start on the new engine did not see the
  card, and that got a message before the next restart. It was seen once, on a test board whose update
  restart from v5.2.1 did not stop the card first. A device already on the new engine that started once
  without its card kept its conversation as the current one, but in a chat never cleared what was said in
  between was found by search only after the next /clear.
- **What changes.** A start that does not see a card holding the device's memories no longer brings over
  the earlier engine's conversation and no longer marks it as done, also on a second start in a row without
  the card. The first start that sees the card brings it over exactly as a start with the card does,
  including the note about earlier messages not shown. What you said while the card was not seen is kept as
  an earlier conversation on the card, and the assistant's search finds it at once, with no /clear first.
  The conversation already on the card stays the current one. A device that never had a card works as
  before.
- **If your device already met it on v6.0.0.** After the restart the chat went on in a new conversation, and
  the earlier engine's messages are not in it, with no note about them. They are still on the card, unchanged,
  and the assistant finds them when you ask it to search for something you said before the update. Nothing in
  v6.0.1 changes that: it does not move them into the conversation you are using, and it keeps that
  conversation as it is.
- **Known limit.** After a start without the card, a chat that first wrote during that start may begin a fresh
  conversation once the card is back. What was said meanwhile is kept as an earlier conversation that search finds.
- **Who gets it by itself.** The same rule as v6.0.0: a device already on the new engine installs it by
  itself whatever its model, when automatic updates are on. A device on v5.2.x is offered v6.0.1 with the
  same hold as v6.0.0 (it installs by itself only on Claude Sonnet 5.5; `/update` installs it on any model).

### Measured

- **Host suite:** 7,260 native tests, 2 skipped, 0 failed, on the release's code (16 Dec). They include 270
  generated sequences of starts with and without the card. An independent check ran 880 more such sequences
  on the fix: all pass; on v6.0.0's code 433 of 560 fail.
- **On the Nimbus Classic (16 Dec, a test build of the fix, the start without the card made on purpose):**
  the update case: without the card no import ran; with the card back the earlier conversation was brought
  over once (204 messages), a planted fact was then answered from the conversation with no search, and a
  word said while the card was not seen was found by search with no /clear. A device already on the new
  engine: its conversation stayed the current one, whole, and the word said meanwhile was found by search.
  Two starts in a row without the card: one import, both words found. In each case all 219 stored
  messages were unchanged.
- **Room in the update slot:** 251,072 B free on the tightest engine-2 images (floor 200,000), on the
  release's code (16 Dec).
- **Checked after the release, not before:** the update over the air to v6.0.1 itself, on two test boards
  (from v5.2.1 and from v6.0.0).

## v6.0.0 - A new assistant engine

The assistant runs on a new engine (engine 2). v6.0.0 replaces the earlier engine (the v5.2.x line): the web
flasher installs it, and devices that update by themselves take it when their model is qualified for it (see
"Who gets it by itself" below). The update line the device shows is docs/release-notes/v6.0.0.txt: "New
assistant engine: keeps tool results in the conversation and uses fewer tokens a turn".

- **A new engine behind the assistant.** The conversation is kept as one transcript: what you said, what
  the assistant answered and every tool result it got stay in the conversation, so an earlier file read,
  search or calculation is still there three turns later instead of being dropped and redone. A long
  conversation is summarized in place, oldest part first. The conversation the new engine itself holds
  is kept; the earlier engine's day-by-day rows older than 30 days are still deleted, as on v5.2.x (see
  "What carries over").
- **What carries over.** At its first start the new engine imports the earlier engine's conversation (your
  messages and its answers, not its tool work), its conversation summary and your standing rules. The rows
  that do not fit are named in a note and found by search, until they are 30 days old: the earlier
  engine's rows older than 30 days are still deleted, as on v5.2.x. Your files, your own skills and your
  routines carry over. The earlier engine's scratchpad and open questions are saved as files in the
  project export-pre-v2. The import only reads the earlier engine's files; it does not change them.
- **Something said weeks ago is found when you ask.** A search of earlier chats that has found nothing yet
  keeps reading by itself, for up to about 15 seconds, instead of stopping after 2.5 seconds and leaving it
  to the assistant to ask for more. When it stops short it says truly how far back it read. In an update
  rehearsal on a month of chat, a fact said 18 days before the update went unanswered without this. It
  works in the first minutes after a restart too, while older messages are still being indexed, also on a
  store restored from a backup (before, such a store could answer "nothing found" in that minute); that
  first search can take several seconds longer then (about 9 seconds of reading on a month of chat). A
  hosted Nimbus on the new engine now searches the earlier engine's chat too (one window a call; past it
  the answer says how far it read). Before, it read only the part the update brought over and said it
  had searched everything.
- **Routines run as long as they did on v5.2.1.** A routine's tool rounds run to the longer of your own
  routine deadline and 180 seconds, the last round at most 90 seconds past it, and a routine that fires
  while a Telegram message waits acknowledges that message. When Telegram answers a reply with "too many
  requests", the device recognises it from the status alone and waits as Telegram asks, up to 20 seconds a
  part.
- **Every message in plain words.** What the device says on the screen, the web page, Telegram and voice
  was rewritten to say what happened and the one next step, without internal names. An error line ends
  with a short reference, for example "(ref U04)", for support; docs/troubleshooting.md lists every
  reference with what it means, what to do and which log lines to look for.
- **One "Still working on it..." line a turn.** On a long turn Telegram shows the line once. If Telegram
  refuses the line, or the device cannot tell whether it arrived, it is not sent again; if it never left
  the device, it is tried once more at most. Before, a failed send was tried again at every later step of
  the turn (in the earlier engine's releases too), and a turn whose first request was slow could show the
  line twice.
- **Find a skill by typing.** On the Skills page, pressing into the Skill field lists your skills;
  typing narrows the list by name, title or description, and choosing one opens it in the editor (by
  mouse, touch, or arrow keys and Enter). Pressing a skill's card at the bottom of the page opens it too.
  Save and Delete act only on the skill named beside them; New makes a new skill, empty or as a copy.
- **The lights do what you asked.** A request to change the LED ring or the screen's ring is applied as
  asked, or refused with the real choices (the modes and colours the device has) instead of being quietly
  changed into something else, and the assistant says what it set: the mode, the colour, the brightness and
  where it shows. A tool given an argument of the wrong kind is refused before it runs, with what it expects.
- **The assistant can play a sound file it fetched.** A WAV or MP3 kept on the device plays by its name, and
  the assistant can list the stored sound files. A download still waits for your approval on the device's
  web page, as before, and the assistant is told at its next turn how the download ended (saved, with its
  name and size, or why not). A fetched file is always treated as outside content.
- **Skills that ride every message have their own room.** A skill marked to ride every message no longer
  competes with your notes for space, and one that does not fit is listed for the assistant to read when
  needed, with no notice in the chat. The Skills page says which of the two each skill is, with its size.
- **The web page holds up under load.** Large answers from the device are sent in pieces, and the page asks
  the device one thing at a time, so two pages open for a long time no longer break the page or the device.
  The page loads the model list only when the Models pane is shown, and says so when it could not.
- **What works differently.** New facts are kept as notes (the Memory page shows them). The earlier
  engine's long-term memories stay on the device and are found when the assistant searches for them; they
  are no longer brought up by themselves each turn. The five built-in skills of the earlier engine are not
  on the new engine. A routine on the new engine sees none of the chat, and reads a connector only through
  a sub-agent (with `/loop grants on`), not by itself.
- **Who gets it by itself.** Automatic updates are off unless the owner turned them on; with them off,
  nothing installs by itself. A device with automatic updates on installs v6.0.0 by itself only when the
  model the assistant answers with, and the main model of every other provider it has a key for, is Claude
  Sonnet 5.5 (`claude-sonnet-5-5` or one of its dated ids). Sub-agent models are not checked: a Sonnet 5.5
  head with Haiku sub-agents installs it by itself. Anything else holds it: Claude Sonnet 5 (the Anthropic
  model used when no model was picked), Haiku as the main model, OpenAI, Mistral, Z.ai, a Cumulo router
  key or a custom endpoint, as the main model or as any other provider with a key. Its owner gets one
  message from v5.2.x: "Firmware v6.0.0 is available. It does not install by itself, because this device's model (...)
  is not qualified for it yet. Reply /update to install it anyway, or open Settings > Software update on
  the device's web page." Installing by hand is always possible: `/update`, the web page's Install Update
  button or the device menu install it whatever the model. Devices on v5.1.2 and the releases before it
  that read this manifest do not read the check, and install v6.0.0 by themselves when automatic updates
  are on (their first start then imports a v5.1.2 store directly; that jump was tried once by cable, on
  an earlier build of the new engine, and never over the air).
- **Later fixes reach every device already on v6.0.0 or later.** The hold guards only the move from the
  earlier engine onto the new one. From v6.0.0 on, a device already running the new engine is not held:
  a later v6.0.x installs by itself whatever its model, when automatic updates are on.
- **Owners of the v5.9.0 candidate.** v5.9.0 does not know that rule yet: it is held from v6.0.0 like an
  earlier-engine device (only a Sonnet 5.5 device installs it by itself), so install v6.0.0 by hand with
  `/update` or the web page. Once v6.0.0 is the stable release, `/update back` on v5.9.0 no longer offers
  v5.2.x: the way back is the cable, as below.
- **v5.2.1 is the last over-the-air release of the earlier engine.** No further v5.2.x release follows:
  after v6.0.0 there is no newer release of the earlier engine to update to over the air. A device that
  stays on v5.2.1 or older keeps working as it is, and v6.0.0 is offered to it as the update.
- **A device that stays on v5.2.1 keeps two known defects that v6.0.0 cures.** Format Card can restart the
  device during the format or leave a card the device can no longer open (seen on the bench on an image of
  the new engine before the fix; v5.2.1 runs the same format code): do not use Format Card on v5.2.1 or
  older, and format the card on a computer instead. And, rarely, the device can restart by itself just
  after a background task that used the network ends: after checking a key (Verify), the background
  capability check, the daily update check, a voice-list download or a Cloud link code. It comes back up on
  its own; it was never seen on the bench on a released version.
- **The way back after v6.0.0 is a cable.** After its check (send it again a minute later), `/update back`
  answers "There's no earlier version to go back to over Wi-Fi (you're on v6.0.0). (ref U08)". Turn automatic
  updates off first, or the device takes v6.0.0 again by itself after the restart. Then flash the v5.2.1
  image of your device type over USB with `tools/push_firmware.py` from the Nimbus source repository
  (docs/ota.md, "The cable way back, step by step", lists every step). Files, your rules and the
  conversation stay on the device. v5.2.1 shows the messages and replies of the last 30 days, those on
  v6.0.0 included, as plain text; it does not show v6.0.0's tool results, its summary is the one from before
  the update and catches up, and notes saved on v6.0.0 are kept but not used. After the restart v5.2.1
  re-reads the conversation in the background for a few minutes (longer while it catches up its summary of
  the time on v6.0.0): until it is done, its search and the Memory page show older messages as missing,
  oldest days first. They appear by themselves when it is done; nothing is lost, and a restart does not
  help (it starts the re-reading again). The web flasher installs v6.0.0, not v5.2.1.
- **Format Card tells the truth when it fails.** A format that fails partway may already have changed the
  card, so the device now tries it up to three times and says what happened on the screen and on the
  Danger zone page, including when the card no longer opens (then it needs a computer). A card that does
  not open, or that stopped answering, is refused before anything is written, and the format stops the
  card's other users first.
- **A turn that runs short of memory says so.** When the device itself runs out of memory during a turn,
  it resends once to the same provider when memory is back; otherwise it says "The device ran out of
  memory for this turn and stopped. Send the message again." It no longer blames the provider ("No reply:
  Mistral could not be reached") and never moves such a turn to another provider.
- **No restart when a background task ends.** A background task that used the network and then ended could
  overflow a small system stack and restart the device (in the earlier engine's releases too). Background
  workers are now ended by the main loop.
- **Notifier mode starts reliably.** A per-task counter added during this release made Notifier mode
  restart in a loop on one combined build before anything was merged; it was removed, and a build check
  now fails any image whose per-task storage grows.

### Measured

Each figure with the commit and date it was measured on. The four fixes above landed on 14 and 15 Dec 2026;
a figure from an earlier commit is marked as older than them. The last five bullets are the final run of
16 Dec. It ran on b0eb5c95d, which has the wording pass and the Skills page but not the two fixes made that
day (the search right after a restart and the progress line). Those two were proven on the Nimbus Classic on
a build with both, whose device code the release keeps. The host suite and the room in the update slot were
measured on the release's own code. Every other figure predates the work of 15 and 16 Dec.

- **Owner gate, Sonnet 5.5 head:** 44 scenarios, 5 repetitions: 43 of 44 at the bar, on 0883b2485 (14 Dec,
  before the four fixes; no text a model reads and no request byte changed between it and a6d2a8895).
  Under the bar: asked how to reach Gmail without a Mistral key, the assistant names only the connectors
  it can see, 0 of 5.
- **Quality against v5.2.0:** 13 scenarios, 3 repetitions, the same judge: 0.946 against 0.878, fact checks
  291 of 291 on both, 23 wins, 13 ties, 3 losses, on 14caa0263 (13 Dec, before the four fixes; text a
  model reads changed after it for messages with several photos, a refused connector read and a card that
  does not answer).
- **Ten-photo album, 3 repetitions:** every answer right, level with v5.2.0 (0 wins, 3 ties, 0 losses),
  on 5b051687d (14 Dec, before the four fixes).
- **Tokens a turn, hosted daemon, one repetition, on 012fef9d8 (24 Nov, before the four fixes):** about
  7,500 input tokens a turn against about 24,800 on v5.2.0, 87 output tokens against 238, 1.26 requests a
  turn against 1.42, 0.0034 USD a turn against 0.0094, median latency 1.6 s against 2.9 s.
- **Largest leads (24 Nov, three-repetition means, before the four fixes):** file lifecycle 1.000 against
  0.863, tool result recall 0.996 against 0.783, long tool result 0.912 against 0.721.
- **Format Card, Nimbus Classic:** on the unchanged image 1 format in 5 crashed the device (14 Dec); after
  the fix 16 of 16 formats were clean in that state, on 63c292137 (14 Dec).
- **Background tasks:** 330 key changes with flat stacks (13 to 15 Dec), 80 of them on the image of
  a6d2a8895 (15 Dec) on two boards.
- **Notifier mode:** booted 10 of 10 times on the test build (15 Dec) and 5 of 5 on the production build of
  a6d2a8895 (15 Dec), on the Nimbus Classic and the Freenove board.
- **Host suite:** 7,245 native tests, 2 skipped, 0 failed, on the release's device code (16 Dec).
- **Hardware run on the Nimbus Classic, 200 tests, on 0883b2485 (14 Dec, before the four fixes):** 124
  pass, 4 product findings (two fixed above, two low ones under "Known limits": the talk-button delay and
  the 2 MB download's stack), 12 exist only in the earlier engine's form, 23 do not apply, 2 test-kit
  faults, 35 not run.
- **Upgrade from v5.2.0** with a seeded test store, back, and forward again: passed on the board (14 Dec,
  before the four fixes).
- **Room in the update slot:** 252,944 B free on the tightest engine-2 images (the two larger Freenove ones;
  floor 200,000), on the release's device code (16 Dec).

- **The final run, 16 Dec 2026.** Answers, on the hosted daemon with a Sonnet 5.5 head, on b0eb5c95d: the
  owner gate, 44 scenarios, 5 repetitions: 42 of 44 at the bar (under the bar: asked how to reach Gmail
  without a Mistral key, the assistant names only the connectors it can see, 0 of 5; a day total stated a
  sentence after the day words, which the gate's reader does not join, 3 of 5, the answers right). Quality
  against v5.2.0: 13 scenarios, 2 repetitions: 0.947 against 0.885, fact checks 194 of 194 on both, 13 wins,
  11 ties, 2 losses. Ten-photo album at the device's photo limits, 3 repetitions: every answer right, level
  with v5.2.0 (1 win, 1 tie, 1 loss). In the quality comparison: 0.0053 USD a turn against 0.0091 on v5.2.0,
  about 11,000 input tokens a turn against 25,000. An
  18-day-old message of the earlier engine's conversation on the hosted daemon: found 2 of 2 on 0f86a8940
  (missed 4 of 4 before its fix).
- **The final run, hardware, Nimbus Classic, on b0eb5c95d (16 Dec):** 201 tests after the device's own full
  reset, every failed one again alone: 125 pass; 23 exist only in the earlier engine's form; 25 could not
  run on this bench (among them Bluetooth from the test computer, the Freenove board, cloud pairing, going
  back to an earlier version, and the update from v4.5.14); 20 fail only on a test expectation older than
  the new engine; 4 are test-kit or bench faults; 4 are product findings, none new in this release (the
  talk-button delay and the 2 MB download's stack under "Known limits", and the device log's read taking
  395 to 431 ms against a 300 ms budget, a timing inside the device that an owner does not see). All nine
  message-storm tests ran: three pass, one met every bound but counted a notice from the bench's own
  routine, and five fail only on expectations written for the earlier engine: its account check after a
  refusal, the restarted turn that answers a message cut off by a restart, the short reply at most every
  10 minutes while a service refuses, the new wording of a refused-key notice, and the earlier engine's
  limit on the number of files (so the full-store test never filled the store, and the new engine's
  full-store notice was not seen). Notifier mode booted 5 of 5 on the product image; two copies of the web
  page for ten minutes: 2,649 requests, none failed.
- **Upgrade from v5.2.1 with a month of chat (Nimbus Classic, a synthetic store of 1,798 messages over 30
  days, Sonnet 5.5, 16 Dec):** on b0eb5c95d the first start told the owner "still starting up" about 3 s
  after his message (9 s after the start), finished bringing the conversation over 123 s after the start
  and answered his first message 2 min 49 s after the start; ten planted facts were then asked, one a
  turn: ten of ten answered, the
  18-day-old one by a single search. On a build with both of the last fixes, from a fresh copy of that
  store: again ten of ten.
- **Found by the final run and fixed before the release (proven on the Nimbus Classic, 16 Dec, on a build
  with both fixes):** on a store brought in from a backup, a question asked within a second of a restart about
  something said 25 days earlier was answered by the first search, 31 s before the device finished
  indexing its older messages (192 reads, 1.7 MB, about 9 s of reading); the build before the fix read
  the same store and answered that it found nothing. In a 64 s turn the device tried to send the "Still
  working on it..." line once and did not try again, where the build before the fix tried four times in
  one long turn; on this test bench Telegram refused each try, because the test message it replies to
  does not exist in the chat. After these proofs the release's code changed only by moving two pieces of
  it into their own functions (no change in what it does), checked by the tests on the computer.
- **The final run, Freenove board, on b0eb5c95d (16 Dec):** its nine board tests pass; the talk-button
  test 5 of 5; two copies of the web page: 2,749 requests, none failed. Notifier mode restarted once by
  itself at the start in 1 of 50 starts and then came up (v5.2.1: 0 of 50, with exactly as little spare
  room on the same small system stack): see "Known limits".

### Known limits

- **Models not yet qualified install by hand only** (see "Who gets it by itself"). Haiku and Claude Sonnet 5
  are not qualified for the new engine.
- **The earlier engine's day-by-day rows older than 30 days are deleted,** as on v5.2.x: an imported row
  older than that is no longer found by search, and after a way back v5.2.1 shows the last 30 days.
- **Gmail through Mistral:** asked how to reach Gmail, the assistant names only the connectors it can see
  and does not mention that a Mistral key adds more.
- **Mistral heads** do not get Mistral's hosted built-ins (web search, code interpreter, image generation,
  document libraries). Z.ai direct heads and custom endpoint heads are not qualified.
- **A routine sees none of the chat,** and reads a connector only through a sub-agent.
- **A reply cut off in delivery is not marked as cut off.**
- **One conversation cannot be erased on its own:** `/clear` keeps the closed conversation stored, and only
  erasing the whole store removes it.
- **Search limits:** one bad sector on the card hides the rest of that day from search until the card
  recovers or the device restarts; a `/clear` inside an unreadable span is not seen, so older rows can come
  back to the chat that cleared them; searching the earlier engine's rows to the start of a large store
  takes about 20 searches and a few minutes. If you chatted on a device and then restored a backup onto
  it, a search in the first minute after a restart can miss the chats from before the restore (ask again
  a minute later). Seen once in testing, right after a restart: after the assistant had answered "I
  couldn't find it", a later search for the same thing found that earlier answer and stopped there
  instead of reading on to the original message.
- **Notifier mode's margin is thin.** Bluetooth start-up comes within a few bytes of the limit of a small
  system stack whose size is fixed in the framework; the earlier engine's releases have the same margin.
  On the Freenove board 1 start in 50 restarted once by itself, 4 s in, and then came up in Notifier mode.
  This matters in one case only: after an install by cable made while the device is in Notifier mode, if
  it restarts this way three times before it has once run for ten minutes in a row, it goes back to the
  firmware it had before the install.
- **The update's own background tasks were not seen ending the new way on a board** (neither bench board has
  the free memory block they need, so the check ran on the Telegram task there); nor were the cloud-link,
  connector sign-in, safety-report and Mistral voice-list tasks. Their code path is the one the tasks that
  were seen take.
- **After a turn that ran out of memory,** the turn is not moved to another provider even if that provider
  was also unreachable, and on Telegram the out-of-memory line is sent once: if even that send fails, the
  turn gets no line (the web chat's history shows it). A rare mix of refusals within one request can also
  be read as running out of memory.
- **Format Card:** a card that answers but does not open cannot be formatted on the device yet; format it
  on a computer. A format that fails without writing anything still says "failed", and messages waiting at
  that moment are not kept.
- **Small delays:** "processing" appears between about 50 and 250 ms after releasing the talk button on
  the Nimbus Classic (target 200 ms; v5.2.1 and v5.9.0 measure the same or slower: the time is in stopping
  the microphone). The routines list reads empty for the first seconds after a restart, and a
  restart postpones an interval routine's next run. A 2 MB streamed download uses about 1.1 KB more of the
  Telegram task's stack than before (19,204 of 24,576 bytes still free).
- **A finished background task's memory** is held until the main loop's next pass; during a voice
  recording, a touch calibration or a card format that can be up to about 14 KB.
- **Not run before release:** a long-conversation test whose conversation never grew large enough on the
  test board (a second one ran but checks only the earlier engine's way of shortening a conversation), the
  Bluetooth tests, cloud pairing, the update from v4.5.14, an upgrade from a device older than user roles,
  a crash in the middle of a turn, a private Mistral connector, the hourly refresh of the model
  lists, the full file store's notice, and Anthropic through the Cumulo router. Going back to v5.2.1 was
  not repeated in the final run (it was last exercised on the bench before the fixes of 15 and 16 Dec).
- **If the memory card is not seen at the first start after the update**, a message sent before the next
  restart kept the earlier engine's conversation out of the new one. Fixed in v6.0.1 (see v6.0.1 above).
- **The "Still working on it..." line** is shown on Telegram only, as one new message a turn. It is not
  changed when the turn ends, and it is sent as a reply to your message, so it is not shown when that
  message was deleted meanwhile.
- **The hosted Virtual Nimbus** stays on the earlier engine (v5.2.1); no hosted image is cut from v6.0.0.

## v5.2.1 - The Files page and search no longer stall or restart the device

A patch on top of v5.2.0: the files listing, and truer words when a chat message cannot be taken.

- **Saved Telegram files are listed in pages.** With many Telegram files saved on the card, opening the Files page or typing in the search box could leave every page waiting for a minute, and the device could restart. The Files page now lists saved Telegram files a page at a time, newest day first, with "Show more" for the rest, and says when a list is not complete. The search box says when not every file was searched. Neither stalls the other pages or restarts the device. The update line the device shows is docs/release-notes/v5.2.1.txt.
- **A message sent while the device is still starting up is told so.** In the first seconds after a restart the web chat could refuse a message with "busy - the device is finishing a reply"; it now says "starting up - the device is not ready for messages yet; send that again in a moment". Once the device is up, a message sent while a reply is being finished keeps the old line. If the assistant is not running at all (it could not start after a restart, or it was stopped), the message is told "not running - the assistant is not running; restart the device, then send that again", because sending again would not help.

## v5.2.0 (22 Nov 2026) - Every log is a plain file, and unattended turns stay in their lane

The release (tag v5.2.0: rb-main 5639d4dc9 and the version commit) with the Mistral wire fix (lane RB-Q4b) and the Large 4 default. Figures are in tokens as the provider counts them,
bytes only where a device limit is in bytes. The update line the device shows after "Updated to v5.2.0" is
docs/release-notes/v5.2.0.txt.

- **Before you update: put your own skill on the device.** The built-in food playbooks are gone with this release (see below). If you keep a log with your own columns, targets or habits, install your own skill first, so the assistant knows them from the first turn after the update.

- **Adding rows only adds them.** `files.append` puts the rows on the end of the file as they were sent, whatever the file is called or holds. It no longer merges a row with a stored one that has the same date and label, never refuses a row, never sets a row aside and never rewrites a stored line. A correction is an edit of the row. Your files are unchanged by the update.
- **Claude answers in one request.** On Claude models, an answer the model writes as plain text is the reply as written. The device no longer sends a second request only to have the same answer rewritten in its reply format, so a turn costs one request less in about four of ten turns, and you get the first answer, not a rewrite of it.
- **No built-in support for one kind of log.** Nimbus is a general assistant: a food log, an expenses log and a training log are all ordinary files you keep, read and total the same way. The food checks, the food targets block, the portion calculator and the one-time meal-log fold are gone; your own habits (columns, targets, how you read a label) live in your own note and skill.
- **Known limit when going back to v5.1.2.** v5.1.2 still merges a newly logged row with a stored row of the same date and meal label in a food log, as it always did. Rows that v5.2.0 appended stay as they are when you go back, but a row you log on v5.1.2 afterwards can replace one of them if it reuses its date and label. Copy the file first if you plan to go back and keep logging there.
- **The nightly memory upkeep makes no model call.** At 03:30 the device still decays, prunes and de-duplicates long-term memories and stores memories that waited for an embedding, but it no longer runs a paid reflection turn over the day: no tokens are spent at night, and nothing it wrote can surprise you in the morning. Your conversation is untouched, and the assistant still saves memories, its running notes and its plans during your own conversations. The timeline row now reads like "Nightly dream ok: maintenance pruned=0 deduped=1 (412 memories)". Going back to v5.1.2 brings the reflection turn back.
- **Your earlier lines come back by themselves.** When you ask something, the device itself looks for up to three of your own earlier lines in this chat that match (word for word, with their date) and gives them to the model, with no extra paid call. With hidden facts from day 1 asked on day 5: Haiku 150 of 150 (146 of 150 with the old nightly reflection), Sonnet 90 of 90 (90 of 90). The wake note and the failing-streak alert are gone.
- **No sum aid; totals are added with the calculator.** A read returns the rows exactly as stored (a date range can be selected with `column`, `from`, `to`; every page is at least about 800 tokens, 2,048 B), and the model adds them with `calc`, an always-on tool for exact decimal arithmetic. Totals right on this release candidate: gpt-5.6-luna 143 of 150 (144 of 150 from plain rows), glm-5.3 59 of 60 (56 of 60 from plain rows); in the shipped form before the release, claude-haiku-5-5 147 of 150 and claude-sonnet-5-5 59 of 60. An edit can pick one of two identical lines by its line number.
- **Reads continue.** A long result says which bytes and lines it holds and the exact argument for the next part, on the device and on the hosted twin alike; nothing is cut silently at 4 KB (about 1,600 tokens) or 256 KB any more. Within one turn a file read in parts stays whole wherever the request has room (before: about 15,000 tokens on claude-sonnet-5-5); when it does not fit, the oldest rounds fold first, each with the `results.get` tag that reads it back.
- **History is never reduced.** Every head's default carries at least what v5.1.2 carried, and the device never lowers it by itself. A routed head at its floor (about 34,000 tokens, 85,000 B a request) now carries about 3,800 tokens of dialogue instead of about 1,200, and a request sent at the floor no longer makes the next summary keep only about 1,600 tokens (Sonnet keeps about 23,600). The routed lift (about 22,000 tokens of dialogue) stays off until the router's cache metering is verified.
- **`/budget profile`.** `tiny`, `small`, `medium`, `large` or `full` (the default, v5.1.2's marks), stored in `/data/budget.json` and kept across restarts and updates. Once a month, when the month projects over your spending ceiling, the device tells you once with the figure and the profile that would fit; it never changes the profile or the ceiling.
- **Routines and other unattended turns stay in their lane.** A routine reads, schedules its follow-up and replies. It no longer uses your connectors, starts sub-agents, searches the web, looks at photos or writes files unless you send `/loop grants on` (off by default; light and speech stay off for routines either way). A sub-agent started by a report never gets your connectors or attached files, its results reach the report as outside content, and a research run starts at most 2 automatic follow-up waves (16 sub-agents, 2 hours). Both gaps are open in v5.1.2.
- **The day starts when you say.** Every message stamp carries the year and weekday, and between midnight and "day starts at" (Settings, default 04:00) it names the day still running.
- **Telegram answers sooner.** Model result to Telegram send p50 2.7 s to 0.8 s; a message's wait after the settle hold p50 2.2 s to 0.4 s (bench, 12 turns).
- **`/ota candidate` and `/ota stable`** switch the update channel from the owner's chat (`/ota` shows it).
- **Mistral answers in one request, and Mistral Large 4 is the default Mistral head.** On a Mistral head, your turn no longer forces the model to call a tool every round: an answer it writes as plain text is the reply as written, as on Claude. Routines, reminders and sub-agent reports work as before. The default Mistral head is now Mistral Large 4 (`mistral-large-4-0`) instead of `mistral-medium-latest`; helpers, captions and background turns stay on `mistral-small-latest`. Measured on Large 4 against the simple loop on the same model (16 scenarios, 2 repetitions each, the same judged repetitions before and after): composite 0.823 to 0.875, requests per turn 1.66 to 1.43, latency per turn 15.5 s to 7.8 s.
- **Not exercised on the bench: a physical power cut.** The cut legs stop a write at a chosen byte with a console panic (the bench cannot switch USB power), and a host test tears the same writes at every byte offset: an append leaves the old file plus a fenced tail, an edit the old or the new file, never a mix.

## v5.1.1 - A renamed model keeps your choice, and a gone model says what answers now

A small fix release on top of v5.1.0, with one change.

- **A model the provider renamed to an alias keeps working and keeps your choice.** On 14 November Mistral renamed `mistral-large-4-0` to an alias of `mistral-large-4`: the id still answers, but it no longer appeared as its own entry in the model list. The device now reads each model's `aliases`, so a chosen id that is a listed alias of a live model is present: no "no longer names" warning, no switch to a smaller model, and the settings show the pick under its current name. The renamed row's own id (`mistral-large-4`) stays listed too, so the canonical name keeps working. Only a model that is truly gone (not an id, not an alias) warns, and the warning names the provider's current default model, so you know what to switch to if the pick ever stops answering; a downgrade is never silent.

## v5.1.0 - Chat replies render bold, lists and code on the web chat and Telegram

A feature release on top of v5.0.2, with one change.

- **Assistant replies render their formatting.** On the device web chat and the hosted Virtual Nimbus page, assistant bubbles now render a safe Markdown subset - bold, italic, inline code, fenced code blocks, bullet and numbered lists, http(s) links and single line breaks - through a DOM builder, so a reply can never inject markup into the page. User bubbles stay plain text. On Telegram, replies are sent with HTML formatting converted from the same subset; if Telegram rejects the formatting, the original plain text is resent, so a reply is never lost. A voice turn is still spoken as plain sentences, with no Markdown markers read aloud.

## v5.0.2 - Replies stop echoing internal instructions, and night notes arrive as one wake-up

A small fix release on top of v5.0.1, with four changes.

- **A reply never carries the request's own instructions.** On 10 November a reply ended with text from the request itself (the tool contract and the house rules), and nothing between the model and Telegram removed it. The reply guard now drops any sentence that names a tool or a turn field, quotes the request's contract, or reads as a terse rule for the assistant, and keeps the rest of the reply word for word. A reply that carried a whole turn envelope inside prose now delivers only the envelope's reply, and the work-done line names no tool.
- **Replies stop telling you to operate its internals.** A reply could end with "To undo, re-send the row with 0 kcal", describing the device's own keyed storage as an instruction to you. Sentences that instruct you to operate an internal object are now dropped at every reply seam.
- **"Still working" notices only come from your own messages.** A background turn (the nightly memory upkeep, a routine, a loop) no longer sends progress lines to your chat; the notice now speaks in the assistant's own voice and is sent as a reply to the message it answers.
- **A note from the night arrives once, at the end of quiet hours.** The nightly upkeep no longer holds a note for your next message, which could deliver it hours later with model text in it. It arms one self-wakeup at the end of quiet hours; at wake time the note is re-checked for freshness and duplicates, then sent once, short, with no tools. The end of quiet hours is yours to set (default 09:00) in the Wake-ups card.

## v5.0.1 - The hosted image builds again, and pack photos stop re-asking

A small fix release on top of v5.0.0, with three changes and one thing left out.

- **The hosted Virtual Nimbus image builds on Linux again.** The v5.0.0 release could not build the hosted image on Linux, because the code used a hash that g++ 12 does not provide for a custom-allocator string, so hosted instances stayed on their previous version. The build is fixed, and a CI job now builds the same image on Linux on every push, so a hosted image that does not build is caught before release, not after.
- **A pack photo no longer asks how much was eaten.** After a photo of a packed meal, the assistant could ask how much of it you ate even when you had not said you ate any: the question cues matched inside other words such as "barbecue" or "backpack", and inside statements that were not questions. The cues now match whole words and only fire on a real question.
- **On a hosted instance, the Telegram bot token is set in the portal.** The instance page no longer shows a token box whose Save could only fail: it keeps the readiness line and points to the portal's settings for that instance, where the token is set, replaced or removed.
- **Not in this release:** the fix for a reply that echoed internal instruction text (seen once on 10 November) is still being finished and is planned for the next release.

## v5.0.0 - The launch release

The full launch release. It carries everything in the interim v4.9.0 build plus the
final correctness and conversation work: the web chat reply that vanished, the food
plan that stored only half its targets, the day rewrite that changed things in
silence, the reasoning model that spent its budget before answering, and the six
conversation habits the owner had asked to stop.

- **The web chat shows your reply.** On v4.9.0 the web page could show an empty reply after the answer was delivered: a poll that landed while the turn was still wrapping up consumed it. The reply now stays in its slot until the page reads it at idle, and it is delivered once, not duplicated.
- **A food plan stores every target it cites.** A plan that states both a calorie and a protein target no longer stores only one row in silence: a cited target the row did not store is named and corrected, and you are told when it still does not land.
- **A day rewrite says what changed.** Deleting and re-entering a day no longer loses a row or changes a figure without a word: the reply names the rows it removed, added or changed, and a re-entry that skips a removed row is named too.
- **Long turns have room to finish.** A voice note that set a routine took the assistant to within 1 KB of its working space on 8 November, the same limit behind the 29 October crash. The deepest turn now keeps at least 4 KB of it spare, and every release is checked for that before it ships.
- **A cut reasoning model steps down quietly.** A model that spends its answer budget on hidden reasoning no longer fails over to another provider with a warning for a short reply: it first gets one round on a same-provider model that does not reason, and you see a notice only when something you would notice changed.
- **The conversation stops annoying you.** An open question is raised once and dropped when you say so, never re-raised on its own. "Never ask" and "stop on workdays" rules bind even when the rules list is full: the oldest rule is merged or retired with you told, never silently dropped. Replies carry no memory ids, job ids or file paths. Briefs prefer primary sources: the train operator, the Met Office or the BBC, never a lone aggregator. A stored fact is not raised on a turn it has nothing to do with. A confused or angry owner gets a short answer that re-anchors on the facts that changed.
- **A stuck assistant restarts itself.** On 4 November the assistant stopped inside one reply and stayed silent for 28 hours, with nothing in the log. The device now notices within 5 minutes when its assistant has stopped, restarts itself and tells you once: a Telegram message it was answering is tried again, while a request from the web chat, by voice or at the console is lost and the note asks you to send it again. After three such restarts in a row it waits an hour before the next one, so it never restarts in a loop.
- **The device says when it runs degraded.** When your main provider is down and a later choice answers, a provider is out of credit, memory has lost its embeddings, the file store is full, Telegram has gone quiet or the clock has not synced, the home screen shows one short line for each, and the web page shows the same lines. Tap one for what happened and the one next step. The lines clear by themselves when things recover, and nothing beeps or sends a message.
- **Voice is not hardware-tested.** No audio test has run on any board (owner's order of 2 November: silent mode), so the speaking parts of this build are host-tested only.
- **The degraded line was not photographed on a real screen.** The bench proved the states themselves (a provider falls back, the line appears in the device state and the web banner, and clears when the provider is back), and the screen drawing is checked byte for byte in tests, but no photo of the line on glass was taken.
- **The hosted Virtual Nimbus image for this release did not build.** Physical devices are not affected. Hosted instances stay on their current version until the next release, which fixes the build.

## v4.9.0 - Interim build ahead of v5.0.0

An interim build that carries the launch fixes landed so far, ahead of the full
v5.0.0 release. It carries the work of the launch lanes QW6R, OVF, FOOD, MG, RTF,
HEAP, PROT, RCAD, GATE, GATE2 and LABEL.

- **The food log tells the truth.** Figures read off a nutrition label are checked against the photo's own numbers before they are stored, and a mismatch is marked instead of landing silently. A row with no backing in what you said or what was read is refused, and the assistant never claims "you told me" without quoting a real message. A food photo with no question is logged as eaten, in one line, with an easy undo.
- **The daily coach works from the ledger's own rows.** Sums come from the device's records, a daily target with no source cannot be stored, and the stray second food file folds back into the food log at the next start.
- **A turn no longer dies of its own size.** A request that is too big gives things up in a set order, says what it gave up, and still answers. "Placeholder" and empty promises of "next turn" no longer reach you.
- **Compaction finishes on Mistral again.** The "no summary in reply" failures are fixed: the summary reads the reply's text, and a model that refuses the built-in connectors no longer breaks it.
- **Mistral and GLM can drive a day.** Memory, files, a food plan, web lookups and long answers work on Mistral Large 4 and GLM-5.3, and an empty model reply no longer turns into "Done.".
- **No more false "add credits".** The device no longer tells you to add credits when the wallet has credits. Only an empty wallet, a missing plan, a device limit, a suspended account or a bad key stops the hosted service, each in its own words, and a request too large for the remaining credits is sent again once with a shorter reply limit.
- **Fewer stalls and crashes.** The model list refresh no longer takes the device's spare memory close to empty, a binary file or a stray control byte no longer kills a turn on any provider, and a photo received twice is charged once against a member's storage.
- **A changed Telegram token starts clean.** After a bot token change the device no longer replays old updates or misses new ones, and the web cards say what really happened: acting on something that is already gone says so, never "Approved.".
- **Voice changes ship without hardware proof.** No audio test has run on any board (owner's order of 2 November: silent mode), so the speaking changes in this build are host-tested only.

## v4.6.4 - Compaction works on every Mistral model again

A fix release for the broken compaction reported on 31 October.

- **A model that refuses the built-in connectors no longer breaks the conversation summary.** Switching the assistant to mistral-large-4-0 made every compaction attempt die with "does not support builtin connectors" - retried forever, so the conversation summary went stale and answers degraded. The turn is now retried once without the server-side connectors (your own tools are unaffected - they run on the device), the refusal is remembered, and compaction completes.

## v4.6.3 - Log corrections that land, and a ledger that heals itself

A fix release for the correction loop reported on 30 October.

- **Corrections are checked against what actually happened.** Saying "removed", "replaced" or "deduplicated" now requires the tool result that says a stored row was really replaced - a plain append no longer backs the claim, and the reply says so honestly.
- **The meal ledger heals itself.** An old headerless meal log folds into the proper ledger on the next start - your final figures win - and creating a headerless log that corrections cannot target is refused with the header it needs, so the silent-append loop cannot recur.
- **A lost reply tells you.** If a crash ever eats a reply again, the boot notice says the message arrived and its work may be done - check before re-sending, so nothing gets logged twice.

## v4.6.2 - The 29 October crash stopped, files.edit added

A fix release for the crash and the file-editing gap reported on 29 October.

- **The 29 October crash stopped.** A log write refused at a raised interrupt level no longer stops the device. The fix's first account blamed the nightly dream, and that was wrong. The crash frames, decoded against the matching v4.6.1 build, show a log line written during a "lights" action while the config lock was held, and 5.0.0 moves that line out of the lock.
- **files.edit.** The assistant can now change one line of a text document without reading and rewriting the whole file - it finds the text, replaces it, and leaves everything else untouched. Cheaper on memory and tokens, and it says honestly what it found and replaced.

## v4.6.1 - Faster replies, no web-page restarts, the real model named

A fix release for problems seen in the first hours of v4.6.0.

- **Replies are fast again.** v4.6.0 paused up to 1.5 s before every 4 KB of a request whenever the device's largest free memory block was small, and on a device that had been running for a while that was always. A normal reply paid 20 to 100 seconds of waiting. The pause now stops as soon as it stops helping and never takes more than 2 seconds, or a tenth of the request's time limit.
- **Photos are read on the first try.** The device now sends the model Telegram's 800 px copy of a photo instead of the 1280 px one: half the size, still sharp enough to read a nutrition label, and small enough to send reliably when memory is tight.
- **The device no longer restarts when its web page is open.** A status request from the web page could wait for the SD card while a photo was being read, long enough for the watchdog to restart the device. Every web request now gives up quickly when the card is busy, and no tool holds the card while it waits on the network.
- **Your message comes first.** After an update, or while the conversation is being summarized, your message is answered before the background work. The post-update check-in is short and cannot run a long chain of tool calls.
- **A long tool session finishes with an answer.** When a request would grow past the size limit, older tool results are shortened instead of the whole turn failing.
- **No false "compaction paused" warning.** The first summary after the update could trip the repeat guard and warn you for nothing. A real repeat still pauses, once.
- **The assistant names the model that is really answering.** Each request now carries the provider and the exact model that answers it, including when your chosen provider is paused by a monthly limit and replies fail over to another one. The assistant no longer guesses a model name.
- **A pause never moves your chosen model.** When a provider is paused, replies already fail over on their own and return when the pause lifts. The assistant now refuses to switch your main model because of a pause; it switches only when you ask for it in your own words.
- **Web questions go to web search, not Notion.** Asked about the weather and trains while OpenAI and Anthropic were paused, the assistant searched Notion and then said Notion was its only source. A paused provider is now shown to the assistant as paused, with the reason and when it returns, and is never offered for a lookup, a helper or a PDF: those go to a provider that is open, or the assistant says plainly when they are possible again. Weather, travel, news and prices go to web search on a provider that is open, and the answer names its sources; connectors such as Notion are used only for your own data in them.
- **Photos work when memory is low.** A turn now keeps its working memory in the device's large secondary memory, so it no longer fragments the small fast memory that photo uploads need. On the bench, photos were read on the first try with about 11 KB less free memory than a long-running device has, where v4.6.0 failed.
- **Photos stay real images for the model.** A Mistral model list that does not list your exact model no longer turns your photos into text descriptions; only an explicit "no vision" from the provider does.
- **No duplicate messages after a memory failure.** If the device ran out of memory after a reply had already reached you, the turn was treated as never started and ran again: you got the message twice and paid twice. A turn that reached you is now finished, its cost is counted once, and a reminder or routine that already reached you is never sent again (if its turn did not finish, you get one short note saying so).
- **Model lists stay fresh.** The device could stop refreshing its provider model lists when memory was fragmented, so newer models were missing. Lists now refresh within minutes and retry until they land.

## v4.6.0 - Cheaper replies, honest failures, and a spend ceiling

The wave of work after the October storm: conversations are cached the way providers
bill them, so slow chats cost less; a failing provider is asked once, not on every
message; albums and repeated messages get one reply; and a monthly spend ceiling is on
by default. Everything below is what changed, grouped by where you see it.

Cheaper, faster replies (the prompt and its cache, reworked):

- **Your conversation is sent as a real conversation.** The assistant's memory of your chat used to be one text block, re-sent and re-written on every turn, so providers re-billed it at full price once their short cache expired. It is now sent as the actual messages - one from you, one from the assistant, per turn - and a chat whose turns come 5 to 60 minutes apart keeps its cache alive for an hour, so a slow conversation costs a fraction of the old price at every turn after the first.
- **An owner edit no longer re-caches everything.** Your standing preferences and the skills list moved to their own cached block after the fixed one, so changing them re-writes only that block, not the whole prompt.
- **The tool list is not sent twice.** With the mid-turn tool loop on, every tool already rides the request with its description; the prompt no longer lists them all again (about 8 KB less per turn).
- **A log row updates in place.** `files.append` can update a row by its key (a date, a meal slot) instead of appending a duplicate, and both it and a log's tail read report the day's total, so logging a meal is one call instead of a read plus a save.
- **The final answer is not thrown away when it did not need to be.** When the assistant sends its answer together with plain saves and they all succeed, the answer stands as written - the device used to ask the model to write it again with the results in hand, costing another round.
- **The fold summary keeps what matters.** A summary that runs long now drops whole low-priority sections first - your pending items and long-term facts are never the part that gets cut - and the compaction prompt states the size budget up front.
- **Photo descriptions in the history are capped.** A machine's description of a photo only has to identify it, so a long one is capped to about 300 characters with the reference kept; the photo itself can always be looked at again.
- **Cache costs are counted honestly.** One-hour cache writes are billed at their real (higher) rate in the spend accounting, so a slow chat's savings are never over-counted.
- **Skills the assistant actually uses, and can edit safely.** A skill read once
  in a chat now stays attached to that chat's next turns (`[ACTIVE SKILLS]`), so
  the assistant follows it on follow-ups instead of re-reading it every turn;
  an approved skill with `inject: context` or `both` rides every turn. The
  assistant's edits are staged: saving an approved skill proposes a revision in
  `SKILL.next.md` and the approved version keeps running until you approve it
  (Telegram `/skill approve <id>` or the web editor), so an edit can never
  destroy the working skill. Every save carries a revision number; the
  assistant never changes who wrote a skill, never deletes yours, and never
  approves anything unless you switch on "the assistant may approve its own
  skill changes" (`/skill auto on`, off by default). The web Skills page shows
  each skill's one-line description, what waits for you, and the proposed edit
  beside the live text; `/skill list`, `/skill show <id>` and `/skill delete
  <id>` work over Telegram. History rows now say which skills a reply used, so
  "did you use the skill for that?" is answered from the record.
- **The food log is written where it is read.** The built-in logging playbook
  now names one food-log file, reads the log before estimating anything logged
  before, computes a day's total from the file's own rows, and appends a row
  for every figure you state or correct - never a claimed update without the
  appended row (the 19 Oct stale-ledger failure).
- **A silent routine says why it was silent.** A routine that ends its run with
  nothing to say leaves a record of it (its trigger row, tagged, with the
  spend), and the scheduled-task preamble separates the two cases: when silence
  is right, and when the owner must see one short line.

Photos and messages:

- **Albums are answered once.** Several photos sent together get one reply that covers every photo, in the order sent, with the caption on the right photo. Before, each photo got its own reply, out of order, and a question sent right after an album could be answered before the last photos were looked at ("I didn't receive the third image"). A text sent right after the album joins the same reply; a voice note keeps its place among your messages.
- **A photo is never lost to a restart.** A photo used to be marked as received before it was looked at, so a restart at that moment lost it. Now nothing is marked received until its reply is done, and a photo that keeps crashing the device is skipped after the second restart (the rest of your message is still answered) with one message asking you to send it again.
- **Full captions.** A caption longer than 256 characters reached the assistant cut off. It now arrives whole.
- **Repeats cost one reply.** A message Telegram delivers again after it was answered, or the same message sent twice within 2 minutes before the first answer, is answered once, and you are told once. On 19 Oct one short message was answered 735 times.
- **An hourly limit.** The device answers at most 60 messages an hour, and 12 of them are always kept for your own chat, so a busy shared chat cannot use up your replies. When it pauses, it tells you once, with the time replies resume. Commands always work.
- **One download per photo.** The Telegram archive and the assistant used to download the same photo and voice note twice; they now share one download.
- **A full file store is said once.** When the file store is full, the device now tells you once, with how to make room, and each photo you send gets one short reply. Before, every photo got a long reply that explained the full store again and asked which files to delete, and the device itself said nothing.
- **Late messages show their time.** A message or photo that arrives late, or is delivered again, carries the time it was sent, so the assistant does not take it for a new one.

Provider failures, spend and long reports:

- **Out of credit or a rejected key means no requests until it is fixed.** When every provider you have a key for is out of credit or rejects its key, your next messages make no request at all: you are told once what happened and what to do (add credit, or update the key under Assistant > Models), your next message gets one short line saying it was not answered, and later messages wait quietly. The check every 30 minutes, or a new key, is the only request until then. Before, each message asked the provider again and repeated the same message.
- **An out-of-credit provider is set aside everywhere.** When a provider refuses for credit or rejects its key, every part of the device stops asking it: replies, background helpers, memory, photo descriptions, speech and the download check. It is asked again after 30 minutes or when its key changes, and you are told once. This now holds across a restart, so a restart no longer costs one more refused request or a second message.
- **One message when a turn fails.** A failed turn used to send a "switching to" message for each provider it tried and then a failure message. It now sends one message that names the first cause, says when your message was not answered, and lists what the turn had already done.
- **A daily spend warning.** Each provider warns you once a day when its spend passes 5 USD or three times your usual day, whichever is larger (or the limit you set for it).
- **Long reports arrive whole.** A helper's report longer than 16 KB was cut and passed on as if complete. The whole report is now saved as a file in its project, and the reply says where; a report left in a helper's sandbox is marked as not retrieved, and a helper that stopped early keeps its partial answer.
- **A cut answer gets more room.** When a long tool call late in a turn is cut, the one retry now always has more room than the first attempt, so it is not cut twice and handed to another provider.
- **A request the device could not send is not blamed on the provider.** It is resent once only after memory recovers, never switched to another provider, and the reply says the device was short of memory.
- **No working memory spent on these additions.** The machinery behind turns and helpers now lives in the device's larger external memory, so about 3.8 KB of the scarce internal memory every reply needs is back, more than this release's additions took.
- **The device starts reliably however much it grew.** A fault that entered late in this release's development could put the device in a restart loop moments after it started: the startup path had grown to fill the small space the start itself runs in. The heavy startup work now runs in its own larger space, every start is checked against a floor that leaves room, and the check fails a release loudly before it can reach a device.
- **A notice reaches you without Telegram too.** A one-time notice about your device, such as a settings storage that filled up, used to reach you only over Telegram. It now reaches the web chat as well when Telegram is not set up, and a notice raised during a restart is kept for you, so nothing goes unsaid because of how you reach the device.

PDFs, connectors and the web page:

- **PDFs on every key you have.** The assistant makes a PDF through OpenAI's sandbox when you have your own OpenAI key and Code sandbox is on, otherwise through Anthropic's sandbox with your own Anthropic key, otherwise with the device's own PDF writer (text and tables). With an SD card the file is kept under Files and sent to you on Telegram. The Code sandbox switch shows which route is ready right now.
- **One switch for the code sandbox.** A Code Interpreter connector card could hide OpenAI's sandbox from every PDF request. Code sandbox under Tools is now the only control; a card from an older version moves into it once. The prompt, the switch's status line and the routing of a file task all follow one rule, so the assistant never says "not possible" and "available" in the same breath.
- **Mistral connectors tell the truth.** A confirmed connector stays confirmed across a restart. While one is not confirmed, the device checks again every 30 minutes, the card says why the last check did not finish, and Check Now runs the check alone. A connector your Mistral workspace does not offer is no longer sent to Mistral, and the card fills in Mistral's own connector id.
- **Sign-in and key minting work from the web page again.** The MCP sign-in buttons and the Cloud access key mint were answered by the wrong handler; they now reach their own.
- **The web page.** Switches under Tool use save the moment you flip them and are no longer reset by the page's refresh; the Primary provider saves on change; a card you have not saved keeps your edits when another card saves; the "?" next to each setting opens its own help; a slow voice list can no longer overwrite the voice you just picked; Mistral's console is called Mistral Studio everywhere.
- **New on the web page.** A banner on Home when the settings storage is almost full, and a Health row that says how full it is and which saves failed; a turn that switched providers names each one under its reply; the chat says when older history is still being indexed and can load older messages; and a Telegram archive view under Memory to browse by chat and day, open an item and export a day as a ZIP.
- **A file that cannot be sent says so.** When a file queued for Telegram fails to upload, the chat gets one line naming it and saying it is still under Files, instead of silence.
- **Lighter page loads through the cloud.** The page and its script now load as two smaller responses, so the page fits the cloud link with room to grow.

Spend ceiling and default models:

- **A monthly spend ceiling, on by default.** Paid AI calls pause once a calendar
  month's estimated spend across all providers reaches 20 USD (change it under
  Assistant > Usage). The device stops the calls itself, so a provider account on
  auto-recharge cannot run away; you hear about it once on Telegram, once in the web
  chat and on the device screen, and raising the ceiling or the new month lifts it.
  Devices set up before this update keep their models and get one message about the
  ceiling on their first start. Every paid call counts: helpers on every provider,
  memory, photo descriptions, speech, images, file checks and message screening, at
  the usage the provider reports or a high estimate where it reports none. A reminder
  or wakeup due during a pause runs soon after it lifts. [Monthly spend ceiling](spend-ceiling.md)
- **Monthly limits per provider, as hard stops.** A provider budget's $ per month amount
  now pauses that provider alone for every paid call once it is reached (replies move to
  the next provider, helpers start elsewhere), with one message per channel naming the
  provider and the limit and a heads-up at 80%; raising it lifts the pause at once. With
  provider limits set, the overall ceiling is off unless you choose one, and you can turn
  it off yourself. A daily spend warning of your own replaces the built-in one.
  [Monthly limits per provider](spend-ceiling.md#monthly-limits-per-provider)
- **Cost-conscious default models.** New setups run the assistant on each provider's
  standard model (Claude Sonnet 5, OpenAI's mini class, Mistral Medium, GLM-5.3) and
  helpers, photo captions, routines and the nightly dream on its cheapest model.
  Routines, reminders, wakeups and the dream now always run on the cheapest model with
  light reasoning, whatever the assistant runs on.
- **A release check on internal memory.** A release image whose static internal RAM
  grows past its recorded ceiling now fails the release gate.
- **A storm check before every release.** Both bench devices now run eight storms before this update ships: a full settings storage, the same message served many times, a provider refusing payment, a provider stuck on the same error, low memory, a crash in the middle of an answer, a full file store and an assistant claiming a save it did not make. The release refuses to ship until the device stays usable, never loops, stops paying for repeats and tells you exactly once through all eight, on the very image being released.

Settings storage and helpers:

- **Helpers survive a full settings storage.** A helper's record now lives in a file in
  flash instead of the small settings storage, so a restart while it runs no longer loses
  it silently. If the file cannot be written, you hear "On it, but storage is full, so
  this helper will not survive a restart." instead of a plain "On it."
- **Finished work is not run again after a restart.** The device remembers the last 8
  helpers that finished (name, project, the file the result went to, when), and the
  assistant sees them after a restart, so it no longer starts the same research again and
  sends its report twice. A helper whose result was lost in a restart is reported as lost,
  not "expired".
- **Less churn in the settings storage.** The battery model is saved at most once an
  hour instead of every few minutes, the "update available" message is sent once per
  version even when its note cannot be saved, the managed-agent ids moved to flash files,
  and Telegram display names keep only allowed chats. A routine fires only after its next
  time was saved, so a restart cannot fire it twice.
- **Spend counts survive a stale copy.** At start the month's spend counters are checked
  against the daily history and caught up when they were behind.
- **Honest saves.** Removing a safety exception that could not be saved now says so and
  keeps it (before, it came back after a restart), and a flash write that fails no longer
  shows as a full settings storage.
Models:

- **The whole model list, kept up to date.** Each provider's model list is read whole and kept in flash, up to 160 models per provider: the Cumulo list (about 95 KB) used to stop at 64 KB and fall back to 12 models. Each model shows its price or "price unknown", one model's two spellings take one place, models past their shutdown date are left out, and the list says how old it is. Nothing about it is kept in settings storage any more, which frees room there.
- **What the picker offers is accepted.** Switching models from a chat, starting a helper and saving a model on the web page now use one check, so a model the device lists (Claude Sonnet 5.5, for example) is never refused by another part of it. The built-in starting lists now name current models, including Claude Haiku 5.5 and GPT-5.6 Sol.
- **A model you chose keeps working.** A helper started with no model named runs the helper model you chose, also on Cumulo when it was saved without its "openai/" prefix (it used to run the cheapest model on the list). If a provider's list stops naming a model you chose, it keeps running and you are told once. OpenAI's gpt-5.6, which OpenAI answers but does not list, is accepted.
- **A provider whose key you removed is skipped.** When the provider set as the assistant has no key, the device answers on a provider that has one and tells you once, instead of failing with a rejected-key message. With no key anywhere it says "No AI provider has a key: add one under Assistant > Models." instead of "Done."

- **The assistant looks up current models itself.** It asks the device for a provider's model list when it needs a model id, instead of carrying every list in every message, so each message is smaller. A switch to a model the saved list does not have says so, with the list's date, and a fresh list is fetched after the turn.
- **Model dropdowns refresh when you open them.** Opening a model dropdown shows the saved list at once, fetches a fresh one and then says "Updated" with the time. Each list is also refreshed weekly and after an update, and no provider's list is fetched more than once an hour.
- **More models to switch to.** The assistant can switch itself to a Z.ai or Cumulo Nimbus model too. A Cumulo Nimbus model id asked of another provider is refused with the name that provider uses.
- **A question is asked once.** When a reply already ends with a question and the assistant also sends the same question reworded, the copy is no longer added below it; a different question still is, and the chat history keeps the reply and its question as the one message you received.

## v4.5.16 - No more restarts every few hours

A fix release for a restart found on a desk device and reproduced on a bench device before the fix.

- **No more restarts every few hours.** The device restarted itself about every three and a half hours, and during busy moments more often. A routine or a message that called a tool for longer than about 8 seconds held the memory card, and the device's main loop waited for the card with no time limit until the watchdog restarted the device. The main loop now only tries the card for a moment and, when it is busy, skips that round of upkeep or keeps the event for the next round, so a long tool call can no longer restart the device.

## v4.5.15 - Working memory is back

A fix release on top of v4.5.14, found by the release test runs on two bench devices before v4.5.14 reached any desk device.

- **Working memory is back.** v4.5.14 started with about 4.5 KB less free working memory than v4.5.13, so every message had that much less room before the device refused it. Twelve long-lived buffers (the web memory echo, the system message prompt, the connector sign-in handoff and the pending Telegram voice, attachment and media slots) now live in the device's large external memory. Each request now starts with slightly more free working memory than on v4.5.13: on the test device 26.3 KB against 26.1 KB, and 42.5 KB against 42.2 KB at idle.
- **A night cut short by a restart says so.** When a restart interrupted the nightly upkeep, its routine record showed a failure with no reason. It now reads "the device restarted during this run".
- **A crash is not blamed on an older crash.** When the newest crash left no saved report, the boot row named the cause of an earlier one. It now says the cause is unknown.

## v4.5.14 - No repeated messages, no silent losses, a reason for every failure

Found on a desk device between 13 and 21 Oct, and reproduced on a bench device before each fix. Its small settings storage filled up on 14 Oct, and from then on several things went wrong together:

- **Telegram repeated itself.** The device could no longer store which messages it had handled, so Telegram served the same ones again every few seconds: a photo was taken in 17 times, one batch of messages was answered 11 times, and on 21 Oct one page of six messages came back 50 times, each time as a paid turn and a duplicate notice.
- **Saves failed in silence.** Settings answered "saved" when nothing was stored, and most of October's spend and every change to the assistant's notes lived only until the next restart.
- **Memory was lost.** Facts you asked it to remember were thrown away while the embedding provider (the one that indexes memories) was out of credit (8 of them on 13 and 14 Oct), and after a restart a clean-up pass deleted the photos, voice notes and full tool outputs of older messages.
- **Failures had no reason.** A crash left no readable cause. On 18 Oct the nightly dream failed on Anthropic, then on the two providers it switched to, and only the last provider's bare "HTTP 400" was kept; asked why, the assistant guessed.
- **Spend ran on.** A provider that was out of credit was asked again on every message, a wrong model name was sent two to four times, and every turn resent the same 30 KB of instructions at full price. A turn that switched providers filed every provider's spend under the last one, and a failed turn's spend was not counted at all.
- **Replies claimed work that never happened.** Between 16 and 18 Oct replies said a plan was written, research had started or a note would survive a restart when none of it was true, and six replies promised 34 research helpers that never started. The nightly dream sent its error notices to Telegram at about 03:30.

### What changed

Telegram and the settings storage:

- **Messages are never handled twice because storage is full.** The device remembers which Telegram messages it has handled in memory while it runs and only keeps a copy in its settings storage for restarts. When that storage is full, Telegram still learns the messages were handled, so nothing repeats. A restart right after a message can repeat that last batch once.
- **Commands in a burst run as commands.** Several messages sent quickly are still answered together, but a command among them (such as `/skill approve`) now runs on its own, in order, instead of being read as part of the conversation. If the device restarts in the middle, it repeats at most the message it was handling at that moment, never a command it had already finished, and a forwarded message that starts with `/` is read as a message, never run.
- **The device backs off when Telegram answers with an error.** Any error answer, including "too many requests", now makes the device wait before it checks for messages again, for at least as long as Telegram asks, instead of asking again every second.
- **The settings storage keeps room for what keeps the device safe.** The last 24 free entries are kept for the Telegram message position, the update rollback guard and the cloud sign-in, so a filling device no longer repeats messages or loses the ability to roll back a bad update. Background saves (caches, counters) are refused first, and rebuildable caches are cleared to make room. If even that is not enough, your own settings still save and only background saves wait, down to a last reserve of 8 free entries for the Telegram position and the update safety net: a save that would take one of those is refused too, and the device tells you ("storage full").
- **Spend and the assistant's notes are kept.** The usage ledger and the assistant's scratchpad were rewritten in the small settings storage after every message, so once it filled, their changes lived only until the next restart. Both now live in files in flash. The first start of this release carries them over, and the old copies are removed only once this release has proven itself (an update that rolls back still finds them). A save that fails is retried until it lands.
- **Saves that did not happen say so.** Removing, renaming, approving or promoting a Telegram chat, the fallback rules, the scratchpad and the memory settings now answer "storage full" when the change could not be stored, instead of a silent "saved". Removing a chat can no longer leave it as an owner, and only chats on the allowlist keep a display name.
- **See what fills the settings storage.** The device tells you once on Telegram when a setting could not be saved, the device log names the setting that failed, and the web API lists every stored setting with its size (never its value). The assistant's device status reports the storage's free space, the saves that failed since boot, the last setting that failed to save (never its value) and whether the Telegram read position was saved, so when the same answer repeats it can point at the device instead of guessing about your phone or app.
- **An update never starts without its safety net.** If the rollback guard cannot be stored, the update stops with "storage full" instead of installing an image that could not roll back, and a crash-looping image now rolls back even on a full storage.
- **Helper jobs survive a full storage.** Tidying the job list could erase a running job's record when the storage was full; running jobs are now never moved or erased.

Memory and history:

- **Facts you ask it to remember survive a provider outage.** When the embedding provider refuses (out of credit, key rejected, offline), the fact is kept on the device and stored automatically once the provider works again. Every save ends as stored, waiting or not stored, and the assistant is told which, so it no longer says "saved" for something that was not. While the provider keeps refusing, the device stops calling it on every message (each doomed call delayed the reply by 1 to 2 seconds), still finds the waiting facts by keyword (without copying the whole memory store, and skipping that search with a note when the device is low on memory), and says when its recall is keyword-only.
- **Attachments survive a restart.** After a restart the device looked at only the newest few hundred saved messages, and the next clean-up deleted the attachments of every older one. It now deletes no attachment until it has looked at every saved message: right after a restart it works through the rest in the background, in small steps, pausing while a reply is written. The clean-up never runs during a reply, and history files still age out after 30 days. A search of old history reaches about three times further per step and says how far back it got.
- **Every Telegram message is kept on the SD card.** Each message as it arrived, every photo at the full size Telegram has, voice notes, documents, videos and stickers (files up to 20 MB), and every reply in full before it is split into parts. Chats not on your allowlist are kept as text only. Nothing is deleted by age and the clean-up never touches it; if the card runs low, the oldest days go first (chats not on your allowlist before your own), the newest day of your own chats is always kept, and you get one message about it. Read it through the device's web API; the files also show, read-only, under Memory, then Files.
- **Memory answers that tell the truth.** Pinning a memory that is already pinned says nothing changed. A note that could not be saved says it lasts only until the next restart, on the web page too ("kept until restart only"), and the assistant's notes say so until saving works again. Since the notes now live in a file in flash, a full settings storage no longer stops them saving.
- **Memory search results stay in their conversation.** Results of a memory search went to whichever conversation spoke next; they now go back only to the conversation that asked. On a device shared with other people, the same fact saved by two people is kept for each of them.

Spend and providers:

- **Each provider's spend goes to that provider.** When a turn moves between providers, each one's tokens, cache reads and writes included, are filed under the provider and model that billed them, and the turn's summary lists each of them. A turn that fails after some rounds still counts what those rounds cost, and a routine or the dream reports its own spend, never the previous turn's.
- **An out-of-credit provider is set aside.** Once a provider refuses for lack of credit or rejects its key, it is skipped, and later turns go straight to the next provider until you change its key or model, or a check 30 minutes later succeeds. This holds on every kind of turn, plain single-answer turns and conversation compaction included, and an out-of-credit provider gets one notice per episode, not one per turn; memory saves on the same provider share that notice. A bad request is never repeated: a wrong model name gets one request, not two to four.
- **Helpers never fall back to the priciest model.** A research helper asked for a model its provider does not offer now runs on the cheapest model that provider lists, never on whichever is listed first (often the most expensive), and the assistant is told the swap, including when no model was named. If none of the listed models has a known price, the helper does not start and you are told why.
- **Repeated instructions cost about a tenth.** The instructions sent with every turn are now ordered so the part that changes only with your settings or the day comes first and the per-message part last, and providers bill the repeated part at about a tenth of the price. On a test pair of turns a minute apart, the second read 99% of it from the provider's cache (about a third before).
- **Cache pricing for OpenAI and current prices.** OpenAI's cached and cache-written tokens are now counted and priced at each model's own rates (0.1x and 1.25x of the input price where there is no rate). New built-in prices: Claude Haiku 5.5, Sonnet 5.5, Opus 5.5 and Fable 5.1, GPT-5.6 (at its regular price; its promotional price runs until at least 21 Nov), GPT-6 Luna and Sol, GPT-6.1 Sol, Mistral Medium. A model with no built-in price is estimated at its provider's highest price, never a cheaper one.
- **Providers refuse less.** Every text sent to a provider is valid UTF-8 and within its size limit, so one broken character no longer makes every provider refuse the whole turn. Claude now chooses its own tool calls on every model, so Sonnet 5.5, Opus 5.5 and Fable 5.1 no longer refuse the final round, and a plain-text final answer is accepted. Claude, OpenAI, Mistral and custom endpoints share one 120-second limit per round (Z.ai keeps its 50 seconds), and Mistral errors now say why.

Crashes and low memory:

- **Every crash leaves a reason.** The next start writes down which part of the device stopped, where, and the exact error. The record stays on the device and shows in the device log, the device status and the history the assistant reads, so it can say why it restarted. The log keeps its first lines on every start, and routine network chatter no longer pushes the lines that lead up to a crash out of the log within hours.
- **After a crash, one message says what was lost.** It says in plain words what went wrong, names the request that was cut short (for example your photo from 12:30) and asks you to send it again. A crash during a routine or a background task, such as the nightly memory upkeep, waits for the next time you talk to the device instead of messaging you at once.
- **Low memory is handled, not crashed into.** Every failed memory allocation and every new memory low is recorded in the device status with what was running at the time. The cloud dashboard's status updates go straight out while a reply runs; only a large cloud page shares the device's one secure connection with the reply, and it waits its turn or the cloud shows a short busy page and retries. Large pages on your own network are sent in small pieces while a reply runs, background work starts only when there is memory for it, and a provider check put off for lack of memory runs once memory recovers.

The nightly dream:

- **No more messages at night.** When the nightly memory upkeep (the dream) failed, its error notices were sent to Telegram at about 03:30. Background turns now keep their notices to themselves; the result is recorded in the timeline instead. When the dream has something to tell you, it now waits for your next conversation instead of arriving at night.
- **The dream says what it did.** The timeline row now reads ok only when every memory it saved landed, and gives the counts: how many were stored, updated and failed. A failed night names the cause; a deferred night says when it will try again.
- **A failed night tries again, a few times.** A night that was deferred for low memory, or failed for a passing reason, retries 15 minutes later, up to three times before 07:00. Repeated failures no longer switch dreaming off; after three failed nights in a row you get one message the next time you talk to the device.
- **A restart no longer hides a night.** If the device restarted during the nightly memory upkeep, the night looked like it never happened: the previous night's result stayed, nothing was written down and no retry was made. The device now notices the interrupted night at startup, records it as failed in the timeline, and tries again the same night while it is not too late. A damaged state file or an old leftover from an earlier night is ignored, never reported as a new failure.
- **Memory only.** The dream can read and save memories and tidy the scratchpad, and nothing else: no files, helpers, web searches or routines in the middle of the night.
- **Storage trouble is said, never looped on.** If the device's internal storage is not mounted or refuses a write, the dream still finishes, still stops after three tries and still tells you about a failing streak; its row ends "state not saved" with the reason, and the health panel shows an Internal storage row. Saving settings or chat state on unmounted storage now fails at once instead of filling the log.

Replies and failures:

- **Replies say only what happened.** Before a reply goes out, the device now compares what it says was done (saved, written, started, sent, pinned, survives a restart, checked live, a figure read from a label) with what the turn actually did and saw. When they disagree, the assistant first gets one chance to do the work or rewrite the reply; when that cannot run or does not fix it, the reply ends with one short line, for example "(Correction: that has not been saved.)".
- **Promised research helpers start.** When the assistant says it started research helpers, they now start, or you are told plainly that they did not, and anything in its answer the device cannot understand is reported instead of dropped. That holds for an answer that was cut off or could not be read too: if the part you receive says helpers were started, it ends with the line saying none were. The assistant sees which helpers it started, which finished and which were refused and why, from the device's own job list.
- **A failed turn says why.** The first thing that went wrong is kept, along with every provider that failed after it, and it now reaches every place a failure shows: the reply ("That didn't finish - anthropic: ... (openai and mistral also failed)"), the turn's summary in the chat, the device timeline, the dream's line, the routine's record and the assistant's device status, so it can answer "why did that fail" from what was recorded. A turn where no provider answered is no longer reported as a provider switch.
- **A failed turn says it plainly.** The closing notice now names the first cause in the assistant's own words, never the provider's raw error line, and it suggests asking again only when asking again can help (a busy server or a dropped connection, not a refused request). When helper jobs are still running, the notice says so and that their results will arrive, and it no longer claims nothing is running.
- **Failures explained from evidence.** The assistant is told to give only causes it can show, and to say when the cause is not recorded instead of guessing.
- **The turn summary is always written.** A long summary used to be dropped without a trace; it now shortens to fit.
- **Research results say whether anything was looked up.** A helper's answer to a live question (a status, today's weather, prices) that ran no lookup is marked as not checked, and the assistant sees how many tools and web searches each helper ran.
- **Cleaner replies.** Leftover tool markup, private reasoning and wrapper tags never reach a chat. An answer cut off at the length limit is retried once with more room; if it is still cut off, none of its actions run and you get the part that finished with a short note that it was cut off.

Smaller fixes:

- **Battery health no longer blocks an update.** Battery health is an estimate learned from use, and a desk device that rarely runs down can read low without a way to fix it. It is now labeled an estimate, never stops an update, and a low reading only adds a note to keep the device on power while it updates.
- **Fewer storage errors on Freenove and CYD boards.** On boards whose SD slot is SDMMC, the device tried to download the larger sound set through the wrong card driver, and logged a storage error every second or two, forever. It now keeps to the built-in sounds on those boards.
- **Cheaper meal logging.** Logging a meal no longer reads and rewrites whole files: a new "add rows" action writes only the new line, and a "last rows" read looks only at the end of a log.
- **Hosted Virtual Nimbus.** With no Anthropic model picked, the hosted assistant now uses Claude Haiku 5.5 instead of Claude Sonnet 4.6. A model you picked is unchanged.

### What you will notice

- One answer per message, even when the settings storage is full, and a command sent in a burst gets its own answer, in order.
- The cloud dashboard keeps updating while the assistant is replying, instead of stalling for up to 20 seconds and then showing busy.
- A research helper asked for a model its provider does not offer runs on the cheapest model that provider lists (the assistant is told which), not the most expensive one.
- At most one Telegram message per start when a setting could not be saved: "settings storage is almost full, so some changes may not be saved. To free space, open the device web page and remove connectors or provider keys you don't use."
- "storage full" in place of "saved" when a change could not be stored.
- When a provider runs out of credit, one message that names it and the provider answering instead ("... says the account is out of credit. Add credit on its billing page; until then, mistral answers."), and no more refused calls to it.
- After a crash, one message such as "Nimbus restarted after a crash while answering your photo from 12:30. That reply was lost, so please send it again if you still need it."
- No messages at night: anything the nightly upkeep has to tell you arrives with your next conversation. After three failed nights in a row, one message the next time you talk to the device: "Nightly memory upkeep has not worked for 3 nights in a row (...). It keeps trying each night. To pause it, send /loop off dream."
- A short "(Correction: ...)" line at the end of a reply that claimed something the turn did not do.
- Asking whether a fact was saved while the embedding provider is down gets an honest answer: it is waiting, and it is stored later on its own.
- Battery health shown as "Health (estimate)".
- "Updated to v4.5.14" on Telegram once the update has proven itself.

### Before and after the update

- **Before, on a full device.** v4.5.13 cannot tell when the update's rollback guard fails to save, so on a device that already reports a full settings storage, remove one connector or provider key you do not use first (Assistant, then Connectors or Models). If the battery health reads low, v4.5.13 asks before it installs: choose Install Anyway while the device is on power.
- **Nothing to set afterwards.** The install takes about two minutes, and the update counts as proven after two more minutes of healthy running, when "Updated to v4.5.14" arrives on Telegram.
- **Restart once to give back the old copies' space.** The spend record and the assistant's notes move into files at the first start, but their old copies stay in the settings storage until the first restart after the update has proven itself, so a return to v4.5.13 still finds them. After "Updated to v4.5.14" arrives, restart from the web page (Device, then Restart); a nearly full device gains the most room.

## v4.5.13 - Prices and usage per model

Asked for by the owner: prices were set per provider, though models from the same provider cost differently, and the usage graphs showed providers only. Checked on a desk device over turns on three router models and by four adversarial review rounds over the change and the release.

- **Prices per model, usage per model.** Each model now has its own price: two models from the same provider no longer cost the same, and a provider's dollar budget adds them up. The Usage page lists this period's spend per model, the Spend over time chart shows models (or providers, your choice), and Prices takes dollars per million tokens for each model, with a last row that sets the provider's default in place of the estimates. Cumulo usage is priced at what Cumulo bills for each model. Models you have not priced use built-in estimates, marked ~.
- **A dollar budget now counts built-in estimates.** A dollar cap used to count only the prices you had entered, so a cap with no prices never stopped anything. It now counts every model at its price, built-in estimates included, and stays off only for a model nothing prices (such as a custom endpoint model you have not priced). If you set a dollar cap without entering prices, check it under Usage, Budgets: the cap may now stop a provider when its estimated spend reaches it.
- **Going back to an earlier release.** An earlier release keeps your usage, budgets and provider prices, and reads the per-day history (each day's spend is still counted). It ignores the per-model prices and per-model spend, which come back if you update again. Spend recorded while the earlier release ran has no model, and that release may also have reset its settings, so after the update that spend is priced at the provider's highest known price; when the device can tell the earlier release ran (it rewrote the history), the whole billing period of each provider it used is priced that way (the per-model rows start again with your next turn). The history it rewrites while you run it records days without the model.
- **A storage failure never makes spend cheaper.** If the device could not save its usage (settings or flash storage full) and then restarts, spend it can no longer tie to a model is priced at that provider's highest known price, never at a cheaper default, so a dollar cap cannot lift early. The same goes for a model the device could not keep a row for, and for this period's spend after Erase Storage on a device with no SD card. Usage from before this update is priced at your default for that provider, else the highest price you or Cumulo set for one of its models, else the built-in estimate.
- **Spend goes to the model that answered.** When an attempt failed partway through a turn and another attempt answered (the same provider again, or another one), the turn's spend is filed under the model that answered, never under a model the failed attempt named.
- **Easier to read amounts.** The Spend over time chart's lines land on round amounts, and money shows two decimals unless an amount is under a cent.
- **Cumulo prices right after an update.** A device with a verified Cumulo key now fetches what Cumulo bills for each model on its own shortly after it starts, instead of showing estimates until you press Verify.

## v4.5.12 - Updates on a busy device, a reset that erases, keys that apply at once

Found by hardware checks on two desk devices (a full factory reset read back from raw flash, a device with Telegram and the cloud link that could not update), a live check of a fresh hosted Virtual Nimbus on v4.5.11, and adversarial reviews of each change and of the whole release.

- **A busy device updates over the air again.** A device with Telegram, the cloud link and audio on could refuse every update check with "Can't check now: low memory", the daily one included. When the update cannot get memory of its own, it now runs on the assistant's own task between messages; while an install runs, new messages wait. Nothing is paused or restarted, so Telegram keeps working afterwards.
- **A full factory reset erases the internal storage.** Deleted routines and chat state used to stay readable in the internal storage after a full reset to anyone with the board and a flashing tool. A full reset now erases all of it before it clears the settings; if the erase cannot finish, the reset stops and the device keeps its settings. Files on the SD card are deleted but not overwritten: to hand a device over, remove the card or format it on a computer with an overwriting format ([security](security.md)).
- **A key added later works at once.** A Cumulo, Z.ai or custom endpoint key added on the web page after the device started left research helpers failing with "isn't configured" until a restart. It now applies to the next helper.
- **Helpers on the Cumulo router get time to finish.** A router helper now has 120 seconds to answer (Z.ai 50 seconds, under its own cutoff) instead of 30, so a normal brief on a reasoning model no longer times out and then passes on a retry.
- **Answers from reasoning models are read.** A model that sends its answer after a "thinking" part (Mistral's mistral-large-4-0, Anthropic with thinking) was reported as "couldn't read its result" after it had run. Every reply reader now takes the answer text.
- **A quieter setup mode.** A new device waiting for Wi-Fi no longer logs a settings error every five seconds.

## v4.5.11 - Helpers that run on your Cumulo key

Found by a live check of a fresh hosted Virtual Nimbus on v4.5.10 with only a Cumulo key.

- **Research helpers run on your Cumulo key.** When the assistant asked for a helper on a provider you have no key for, the helper failed even though the Cumulo router offers that model, and the assistant had already said it started. A helper now runs on the router when you have no key of your own for its provider, on a desk device and on a hosted Virtual Nimbus. A connector task (your calendar, inbox or workspace) never runs on the router, because the router cannot use your connectors; it is refused with the provider that can.
- **A hosted Virtual Nimbus knows where a message came from.** A message typed on its web page is described to the assistant as the web chat, not Telegram, so replies and reminders go back to the page.
- **Hosted settings that do not apply say so by name.** Device-only switches on a hosted page (such as automatic updates) are refused with their real name instead of an unreadable message.

## v4.5.10 - A hosted Nimbus that keeps its promises, helpers that say what they did

Found by a new joiner's journey on a fresh hosted Virtual Nimbus with only a Cumulo key, a second journey on a freshly provisioned desk device, a page-by-page review of the public docs, and six adversarial review rounds over the change set.

- **A hosted Virtual Nimbus now behaves like a device.** A Claude or Mistral pick over the Cumulo router runs that provider's own API with the full tool loop, so memory saves, searches and research actually run instead of being narrated. With only the Cumulo key, memory embeddings and research helpers run through the router, the assistant knows the real time in your time zone and that it is an online hosted instance, and the key verifies so the model picker fills.
- **Hosted settings apply or say no.** Primary provider, fallback order, directive, time zone and Clear conversation take effect and read back; `/clear` clears without a model call; Files work on the instance disk; routines, skills and wake-ups answer "Not available on a hosted Nimbus" instead of a false "Saved". Usage counters survive key and model saves, the hosted page gains the last-turn, log and error-log views, and those views mask keys. A key saved earlier with a surrounding space is kept, trimmed.
- **A refused model gets an answer, not a dead assistant.** If the Cumulo router does not offer the model you picked, the turn is answered by the model you used last, or the router default, and the reply says so. On a desk device your Orchestrator pick then moves to the model that answered, so choose another under Assistant > Models if you want a different one. The Cumulo list keeps the router default and one model of each provider family, drops ids the router cannot serve, and keeps a pick's real context window.
- **Helpers say what they did.** A Mistral helper asked for your calendar or inbox that never ran the connector opens its answer with that fact, and nothing from it is written to memory as a fact. Text that merely uses the words Linear, Notion or Slack is not mistaken for a connector request. A helper that may have started is never spawned again, on any provider, on a device or a hosted instance. When the model calls a reply field or a connector name as a tool, the error tells it the real way back.
- **Z.ai answers in time.** It now asks for bounded reasoning and waits at most 50 seconds instead of over four minutes, and says so when the provider did not answer.
- **Fewer wrong turns on the device.** The assistant describes the board it was built for. A request the device could not finish sending because memory ran low is sent once more after memory recovers, and the message says memory, not connection. A device without a Telegram bot, or in public mode without an allowlist, is never steered toward a Telegram tool it cannot deliver with, so a web reminder arrives without an apology. Saved helper reports start at the report.
- **Web page and connectors.** Saving a Mistral Studio connector checks your Mistral workspace right away and on boot; the connector card keeps what you are typing while it checks; a key with a hidden character is refused with a sentence that now reaches the page; the Wake-ups control saves; the Factory Reset dialog says what it keeps; wording points at the real page locations.
- **Docs re-checked against the firmware.** 167 claims on 43 public pages were verified in the code and 161 corrected, including the battery cell count (a setting), the touch calibration location, auto-install behind your opt-in, the three Freenove panel images and the Linear connector sign-in.

## v4.5.9 - Honest saves, reminders that reach you, helpers that start

Found by two invented new joiners running 15 to 20 turn sessions on fresh boards, a blank-machine walk through the docs, and an adversarial review of the whole change set.

- **Saving settings is honest again.** On a device with several provider keys the settings store could fill up, and the web page still said "Saved" while nothing landed (connectors, provider switches, scratchpad). Every save now reports the failure (HTTP 507 with a plain next step), provider model lists moved out of the settings store into flash, and an already-full device frees the space on its first boot of this version.
- **Reminders and routines reach the place you asked from.** A reminder set in the web chat used to fire into an empty Telegram list; it now lands in the web chat (and the open page picks it up without a reload).
- **The clock sets itself on every boot.** On a fast Wi-Fi join the time sync was skipped, so daily routines never ran and the device did not know the date.
- **Research helpers finish properly.** Anthropic helpers failed to start; results that arrived minutes apart were dumped raw instead of summarized; helper notes and summaries now stay in the chat history. The Z.ai host answers in its own words instead of a formatting apology, "remember these facts" writes every fact before it says so, a previous code answer reaches the next turn whole, and a Tavily key enables web search immediately.
- **Web chat replies pair with their own message.** A failover notice or a late summary can no longer appear under the next question; /clear starts a genuinely fresh conversation.
- **Memory search finds partial matches**, best match first, instead of requiring every word.
- **Installer and build.** The command-line installer keeps its board and screen checks on every Python, picks the right Freenove image for the screen size, and the firmware's web-server libraries are pinned so a tagged release rebuilds to the same bytes. Docs for a first install on Linux, macOS and Windows were corrected end to end.

## v4.5.8 - A factory reset you can trust, voice that starts now, memory on Mistral

- **Factory reset now erases everything, and says so first.** Settings > Reset opens a
  choice: "Reset settings" returns every setting to its default and keeps your Wi-Fi,
  keys, and memories; "Factory reset" erases all of it - Wi-Fi and passwords, provider
  keys, paired computers, settings, memories, routines, and logs, including the SD
  card - with the full list on screen before you confirm. The erase refuses honestly
  if the card holding your memories is not readable ("Reseat the SD card and try
  again"), and the confirm button needs a second deliberate tap, so a bounced touch
  can never erase the device.
- **Voice and web messages start right away.** A hold-to-talk or web message used to
  wait for the next Telegram check, up to half a minute. It now starts at once, and
  Telegram messages still arrive as before.
- **Two devices no longer end up with the same name.** A second Nimbus set up next to
  a running one now calls itself Nimbus-2 - its setup network and web address stay
  distinct.
- **Mistral works for memory.** Choosing Mistral as the memory (embeddings) provider
  now works; before, every save failed. If the memory store and the model disagree on
  size, the device says exactly that instead of pretending nothing matched.
- **Rate limits name their window everywhere.** A Virtual Nimbus and background
  helpers now say which limit was hit and when it resets, the same way the device
  already did.
- **Behind the scenes:** the release pipeline's remaining actions are pinned, and a
  weekly full build of every firmware variant guards against silent rot.

## v4.5.7 - Voice that responds instantly, setup that signs you in, connectors that really work

- **Letting go of the mic responds instantly.** Releasing the hold-to-talk button now
  changes the screen and ring at once, shows a thinking state while your request is
  processed, and ends with the reply. Off Wi-Fi, the answer comes back in about two
  seconds and says the real reason: "No network. Check Wi-Fi and try again." Every
  failure now names itself (provider error, nothing heard, busy) instead of a
  catch-all "didn't catch that".
- **Publish Setup Network now walks you through it.** The button confirms what happens
  next, and the device screen switches to the setup network: the network name and
  password, a join QR, numbered steps, and a sign-in code that the sign-in page
  actually accepts. Tap the code to enlarge it. The code field on the phone no longer
  capitalizes what you type, and every card fits the screen.
- **Wi-Fi status is back on the screen.** The header shows connected, searching, or
  not set up, plus an amber AP marker while the setup network is up.
- **Mistral connectors work, verified against your Mistral account.** The device now
  asks Mistral which connectors your account really offers and uses exactly those;
  Google Calendar, Notion, and Slack pulls were proven end to end. Connector turns no
  longer stall for a minute, and a rate-limit reply tells you the actual limit you
  hit and when it resets.
- **A Virtual Nimbus now matches the device.** It runs sub-agents, uses the same
  connectors, and handles Telegram the device way: nobody is trusted by default, and
  you approve each chat from its own web page with the roles you already know.
- **The sign-in page keeps everything behind it hidden** on the phone until you sign
  in, and the chat no longer piles up old tool-call disclosures without their
  conversation.

## v4.5.6 - Stuck key checks clear themselves, clearer Mistral connector setup

- **A key check stuck on "Verification deferred" now recovers, and Verify works for
  every provider.** The Cumulo Nimbus and Z.ai keys were missing from the manual
  re-check, so their Verify button did nothing, and a check deferred during a
  low-memory moment could be abandoned and never retried, leaving the key stuck
  "deferred" for good. The check now retries itself once memory frees, and Verify
  re-runs it on demand for every provider.
- **Mistral connectors tell you where to finish setup.** Turning on a Mistral
  connector (Google Calendar, Notion, Slack, or a hosted tool) now says plainly that
  it is authorized in your Mistral account (La Plateforme > Connectors), not on the
  device: add your Mistral key here, then turn the connector on in Mistral. Before,
  an enabled-but-unauthorized connector looked on but did nothing, and the hint
  pointed at the wrong place.

## v4.5.5 - More free memory on the Freenove, clearer key and memory checks, a Safety activity view

- **More free working memory on the Freenove board.** The audio parts now release
  their buffers when sound is idle instead of holding them for the whole session, so
  the board keeps far more of its scarce internal memory free at rest, well above the
  low-memory floor. Sound still plays and records the same; the parts come back the
  moment they are needed.
- **A deferred key check now explains itself and retries on its own.** When you
  paste a provider key and the device is low on working memory, it saves the key and
  shows "Verification deferred" instead of a failed check. The badge and a line under
  the key field now say what happened and what happens next: the key is saved, and it
  is checked again automatically when memory frees up, or you can tap Verify to retry.
  Hovering the badge shows the measured numbers (the largest free block and the amount
  the check needs). The device re-runs the check by itself on a short, backing-off
  schedule while memory is tight, and the Memory health row notes when a check has
  been waiting a while.
- **A Virtual Nimbus now accepts your own provider keys from its web app.** Setting
  an OpenAI, Anthropic, Mistral, or Z.ai key on the Providers & keys page of a hosted
  instance now takes effect on that instance, the same as on a device: the key shows
  "Key set", the model picker unlocks, turns run on that provider, and the key
  survives a restart. Before, only the Cumulo Nimbus key took; the other providers
  looked saved but nothing applied. Z.ai is now offered as a direct provider on a
  hosted instance too. An unrecognized key field is refused with a clear error rather
  than being quietly accepted.
- **A Virtual Nimbus reports its real version, like a device.** A hosted instance now
  shows the same engine version a physical device shows (for example v4.5.x) instead
  of a container tag, and each release builds and publishes the hosted image so an
  instance is never left several versions behind.
- **Checking for updates over a remote connection no longer shows a gateway
  error when the check actually worked.** The device accepts an update check right
  away and runs the download-and-verify work in the background, so a check started
  through the remote link returns promptly instead of the connection timing out at
  the edge while the device quietly finished. The result still appears on the
  Software update panel once it settles: up to date, a new version, or an honest
  failure with the reason.
- **Cumulo Nimbus is now a selectable voice provider.** The web Voice settings and
  the device Sound menu both offer Cumulo Nimbus for dictation and spoken replies,
  alongside Mistral and OpenAI. Choosing it routes voice through the metered router,
  so a one-key device can speak without a separate OpenAI or Mistral key. An explicit
  choice of Cumulo Nimbus is honored even when another provider key is present, and
  the voice picker shows an honest hint when no Cumulo key is set.
- **Memory tools say why when embeddings are unavailable, and search still
  answers.** When the assistant cannot turn text into a vector, it now names the
  real cause (no embeddings key, a rejected key, a busy connection, an
  unreachable provider, a timeout, an HTTP error, or a provider that is out of
  credit or rate limited) instead of one fixed "provider offline?" message, and
  never shows a key. Memory search and archive search keep working through the
  outage by falling back to a labeled keyword match over your stored memories, so
  recall no longer reads as empty. Saving a memory during an outage is refused
  with the real reason rather than stored without a vector.
- **A new Safety activity surface shows what the scanner blocked or flagged.** Under
  Assistant, Safety, Activity you see a list of the most recent blocked or suspected
  items, newest first. From it you can approve an item to allow that sender, that exact
  content, or that pattern from then on, dismiss it, or report it to Cumulo if you
  subscribe. Approving is always scoped and bound to the gate it came from, never a
  blanket off switch, and the Allowed items list below lets you revoke any approval.
- **The LAN MCP endpoint no longer buffers a request before checking the device
  token.** An unauthenticated `POST /mcp` is refused with nothing kept in memory, and
  an authenticated request larger than 64 KB is refused rather than silently cut
  short. Normal MCP clients see no change.
- **Power off and wake, and button feedback, are now checked repeatedly on real
  hardware.** A repeated hardware test drives many power-off then wake cycles and confirms the
  device comes back each time with its settings intact, and a second hardware check confirms
  every actionable menu control gives its sound and ring cue and then the ring goes
  dark. No change to how the device behaves; these close gaps in what was proven.

## v4.5.4 - Touch works again on classic boards, honest display check, cloud-sync headroom

- **Touch responds again on the classic (display + ring) board.** v4.5.0 introduced a
  background display-health poll that shares the display bus with the resistive
  touch controller on the classic board and could pin touch. That poll is now
  off on those boards; the display and touch reads the board shipped with in
  v4.4.6 are back as they were.
- **The display check tells the truth on the classic board.** Because that
  board cannot read its display controller without disturbing touch, the
  installer, the boot log, the health panel and the device status now say the
  display "cannot self-check on this board, look at the screen" instead of
  reporting it healthy. A display that fails to start is still reported as
  such. The Freenove board keeps its full self-check.
- **Cloud sync no longer runs out of memory.** The relay staging buffers behind
  "Not enough memory right now" live in the large PSRAM, and the memory floor
  the cloud dial checks is sized for that; a serve of the full device page now
  leaves the scarce internal memory almost untouched. A release check keeps
  those buffers from creeping back.
- **An unseeded Freenove is offered no update rather than the wrong size.** The
  three Freenove screen sizes cannot be told apart by the hardware, so a board
  with no seeded type no longer guesses 2.8" and is skipped by typed updates
  until it is set up with the installer.
- Installer and test tooling: `tools/board_info.py` reads a board over USB
  without resetting it; the installer picks the provisioning image by board and
  cable; the on-device test suite measures the classic board honestly instead
  of skipping.

## v4.4.9 to v4.5.3 - stability under low memory, honest routines and storage

These releases shipped without separate notes. The user-visible changes across them:

- Turns wait honestly under low memory instead of failing over to a different
  provider, and routines that could not run say why.
- A message the device already handled is never replayed after a restart, and
  rapid messages are batched into one turn.
- A durable error log on the card or flash, readable from the device page.
- A loud "SD not detected, memories are on the card" banner when the card
  drops, instead of an empty Memory panel.
- A first-class memory restore over HTTP from a device backup.
- The Cloud access card can mint a Cumulo key for the device.

## v4.4.8 - GPT-6 Astra, current model lineups, router-driven Cumulo catalog

- **The Cumulo Nimbus model list now comes from the router itself.** The device
  reads the router's routable catalog (models with a confirmed price, across
  every upstream), so the Cumulo dropdown offers exactly what your Cumulo key
  can route, newest flagships first, including Anthropic and Mistral models
  through the one key. Size classes ride along from the router.
- **Current models across every provider.** The built-in model lists now lead
  with each provider's September 2026 lineup: OpenAI `gpt-6-astra` plus the
  `gpt-5.6` Sol / Terra / Luna tiers, Anthropic `claude-opus-5` /
  `claude-sonnet-5` / `claude-haiku-4-5`, Z.ai `glm-5.3` / `glm-5.2` /
  `glm-5.3-flash`. Defaults move up with them (OpenAI `gpt-5.6`, Anthropic
  `claude-sonnet-5`, Z.ai `glm-5.3`, Cumulo Nimbus `gpt-5.6`), and the 5.6
  tier names now carry their size, so fallback rules by size match them. The
  Cumulo Nimbus model list also lists newest models first instead of oldest.
- **GPT-6 Astra can be selected.** OpenAI's `gpt-6-astra` (released 2026-09-03) is
  offered as the Orchestrator model and as the sub-session model under Assistant >
  Models, with its full context window and reasoning support. The OpenAI model list
  now keeps the newest GPT generation first instead of only the GPT-5 family, so
  the next generation shows up on its own. Cumulo Nimbus prices it from day one.
- **Cumulo Nimbus provider slot in the device Models UI.** Assistant > Models >
  Providers & keys now lists **Cumulo Nimbus** first, the recommended one-key path:
  paste your device key, and Verify checks it against the router (not a third-party
  API) with the base wiring already set, so there is no URL to type. **Z.ai** is
  listed too. Pasting a Cumulo key into a direct provider now says to use the Cumulo
  Nimbus slot instead of a bare "key rejected."
- Removed the deprecated e-ink display and rotary-knob code paths. Both shipping
  configurations are color touchscreens (the Solide S3 with its LED ring, and the
  Freenove CYD all-in-one). E-ink devices stay on their final firmware (typed OTA
  delivers them no further updates).
- **Multi-resolution touch UI.** The color renderer is now parameterized by screen
  resolution, so one code path draws every supported size. The 2.8" screen is
  unchanged (its goldens are byte-identical). Two larger Freenove sizes are added
  as their own firmware images and typed updates: **3.5" (480×320, `freenove-35`)**
  and **4.0" (480×480, `freenove-40`)**. Both are **host-verified only** - proven
  by per-size golden framebuffers and a linking firmware image, not yet run on a
  physical screen (the display driver gains the larger geometry when hardware is in
  hand). See [Supported panels](hardware/all-in-one-cyd.md#supported-panels).

## v4.1.0 - Orchestrator self-knowledge, honest capacity, real file delivery

Everything the assistant tells you about itself is now generated from live,
validated device state - never hardcoded prose - and it can finally produce and
deliver real files. Every change below traces to a two-sub-agent task (collect
news, build a PDF, deliver it over Telegram, then draft an email) that failed end
to end on v4.0.0, or to the review of the composed prompt that followed.

### 1. Dynamic, validated self-knowledge (the composed prompt)
- The provider/connector catalog is **generated from the live device state**:
  each provider is marked *available, VERIFIED* / *key present, not yet
  verified* / *REJECTED* from the real verify cache - never a checkbox printed
  as fact. Custom MCP servers get an honest "capabilities not catalogued" line.
- A new **[SUB-AGENT CAPABILITIES]** block states, per keyed provider, what a
  spawned agent actually gets - and the universal rule the failed task broke:
  **sub-agents gather (and may run their provider's connectors server-side);
  the head does every owner-delivery step.** It also answers "can a sub-agent
  code?" (anthropic sandbox: writes AND runs code; openai/mistral: Python via
  code_interpreter; nothing pushes to a repository).
- **Every prompt surface reads live state**: the role line carries the device's
  own name (a renamed device no longer introduces itself twice under two
  names); the identity block names *who this turn's message is from* and their
  role (multi-tenant honesty - not everyone is "your owner"); the hardware
  manifest reflects the fitted display, the live SD tier, the real battery
  hardware, and the actual LED count.
- **Per-connector credential state**: the catalog marks a failed OAuth sign-in
  ("sign-in FAILED - tell the owner") and a missing credential ("NO credential
  - not usable"), fed from the one credential choke point. Enabled is a
  checkbox; these markers are evidence.
- **Capability validation is a user setting** (now under Assistant > Tools >
  Tool use): Off / Passive (default) / Active. Passive marks a provider verified
  when a real turn succeeds; active adds a periodic free re-verify
  (`GET /v1/models`, ~$0) so a revoked key is caught.

### 2. On-board documentation (`docs.list` / `docs.search` / `docs.read`)
The device carries a generated pack of its own documentation (14 curated docs,
169 sections, ~195 KB of flash rodata) and the prompt tells the model to check
it before claiming what it can or cannot do. The pack is regenerated from
`docs/` at build time and ships inside `firmware.bin` - **OTA updates the
device's self-knowledge automatically and it can never version-skew.**

### 3. Complete live self-state (`device.status`)
One tool call now answers every "what is your current state" question: firmware
+ update engine + slot + auto-update, time + timezone + clock sync, heap/PSRAM,
SD (including live *lost* state) + internal flash, battery, ring posture +
battery mode (user and effective), memory counts **vs live caps** (vectors,
episodic, scratchpad), file-store usage + free, **sub-agent capacity**
(running/queued vs limits), real billed token usage, and every settable knob's
current value. `tenant.list` shows usage beside quota; `files.list` leads with
totals; the scratchpad view shows fill vs caps.

### 4. Scratchpad as a first-class response field
The model's persistent working memory (`active` / `short` / `mid` / `long`) is
now a top-level `orch_turn` response field - a free write with no tool round -
that survives across turns and restarts. The prompt renders it every turn with
the write instruction beside the data. It was an admin-only tool nobody
triggered; now multi-step plans persist. (Admin-gated: the global scratchpad
renders into every prompt, so non-admin writes are refused.)

### 5. Honest throughput - `[SPAWN CAPACITY]` (no concurrency, by design)
"6 spawn slots free" implied a hard ceiling; the model under-spawned deep runs.
The prompt now states the true model: N startable this turn, running
**sequentially** (single task, one TLS connection at a time), draining over
successive waves - *not a hard total limit*. A deeper pending queue (12,
decoupled from the concurrency window) accepts a full wave up front. A >60 s
Mistral sub now reports an honest timeout instead of the false "couldn't
start". Sub-agent concurrency was investigated and permanently rejected: it is
unstable on this hardware (see the development guide).

### 6. Provider file delivery - the PDF path
A sub-agent that generates a file in its provider sandbox now has that file
**captured to the SD artifact store and delivered over Telegram**:
- **OpenAI** code_interpreter (container files) - **including PDF** (verified
  live end-to-end at the API level).
- **Mistral** code_interpreter (files API) - images/text (their sandbox
  currently errors on PDF/CSV output; the capture is type-agnostic and needs
  no change when they fix it).
Downloads stream to SD under the TLS arbiter (the OTA pattern), are
Content-Length-verified (a truncated download is refused, never registered as
saved), and respect the file store's ownership boundary.

### 7. Ring: the orchestrator arc persists while children run
The head's blue arc used to collapse the instant a fan-out turn returned. A
host-tested reconciler on the always-alive main loop keeps it lit while
sub-agents run, bridges the synchronous-dispatch window, clears exactly once
when the last child finishes, and latches off if the system wedges (a dead
task can't pulse "working" forever).

### 8. Clock & timezone, dream honesty, memory dashboard (merged sibling work)
Owner-set timezone with device clock + sync badge on the web UI; routines adopt
a timezone edit budget-neutrally; the nightly dream skips its paid reflection
turn on quiet nights and respects an honest fact quota; the memory dashboard
gained lifecycle columns (created / expires-in / last-used), browse pagination,
Delete All (typed confirm), file content search, SD erase danger controls, and
photo-aware `files.send`.

### Main architectural decisions

1. **No on-device sub-agent concurrency, permanently.** Investigated on
   request; hardware evidence (the tlsSlots=2 A/B failure, recurring
   poll-task stack overflows, a watchdog reset from contending work, ~22.5 KB
   largest contiguous internal SRAM) closed it. Serial single-task/single-TLS
   is the design, not a limitation to fix. Throughput improves only via honest
   wording, queue depth, and remote-side parallelism (openai/anthropic).
2. **Self-knowledge is generated, never asserted.** Anything the prompt claims
   must come from a live seam (verify cache, HAL health, storage tier, tenant
   table, driver constants) - the same "advertised == callable" principle
   extended to "described == measured". Golden tests pin every prompt surface.
3. **Docs ride the firmware image.** Embedded generated pack (rodata) over
   LittleFS images or SD sync: zero RAM cost, works with no card, and OTA can
   never ship firmware whose self-description lags its behavior.
4. **Delivery is the head's job; provider sandboxes are hands.** Sub-agents
   return text plus captured file references; only the head touches the owner
   (Telegram/files/memory). This is the decomposition contract the prompt now
   teaches, and the file-capture path enforces it mechanically.
5. **Honesty gates at the data path.** Truncated downloads refuse to register;
   cross-tenant overwrites refuse at begin AND at the destructive rename; a
   transient verify failure cannot demote a proven credential; every "not
   captured / not usable / sign-in failed" state is surfaced instead of
   silently dropped.

### Verification
Host: 1164 native test cases green (grew from 1117 at v4.0.0). Device:
`esp32s3` + `test` builds green (~60% app slot after the docs pack). The full
diff was reviewed for regressions before tagging. Website docs regenerated and
building clean.

## v4.0.0 - Skills authoring · Deep research · Canonical wire · Deep history

### New
- **Skills authoring**: the assistant can draft its own reusable skills
  (`skill.save`/`skill.delete`). Every assistant-written skill arrives pending
  your approval (web Assistant → Skills, or `/skill approve <id>` in
  Telegram) and does nothing until approved. Built-in skills can't be
  overwritten; you can delete any skill, the assistant only its own.
- **Deep research** (built-in skill): multi-wave sub-agent fan-out into a
  per-run project on the SD card - each sub-agent's findings auto-save as a
  document, a final large-model writer gets the strongest docs attached, and
  the report is delivered to your Telegram.
- **Sub-agent attachments & projects**: a spawned sub-agent can carry up to 4
  on-device documents (spliced in by the firmware) and a project tag that
  auto-saves its full result - multi-stage runs plan from what actually landed.
- **Deep history**: conversation search now reaches months back - past what is
  loaded at startup - with honest paging ("searched back to a date; older
  history exists"). "I don't remember" now means it actually isn't there.
- **Mid-turn provider failover**: a turn that loses its provider partway
  through continues on the next verified provider, carrying its work
  (Settings toggle "Switch providers mid-turn", default on).

### Changed
- All three providers' tool loops now replay a single device-owned transcript
  (stateless wire) - eliminates the OpenAI chain-poisoning failure class.
- Prompt honesty: delivery claims ("sent", "spoken") require a tool result;
  memory saves are phrased as intent until confirmed; the spawn-slot budget is
  visible to the model so it says when it can't start everything.
- `/api/chat` `pending` now means a turn is actually running.

### Fixed
- Episodic search silently returned nothing from any day-file over 128 KB
  (tail-read offsets were indexed wrong) - a busy month of history was
  invisible while the RAM cache quietly served recent rows.
- Cold-history paging: byte cursors no longer re-emit recent rows or strand
  deep history on the shipped configuration.
- Attach reads now enforce the same per-person file boundary as `files.read`.
- Skill approval holds its lock across the read-modify-write, so a concurrent
  assistant save can't slip an unreviewed body into an approved skill.

## Older releases

Release history before v4.0.0 lives on the
[releases page](https://github.com/ristllin/nimbus-fw-releases/releases).
