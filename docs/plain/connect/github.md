<!-- audience: user -->
# Connect GitHub

**You can then ask:** "Any new issues on my repo?" "Summarize the open pull requests." "Create an issue for the login bug."

**It cannot:** clone, build or run code. It reads releases only.

**You need**

- **On a Virtual Nimbus and on a device:** your GitHub account and a token. It works with any key, also only a Cumulo key.

**Steps**

1. Create a token: on GitHub open your picture > **Settings** > **Developer settings** > **Personal access tokens** > **Fine-grained tokens** > **Generate new token**.
2. Give it a **Token name**, an **Expiration**, choose the repositories under **Repository access**, and only the **Permissions** you need (Issues, Pull requests, Contents). Press **Generate token** and copy it.
3. Open **Assistant > Connected apps** (on a phone: **Settings > Connected apps**; before v6.6.0 it was called Connectors), find the **GitHub** card (its address is filled in), paste the token, keep **enabled** ticked and press **Save**.
4. Press **Approve** on the card, then send one message to the assistant.

**Check that it works:** send "Any new issues on my repo?" to the assistant.

**Cost:** Nimbus charges nothing; your model's usual usage applies. GitHub's own plan limits apply.

**If it goes wrong**

- "Rejected the credential": the token is wrong, expired or lacks a permission. Make a new one and paste it.
- No tools: press **Approve**, then send one message.
- A private repository is "not accessible": add it to the token under **Repository access**. An organization may need to approve the token.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
