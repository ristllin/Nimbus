# Set up the device

From first power-on to a configured device: join the setup network, walk the
onboarding wizard, land on the dashboard. About ten minutes; no serial console.

The whole flow at a glance - every step is detailed in the sections below.
On a touchscreen board the device shuts its setup hotspot down once it is on
your Wi-Fi and the wizard follows it to the new address automatically:

```mermaid
sequenceDiagram
  actor You as Your phone / laptop
  participant Dev as Nimbus
  participant LAN as Home Wi-Fi

  Note over Dev: first boot after flashing
  Dev->>Dev: broadcast setup network "Nimbus-setup"<br/>show its name, password, and a join QR on the screen
  You->>Dev: join Nimbus-setup (password shown on the device screen)
  You->>Dev: captive page opens → http://192.168.4.1<br/>(already signed in - a brand-new device signs you in automatically)
  You->>Dev: wizard: choose your display (skippable: flip it if mounted upside down)
  You->>Dev: wizard: pick your Wi-Fi + password (required)
  Dev->>LAN: join your home Wi-Fi
  Dev->>Dev: setup hotspot shuts down after handoff
  Dev-->>You: wizard carries you to the device's LAN address
  You->>Dev: wizard: pick a provider, paste its key, Save & Verify (required)
  opt skippable steps
    You->>Dev: timezone · mode · Telegram · voice · directive · device name
  end
  Dev-->>You: dashboard at the device's LAN address
```

## 1. Power on

Power the board over USB-C. What you see depends on the board's operating
mode. A board installed from the **browser flasher** always starts in
**Orchestrator**; the **command-line installer** asks which mode to start in.

- **Orchestrator** shows its own **setup Wi-Fi network name**, its password, and a
  QR code that joins it on the screen. Continue below.
- **Notifier** shows Bluetooth pairing guidance instead - there is no Wi-Fi
  or web UI in that mode. Jump to the
  **[Notifier quick start](notifier-quick-start.md)**.

## 2. Join the setup network

Two steps, in order - the same two the device screen shows:

1. **Join the setup network** shown on the screen:
   - **Network:** `Nimbus-setup`. While another Nimbus nearby still has its
     setup network on, a new one numbers itself: `Nimbus-2-setup`, and so on.
     A device that has joined your Wi-Fi turns its setup network off, so one added
     later can also be called `Nimbus`; rename one of them under **Home > Device name**
   - **Password:** shown on the device screen (unique to your device) - or just
     scan the on-screen QR code to join automatically
2. **Open the setup page.** It usually opens on its own once you join. If
   nothing opens, visit `http://192.168.4.1` in your browser.

Do not use `nimbus.local` for this first hop: it is a LAN name and can resolve to
a different Nimbus. The setup page opens the wizard **already signed in**; there is
no code to copy.

## 3. Walk the wizard

The wizard asks for two required things and lets you skip the rest. It takes about
five minutes. If you close the page or the device restarts, setup picks up where you
left it in the same browser, never past a required step that is not done yet. If you
typed something on a step and tap **Next**, it is saved first; tap **Next** again to go on.

| Step | Required? | Notes |
|---|---|---|
| Choose your display | Skippable | Shown before Wi-Fi. Tick **Flip display 180 degrees** if the screen is mounted upside down; it applies right away. |
| **Connect to Wi-Fi** | Yes | Scan, pick your home network, type its password. 2.4 GHz only; SSIDs are case-sensitive. |
| **Add an AI provider** | Yes - one verified key | Choose **Use Cumulo, everything included** or **Use my own keys**, then paste the key and click **Save & Verify**. The device checks the key with the provider before you continue. Providers: Cumulo Nimbus (preselected, recommended), Anthropic, OpenAI, Mistral, Z.ai; [Get your provider key](provider-keys.md) helps you choose. A key pasted under the wrong provider is saved under its own when its published prefix names it (`sk-ant-`, `sk-proj-`, `cumulo_sk_`); a key recognized by its shape alone is pointed at, never moved. A check that fails says why: the key was rejected, the account has no credit, the provider could not be reached, or the device was busy, each with the next step. Have the key ready before you start: you cannot fetch one while connected to the device's own Wi-Fi. The key stays on the device and is never shown again. |
| Your timezone | Skippable | Shows this computer's timezone (for example Europe/London) and sets the device to it with one tap, then checks the device's clock against this computer's. Routines, reminders and each day's records follow it; a device left on UTC can date a late entry on the wrong day anywhere UTC is not the local time. Change it later under **Device → Mode & identity → Timezone**. |
| Choose a mode | Skippable | **Orchestrator** is the assistant, managed from this web page. **Notifier** is a Bluetooth status light: it turns Wi-Fi and this web page off, so the wizard asks you to confirm, skips the assistant-only steps, and the way back is **Settings → Mode** on the device's screen. Applied when you finish; a mode change restarts the device. Only want the status light? You need no key: switch on the device under **Settings → Mode** instead of finishing the wizard. |
| Telegram | Skippable | Paste a bot token from @BotFather and click **Save & Verify**: the wizard shows the check's result and the bot it reached. It works right away, no restart. Or add it later under **Assistant → Connected apps → Telegram**. |
| Voice | Skippable | Who hears your voice notes and speaks the replies: the provider whose key you just verified (Cumulo Nimbus, OpenAI or Mistral). With only an Anthropic or Z.ai key the wizard leaves this step out: they have no voice. |
| Directive | Skippable | Standing guidance that shapes how the assistant behaves for you. Keep the default or edit it. |
| Name this device | Skippable | One name drives the setup network name, the LAN address, the Bluetooth name, and what the assistant calls itself. Applies after the next restart. |

