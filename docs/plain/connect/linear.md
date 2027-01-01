<!-- audience: user -->
# Connect Linear

**You can then ask:** "What issues are assigned to me?" "Create an issue: the login button is cut off." "Move CUM-12 to Done."

**It cannot:** reach teams your Linear account cannot see.

**You need**

- **On a Virtual Nimbus:** only your Linear account. It works with any key, also only a Cumulo key.
- **On a device:** your Linear account and any provider key, Cumulo too. The device connects by itself.
- A Linear API key also works in place of Sign in: put it as `"tok"` in the device entry.

**Steps**

1. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), find the **Linear** card, press **Sign in**, approve on Linear's own page and come back. Details: [Connect with a browser sign-in](browser-sign-in.md).
2. **Device:** open the same page, **Advanced - edit raw JSON**, add `{"name":"linear","kind":"mcp","url":"https://mcp.linear.app/mcp","dev":1,"en":1}` to the list (keep your other entries), **Save JSON**.
3. **Device:** press **Approve** on the new card, then **Sign in**, and approve on a phone or laptop on the same Wi-Fi.
4. Send one message to the assistant so it reads the new tools.

**Check that it works:** ask "What issues are assigned to me?". The card says it is connected.

**Cost:** Nimbus charges nothing; your model's usual usage applies. Linear's own plan limits apply.

**If it goes wrong**

- The sign-in does not finish: press **Sign in** again and approve within a few minutes; on a device use the same Wi-Fi.
- Pending approval or no tools: press **Approve**, then send a message.
- It stopped working: press **Sign in** again. To disconnect, press **Remove**.
- Want read-only: choose read access on Linear's approval screen, or use https://mcp.linear.app/mcp/readonly.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
