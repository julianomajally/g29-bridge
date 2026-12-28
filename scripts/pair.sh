#!/bin/zsh
# Pair this Mac with the PS5 for Remote Play. Run once.
cd "$(dirname "$0")/.." || exit 1
echo "=== G29 Bridge: pair with the PS5 ==="
echo
echo "On the PS5 first:"
echo "  1. Settings > System > Remote Play > Enable Remote Play: ON"
echo "  2. Settings > System > Power Saving > Features Available in Rest Mode:"
echo "     'Stay Connected to the Internet' and 'Enable Turning On PS5 from Network': ON"
echo
bin/g29bridge discover || { echo; echo "The PS5 must be switched on and on the same network as this Mac."; exit 1; }
echo
ACCOUNT_FILE="$HOME/Library/Application Support/G29Bridge/account_id"
mkdir -p "$HOME/Library/Application Support/G29Bridge"; chmod 700 "$HOME/Library/Application Support/G29Bridge"
if [[ -s "$ACCOUNT_FILE" ]]; then
  ACCOUNT_ID="$(cat "$ACCOUNT_FILE")"
  echo "Using the PSN account ID saved earlier."
else
  ACCOUNT_ID="$(.venv/bin/python scripts/psn_account_id.py)" || exit 1
  print -r -- "$ACCOUNT_ID" > "$ACCOUNT_FILE"; chmod 600 "$ACCOUNT_FILE"
  echo "PSN account ID received."
fi
echo
echo "Now on the PS5: Settings > System > Remote Play > Link Device."
echo "It shows an 8-digit number, valid for 5 minutes."
printf "Type the 8 digits (no spaces), then Enter: "
read -r PIN
PIN="${PIN// /}"
bin/g29bridge pair --account-id "$ACCOUNT_ID" --pin "$PIN"
