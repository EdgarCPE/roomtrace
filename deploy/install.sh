#!/usr/bin/env bash
# install.sh - install RoomTrace on the Raspberry Pi. Run from the repository
# root after "make".
#
# Usage: sudo deploy/install.sh       install, then enable and (re)start the service
#        deploy/install.sh --root DIR stage the files under DIR only: no user,
#                                     no systemctl, no root needed (for testing)
#
# Installs build/supervisor, build/hub, and (if built) build/bme280 and
# build/veml7700 into /opt/roomtrace/bin, the unit into
# /etc/systemd/system/roomtrace.service, and this directory's README.md
# into /opt/roomtrace/README.md.
set -euo pipefail

ROOT=
REAL=1
case ${1:-} in
"") ;;
--root)
    [ $# -eq 2 ] || { echo "usage: $0 [--root DIR]" >&2; exit 1; }
    ROOT=$2
    REAL=0
    ;;
*)
    echo "usage: $0 [--root DIR]" >&2
    exit 1
    ;;
esac

if [ ! -f deploy/roomtrace.service ]; then
    echo "install.sh: run this from the repository root" >&2
    exit 1
fi
for b in supervisor hub; do
    if [ ! -x "build/$b" ]; then
        echo "install.sh: build/$b is missing; run make first" >&2
        exit 1
    fi
done
if [ "$REAL" = 1 ]; then
    if [ "$(id -u)" != 0 ]; then
        echo "install.sh: run with sudo (or use --root DIR to stage)" >&2
        exit 1
    fi
fi

BIN=$ROOT/opt/roomtrace/bin
install -d -m 0755 "$BIN" "$ROOT/etc/systemd/system"
install -m 0755 build/supervisor build/hub "$BIN/"
for s in bme280 veml7700; do
    if [ -x "build/$s" ]; then
        install -m 0755 "build/$s" "$BIN/"
    else
        echo "install.sh: warning: build/$s not built yet; the supervisor will" >&2
        echo "  keep retrying it (every 60 s at most) until it is installed" >&2
    fi
done
install -m 0644 deploy/roomtrace.service "$ROOT/etc/systemd/system/roomtrace.service"
install -m 0644 deploy/README.md "$ROOT/opt/roomtrace/README.md"

if [ "$REAL" = 0 ]; then
    echo "install.sh: staged under $ROOT"
    exit 0
fi

# The unit puts the service in the i2c group. It exists once I2C is enabled
# on the Pi; create it otherwise so the hub and supervisor (which never
# touch the hardware) install and run anyway.
if ! getent group i2c >/dev/null; then
    echo "install.sh: warning: no i2c group (I2C not enabled?); creating it." >&2
    echo "  The sensors need I2C: sudo raspi-config, Interface Options, I2C." >&2
    groupadd --system i2c
fi
if ! getent passwd roomtrace >/dev/null; then
    useradd --system --user-group --no-create-home --home-dir /var/lib/roomtrace \
        --shell /usr/sbin/nologin roomtrace
fi
systemctl daemon-reload
systemctl enable roomtrace.service
systemctl restart roomtrace.service
echo "install.sh: installed and started; check with: systemctl status roomtrace"
