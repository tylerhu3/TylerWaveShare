#!/usr/bin/env bash
# Launches a Cloudflare Quick Tunnel for the local Super Mouse web app,
# captures the newly generated trycloudflare.com URL, and publishes it both
# on-screen (console/HDMI tty1, terminal, Desktop) and off-screen (saved files,
# SSH login banner, and optional ntfy/webhook push notification).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SM_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CONFIG_FILE="${SM_CONFIG_FILE:-/etc/super-mouse/config.env}"

if [ -r "$CONFIG_FILE" ]; then
  # shellcheck disable=SC1090
  source "$CONFIG_FILE"
fi

PORT="${PORT:-8765}"
DATA_DIR="${SM_DATA_DIR:-$SM_DIR/data}"
URL_FILE="${SM_URL_FILE:-$DATA_DIR/tunnel-url.txt}"
JSON_FILE="${SM_URL_JSON_FILE:-$DATA_DIR/tunnel-url.json}"
HOME_URL_FILE="${SM_HOME_URL_FILE:-$HOME/super-mouse-url.txt}"
SHOW_TTY="${SM_SHOW_TTY:-1}"
TTY_DEV="${SM_TTY_DEV:-/dev/tty1}"
TUNNEL_PROTOCOL="${SM_TUNNEL_PROTOCOL:-}"

mkdir -p "$DATA_DIR"

# Clear stale URL files until this tunnel session mints a fresh URL.
rm -f "$URL_FILE" "$JSON_FILE"

wait_for_webapp() {
  local tries=30
  for ((i = 1; i <= tries; i++)); do
    if curl -fsS --max-time 2 "http://127.0.0.1:${PORT}/login" >/dev/null 2>&1; then
      return 0
    fi
    sleep 1
  done
  echo "[tunnel] warning: http://127.0.0.1:${PORT}/login did not respond after ${tries}s; starting tunnel anyway" >&2
}

format_banner() {
  local url="$1"
  local ts="$2"
  local lan_ip="$3"
  local qr=""
  if command -v qrencode >/dev/null 2>&1; then
    qr="$(qrencode -t ANSIUTF8 -m 1 "$url" 2>/dev/null || true)"
  fi

  printf '\n'
  printf '============================================================\n'
  printf '  SUPER MOUSE — CLOUDFLARE ACCESS URL\n'
  printf '============================================================\n'
  printf '  URL:      %s\n' "$url"
  printf '  Updated:  %s\n' "$ts"
  if [ -n "$lan_ip" ]; then
    printf '  Pi IP:    %s  (SSH: ssh %s@%s)\n' "$lan_ip" "${USER:-pi}" "$lan_ip"
  fi
  printf '  Saved to: %s\n' "$HOME_URL_FILE"
  printf '============================================================\n'
  if [ -n "$qr" ]; then
    printf '%s\n' "$qr"
  fi
  printf '\n'
}

