<!-- audience: user -->
# Get a Mistral key and connect accounts in Mistral Studio

This is today's way to read Gmail, Google Calendar, Google Drive, Outlook and Slack. Nimbus never sees the password of those accounts.

1. Sign up at console.mistral.ai. Open **API Keys** (console.mistral.ai/api-keys), choose **Create new key**, and copy it. Note the workspace you are in.
2. In the **same workspace**, open **Connectors** (console.mistral.ai/build/connectors, or **Connectors** in the Vibe sidebar). Since January 2027 a connection belongs to one workspace.
3. On the service's card choose **Connect** and approve the account until it says **Connected**. A service that is not offered needs an admin to add it.
4. In Nimbus: **Assistant > AI** (on a phone **Settings > AI**), row **Mistral**, paste the key, **Save & Verify**.
5. **Assistant > Connected apps**, **Found from your keys**, **Refresh**. If the assistant runs on another provider, turn on **Let answers from Mistral connectors go to the assistant's model when it runs on another provider**.

Only read-only tools run. Mistral limits connector calls per minute and per day. To stop, disconnect the account in Mistral, or remove the key in Nimbus.

*Checked with Nimbus v6.6.0.* Pages: [Gmail](gmail.md), [Google Calendar](google-calendar.md), [Google Drive](google-drive.md), [Outlook](outlook.md), [Slack](slack.md).
