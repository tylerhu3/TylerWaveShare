#!/usr/bin/env bash
# Displays the active Super Mouse Cloudflare URL, QR code, and service/USB status.
#   super-mouse-url          show URL, QR code, and status
#   super-mouse-url --raw    print only the bare URL
#   super-mouse-url --new    restart tunnel to mint a brand-new Cloudflare URL
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
SM_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CONFIG_FILE="${SM_CONFIG_FILE:-/etc/super-mouse/config.env}"

if [ -r "$CONFIG_FILE" ]; then
  # shellcheck disable=SC1090
  source "$CONFIG_FILE"
fi

DATA_DIR="${SM_DATA_DIR:-$SM_DIR/data}"
URL_FILE="${SM_URL_FILE:-$DATA_DIR/tunnel-url.txt}"
JSON_FILE="${SM_URL_JSON_FILE:-$DATA_DIR/tunnel-url.json}"
MODE="${1:-}"

if [ "$MODE" = "--new" ]; then
  OLD_URL=""
  [ -r "$URL_FILE" ] && OLD_URL="$(tr -d '\r\n' <"$URL_FILE" || true)"
  echo "Restarting Cloudflare tunnel for a new URL..."
  if [ "$EUID" -eq 0 ]; then
    systemctl restart super-mouse-tunnel.service
  else
    sudo systemctl restart super-mouse-tunnel.service
  fi
  for ((i = 1; i <= 30; i++)); do
    if [ -r "$URL_FILE" ]; then
      NEW_URL="$(tr -d '\r\n' <"$URL_FILE" || true)"
      if [ -n "$NEW_URL" ] && [ "$NEW_URL" != "$OLD_URL" ]; then
        break
      fi
    fi
    sleep 1
  done
  MODE=""
fi

URL=""
if [ -r "$URL_FILE" ]; then
  URL="$(tr -d '\r\n' <"$URL_FILE" || true)"
fi

if [ "$MODE" = "--raw" ]; then
  if [ -z "$URL" ]; then
    echo "No active Cloudflare URL yet. Check: journalctl -u super-mouse-tunnel -n 30" >&2
    exit 1
  fi
  printf '%s\n' "$URL"
  exit 0
fi

APP_STATE="$(systemctl is-active super-mouse.service 2>/dev/null || echo unknown)"
TUN_STATE="$(systemctl is-active super-mouse-tunnel.service 2>/dev/null || echo unknown)"

BADGE_STATUS="not detected (plug Waveshare into USB)"
if [ -e /dev/waveshare-badge ]; then
  BADGE_STATUS="connected ($(readlink -f /dev/waveshare-badge))"
elif command -v lsusb >/dev/null 2>&1 && lsusb -d 303a: >/dev/null 2>&1; then
  BADGE_STATUS="USB detected (VID 303a)"
fi

UPDATED=""
if [ -r "$JSON_FILE" ]; then
  UPDATED="$(sed -n 's/.*"updatedAt":"\([^"]*\)".*/\1/p' "$JSON_FILE" || true)"
fi

echo "============================================================"
echo "  SUPER MOUSE STATUS"
echo "============================================================"
echo "  Web App:    $APP_STATE (http://127.0.0.1:${PORT:-8765})"
echo "  Tunnel:     $TUN_STATE"
echo "  Waveshare:  $BADGE_STATUS"
if [ -n "$URL" ]; then
  echo "  URL:        $URL"
  [ -n "$UPDATED" ] && echo "  Updated:    $UPDATED"
else
  echo "  URL:        (waiting for cloudflared... check: journalctl -u super-mouse-tunnel -n 30)"
fi
echo "============================================================"

if [ -n "$URL" ] && command -v qrencode >/dev/null 2>&1; then
  qrencode -t ANSIUTF8 -m 1 "$URL" || true
fi
