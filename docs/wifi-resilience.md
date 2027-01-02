# Wi-Fi resilience: saved networks and automatic failover

Orchestrator mode keeps the device online the way a phone does. It remembers several
Wi-Fi networks, and when the one it is using goes away it scans and joins the next
reachable saved network on its own, with no setup step and no restart. This page
describes what the device stores, how it chooses, and how that cooperates with the
first-run setup hotspot.

Notifier mode has no Wi-Fi: its transport is Bluetooth and the radio stays off. None
of this applies there.

## What is stored

The device keeps a bounded list of up to **five** saved networks. Each entry is an
SSID, its password (an open network stores an empty password, which is a real value,
not "unset"), an auto-join flag, and the day it last connected.

Five is a deliberate cap, not a technical limit. It comfortably covers a home
network, an office, a phone hotspot, and a couple of travel or guest networks, while
staying small enough to hold in a single NVS record that is read on the very first
boot step, long before any filesystem is mounted. When the list is full, adding a
genuinely new network evicts the least recently joined entry, and the network you are
currently connected to is never the one dropped. The web page refuses to silently
evict: at capacity it asks you to forget one first.

The list lives in NVS under a new key and never touches the older single-network
keys except to read them once: on the first boot after upgrading, the legacy single
credential is folded in as the first saved network, and the list head is mirrored
back to those legacy keys so that an OTA rollback to an older image still finds a
working network. A factory reset (`nvs_flash_erase`) erases the whole list, exactly as
the danger-zone copy promises.

## How the device chooses

Selection is **scan-then-match**, not retry-one-forever. When the link is down the
device scans, intersects what the radio can actually see with the saved list, and
tries them **strongest signal first**. Saved order is only a tie-break between
networks of equal strength, so it acts as a light priority hint. A successful join
promotes that network to the top of the list, so the order also tracks what has
worked recently.

A hidden network shows up in a scan without its name. When one is in reach, the device
also tries the saved networks it did not see, last and in saved order, because asking
for a name is the only way to find out whose network it is.

If a join fails, the reason decides what happens next:

- **Network not found** or **wrong password**: move to the next candidate at once.
  Retrying either is exactly the airtime waste this design removes.
- **A transient error**: one more attempt on the same network, then move on.
- **Our own deliberate disconnect**: never counted as a failure.

When every reachable saved network has been tried and none worked, the device enters
a slow-retry state: it keeps looking on a backoff schedule (about 30 seconds growing
to a 5-minute ceiling, roughly one percent radio duty) rather than scanning
continuously. Continuous scanning would starve the setup hotspot's beacons on the
single shared 2.4 GHz radio and lock you out, so the slow schedule is a hard rule
with its own test.

## When the link is lost

A short loss (a router that restarts a radio, a phone hotspot that blinks) is handled by
the radio library itself: for the first **8 seconds** it tries the same network again and
again. After that no state searches without a pause, because a search takes the one radio
away from the setup hotspot: a phone beside the device then finds the hotspot in only
about one scan of three.

| Saved networks | What is searched | How often |
|---|---|---|
| One | That network, by name (a hidden one is found too) | every 30 seconds in the first 10 minutes after the loss, every 60 seconds later |
| Two to five | All of them in one scan, strongest first, then by name if a hidden network is in reach | at once, after 30 seconds, then with growing pauses up to 5 minutes |
| None, and the lost one was forgotten while the device was on it | That network, by name, until the next restart | as for one |
| None | Nothing | - |

One search for one name takes just under 3 seconds, so with one saved network the radio is
busy for less than a tenth of the time in the first 10 minutes and about a twentieth later.
The rest of the time the setup hotspot has the radio to itself. It makes no difference
whether the setup wizard was finished. The one dearer case is four or five saved networks
with a hidden network in reach: up to 15 percent in the first 10 minutes.

