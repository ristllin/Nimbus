<!-- audience: user -->
# Connect any other service (your own tool server, MCP)

**You can then ask:** "Turn off the living room lights (Home Assistant)." "What does the DeepWiki say about this project?" "Search my home server for the recipe."

**It cannot:** use a server that needs an app made by hand or a fixed return address. Only tool servers that speak MCP over Streamable HTTP work.

**You need**

- **On a Virtual Nimbus and on a device:** the server's address, and a token if it asks for one. It works with any key.
- A server at home (192.168.x.x or .local) works only on a device. A Virtual Nimbus needs a public https address.

**Steps**

1. Open **Connected apps** (on a computer under **Assistant**, on a phone under **Settings**; before v6.6.0 it was called Connectors). At the bottom, open **Advanced - edit raw JSON**. On a phone it is also under **Settings > Tool servers**.
2. Paste one entry with your own name and address, for example `{"name":"myserver","kind":"mcp","url":"https://example.com/mcp","dev":1,"en":1}`. If it needs a token, add `"tok":"..."` before the last bracket, with a comma. Keep `"dev":1`: without it the address and the token can go to your AI provider.
3. Press **Save JSON**. This adds the new app, or changes the one with the same name. Your other apps stay as they are.
4. Open the new card. If the server has a sign-in page of its own, press **Sign in**. If the card shows **Approve**, press it.

**Check that it works:** send one message to the assistant, then open the card again: it lists the tools the server offers.

**Cost:** Nimbus charges nothing; your model's usage applies.

**If it goes wrong**

- Once approved, the assistant can use its tools, also those that change things. After it has read something from outside, a changing tool asks you first. Approve only servers you trust.
- "No tools known yet": check that the address is the server's MCP address and that the server is running.
- If you change its address later, give its token again and press **Approve** again.
- To take it out again, press **Remove** on its card.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
