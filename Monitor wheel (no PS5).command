#!/bin/zsh
cd "$(dirname "$0")" || exit 1
bin/g29bridge monitor
echo
echo "Finished. You can close this window."
