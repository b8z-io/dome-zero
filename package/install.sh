#!/bin/sh
# Installs Dome Zero on the CardputerZero so it appears in the launcher. Run on the device from the unpacked folder:
#   sudo ./install.sh
# Then put a domemaster .mp4 in ~/Videos/dome/ (see tools/prepare.sh in the repo).
set -e
cd "$(dirname "$0")"
[ "$(id -u)" = 0 ] || { echo "run with sudo: sudo ./install.sh"; exit 1; }
APP=/usr/share/APPLaunch

need=""
for p in ffmpeg libgomp1 libasound2; do dpkg -s "$p" >/dev/null 2>&1 || need="$need $p"; done
if [ -n "$need" ]; then
  echo "installing:$need"
  apt-get update -q && apt-get install -y -q --no-install-recommends $need
fi

install -D -m 755 dome-zero "$APP/bin/dome-zero"
install -D -m 644 dome_100.png "$APP/share/images/dome_100.png"
install -D -m 644 dome_80.png "$APP/share/images/dome_80.png"
install -D -m 644 dome-zero.desktop "$APP/applications/dome-zero.desktop"

user=${SUDO_USER:-pi}
home=$(getent passwd "$user" | cut -d: -f6)
install -d -o "$user" -g "$user" "$home/Videos" "$home/Videos/dome"
for g in video audio input; do
  getent group "$g" >/dev/null && ! id -nG "$user" | grep -qw "$g" && usermod -aG "$g" "$user" && echo "added $user to $g (takes effect at next login or reboot)" || true
done
echo "installed: Dome Zero is in the launcher. Put a domemaster .mp4 in $home/Videos/dome/"