publish_url() {
  local url="$1"
  local ts host lan_ip banner tmp_file

  ts="$(date -u +"%Y-%m-%dT%H:%M:%SZ")"
  host="$(hostname 2>/dev/null | tr -cd 'a-zA-Z0-9._-' || true)"
  lan_ip="$(hostname -I 2>/dev/null | awk '{print $1}' | tr -cd '0-9.' || true)"

  # 1) Off-screen: atomic file writes (data dir + $HOME).
  tmp_file="$(mktemp "${DATA_DIR}/.tunnel-url.XXXXXX")"
  printf '%s\n' "$url" >"$tmp_file"
  chmod 0644 "$tmp_file"
  mv -f "$tmp_file" "$URL_FILE"

  tmp_file="$(mktemp "${DATA_DIR}/.tunnel-json.XXXXXX")"
  printf '{"url":"%s","updatedAt":"%s","host":"%s","lanIp":"%s","port":%s}\n' \
    "$url" "$ts" "$host" "$lan_ip" "$PORT" >"$tmp_file"
  chmod 0644 "$tmp_file"
  mv -f "$tmp_file" "$JSON_FILE"

  if [ -n "$HOME_URL_FILE" ] && [ -d "$(dirname "$HOME_URL_FILE")" ]; then
    printf '%s\n' "$url" >"$HOME_URL_FILE" 2>/dev/null || true
  fi

  # 2) On-screen: Desktop file (if Raspberry Pi OS Desktop is present).
  if [ -d "$HOME/Desktop" ]; then
    {
      printf 'Super Mouse Cloudflare URL\n'
      printf '==========================\n\n'
      printf '%s\n\n' "$url"
      printf 'Updated: %s\n' "$ts"
    } >"$HOME/Desktop/SuperMouse-URL.txt" 2>/dev/null || true
  fi

  # 3) On-screen: terminal/journal stdout + physical HDMI console (/dev/tty1).
  banner="$(format_banner "$url" "$ts" "$lan_ip")"
  printf '%s' "$banner"
  if [ "$SHOW_TTY" = "1" ] && [ -w "$TTY_DEV" ]; then
    printf '\033[2J\033[H%s' "$banner" >"$TTY_DEV" 2>/dev/null || true
  fi

  # Optional GUI desktop notification if running inside an X11/Wayland session.
  if [ -n "${DISPLAY:-}" ] && command -v notify-send >/dev/null 2>&1; then
    notify-send "Super Mouse Ready" "$url" 2>/dev/null || true
  fi

  # 4) Off-screen push: ntfy.sh (zero-account phone/browser push).
  if [ -n "${SM_NTFY_TOPIC:-}" ]; then
    local ntfy_server="${SM_NTFY_SERVER:-https://ntfy.sh}"
    local ntfy_url="${ntfy_server%/}/${SM_NTFY_TOPIC}"
    if curl -fsS --max-time 10 \
      -H "Title: Super Mouse URL (${host:-pi})" \
      -H "Click: ${url}" \
      -H "Tags: computer_mouse,link" \
      -d "${url}" \
      "$ntfy_url" >/dev/null 2>&1; then
      echo "[tunnel] pushed URL to ntfy topic"
    else
      echo "[tunnel] warning: failed to push URL to ntfy" >&2
    fi
  fi

  # 5) Off-screen push: Discord / Slack / generic JSON webhook.
  if [ -n "${SM_WEBHOOK_URL:-}" ]; then
    local payload
    payload="$(printf '{"content":"Super Mouse (%s): %s","text":"Super Mouse (%s): %s"}' \
      "${host:-pi}" "$url" "${host:-pi}" "$url")"
    if curl -fsS --max-time 10 \
      -H "Content-Type: application/json" \
      -d "$payload" \
      "$SM_WEBHOOK_URL" >/dev/null 2>&1; then
      echo "[tunnel] pushed URL to webhook"
    else
      echo "[tunnel] warning: failed to push URL to webhook" >&2
    fi
  fi

  # 6) Off-screen custom hook script (receives URL as $1).
  if [ -n "${SM_URL_HOOK:-}" ] && [ -x "$SM_URL_HOOK" ]; then
    "$SM_URL_HOOK" "$url" || echo "[tunnel] warning: custom hook exited non-zero" >&2
  fi
}

wait_for_webapp

CF_ARGS=(tunnel --no-autoupdate --url "http://127.0.0.1:${PORT}")
if [ -n "$TUNNEL_PROTOCOL" ]; then
  CF_ARGS+=(--protocol "$TUNNEL_PROTOCOL")
fi

TMP_DIR="$(mktemp -d)"
FIFO="$TMP_DIR/cf.fifo"
mkfifo "$FIFO"
CF_PID=""

cleanup() {
  if [ -n "$CF_PID" ] && kill -0 "$CF_PID" 2>/dev/null; then
    kill "$CF_PID" 2>/dev/null || true
    wait "$CF_PID" 2>/dev/null || true
  fi
  rm -rf "$TMP_DIR"
}
trap cleanup TERM INT EXIT

echo "[tunnel] starting cloudflared -> http://127.0.0.1:${PORT}"
cloudflared "${CF_ARGS[@]}" >"$FIFO" 2>&1 &
CF_PID=$!

PUBLISHED=0
while IFS= read -r line; do
  printf '%s\n' "$line"
  if [ "$PUBLISHED" -eq 0 ]; then
    if [[ "$line" =~ (https://[a-zA-Z0-9-]+\.trycloudflare\.com) ]]; then
      PUBLISHED=1
      publish_url "${BASH_REMATCH[1]}"
    fi
  fi
done <"$FIFO"

wait "$CF_PID"
