<!-- audience: user -->
# Connect GitHub

**You can then ask:** "Any new issues on my repo?" "Summarize the open pull requests." "Create an issue for the login bug."

**It cannot:** clone, build or run code. It can read releases, not make them.

**You need**

- **On a Virtual Nimbus and on a device:** your GitHub account and a token. It works with any key, also only a Cumulo key.

**Steps**

1. Create a token: on GitHub open your picture > **Settings** > **Developer settings** > **Personal access tokens** > **Fine-grained tokens** > **Generate new token**.
2. Give it a **Token name**, an **Expiration**, choose the repositories under **Repository access**, and only the **Permissions** you need (Issues, Pull requests, Contents). Press **Generate token** and copy it.
3. Open **Connected apps** (on a computer under **Assistant**, on a phone under **Settings**; before v6.6.0 it was called Connectors) and tap **GitHub**.
4. **On a device only:** open **Technical details** on the card and choose **the device** under **Which AI provider runs it**. On a Virtual Nimbus this is set already. The address is then filled in.
5. Paste the token, keep **enabled** ticked and press **Save**. Then press **Approve** on the card and send one message to the assistant.

**Check that it works:** send "Any new issues on my repo?" to the assistant.

**Cost:** Nimbus charges nothing; your model's usual usage applies. GitHub's own plan limits apply.

**If it goes wrong**

- The card says **refused**, in red: GitHub did not accept the token. It is wrong, has expired or lacks a permission. Make a new one, paste it on the card and press **Save**.
- No tools: press **Approve**, then send one message.
- A private repository is "not accessible": add it to the token under **Repository access**. An organization may need to approve the token.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
