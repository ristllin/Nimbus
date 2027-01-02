<!-- audience: user -->
# Connect Jira and Confluence (Atlassian)

**You can then ask:** "What Jira tickets are assigned to me?" "Find the Confluence page about onboarding." "Create a bug in project APP."

**It cannot:** reach sites you did not pick at sign-in. Your Atlassian admin can switch this off.

**You need**

- **On a Virtual Nimbus and on a device:** only your Atlassian account. It works with any key, also only a Cumulo key.
- **Virtual Nimbus, once:** an Atlassian admin allows `https://app.cumulo-nimbus.ai/**`: Atlassian Administration, **Connectors**, **Atlassian MCP server**, **Add domain**. On a free site that admin is you.

**Steps**

1. Open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors) and find the **Jira and Confluence** card. Its address is filled in.
2. Press **Sign in**. **Virtual Nimbus:** Atlassian's page opens; approve and you come back. That is all.
3. **Device:** open the link or scan the QR code with a phone or laptop on the same Wi-Fi, approve, then press **Approve** on the card.
4. Send one message to the assistant so it reads the new tools.

**Check that it works:** ask "What Jira tickets are assigned to me?". The card says it is connected.

**Cost:** Nimbus charges nothing; your model's usual usage applies. Atlassian's own plan limits apply.

**If it goes wrong**

- The sign-in does not finish: press **Sign in** again and finish within 10 minutes.
- It stopped working, or the card says **refused** in red: press **Sign in again**. To disconnect, press **Remove**.
- Sign-in is refused: the domain above is not allowed yet.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
