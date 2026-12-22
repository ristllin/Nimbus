# The assistant's world on the new engine

What the assistant is told each turn, and where the rest comes from when it needs it.

## In every request

- Who it talks to and on which channel (Telegram, the web chat, hold-to-talk or the console), the
  local time and time zone, and how to reply there.
- The owner's directive (Assistant > Directive; the shipped default when none is saved).
- Whether voice replies are on, and how the owner turns them on.
- The pinned notes, the skills index, the files used recently and, on the owner's turns, his open
  questions.

## Asked for when needed

- The board and its parts: `device.status` names the board, its ring (LEDs or drawn on the screen)
  and whether the display, microphone, speaker and voice replies work; `system.health` gives the
  health of each part.
- Settings: `device.control` changes the volume, ring level, theme, battery mode, voice replies and
  the model; a move away from a paused head needs the owner's word.
- History: `search` and `view`; documentation: `docs.read`.

## Checks around a reply

A reply that says an action happened when it did not is caught by the truth check: the reply goes out
at once, is then checked, and a second message follows when the check finds something (a write that
failed, or nothing saved this turn). A refused
router model answers on the last model that worked, then on the router's default, and the owner is
told.