**With a phone on the setup hotspot** the pace is slower. For 3 minutes after it joined,
and for 3 minutes after every request to the page, there is no search at all, so the page
stays quick while somebody uses it. After that the search goes on, one every 60 seconds.
With several saved networks the pauses are those of the table, and two rounds never start
within 60 seconds of each other. This matters after a power cut: the router starts later
than the device, and a phone that once used the hotspot joins it again by itself and stays.
With one saved network the device is then back on your Wi-Fi at most about 4 minutes after
the phone joined or last used the page, or about a minute after your network returned if
that is later.

What a phone sends by itself is no request to the page: the addresses phones and computers
use to find out whether a network has internet, and whatever its apps ask of other servers.
A page that is open and signed in does count, also when nobody looks at it, because it asks
the device for news every few seconds. A phone pauses it when you lock the screen or switch
to another app. If you leave it open on a computer that is on the setup hotspot, the device
stays off your Wi-Fi until you close it. The page says so, on Home and in the Wi-Fi settings:
"The device looks for your Wi-Fi again about 3 minutes after you close this page."

When it looks for one network, and that network is there but turns the device away (a
router that is still starting, a weak signal), it asks again about 5 seconds later, up to
four times in a row. Then the pace in the table applies again until a search has found
nothing once more. With a phone on the hotspot there are no such early tries.

There is no search at all:

- **While somebody uses the page over the setup hotspot**, and for 3 minutes after, as
  described above. When the last phone leaves the hotspot, the search comes back at once, or
  as soon as the last one is 30 seconds old (60 after the first 10 minutes). So a phone that
  keeps joining and leaving does not make the device search more often.
- **While the setup network is published** (see below), until you choose Resume or join a
  network.

A network you join by hand is the exception: the device keeps trying it without a pause
for up to 30 seconds, as long as the web page waits for it. What comes after that depends
on why it did not work. Nobody answered to that name: the searches go on with the pauses
above, also when the setup wizard is not finished. Turned away, which is what a wrong
password looks like, while the setup wizard is not finished: the setup network is published
and there is no search until you join a network or choose Resume. A router that is still
starting or a weak signal can look the same, so if the password is right, choose Resume
once more.

The log has one line when the link is lost, one when the searches start, stop or change
their pace (a minute apart at least, so a phone that joins and leaves the hotspot all day
does not fill it), and one when the link is back. A single search writes nothing.

## Failover and the setup hotspot

During first-time setup the "…-setup" hotspot is the only way in, and the firmware
protects it (see [security](./security.md) and the setup-AP recovery logic). Multi-
network failover is designed to cooperate with that, not fight it:

- Failover only engages with at least **two** saved networks. While the setup wizard is
  unfinished it leaves a network you just entered alone for 35 seconds. If that network
  turned the device away, the setup network is published before then; if it is just not
  there, the search for it and the other saved ones goes on with pauses.
- While the device is actively working through its saved networks, "trying the next
  network" counts as **progress, not churn**. The setup hotspot is not brought back
  during that window.
- On a touchscreen board the setup hotspot is off while the device is connected, and comes
  back within seconds of the loss. If it is not up when a failover round starts, it waits
  until that round is **exhausted** (every saved network tried, none reachable).
- When Wi-Fi drops while the device is very low on working memory, the hotspot waits
  until memory is back (checked every few seconds): starting it allocates inside the
  Wi-Fi driver, which restarts the device when that allocation fails.

To decide whether the hotspot is up, the device asks the radio whether it is really
running, not just whether it still has an address, so a hotspot that failed to start
is brought back too.

Failover only engages after the 8 seconds above, and never while someone uses the page over
the setup hotspot or a manual join is in flight.

That hold on failover is always temporary. If you join a network by hand (say a phone
hotspot) and it then disappears, the device does not stay silent waiting for a network
that is gone: once that hand-picked attempt has had its short window to connect and has
not, the hold releases and the device goes back to trying your other saved networks on
its own, with no restart. The same is true if a person was on the setup hotspot during
the outage and then leaves. You asked for that network, not for the radio to go quiet
until the next power cycle.

