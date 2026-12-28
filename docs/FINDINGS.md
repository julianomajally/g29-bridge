# Findings (26 Dec 2026)

## Tested on
MacBook Pro M4, macOS 26.5.2, PS5 Pro, Logitech G29. No G HUB, no Logitech driver.

## Wheel
- USB `046d:c24f` "G29 Driving Force Racing Wheel", full speed, firmware 0x6400 = **PS3 mode**. (PS4 mode would
  be `046d:c260` with a different report format.)
- Two HID interfaces: a joystick (usage page 1, usage 4; 12-byte input report, no report ID) and a vendor one
  (page 0xff00, used by Logitech software).
- Input report, from the HID descriptor: 4-bit hat, 25 buttons, 3 pad bits | 16-bit wheel (0-65535, little
  endian) | accelerator, brake, clutch (8 bits each, 255 = released) | 2 vendor bytes (shifter position) | 1 vendor byte.
- macOS reads it through IOHIDManager with no permission prompt (it is not a keyboard, so Input Monitoring does
  not apply). At rest: wheel 32384-32385, pedals 255/255/255, hat 8, no button.
- The wheel only sends a report when something changes; the bridge reads the current element values once at start.
- Button numbers (Linux hid-lg4ff / SDL tables): 1 cross,
  2 square, 3 circle, 4 triangle, 5 right paddle, 6 left paddle, 7 R2, 8 L2, 9 share, 10 options, 11 R3, 12 L3,
  13-18 gears 1-6, 19 reverse, 20 plus, 21 minus, 22 dial right, 23 dial left, 24 enter, 25 PS.

## Options looked at
| | Option | Verdict |
|---|---|---|
| A | G29 mapping inside chiaki-ng | does not exist (v1.10.1, 3 Nov 2026) |
| B | SDL mapping string so chiaki-ng sees a gamepad | possible but poor: no rotation range, pedals rest at "pressed", video must be decoded and shown; a Dec 2026 chiaki-ng issue reports the environment-variable route not working on the macOS build |
| C | Virtual game controller on macOS | needs a DriverKit HID entitlement from Apple or a third-party driver; rejected |
| D | Own program feeding chiaki's controller input | **chosen**: `chiaki_session_set_controller_state()` takes exactly the state we compute |
| E | Fork of chiaki-ng | not needed, the library is used unmodified |
| F | Others (karrvel/g29-mac) | 3 stars, created Sept 2026, replaces SDL for Wine sims; not relevant and not trusted enough to install |

chiaki-ng: github.com/chiaki-ng/chiaki-ng (moved from streetpea), 3.6k stars, AGPL-3.0, pushed to daily.
Its protocol has an "audio/video disabled" flag: the library asks for 360p and frees stream packets on arrival.

## GTA 6
Released 19 Nov 2026 on PS5/Xbox. No wheel support (several tests in December). No manual gearbox.

## Force feedback
- The G29 keeps its own centring spring when no driver is loaded, so there is already resistance.
- The classic Logitech command set is public (Linux `hid-lg4ff.c`, SDL3 `SDL_hidapi_lg4ff.c`): range `f8 81 lo hi`,
  spring `fe 0d ..` + `14`, spring off `f5`, constant force `11 08 xx 80`, stop `13`.
  Implemented in `g29core.c`, **never sent so far**; `bin/g29bridge ffb-test` is the low-force test and refuses to
  run without `--i-am-holding-the-wheel`.
- Simulated: spring strength, and controller rumble turned into a buzz (`force_feedback.rumble_gain`).
- Genuine road/tyre feedback: impossible, the game does not send it.

## DualSense at the same time
Not tested. One user report (GitHub, ps5upload issue 649) says the PS5 switches the local DualSense off when
Remote Play connects and that giving it back to the same account ends the session; a second account works but
becomes player 2. If that is confirmed on this console, the fix is to plug or pair the DualSense to the Mac and
let the bridge merge it with the wheel into the one Remote Play controller (not built yet).
