<!-- audience: user -->
# Connect GitHub

**You can then ask:** "Any new issues on my repo?" "Summarize the open pull requests." "Create an issue for the login bug."

**It cannot:** clone, build or run code. It reads releases only.

**You need**

- **On a device:** your GitHub account and a token. The device connects by itself with any provider key, Cumulo too.
- **On a Virtual Nimbus:** your GitHub token and your own **OpenAI** key (OpenAI's servers run the connection). A Mistral account with GitHub connected also works, read only: [Connect accounts in Mistral](mistral-accounts.md).
- **With only a Cumulo key:** on a device yes, on a Virtual Nimbus no.

**Steps**

1. Create a token: on GitHub open your picture > **Settings** > **Developer settings** > **Personal access tokens** > **Fine-grained tokens** > **Generate new token**.
2. Give it a **Token name**, an **Expiration**, choose the repositories under **Repository access**, and only the **Permissions** you need (Issues, Pull requests, Contents). Press **Generate token** and copy it.
3. **Virtual Nimbus:** open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), on the **GitHub** card (or in **Advanced - edit raw JSON**) set provider `openai`, server address `https://api.githubcopilot.com/mcp/`, paste the token, tick **enabled**, **Save**.
4. **Device:** same page, **Advanced - edit raw JSON**, add `{"name":"github","kind":"mcp","url":"https://api.githubcopilot.com/mcp/","tok":"TOKEN","dev":1,"en":1}` with your token (keep your other entries), **Save JSON**, press **Approve**.

**Check that it works:** send "Any new issues on my repo?" to the assistant.

**Cost:** Nimbus charges nothing; your model's usual usage applies. GitHub's own plan limits apply.

**If it goes wrong**

- "Rejected the credential": the token is wrong, expired or lacks a permission. Make a new one and paste it.
- No tools: press **Approve**, then send one message.
- A private repository is "not accessible": add it to the token under **Repository access**. An organization may need to approve the token.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
