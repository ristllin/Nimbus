<!-- audience: user -->
# Connectors: your apps

Connect an app and you can ask about it in chat: "Any unread email?", "What is on my calendar?",
"Add this to Notion". Pick your app below; each guide has the steps, a way to check it, the cost and
what can go wrong. In the web page the card is under **Assistant > Connected apps** (on a phone
**Settings > Connected apps**). Not sure which key you need? [Which key do I need](plain/connect/which-key.md).

Web search, pictures, PDFs, reading files and voice need no connection: see
[What you can do](plain/help.md).

| App | You need | Virtual Nimbus | Device | Can Nimbus change things there |
|---|---|---|---|---|
| [Gmail](plain/connect/gmail.md) | your Mistral key | yes | yes | no, read only |
| [Google Calendar](plain/connect/google-calendar.md) | your Mistral key | yes | yes | no, read only |
| [Google Drive](plain/connect/google-drive.md) | your Mistral key | yes | yes | no, read only |
| [Outlook mail and calendar](plain/connect/outlook.md) | your Mistral key | yes | yes | no, read only |
| [Slack](plain/connect/slack.md) | your Mistral key | yes | yes | no, read only |
| [Notion](plain/connect/notion.md) | Sign in | yes, any key | yes, any key | yes |
| [Linear](plain/connect/linear.md) | Sign in | yes, any key | yes, any key | yes |
| [Jira and Confluence](plain/connect/atlassian.md) | Sign in | yes, any key | yes, any key | yes |
| [Sentry](plain/connect/sentry.md) | Sign in | yes, any key | yes, any key | yes |
| [Stripe](plain/connect/stripe.md) | Sign in | yes, any key | yes, any key | what your sign-in allows |
| [Airtable](plain/connect/airtable.md) | Sign in | yes, any key | yes, any key | yes |
| [Todoist](plain/connect/todoist.md) | Sign in | yes, any key | yes, any key | yes |
| [Calendly](plain/connect/calendly.md) | Sign in | yes, any key | yes, any key | yes |
| [Fastmail](plain/connect/fastmail.md) | Sign in | yes, any key | yes, any key | what you allow |
| [GitHub](plain/connect/github.md) | a token | yes, any key | yes, any key | what the token allows |
| [Zapier](plain/connect/zapier.md) | a token | yes, any key | yes, any key | the actions you add |
| [HubSpot](plain/connect/hubspot.md) | your Mistral key, if Mistral offers it | maybe | maybe | no, read only |
| [Asana](plain/connect/asana.md) | your Mistral key, if Mistral offers it | maybe | maybe | no, read only |
| [Any other tool server](plain/connect/custom-server.md) | address, maybe a token | public https only, any key | yes, also at home | what the server offers |

Shared pages: [get a Mistral key and connect accounts](plain/connect/mistral-accounts.md) and
[connect with a browser sign-in](plain/connect/browser-sign-in.md). For which provider runs what,
security and the raw connector settings see [Connector details](reference/connector-details.md).
"Read only" holds for an account found from your Mistral key, as the guides describe. A Mistral connector set up by hand
(**Advanced** on its card) is different: Mistral runs all its tools without asking you.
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

## Jira and Confluence {#atlassian}

Steps: [Connect Jira and Confluence](plain/connect/atlassian.md).

## Sentry {#sentry}

Steps: [Connect Sentry](plain/connect/sentry.md).

## Stripe {#stripe}

Steps: [Connect Stripe](plain/connect/stripe.md).

## Airtable {#airtable}

Steps: [Connect Airtable](plain/connect/airtable.md).

## Todoist {#todoist}

Steps: [Connect Todoist](plain/connect/todoist.md).

## Calendly {#calendly}

Steps: [Connect Calendly](plain/connect/calendly.md).

## Fastmail {#fastmail}

Steps: [Connect Fastmail](plain/connect/fastmail.md).

## Zapier {#zapier}

Steps: [Connect Zapier](plain/connect/zapier.md).

## Mistral built-ins {#mistral-builtins}

Web search, image generation and your Mistral Libraries run inside Mistral with your Mistral key:
tick the card and **Save**. Details: [Mistral built-ins](reference/connector-details.md#mistral-builtins).
