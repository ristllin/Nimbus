<!-- audience: user -->
# Connect Airtable

**You can then ask:** "What is in my CRM base?" "List the rows due this week." "Which tasks have no owner?"

**It cannot:** reach bases you did not pick for the token.

**You need**

- **On a device:** your Airtable account and a token. The device connects by itself with any provider key, Cumulo too.
- **On a Virtual Nimbus:** your Airtable token and your own **OpenAI** key (OpenAI's servers run the connection).
- **With only a Cumulo key:** on a device yes, on a Virtual Nimbus no.

**Steps**

1. Open airtable.com/create/tokens and press **Create new token**. Name it, add the scopes `data.records:read` and `schema.bases:read` (add write scopes only if you want changes), pick the bases, and copy it.
2. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), on the **Airtable** card (or in **Advanced - edit raw JSON**) set provider `openai`, server address `https://mcp.airtable.com/mcp`, paste the token, tick **enabled**, **Save**.
3. **Device:** same page, **Advanced - edit raw JSON**, add `{"name":"airtable","kind":"mcp","url":"https://mcp.airtable.com/mcp","tok":"TOKEN","dev":1,"en":1}` with your token (keep your other entries), **Save JSON**, press **Approve**.

**Check that it works:** send "What is in my CRM base?" to the assistant.

**Cost:** Nimbus charges nothing; your model's usual usage applies. Airtable's own plan limits apply.

**If it goes wrong**

- "Rejected the credential": the token is wrong, expired or lacks a permission. Make a new one and paste it.
- No tools: press **Approve**, then send one message.
- Only an interface is shared with you: ask a base owner for Editor access.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
