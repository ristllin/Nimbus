<!-- audience: user -->
# Connectors: your apps

Connect an app and you can ask about it in chat: "Any unread email?", "What is on my calendar?",
"Add this to Notion". Pick your app below; each guide has the steps, a way to check it, the cost and
what can go wrong. In the web page the card is under **Assistant > Connected apps** (on a phone
**Settings > Connected apps**). Not sure which key you need? [Which key do I need](plain/connect/which-key.md).

Web search, pictures, PDFs, reading files and voice need no connection: see
[What you can do](plain/help.md).

| App | You need | Virtual Nimbus | Device | Can it change things |
|---|---|---|---|---|
| [Gmail](plain/connect/gmail.md) | your Mistral key | yes | yes | no, read only |
| [Google Calendar](plain/connect/google-calendar.md) | your Mistral key | yes | yes | no, read only |
| [Google Drive](plain/connect/google-drive.md) | your Mistral key | yes | yes | no, read only |
| [Outlook mail and calendar](plain/connect/outlook.md) | your Mistral key | yes | yes | no, read only |
| [Slack](plain/connect/slack.md) | your Mistral key | yes | yes | no, read only |
| [Notion](plain/connect/notion.md) | Sign in | yes, any key | yes, any key | yes |
| [Linear](plain/connect/linear.md) | Sign in | yes, any key | yes, any key | yes |
| [Jira and Confluence](plain/connect/jira.md) | Sign in | yes, any key | yes, any key | yes |
| [Sentry](plain/connect/sentry.md) | Sign in | yes, any key | yes, any key | yes |
| [GitHub](plain/connect/github.md) | a token | own OpenAI or Mistral key | yes, any key | yes (Mistral: read) |
| [Stripe](plain/connect/stripe.md) | an agent API key | own OpenAI key | yes, any key | keep it read only |
| [Airtable](plain/connect/airtable.md) | a token | own OpenAI key | yes, any key | only with write scopes |
| [Zapier](plain/connect/zapier.md) | a server token | own OpenAI key | yes, any key | the actions you add |
| [HubSpot](plain/connect/hubspot.md) | Mistral connector, if offered | maybe | maybe | no, read only |
| [Asana](plain/connect/asana.md) | Mistral connector, if offered | maybe | maybe | no, read only |
| [Any other tool server](plain/connect/custom-server.md) | address, maybe a token | public https only | yes, also at home | what the server offers |

Shared pages: [get a Mistral key and connect accounts](plain/connect/mistral-accounts.md) and
[connect with a browser sign-in](plain/connect/browser-sign-in.md). For which provider runs what,
security and the raw connector settings see [Connector details](reference/connector-details.md).
Finance connectors stay read-only: Nimbus never places trades or moves money.

## GitHub {#github}

Steps: [Connect GitHub](plain/connect/github.md).

## Gmail {#gmail}

Steps: [Connect Gmail](plain/connect/gmail.md).

## Google Calendar {#google-calendar}

Steps: [Connect Google Calendar](plain/connect/google-calendar.md).

## Google Drive {#google-drive}

Steps: [Connect Google Drive](plain/connect/google-drive.md).

## Notion {#notion}

Steps: [Connect Notion](plain/connect/notion.md).

## Slack {#slack}

Steps: [Connect Slack](plain/connect/slack.md).

## Linear {#linear}

Steps: [Connect Linear](plain/connect/linear.md).

## Mistral built-ins {#mistral-builtins}

Web search, image generation and your Mistral Libraries run inside Mistral with your Mistral key:
tick the card and **Save**. Details: [Mistral built-ins](reference/connector-details.md#mistral-builtins).
