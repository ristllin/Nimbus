<!-- audience: user -->
# Connect Zapier (thousands of apps)

**You can then ask:** "Send my daily note to my Google Sheet." "Add a row for this expense." "Post this to our channel."

**It cannot:** do anything you did not add as an action in Zapier.

**You need**

- **On a device:** your Zapier account and a token. The device connects by itself with any provider key, Cumulo too.
- **On a Virtual Nimbus:** your Zapier token and your own **OpenAI** key (OpenAI's servers run the connection).
- **With only a Cumulo key:** on a device yes, on a Virtual Nimbus no.

**Steps**

1. At mcp.zapier.com create a server for "any other MCP client", add the actions you allow, and copy the server address and its connection token. If the page shows another address, use that one.
2. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), on the **Zapier** card (or in **Advanced - edit raw JSON**) set provider `openai`, server address `https://mcp.zapier.com/api/mcp/mcp`, paste the token, tick **enabled**, **Save**.
3. **Device:** same page, **Advanced - edit raw JSON**, add `{"name":"zapier","kind":"mcp","url":"https://mcp.zapier.com/api/mcp/mcp","tok":"TOKEN","dev":1,"en":1}` with your token (keep your other entries), **Save JSON**, press **Approve**.

**Check that it works:** send "Send my daily note to my Google Sheet." to the assistant.

**Cost:** Zapier says tool calls are free for a limited time; Zaps use tasks. Your model's usage applies.

**If it goes wrong**

- "Rejected the credential": the token is wrong, expired or lacks a permission. Make a new one and paste it.
- No tools: press **Approve**, then send one message.
- The connection token is long-lived: never share it. Remove the server in Zapier to revoke it.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
