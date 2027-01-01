<!-- audience: user -->
# Connect Notion

**You can then ask:** "Find my meeting notes about the launch." "Add a page with this summary to Notion." "What is still open in my Tasks database?"

**It cannot:** see pages your Notion account cannot see. Guests of a workspace cannot connect. Changing tools may ask you first.

**You need**

- **On a Virtual Nimbus:** only your Notion account. It works with any key, also only a Cumulo key.
- **On a device:** your Notion account and any provider key, Cumulo too. The device connects by itself.

**Steps**

1. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), find the **Notion** card, press **Sign in**, approve on Notion's own page and come back. Details: [Connect with a browser sign-in](browser-sign-in.md).
2. **Device:** open the same page, **Advanced - edit raw JSON**, add `{"name":"notion","kind":"mcp","url":"https://mcp.notion.com/mcp","dev":1,"en":1}` to the list (keep your other entries), **Save JSON**.
3. **Device:** press **Approve** on the new card, then **Sign in**, and approve on a phone or laptop on the same Wi-Fi.
4. Send one message to the assistant so it reads the new tools.

**Check that it works:** ask "Find my meeting notes about the launch.". The card says it is connected.

**Cost:** Nimbus charges nothing; your model's usual usage applies. Notion's own plan limits apply.

**If it goes wrong**

- The sign-in does not finish: press **Sign in** again and approve within a few minutes; on a device use the same Wi-Fi.
- Pending approval or no tools: press **Approve**, then send a message.
- It stopped working: press **Sign in** again. To disconnect, press **Remove**.
- A page is missing: check you are signed in to the right workspace.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