## What you see

The device screen tells the truth about what the radio is doing. When it is failing
over across more than one saved network that may be in reach, the status reads for example
`Joining Office 2/3...`, so you can see it working through the list rather than
appearing stuck on one name. A single candidate shows the plain `Joining <name>...`.

Every screen's header carries a Wi-Fi glyph beside the battery, so the link state is
visible without opening a menu:

| Glyph | Meaning |
|---|---|
| Dot and three bright arcs | Connected |
| Bright dot, dimmed arcs | A network is saved but not connected (searching, joining, or paused while the setup network is published) |
| Faint arcs with a slash | No Wi-Fi set up, or Notifier mode (the radio is off there) |
| A small amber `AP` under the glyph | The setup network is up while Wi-Fi is not connected |

On a Settings page long enough to need page arrows, the arrows take the header's right
side and the glyphs step aside.

## Where you manage it

The saved-network list is managed on the web page under **Settings → Connectivity**:
add a network, forget one, reorder priority, and see which is connected. A password
is never shown back; joining a saved network reuses the stored one. This is the
canonical home for the list.

The device screen's **Settings > Connectivity > Wi-Fi** is the second surface. Its
Wi-Fi row shows the live status, and the screen offers Publish setup network,
Choose network (scan and join), and Forget network, but not the full list editor.
Both surfaces write into the one shared list.

## Where the logic lives

If this page disagrees with the code, the code wins.

| Thing | File |
|---|---|
| Saved-network model (store, dump/load, ranking, migration) | `lib/core/src/wifi_known_networks.cpp` |
| Selection / failover state machine | `lib/core/src/wifi_policy.cpp` |
| When the radio library may retry by itself, the pace of the searches for one saved network, when failover engages, the log lines | `lib/core/src/wifi_supervise.cpp` (`decideSupervise`, `linkNoteLine`) |
| Setup-AP recovery decision | `lib/core/src/setup_ap.cpp` (`decideSetupAp`) |
| Setup-AP state as the radio reports it (the decision's input) | `src/net/wifi_portal.cpp` (`apRadioUp`) |
| How long nobody on the setup hotspot has used the page (`ApQuiet`), and what counts as a request to it (`isPageRequest`) | `lib/core/src/wifi_supervise.cpp`, `lib/core/src/wifi_copy.cpp` |
| Status copy ("Joining X 2/3...") | `lib/core/src/wifi_copy.cpp` |
| Device seam wiring the machine to the radio | `src/net/wifi_link.cpp` |
| Network-up latch and the SNTP kick schedule (every consumer keyed on "has an IP") | `lib/core/src/wifi_net_up.cpp` (`NetUpLatch`, `SntpKick`) |
| NVS glue for the list | `src/net/wifi_store.cpp` |
| Web management endpoints (`/api/wifi`) | `src/net/webui.cpp` |

Host tests: `test/test_wifi_known`, `test/test_wifi_policy`, `test/test_wifi_recovery`,
`test/test_wifi_supervise`, `test/test_wifi_copy`, `test/test_net_up`. The two-access-point
migration is a hardware test,
`tests/hil/test_l33_multi_network_failover.py`, marked manual because it needs a
person to power one access point down.

## Network-up, and why it is not an event

Everything that should happen when the device gets an IP (setting the clock from the
internet, the Wi-Fi sounds, dropping the setup hotspot on a touchscreen board) hangs off
one network-up latch. It is evaluated on every main-loop tick from the live link state,
not from the "got an IP" event: on a strong network with saved credentials the device
joins within a few seconds of power-on, long before start-up finishes, and an event that
fires before anyone listens is simply gone. That is exactly how the clock used to stay
unset for a whole session. A disconnect event is still noted, because a drop and rejoin
that both land between two ticks must count as a reconnect. The hardware check is
`tests/hil/test_l38_clock_sync.py` (clock set within 60 s of start-up).
