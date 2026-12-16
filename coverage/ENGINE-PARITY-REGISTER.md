# Engine parity register

The owner's standing rule (15 Dec 2026): a fix or a feature lands on both engines, or the gap is written here. One row
per gap: what it is, how each engine stands, why, the date and the lane. A row leaves when the gap closes (the
closing lane says so in its PR body).

| What | Engine 2 | Engine 1 | Reason | Date | Lane |
|---|---|---|---|---|---|
| A tool argument of the wrong JSON type is refused before the tool runs, naming each argument, its type and its declared description | Yes (ToolRegistry::setArgTypeText, set by plain::registerMore on every engine-2 registry; the device's own schemas only, a remote server judges its own) | No: the handler reads what it can, as before | The cure lives in engine 2's tool layer; engine 1 is the way-back line after v6.0.0 and its model-text catalog is frozen (a new refusal line there needs a red scenario and parity rates) | 2026-12-15 | E2-OWN1 |
| A group listing shows each non-string argument's type and declared description | Yes (orch_tool_groups.cpp argDetails; `more` is engine 2's) | Not applicable: engine 1 has no `more` and advertises full schemas | Engine 1 has no group listing | 2026-12-15 | E2-OWN1 |
| device_control refuses a led or lights field it would coerce, and says what it applied (mode, colour, the brightness shown, where it shows) | Yes (src/agent/tools_plain_lights.h) | No: engine 1's device.control still coerces led fields (an unknown mode becomes solid, a stray field is dropped) and answers "led" | Engine 2's tool layer; engine 1's catalog frozen, as above | 2026-12-15 | E2-OWN1 |
| media_play plays a stored WAV or MP3 by its path, and refuses a missing or undecodable file with its reason | Yes (src/agent/tools_plain_files.cpp playHandler over music::playStored) | No: engine 1's media.play takes /music names only, and an unknown name still answers its status | Engine 2's tool layer; engine 1's catalog frozen | 2026-12-15 | E2-OWN1 |
| media_list lists the store's audio files beside /music | Yes ("files") | No | As above | 2026-12-15 | E2-OWN1 |
| A download's outcome reaches the asking chat as a device note at its next turn | Yes (plain/fetch_notes.h, TurnInput::notes) | No: engine 1 tells the owner by Telegram only; the model learns it from list_files | Engine 2's transcript; engine 1's turn machinery is not changed for the way-back line | 2026-12-15 | E2-OWN1 |
| A fetched file is read as outside content wherever it is kept | Yes (the rails read FileEntry::outside) | Partly: the mark is written for both (shared files_subsystem.cpp, every policy); engine 1's readers do not use it | The mark's write is shared; only engine 2's rails read it | 2026-12-15 | E2-OWN1 |
| The Skills page says "rides every message" or "listed, read when needed" with the size | Yes (GET /api/skills/list rides and bytes, device and hosted) | No: engine 1 attaches its own 4,096 B block and the page shows no line for it | Engine 1's attach rule differs; the page shows the line only when the route sends it | 2026-12-15 | E2-OWN1 |
| A refused head switch during a billing park says the cause the status shows; at a status other than 402 it still says "is out of credit" | No: the model reads the base text (lib/core/src/orch_head_switch.cpp pauseWords, the model's words of kAccount) | No: the same base text reaches the model, and the person on engine 1's end-of-turn path | The file is read by a model and scanned by no catalog; correcting it needs that file in the catalog scan and a ruling on its class ceiling, after the release (lane E2-COPYA's record) | 2026-12-16 | E2-COPYA (recorded by E2-OWN1) |

Shared by both engines (no gap): the large-body sender (src/net/web_admission.cpp bodyResponse, every route), the
page's one-read-at-a-time queue (include/web/ui_js.h), the outside mark written with the file's index entry
(files_subsystem.cpp), the player stopped before a stored track is removed, and the fetch queue's reason classes.
