#!/bin/zsh
cd "$(dirname "$0")" || exit 1
bin/g29bridge calibrate
echo
echo "Finished. You can close this window."
