<!-- audience: user -->
# Connect Asana (tasks and projects)

**You can then ask:** "What are my tasks today?" "Which project is late?" "Find the task about the website."

**It cannot:** sign in to Asana by itself: Asana does not clearly allow a program to register itself, so there is no **Sign in** button for it.

**You need**

- **On a Virtual Nimbus and on a device:** your own Mistral key, if your Mistral account offers an Asana connector.
- **With only a Cumulo key:** not possible today.

**Steps**

1. In Mistral Studio (console.mistral.ai/build/connectors) look for **Asana**. If it is there, choose **Connect** and approve.
2. Then follow steps 4 to 6 of [Connect accounts in Mistral](mistral-accounts.md).
3. Not there: use [Zapier](zapier.md), or [any other service](custom-server.md).

**Check that it works:** press **Refresh** under **Found from your keys**; Asana is listed.

**Cost:** Nimbus charges nothing; your model's usage applies.

**If it goes wrong**

- Asana is not offered in Mistral: use Zapier.
- It only reads: from an account found this way Nimbus runs no tool that changes something.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
