# Troubleshooting

**"Wheel: not connected"** — USB cable into the Mac, power supply into the wheel (it spins left-right when it
powers up). `bin/g29bridge status` should say "G29 connected, PS3 mode".

**"G29 in PS4 mode"** — slide the switch on top of the wheel to PS3 and replug the USB cable.

**Values do not move in the monitor** — the wheel only reports changes; turn it. If still nothing, replug.
`swift diagnostics/g29dump.swift 10 --raw` prints the raw 12-byte reports.

**"No console answered"** — the PS5 must be on (or in rest mode with "Stay Connected to the Internet" on) and
on the same network and subnet as the Mac. Guest Wi-Fi and "client isolation" on the router block it.
If macOS asked whether Terminal may find devices on the local network, it must be allowed
(System Settings > Privacy & Security > Local Network). A VPN that captures all traffic can also hide the LAN.
If discovery fails but you know the address: set `ps5.host` in the config, and `--host IP` when pairing.

**Pairing fails** — the 8-digit number lasts 5 minutes; the PlayStation account used in the browser must be the
one logged in on the PS5. Delete `~/Library/Application Support/G29Bridge/account_id` to sign in again.

**"Session ended: ... in use"** — another Remote Play client is connected. Close it.

**"the PS5 asks for the user's login passcode"** — the PS5 user has a login passcode; log in on the console first.

**The car drifts with the wheel straight** — run the calibration again (it stores the centre), or raise
`steering.deadzone`.

**Small wheel movements do nothing in the game** — that is GTA's own stick dead zone. Raise
`steering.output_min` step by step (0.10, 0.15, 0.20...).

**Steering too twitchy / too slow** — raise / lower `steering.rotation_deg`; `steering.curve` 1.3 to 1.6 calms
the centre without losing full lock.

**Lag** — check the "rtt" shown when connected. Above 10 ms: move closer to the router, use 5 GHz, or plug the
PS5 or the Mac into the router.

Logs: `logs/bridge.log` (no keys or tokens are written there).
