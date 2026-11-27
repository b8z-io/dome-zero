#!/bin/sh
# From your computer: install the latest Dome Zero on a CardputerZero over SSH, and optionally copy a movie over.
#   ./deploy.sh [pi@cardputerzero.local] [dome.mp4]
set -e
HOST=${1:-pi@cardputerzero.local}
ssh -t "$HOST" 'rm -rf /tmp/dome-zero && mkdir /tmp/dome-zero &&
  curl -fsSL https://github.com/b8z-io/dome-zero/releases/download/latest/dome-zero.tar.gz | tar -xz -C /tmp/dome-zero &&
  sudo /tmp/dome-zero/install.sh'
[ -n "$2" ] && scp "$2" "$HOST:Videos/dome/" || true
