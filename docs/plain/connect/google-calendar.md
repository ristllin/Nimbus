<!-- audience: user -->
# Connect Google Calendar

**You can then ask:** "What is on my calendar tomorrow?" "When am I free on Thursday?" "Which meetings do I have with Sam this week?"

**It cannot:** send, delete or change anything: Nimbus runs only the connector's read-only tools for now. It cannot create or move events.

**You need**

- **On a Virtual Nimbus and on a device:** your own Mistral API key, with the account connected in Mistral. A free Mistral account is enough to start.
- **With only a Cumulo key:** not possible. A Cumulo key cannot reach your accounts: add a Mistral key beside it (the assistant can stay on Cumulo).

**Steps**

1. Make a Mistral API key and connect your account in Mistral, as in [Connect accounts in Mistral](mistral-accounts.md).
2. In Mistral, on the **Google Calendar** card, choose **Connect** and approve the account. Wait for **Connected**.
3. In Nimbus, paste the key under **Assistant > AI** (on a phone: **Settings > AI**), row **Mistral**, then **Save & Verify**.
4. Open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors). Under **Found from your keys**, press **Refresh**. Google Calendar and your account are listed.
5. If your assistant does not run on Mistral (a Cumulo key counts as another provider), turn on **Let answers from Mistral connectors go to the assistant's model when it runs on another provider**.

**Check that it works:** under **Found from your keys** press **Check** beside the account, then ask for something real, such as "What is on my calendar tomorrow?".

**Cost:** Nimbus charges nothing for the connection. Your model's usual usage applies, and Mistral limits how often a connector may be called (one individual plan allowed 5 calls a minute and 50 a day).

**If it goes wrong**

- Google Calendar is not listed after Refresh: connect it in the same Mistral workspace as the key, then Refresh.
- The answer is refused because of another provider: turn on the switch in step 5.
- "Sign in" or "not connected" answers: reconnect the account in Mistral (Connectors, the connector, Credentials).
- Error 429: wait a minute; a daily limit resets at midnight UTC.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
