<!-- audience: user -->
# Connect Jira and Confluence (Atlassian)

**You can then ask:** "What Jira tickets are assigned to me?" "Find the Confluence page about onboarding." "Create a bug in project APP."

**It cannot:** reach sites you did not pick at sign-in. Your Atlassian admin can switch this off.

**You need**

- **On a Virtual Nimbus:** only your Atlassian account. It works with any key, also only a Cumulo key.
- **On a device:** your Atlassian account and any provider key, Cumulo too. The device connects by itself.

**Steps**

1. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), find the **Atlassian** card, press **Sign in**, approve on Atlassian's own page and come back. Details: [Connect with a browser sign-in](browser-sign-in.md).
2. **Device:** open the same page, **Advanced - edit raw JSON**, add `{"name":"atlassian","kind":"mcp","url":"https://mcp.atlassian.com/v2/mcp","dev":1,"en":1}` to the list (keep your other entries), **Save JSON**.
3. **Device:** press **Approve** on the new card, then **Sign in**, and approve on a phone or laptop on the same Wi-Fi.
4. Send one message to the assistant so it reads the new tools.

**Check that it works:** ask "What Jira tickets are assigned to me?". The card says it is connected.

**Cost:** Nimbus charges nothing; your model's usual usage applies. Atlassian's own plan limits apply.

**If it goes wrong**

- The sign-in does not finish: press **Sign in** again and approve within a few minutes; on a device use the same Wi-Fi.
- Pending approval or no tools: press **Approve**, then send a message.
- It stopped working: press **Sign in** again. To disconnect, press **Remove**.
- Only one site can be picked, or sign-in is refused: your Atlassian admin controls it.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
