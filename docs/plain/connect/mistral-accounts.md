<!-- audience: user -->
# Get a Mistral key and connect accounts in Mistral Studio

This is the way to read Gmail, Google Calendar, Google Drive, Outlook and Slack through Nimbus. Nimbus never sees the password of those accounts.

1. Sign up at console.mistral.ai. Open **API Keys** (console.mistral.ai/api-keys), choose **Create new key**, and copy it. Note the workspace you are in.
2. In the **same workspace**, open **Connectors** (console.mistral.ai/build/connectors). A connection belongs to one workspace.
3. On the service's card choose **Connect** and approve the account until it says **Connected**. A service that is not offered needs an admin to add it.
4. In Nimbus, paste the key into the row **Mistral** and press **Save & Verify**. On a computer: **Assistant > AI > Providers & keys**. On a phone: **Settings > AI > Use my own keys**.
5. Open **Connected apps** (on a computer under **Assistant**, on a phone under **Settings**). Under **Found from your keys**, press **Refresh**. The service and your account are listed. With several services that can take a minute or more.
6. If the assistant runs on another provider (Cumulo counts as one), tick **Let answers from Mistral connectors go to the assistant's model when it runs on another provider**.

**Who answers you does not change.** With a Cumulo key the assistant stays on Cumulo after you add the Mistral key. To change that yourself: **Primary provider**, on a computer under **Assistant > AI > Routing**, on a phone under **Settings > AI > Use my own keys > Routing**.

**What can move to the Mistral key:** web search (about 0.03 USD a search), voice notes and spoken replies, as long as you chose nobody for them. To keep them on your Cumulo credit, choose **Cumulo Nimbus** under **Who does it** on each card in **Abilities**.

**Only reading.** From an account found this way, Nimbus runs only tools that read. A connector set up by hand (**Advanced** on its card) is different: Mistral then runs all its tools, also those that change something, without asking you. So leave it at the steps above.

Mistral limits connector calls per minute and per day. To stop, disconnect the account in Mistral, or remove the key in Nimbus.

*Checked with Nimbus v6.6.0.* Pages: [Gmail](gmail.md), [Google Calendar](google-calendar.md), [Google Drive](google-drive.md), [Outlook](outlook.md), [Slack](slack.md).
