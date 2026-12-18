#!/bin/bash
set -euo pipefail
umask 077
# Qt uses XDG_DOWNLOAD_DIR when the profile has no explicit destination.
dirs="$HOME/.config/user-dirs.dirs"
if [[ ! -e "$dirs" && -w /downloads ]]; then
    mkdir -p "$HOME/.config"
    echo 'XDG_DOWNLOAD_DIR="/downloads"' > "$dirs"
fi
mkdir -p "$XDG_RUNTIME_DIR"
# This private volume is exclusively locked by the container entrypoint.
# A recreated container has a different hostname and can reuse the previous PID.
profile="$HOME/.local/share/MegaBasterd/MegaBasterd 2"
rm -f -- "$profile/desktop.lock" "$profile/smartproxy.sqlite3.lock" "$profile/transfer-history.sqlite3.lock"
password=$(cat /run/secrets/web_password)
[[ ${#password} -ge 16 && "$password" != *$'\n'* ]] || { echo "Invalid web password"; exit 1; }
printf '%s\n%s\n' "$password" "$password" | kasmvncpasswd -u mb2 -wo "$XDG_RUNTIME_DIR/passwd"
unset password
key=$(cat /run/secrets/keyring_password)
[[ ${#key} -ge 16 ]] || { echo "Invalid keyring password"; exit 1; }
printf '%s' "$key" | gnome-keyring-daemon --unlock --components=secrets --control-directory="$XDG_RUNTIME_DIR/keyring" >/dev/null
unset key
gnome-keyring-daemon --start --components=secrets --control-directory="$XDG_RUNTIME_DIR/keyring" >/dev/null
Xvnc :1 -interface 0.0.0.0 -publicIP 127.0.0.1 -geometry 1440x900 -depth 24 \
  -websocketPort 6080 -httpd /usr/share/kasmvnc/www -SecurityTypes None -KasmPasswordFile "$XDG_RUNTIME_DIR/passwd" -nolisten tcp &
server=$!
for i in {1..100}; do
    kill -0 "$server"
    if xdpyinfo >/dev/null 2>&1; then break; fi
    sleep .1
done
xdpyinfo >/dev/null
openbox --config-file /etc/mb2.xml &
for i in {1..100}; do
    if xprop -root _NET_SUPPORTING_WM_CHECK | grep -q 'window id'; then break; fi
    sleep .1
done
/opt/app/bin/megabasterd2 &
app=$!
trap 'kill -TERM "$app" 2>/dev/null || true; wait "$app" || true; exit 0' TERM INT
wait -n "$server" "$app"
