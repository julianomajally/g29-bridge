#!/bin/zsh
# One-time setup: Homebrew packages, chiaki-ng source, Python environment, build.
cd "$(dirname "$0")" || exit 1
command -v brew >/dev/null || { echo "Install Homebrew first: https://brew.sh"; exit 1; }
xcode-select -p >/dev/null 2>&1 || { echo "Install the command line tools first: xcode-select --install"; exit 1; }
for f in cmake pkgconf json-c opus openssl@3 libnghttp2 libssh2 libidn2 miniupnpc libevent protobuf python@3.13; do
  brew list --formula "$f" >/dev/null 2>&1 || brew install "$f" || exit 1
done
git submodule update --init --depth 1 vendor/chiaki-ng || exit 1
git -C vendor/chiaki-ng submodule update --init --depth 1 third-party/nanopb third-party/jerasure third-party/gf-complete third-party/curl || exit 1
[[ -x .venv/bin/python ]] || "$(brew --prefix python@3.13)/bin/python3.13" -m venv .venv || exit 1
.venv/bin/pip install -q protobuf requests || exit 1
./build.sh && bin/g29bridge selftest
