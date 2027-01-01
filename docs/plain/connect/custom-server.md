<!-- audience: user -->
# Connect any other service (your own tool server, MCP)

**You can then ask:** "Turn off the living room lights (Home Assistant)." "What does the DeepWiki say about this project?" "Search my home server for the recipe."

**It cannot:** use a server that needs a hand-made app or a return address it cannot be given. Only tool servers that speak MCP over Streamable HTTP work.

**You need**

- **On a Virtual Nimbus and on a device:** the server's address, and a token if it asks for one. It works with any key.
- A server at home (192.168.x.x or .local) works only on a device. A Virtual Nimbus needs a public https address.

**Steps**

1. Open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), then **Advanced - edit raw JSON**.
2. Add an entry such as `{"name":"myserver","kind":"mcp","url":"https://example.com/mcp","dev":1,"en":1}`, with `"tok":"..."` if it needs a token. Keep your other entries: saving replaces the list. **Save JSON**.
3. Press **Sign in** on its card if it has that button, and **Approve** if the card asks.

**Check that it works:** send one message; the card lists the tools the server offers.

**Cost:** Nimbus charges nothing; your model's usage applies.

**If it goes wrong**

- Once approved the assistant can use its tools, also those that change things: approve only servers you trust.
- Cooling down: the server failed several times; check the address is the MCP endpoint.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
