#!/usr/bin/env bash
# Starts this checkout's daemon at login, as the ramkolfxd systemd user
# service - the counterpart of the GUI's "Start RamkolFX when I log in"
# toggle, which only autostarts the window. A packaged install ships its own
# ramkolfxd.service; this one (in ~/.config) overrides it, so uninstall it
# after installing the package.
#
# Usage:
#   ./install_dev_service.sh            # install + enable (starts at next login)
#   ./install_dev_service.sh --now      # ...and start it right away
#   ./install_dev_service.sh uninstall  # stop, disable and remove it
#
# With the service running, launch the window with ./run.sh gui - plain
# ./run.sh starts a second daemon of its own.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

UNIT_NAME="ramkolfxd.service"
UNIT_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
UNIT_PATH="$UNIT_DIR/$UNIT_NAME"
DAEMON_BIN="$(pwd)/build/daemon/ramkolfxd"

uninstall() {
    systemctl --user disable --now "$UNIT_NAME" 2>/dev/null || true
    rm -f "$UNIT_PATH"
    systemctl --user daemon-reload
    echo "Removed $UNIT_PATH"
}

install() {
    local start_now="$1"

    if [[ ! -x "$DAEMON_BIN" ]]; then
        echo "No daemon at $DAEMON_BIN - run ./build.sh first" >&2
        exit 1
    fi

    mkdir -p "$UNIT_DIR"
    cat > "$UNIT_PATH" <<EOF
# Dev-build daemon, written by $(pwd)/install_dev_service.sh.
# Overrides a packaged ramkolfxd.service - remove it with
# install_dev_service.sh uninstall after installing the package.
[Unit]
Description=RamkolFX spatial audio daemon (dev build)
After=pipewire.service wireplumber.service
Wants=pipewire.service

[Service]
ExecStart=$DAEMON_BIN
Restart=on-failure

[Install]
WantedBy=default.target
EOF
    systemctl --user daemon-reload
    systemctl --user enable "$UNIT_NAME"
    echo "Installed $UNIT_PATH (enabled: starts at login)"

    if [[ "$start_now" == "1" ]]; then
        if pgrep -x ramkolfxd >/dev/null && ! systemctl --user is-active --quiet "$UNIT_NAME"; then
            echo "A ramkolfxd is already running outside the service (./run.sh?) - stop it, then:" >&2
            echo "  systemctl --user start $UNIT_NAME" >&2
            exit 1
        fi
        systemctl --user restart "$UNIT_NAME"
        echo "Started $UNIT_NAME"
    fi
}

case "${1:-}" in
    "")        install 0 ;;
    --now)     install 1 ;;
    uninstall) uninstall ;;
    *)
        echo "Usage: $0 [--now | uninstall]" >&2
        exit 1
        ;;
esac
