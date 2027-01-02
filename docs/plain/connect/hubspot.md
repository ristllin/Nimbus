<!-- audience: user -->
# Connect HubSpot (CRM)

**You can then ask:** "Which deals close this month?" "Find the contact Maria." "What was the last note on Acme?"

**It cannot:** connect with a plain browser sign-in: HubSpot wants an app made by hand, which Nimbus cannot do yet.

**You need**

- **On a Virtual Nimbus and on a device:** your own Mistral key, if your Mistral account offers a HubSpot connector.
- **With only a Cumulo key:** not possible today.

**Steps**

1. In Mistral Studio (console.mistral.ai/build/connectors) look for **HubSpot** in the connector list. If it is there, choose **Connect** and approve.
2. Then follow steps 4 to 6 of [Connect accounts in Mistral](mistral-accounts.md).
3. Not there: you can export a report from HubSpot and send it to the assistant as a file, or use [Zapier](zapier.md).

**Check that it works:** press **Refresh** under **Found from your keys**; HubSpot is listed.

**Cost:** Nimbus charges nothing; your model's usage applies.

**If it goes wrong**

- HubSpot is not offered in Mistral: use Zapier.
- It only reads: from an account found this way Nimbus runs no tool that changes something.

*Checked with Nimbus v6.6.0.* More: [Which key do I need](which-key.md), [all apps](../../connectors.md).
