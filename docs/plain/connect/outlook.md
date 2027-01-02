<!-- audience: user -->
# Connect Outlook mail and calendar

**You can then ask:** "Any new mail from my boss?" "What is on my Outlook calendar today?" "Find the invoice mail from March."

**It cannot:** change anything. An account connected this way is only read: it cannot send a mail or accept an invitation.

**You need**

- **On a Virtual Nimbus and on a device:** your own Mistral key, and Outlook connected in the same Mistral account. A free Mistral account is enough to start.
- **With only a Cumulo key:** not enough, because a Cumulo key cannot reach your accounts. Add a Mistral key beside it. The assistant keeps running on Cumulo.

**Steps**

1. Make a Mistral key: [Connect accounts in Mistral](mistral-accounts.md), step 1.
2. In Mistral Studio (console.mistral.ai/build/connectors), on the **Outlook** card, choose **Connect** and approve the account. Wait for **Connected**. For your calendar, do the same on the **Outlook Calendar** card.
3. In Nimbus, paste the key into the row **Mistral** and press **Save & Verify**. On a computer: **Assistant > AI > Providers & keys**. On a phone: **Settings > AI > Use my own keys**.
4. Open **Connected apps** (on a computer under **Assistant**, on a phone under **Settings**). Under **Found from your keys**, press **Refresh**. Outlook and your account are listed there. There is nothing to add by hand.
5. If the assistant runs on another provider (Cumulo counts as one), tick **Let answers from Mistral connectors go to the assistant's model when it runs on another provider**.

**Check that it works:** under **Found from your keys**, tap Outlook and press **Check** beside the account. Then ask for something real, such as "Any new mail from my boss?"

**Cost:** Nimbus charges nothing for the connection. Your model's usual usage applies. Mistral limits how often a connector may be called (one individual plan allowed 5 calls a minute and 50 a day).

**If it goes wrong**

- Outlook is not listed after **Refresh**, or only under "Also offered, no account connected": connect it in the same Mistral workspace as the key, then press **Refresh** again.
- The answer is refused because of another provider: tick the box in step 5.
- "Sign in" or "not connected": reconnect the account in Mistral Studio (Connectors, the connector, Credentials).
- Error 429: wait a minute. A daily limit ends at midnight UTC.
- Only the way above is read only. An Outlook connector set up by hand (**Advanced** on its card) is different: Mistral runs all its tools, also those that change something, without asking you. **Remove** on its card ends that.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
