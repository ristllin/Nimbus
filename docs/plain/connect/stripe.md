<!-- audience: user -->
# Connect Stripe (look at payments)

**You can then ask:** "How much did we take in this week?" "Did the customer Lee pay the last invoice?" "Which subscriptions were cancelled?"

**It cannot:** move money for you: keep the key read only. Never give it write permissions.

**You need**

- **On a device:** your Stripe account and a token. The device connects by itself with any provider key, Cumulo too.
- **On a Virtual Nimbus:** your Stripe token and your own **OpenAI** key (OpenAI's servers run the connection).
- **With only a Cumulo key:** on a device yes, on a Virtual Nimbus no.
- Start with a Stripe **sandbox** key if you want to try it safely.

**Steps**

1. In the Stripe Dashboard create an **agent API key** (not a secret key: Stripe stops accepting other keys on 11 January 2027) with **read** permissions only. Copy it.
2. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), on the **Stripe** card (or in **Advanced - edit raw JSON**) set provider `openai`, server address `https://mcp.stripe.com`, paste the token, tick **enabled**, **Save**.
3. **Device:** same page, **Advanced - edit raw JSON**, add `{"name":"stripe","kind":"mcp","url":"https://mcp.stripe.com","tok":"TOKEN","dev":1,"en":1}` with your token (keep your other entries), **Save JSON**, press **Approve**.

**Check that it works:** send "How much did we take in this week?" to the assistant.

**Cost:** Nimbus charges nothing; your model's usual usage applies. Stripe's own plan limits apply.

**If it goes wrong**

- "Rejected the credential": the token is wrong, expired or lacks a permission. Make a new one and paste it.
- No tools: press **Approve**, then send one message.
- 401: the key is a full secret key or an old restricted key. Make an agent API key.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
