#!/bin/bash
# In the VM, from tmp/animehub-upgrade: bash rehearsal/lin.sh <walk>. A clean Ubuntu without Qt; nothing outside the container changes.
cd "$(dirname "$0")/.." && mkdir -p evidence
docker run --rm --init --cpus 4 --device /dev/fuse --cap-add SYS_ADMIN --security-opt apparmor=unconfined --name "animehub-upgrade-$1" -v "$PWD":/src:ro -v "$PWD/old":/w/old:ro -v "$PWD/new":/w/new:ro -v "$PWD/evidence":/w/evidence ubuntu:24.04 bash -c '
export DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
apt-get update -qq && apt-get install -y -qq --no-install-recommends python3-gi gir1.2-atspi-2.0 at-spi2-core python3-cryptography xvfb openbox xdotool imagemagick dbus-x11 procps ca-certificates fuse3 mpv aria2 libssl3 libgl1 libegl1 libsecret-1-0 libopengl0 >/dev/null 2>&1
case "$1" in deb*) apt-get install -y -qq --no-install-recommends /w/old/*.deb >/dev/null 2>&1;; esac
apt-get install -y -qq bindfs xfonts-base fonts-dejavu-core >/dev/null 2>&1
export XDG_RUNTIME_DIR=/tmp/run; mkdir -m 700 $XDG_RUNTIME_DIR; Xvfb :9 -screen 0 1400x900x24 >/dev/null 2>&1 & sleep 1
export DISPLAY=:9 QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1 LIBGL_ALWAYS_SOFTWARE=1 QT_QPA_PLATFORM=xcb PYTHONDONTWRITEBYTECODE=1
dbus-run-session -- bash -c "openbox >/dev/null 2>&1 & sleep 1; timeout 1500 python3 /src/rehearsal/${2:-lin.py} $1"; r=$?
chown -R '"$(id -u):$(id -g)"' /w/evidence; exit $r' _ "$1" "${2:-lin.py}"
