# Cloud access (remote tunnel)

Cloud access lets you reach a Nimbus device from anywhere, without port forwarding,
through the CumuloNimbus service at `app.cumulo-nimbus.ai`. It is optional, off by
default, and available in Orchestrator mode.

## How it works

The device opens one outbound secure WebSocket to the relay and keeps it open. When
you open the device in the web app, the relay forwards each HTTP request down that
tunnel; the device answers from its own local web server and streams the response
back. You see the device's own web UI, so there is no second app to keep in sync.

```
browser  ->  app.cumulo-nimbus.ai  ->  relay  ==WSS==>  device  ->  its local web UI
             (sign in, entitlement,       (tunnel)
              ownership checks)
```

The untrusted device UI is served on a separate origin (`d.cumulo-nimbus.ai`) so it
can never touch the signed-in session on the main origin.

## Enable and pair

1. Put the device in Orchestrator mode.
2. Start pairing from either surface:
   - On the device screen, open Settings > Connectivity > Cloud link code.
   - Or on the device web UI, open **Device > Cloud access** and choose **Pair with the cloud**.

   The device shows a **Cloud link code** (8 characters, and a QR) on its screen.
3. Sign in at `app.cumulo-nimbus.ai`, open the pairing page, and enter the Cloud link
   code (or scan the QR) to pair the device.
4. The device connects and appears in your account as online. "Open" serves its UI
   through the tunnel.

To stop remote access, open **Device > Cloud access** and choose **Unpair** (drops
this pairing, keeps cloud access on) or **Turn off** (disables cloud access).

## Security

- The relay connection always validates the server certificate against the device's
  built-in certificate bundle. It never falls back to an unvalidated connection.
- The credential the device uses to connect is issued by the service at pairing and is
  stored only on the device. Unpairing revokes it.
- The credential expires (30 days by default) and the device renews it on its own,
  quietly, before it lapses: it re-mints at a randomized point past the halfway mark of
  the credential's life, and only while the tunnel is idle, so a renewal never
  interrupts a request. An expired credential can still be renewed for a short grace
  period; past that, the device shows a fresh pairing code so you can sign in again.
  Older devices whose credential never expires keep working and pick up an expiring one
  the first time they renew or re-pair.
- Requests arriving over the tunnel are already authenticated by the service (the
  signed-in owner, an active subscription, and device ownership are all checked before
  anything is forwarded). The device treats the tunnel as trusted and stamps its own
  local access token onto the forwarded request; that token never leaves the device.
- The relay refuses a device connection, or drops a live one, when a pairing is revoked
  or a subscription lapses.

## Notes and limits

- Cloud access runs in Orchestrator mode only. In Notifier mode the device does not
  connect; switch modes to use it.
- One request is served at a time over the tunnel, which is ample for a single owner
  viewing the device UI.
- While the device is answering a message, a large page (the full web app, a file
  download) waits for the reply's network calls, or the device asks the web app to
  try again shortly: the page shows "Your Nimbus is busy right now" and reloads on its
  own once the device is free. Small requests, like the app's status updates, are never
  held back.
- If the connection to the relay is interrupted, the device notices on its own within a
  few seconds and reconnects, so remote access recovers without a restart. While it
  reconnects, the web app shows a brief "Reaching your Nimbus" page and loads the device
  as soon as it is back.
- For the relay's full threat model, see [Security](security.md).

## Virtual Nimbus (hosted instances)

A Virtual Nimbus is a hosted instance of the same assistant, with no physical
device. You reach it the same way, and it serves the **same web app**: Home, Chat,
Library, Assistant, and Device, with your chat, memory, and provider settings all
live. Because the cloud session already signed you in, the page opens without a
second sign-in.

What is the same and what differs, area by area:

| Area | On a device | On a Virtual Nimbus |
|---|---|---|
| Chat | Real | Real (the same engine) |
| Memory (files, long-term memory, scratchpad) | Real | Real |
| Assistant (providers, models, tools, usage) | Real | Real |
| Provider keys | Set in the app, applied on the device | Set in the app, applied on the instance (same page) |
| Charts, Word, Excel, PowerPoint and PDF files | With your own OpenAI or Anthropic key; PDFs of text and tables without one | With the Cumulo key alone ([how](reference/connector-details.md#virtual-nimbus-files)) |
| Memory tile | Device free heap | The container's memory, in MB (not device SRAM) |
| Ring, display, touch | Real hardware | Not present |
| Battery | Real reading | Always on external power (hosted) |
| Sound (mic, speaker, tones) | Real hardware | Not present (no mic/speaker test buttons) |
| Wi-Fi and network | Real radio | Managed by the platform (no AP or station line shown) |
| Version | The firmware version, shown in the header | The same version, shown the same way (the engine version, like v4.5.x, not a container tag) |
| Software update | Device firmware update | The platform rolls the instance image; the update panel says so plainly (no device OTA controls) |
| Cloud access | Pair to reach it remotely | Already reached through its cloud link; the panel states that and shows the link, with no pairing step |
| Device sign-in code | A LAN recovery aid | Not shown (a hosted instance is reached through its cloud link, not a LAN sign-in) |

An area with no hardware behind it says so plainly; the instance never shows a
made-up reading or a control that does nothing.

### Provider keys on a Virtual Nimbus

Direct provider keys work on a Virtual Nimbus exactly as they do on a device. Under
AI > Providers & keys, set your own key for OpenAI, Anthropic, Mistral, or
Z.ai; it applies to the instance right away and survives a restart.

These sit alongside the Cumulo Nimbus key (see [Use your Cumulo key](cloud/cumulo-key.md)),
and the two relate the same way they do on a device:

- The **Cumulo Nimbus key** is the recommended one-key path: one key and one
  balance cover every provider through the metered router, so you can run without
  signing up with any provider directly.
- A **direct provider key** (OpenAI, Anthropic, Mistral, Z.ai) runs turns straight
  on that provider, billed by that provider, with no router in between.

A key you add never changes who answers by itself (since v6.6.0): while the key the
assistant runs on works, it stays there. To move it, choose the **Primary provider**
under **AI > Routing**. Set only a Cumulo Nimbus key and everything routes through it. Set only a Z.ai key and the assistant
runs on Z.ai. Each key you set shows "Key set - type to replace" in its field and
unlocks that provider's model picker, the same as on a device.
