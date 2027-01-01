<!-- audience: user -->
# Connect Zapier (thousands of apps)

**You can then ask:** "Send my daily note to my Google Sheet." "Add a row for this expense." "Post this to our channel."

**It cannot:** do anything you did not add as an action in Zapier.

**You need**

- **On a Virtual Nimbus and on a device:** your Zapier account and a token. It works with any key, also only a Cumulo key.

**Steps**

1. At mcp.zapier.com make a new server with the client **Other** and add the actions you allow.
2. On its **Connect** page press **Generate token** and copy it.
3. Open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), find the **Zapier** card (its address is filled in), paste the token, keep **enabled** ticked and press **Save**.
4. Press **Approve** on the card, then send one message to the assistant.

**Check that it works:** send "Send my daily note to my Google Sheet." to the assistant.

**Cost:** Zapier says tool calls are free for a limited time; Zaps use tasks. Your model's usage applies.

**If it goes wrong**

- "Rejected the credential": the token is wrong, expired or lacks a permission. Make a new one and paste it.
- No tools: press **Approve**, then send one message.
- The connection token is long-lived: never share it. Remove the server in Zapier to revoke it.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