The **Add an AI provider** step and the last step of the wizard say what the device
starts with: the provider's standard model for the assistant, its cheapest model for
helpers, photo captions and routines, and a **monthly spend
ceiling of 20 USD** across all providers, after which paid calls pause until you
raise it (**Spending**) or the month ends. The ceiling starts counting once
the device clock has synced with the internet, usually within a minute of joining
Wi-Fi, and the wizard says so while it has not. See
[Monthly spend ceiling and default models](../spend-ceiling.md).

On a **touchscreen board**, keep the wizard open while the device joins your
Wi-Fi: the setup network shuts down after handoff (to protect the display from
its own radio), and the wizard carries you to the device's new LAN address
automatically. "Home Wi-Fi connected + setup hotspot off" is the healthy end
state, not a failure.

:::note Notes need no extra key; searching stored memories by meaning needs one of three
Since v6.0.0 the assistant keeps new facts as notes and keeps the whole conversation with any
provider key. Searching long-term memories by meaning (the memories the earlier engine stored)
needs embeddings, which only a Cumulo Nimbus, OpenAI or Mistral key makes: the device uses
whichever of them you add. With only an Anthropic or Z.ai key, notes and chat work, and the wizard
and the **Library** page say that long-term memory is off until you add one of the three.
:::

## What works with which provider

Any one verified provider runs the assistant. A few features are tied to a
specific provider or key:

| Feature | Mistral | OpenAI | Anthropic | Z.ai |
|---|---|---|---|---|
| Conversation, tools, sub-agents, routines | ✓ | ✓ | ✓ | ✓ |
| Dictation (speech-to-text) | ✓ *(default)* | ✓ | - | - |
| Spoken replies as Telegram audio (when the device cannot play them) | ✓ *(default)* | ✓ | - | - |
| Spoken replies on the device speaker | ✓ *(default)* | ✓ | - | - |
| Making pictures | - | ✓ | - | - |
| Long-term memory embeddings | ✓ | ✓ | - | - |
| Web search | ✓ (or a **Tavily** key, under Assistant → Abilities → Web search) | ✓ | ✓ | ✓ |

A Cumulo Nimbus key routes to these providers, so each feature works when the
matching provider is enabled for your account. Web search can also run on a
separate **Tavily** key. The first time a search or a picture would cost
something it did not cost before, the assistant tells you the price before it
uses it. Which key does what is listed in the
[provider capability matrix](../reference/capabilities-matrix.md).

## 4. The dashboard

The wizard ends on the device's **dashboard** at its LAN address: health,
battery, memory, and sessions at a glance. The tabs are **Home**, **Chat**,
**Library**, **Assistant** (Abilities, AI, Connected apps, Skills, Routines,
Spending, Safety), and **Device**; on a phone **Home**, **Chat**, **Library** and
**Settings**. You sign in once per browser; the Sign-in QR on the
device screen gets any new browser in.

Full tab-by-tab detail: the
[web UI reference](https://docs.cumulo-nimbus.ai/getting-started/webui-reference).

Next: **[Your first conversation](first-conversation.md)**.

---

*How it works → [Orchestrator World](../orchestrator-world.md)*
