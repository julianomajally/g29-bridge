# G29 Bridge

Use a **Logitech G29** steering wheel on a **PS5** in games that do not support wheels, such as GTA 6, with a **Mac** as the go-between.

The Mac reads the wheel over USB, turns it into normal controller input and sends that to the PS5 through Remote Play. You keep playing on your TV; the Mac shows no picture and plays no sound.

    G29 --USB--> Mac (g29bridge) --Wi-Fi, Remote Play--> PS5 --HDMI--> TV

No driver, no kernel extension, no G HUB, no change to the PS5.

## What works

| | |
|---|---|
| Steering, accelerator, brake in GTA 6 | works, played on a PS5 Pro |
| Walking with the D-pad (walk mode) | works |
| Connection | 16-minute session without a drop, 6 to 12 ms network round trip |
| Force feedback | written, off by default, **never tested on a real wheel** |
| H-pattern shifter | reverse swaps the pedals; checked with simulated input only |
| DualSense used at the same time | **not tested**; the PS5 may switch it off while Remote Play is connected |

Tested on one setup only: MacBook Pro M4, macOS 26.5, PS5 Pro, G29.

## What you need

- A Mac with Apple Silicon (the build expects Homebrew in `/opt/homebrew`), [Homebrew](https://brew.sh), and the Xcode command line tools (`xcode-select --install`)
- A PS5 and the PlayStation account that is signed in on it
- A Logitech G29 with its power supply, the switch on top set to **PS3**
- The Mac and the PS5 on the same network, able to reach each other

## Install

    git clone https://github.com/julianomajally/g29-bridge.git
    cd g29-bridge
    ./setup.sh

`setup.sh` installs the missing Homebrew packages, downloads chiaki-ng, builds the program and runs its self-test.

## First time: pair with the PS5

On the PS5, turn on **Settings > System > Remote Play > Enable Remote Play**. Then double-click **`2 Pair with PS5.command`**:

1. A PlayStation sign-in page opens. Use the **same account** as on the PS5.
2. When the page only says "redirect", copy the whole address from the address bar and paste it in the Terminal window.
3. On the PS5, open **Settings > System > Remote Play > Link Device** and type the 8-digit number. It expires after about 5 minutes.

You only do this once. The keys are saved in `~/Library/Application Support/G29Bridge`, readable only by you. Never share that folder.

## Play

1. Turn on the PS5. Plug the wheel into power and into the Mac.
2. Double-click **`3 Start G29 Bridge.command`** and wait for "CONNECTED".
3. Start your game and drive. Keep the window open and the Mac awake.
4. To stop, press **Ctrl-C** in that window.

If the PS5 is in rest mode, starting the bridge wakes it.

### Controls (GTA 6 preset)

| Wheel | Driving | Walking |
|---|---|---|
| Turn the wheel | steer (left stick) | camera (right stick) |
| D-pad | D-pad | walk (left stick) |
| Right pedal | accelerate (R2) | **returns to driving** |
| Middle pedal | brake / reverse (L2) | L2 (aim) |
| Left pedal | Cross (handbrake) | Cross |
| Paddles | L1 / R1 | L1 / R1 |
| **+** | **switch to walking** | **switch to driving** |
| Centre of the red dial | touchpad click | touchpad click |
| Other buttons | as labelled | as labelled |

If the wheel only moves the camera in a car, you are still in walk mode: press the accelerator.

## Calibration (optional)

The standard values work without it. If the car pulls to one side or a pedal does not reach 100%, run **`1 Calibrate wheel.command`**. It sets the centre and the pedal range. The button part is only a check and changes nothing.

**`Monitor wheel (no PS5).command`** shows live what the wheel sends, without a PS5.

## Settings

The first run creates `config/config.json`. Edit it, then restart the bridge.

| Key | Meaning | Default |
|---|---|---|
| `steering.rotation_deg` | wheel travel, lock to lock, for full steering | 300 |
| `steering.deadzone` | dead zone around the centre | 0.02 |
| `steering.curve` | 1 = linear, higher = calmer near the centre | 1.0 |
| `steering.sensitivity` | multiplier | 1.0 |
| `steering.smoothing_ms` | smoothing, 0 = none | 0 |
| `steering.output_min` | smallest stick value, to jump over the game's own dead zone | 0 |
| `<pedal>.target` | `r2`, `l2`, or any button name | r2 / l2 / cross |
| `<pedal>.deadzone`, `.curve`, `.invert` | per pedal | 0.03, 1.0, false |
| `buttons[].action` | what each wheel button does | see the file |
| `shifter.mode` | `off` or `simulated` | simulated |
| `polling_hz` | loop rate | 250 |
| `force_feedback.enabled` | allow commands to the wheel motor | false |
| `ps5.host` | `auto` or an IP address | auto |

Actions: `cross circle square triangle l1 r1 l2 r2 l3 r3 options share touchpad ps dpad_up dpad_down dpad_left dpad_right walk_toggle none`

Presets are in `config/presets`: `bin/g29bridge use-preset gta6` or `plain`. Your calibration is kept.

**Other games:** any PS5 game that works over Remote Play should accept this input, but only GTA 6 was tried. Copy `gta6.json`, change the actions, and load it with `use-preset`.

**Shifter:** GTA 6 has no manual gearbox. In reverse, the accelerator drives L2 so the car goes backwards. Gears 1 to 6 do nothing unless you set `shifter.gear_throttle_cap`.

## Common problems

- **"No console answered"**: the Mac cannot reach the PS5. Some routers isolate Wi-Fi devices from each other ("AP isolation" or "client isolation"). Turn that off, or put both on another network; moving both to a Wi-Fi extender's network fixed it for us. Also allow Terminal in System Settings > Privacy & Security > Local Network.
- **Pairing fails**: the 8-digit number expired, or you signed in with a different account from the one on the PS5. Delete `~/Library/Application Support/G29Bridge/account_id` to sign in again.
- **"Remote Play on Console is already in use"**: close other Remote Play apps. Right after a restart it clears by itself in a few seconds.
- **Wheel not detected**: check its power supply and that the switch is on PS3.

More in [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

## Limits

- The game sees a thumb stick, not a wheel. It will not feel like a racing simulator.
- There is no real road feel: the game does not send any.
- The PS5 allows one Remote Play session at a time.
- PS4 mode on the wheel is not supported.

## Remove it

Delete this folder and `~/Library/Application Support/G29Bridge`. On the PS5, remove the Mac in Settings > System > Remote Play > Connection History.

## For developers

- `src/g29core.c`: reading the wheel, settings, mapping, force feedback
- `src/main.c`: commands, calibration, pairing, Remote Play session
- `bin/g29bridge` lists all commands; `./build.sh` rebuilds; `bin/g29bridge selftest` checks the mapping
- Design notes and USB details: [docs/FINDINGS.md](docs/FINDINGS.md)

## Licence and credits

AGPL-3.0, because it uses the library of [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) (included unmodified as a submodule). Not affiliated with Sony, Logitech or Rockstar Games.
