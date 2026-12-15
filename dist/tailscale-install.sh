#!/bin/sh
# niatemu one-line installer:  curl -fsSL https://minto-dane.github.io/niatemu/install.sh | sh
# Detects the distro, registers the signed APT repository on Debian/Ubuntu,
# and installs niatemu through the system package manager.
set -eu

fatal() { echo "niatemu installer: $*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || fatal "missing required tool: $1"; }

[ "$(uname -s)" = Linux ] || fatal "only Linux is supported by this installer (FreeBSD: build from source)"
[ "$(uname -m)" = x86_64 ] || fatal "only x86_64 binaries are published; build from source for other architectures"

if [ -f /etc/os-release ]; then . /etc/os-release; else fatal "cannot identify distribution"; fi

SUDO=""
if [ "$(id -u)" -ne 0 ]; then
    command -v sudo >/dev/null 2>&1 || fatal "run as root or install sudo"
    SUDO=sudo
fi

# bootstrap curl/gpg on minimal images that lack them
if ! command -v curl >/dev/null 2>&1 || ! command -v gpg >/dev/null 2>&1; then
    if command -v apt-get >/dev/null 2>&1; then
        $SUDO apt-get update -qq || true
        $SUDO apt-get install -y -qq curl gpg >/dev/null
    fi
fi
need curl

case "$ID ${ID_LIKE:-}" in
    *debian*|*ubuntu*)
        need gpg
        echo ">> registering niatemu APT repository"
        curl -fsSL https://minto-dane.github.io/niatemu/niatemu-archive-key.asc \
            | $SUDO gpg --batch --yes --dearmor -o /usr/share/keyrings/niatemu-archive-keyring.gpg
        echo "deb [arch=amd64 signed-by=/usr/share/keyrings/niatemu-archive-keyring.gpg] https://minto-dane.github.io/niatemu/ stable main" \
            | $SUDO tee /etc/apt/sources.list.d/niatemu.list >/dev/null
        echo ">> installing niatemu"
        $SUDO apt-get update -qq
        $SUDO apt-get install -y niatemu
        ;;
    *)
        cat >&2 <<MSG
niatemu: '$ID' is not an APT-based distribution.
Supported one-line install targets: Debian 13, Ubuntu (amd64).
For other distributions, build from source: https://github.com/minto-dane/niatemu
MSG
        exit 1
        ;;
esac

echo ">> done: run 'niatemu' or find it in your application launcher"
