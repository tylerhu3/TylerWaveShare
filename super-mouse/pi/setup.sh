#!/usr/bin/env bash
# One-shot Raspberry Pi 2 (32-bit armhf) / Pi 3/4/5 setup for Super Mouse:
#   1. Installs Node.js v20 LTS (armv7l supported) + build tools + qrencode
#   2. Installs cloudflared (armhf / arm64 / amd64)
#   3. Configures USB serial permissions + udev rules for Waveshare ESP32-S3 (VID 303a)
#   4. Builds super-mouse and sets the login password
#   5. Installs & enables systemd services (webapp + Cloudflare quick tunnel)
#   6. Publishes the tunnel URL on-screen (tty1/Desktop/CLI) and off-screen (files/SSH/ntfy/webhook)
#
# Usage:
#   bash super-mouse/pi/setup.sh
#   bash super-mouse/pi/setup.sh --update   # also re-download cloudflared
set -euo pipefail

UPDATE_TOOLS=0
[ "${1:-}" = "--update" ] && UPDATE_TOOLS=1

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SM_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

if [ "$EUID" -eq 0 ]; then
  TARGET_USER="${SUDO_USER:-root}"
else
  TARGET_USER="$USER"
fi
TARGET_HOME="$(getent passwd "$TARGET_USER" | cut -d: -f6)"
[ -n "$TARGET_HOME" ] || TARGET_HOME="$HOME"

run_root() {
  if [ "$EUID" -eq 0 ]; then
    "$@"
  else
    sudo "$@"
  fi
}

run_user() {
  if [ "$EUID" -eq 0 ] && [ "$TARGET_USER" != "root" ]; then
    sudo -u "$TARGET_USER" -H env PATH="/usr/local/bin:/usr/bin:/bin" "$@"
  else
    env PATH="/usr/local/bin:/usr/bin:/bin" "$@"
  fi
}

node_version_ok() {
  command -v node >/dev/null 2>&1 || return 1
  local ver major minor
  ver="$(node -v | sed 's/^v//')"
  major="${ver%%.*}"
  minor="${ver#*.}"
  minor="${minor%%.*}"
  if [ "$major" -gt 20 ]; then
    return 0
  fi
  if [ "$major" -eq 20 ] && [ "$minor" -ge 11 ]; then
    return 0
  fi
  return 1
}

install_node() {
  local arch node_arch dist_base sums line sha tarball tmpdir
  arch="$(uname -m)"
  case "$arch" in
    armv7l|armv7*) node_arch="linux-armv7l" ;;
    aarch64|arm64) node_arch="linux-arm64" ;;
    x86_64|amd64)  node_arch="linux-x64" ;;
    *)
      echo "Unsupported CPU architecture for auto Node.js install: $arch" >&2
      echo "Please install Node.js >= 20.11 manually and re-run this script." >&2
      exit 1
      ;;
  esac

  # Node 20 LTS is the latest official release line with 32-bit armv7l binaries (Raspberry Pi 2).
  dist_base="https://nodejs.org/dist/latest-v20.x"
  echo "  fetching Node.js v20 LTS (${node_arch})..."
  sums="$(curl -fsSL "${dist_base}/SHASUMS256.txt")"
  line="$(printf '%s\n' "$sums" | grep "node-v20\..*-${node_arch}\.tar\.xz$" | head -n 1 || true)"
  if [ -z "$line" ]; then
    echo "Could not find ${node_arch} tarball in ${dist_base}/SHASUMS256.txt" >&2
    exit 1
  fi
  sha="$(printf '%s' "$line" | awk '{print $1}')"
  tarball="$(printf '%s' "$line" | awk '{print $2}')"

  tmpdir="$(mktemp -d)"
  trap 'rm -rf "${tmpdir:-}"' RETURN
  curl -fL --progress-bar "${dist_base}/${tarball}" -o "${tmpdir}/${tarball}"
  echo "${sha}  ${tmpdir}/${tarball}" | sha256sum -c -
  run_root tar -xJf "${tmpdir}/${tarball}" --strip-components=1 -C /usr/local
  rm -rf "$tmpdir"
  trap - RETURN
  echo "  installed $(/usr/local/bin/node -v)"
}

install_cloudflared() {
  local deb_arch="" bin_name="" url tmpdir
  if command -v dpkg >/dev/null 2>&1; then
    deb_arch="$(dpkg --print-architecture)"
  fi
  case "${deb_arch:-$(uname -m)}" in
    armhf|armv7l|armv7*) bin_name="cloudflared-linux-armhf" ;;
    arm64|aarch64)       bin_name="cloudflared-linux-arm64" ;;
    amd64|x86_64)        bin_name="cloudflared-linux-amd64" ;;
    armel|armv6l)        bin_name="cloudflared-linux-arm" ;;
    *)
      echo "Unsupported architecture for cloudflared: ${deb_arch:-$(uname -m)}" >&2
      exit 1
      ;;
  esac

  tmpdir="$(mktemp -d)"
  trap 'rm -rf "${tmpdir:-}"' RETURN
  if command -v dpkg >/dev/null 2>&1 && [ "$bin_name" != "cloudflared-linux-arm" ]; then
    url="https://github.com/cloudflare/cloudflared/releases/latest/download/${bin_name}.deb"
    echo "  downloading ${bin_name}.deb..."
    curl -fL --progress-bar "$url" -o "${tmpdir}/cloudflared.deb"
    run_root dpkg -i "${tmpdir}/cloudflared.deb"
  else
    url="https://github.com/cloudflare/cloudflared/releases/latest/download/${bin_name}"
    echo "  downloading ${bin_name}..."
    curl -fL --progress-bar "$url" -o "${tmpdir}/cloudflared"
    run_root install -m 0755 "${tmpdir}/cloudflared" /usr/local/bin/cloudflared
  fi
  rm -rf "$tmpdir"
  trap - RETURN
  echo "  installed $(cloudflared --version | head -n 1)"
}

echo "==== 1. System packages"
run_root apt-get update -qq
run_root apt-get install -y -qq curl ca-certificates xz-utils python3 build-essential qrencode usbutils

echo "==== 2. Node.js (>= 20.11)"
export PATH="/usr/local/bin:$PATH"
if node_version_ok; then
  echo "  already installed: $(node -v) ($(command -v node))"
else
  install_node
fi
NODE_BIN="$(command -v node)"

echo "==== 3. Cloudflare Tunnel (cloudflared)"
if command -v cloudflared >/dev/null 2>&1 && [ "$UPDATE_TOOLS" -eq 0 ]; then
  echo "  already installed: $(cloudflared --version | head -n 1)"
else
  install_cloudflared
fi

echo "==== 4. Waveshare ESP32-S3 USB permissions"
if [ "$TARGET_USER" != "root" ]; then
  run_root usermod -aG dialout "$TARGET_USER"
fi
run_root tee /etc/udev/rules.d/99-waveshare-badge.rules >/dev/null <<'EOF'
# Waveshare ESP32-S3 badge (USB-Serial/JTAG, VID 303a):
# allow dialout/uaccess access and prevent ModemManager from probing /dev/ttyACM*.
SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", GROUP="dialout", MODE="0660", TAG+="uaccess", SYMLINK+="waveshare-badge", ENV{ID_MM_DEVICE_IGNORE}="1"
SUBSYSTEM=="usb", ATTR{idVendor}=="303a", ENV{ID_MM_DEVICE_IGNORE}="1"
EOF
run_root udevadm control --reload-rules
run_root udevadm trigger --subsystem-match=tty --subsystem-match=usb || true
echo "  udev rule installed (/etc/udev/rules.d/99-waveshare-badge.rules)"

echo "==== 5. Install & build Super Mouse web app"
chmod +x "$SCRIPT_DIR/setup.sh" "$SCRIPT_DIR/tunnel.sh" "$SCRIPT_DIR/show-url.sh"
run_user bash -c "cd $(printf '%q' "$SM_DIR") && NODE_OPTIONS=--max-old-space-size=512 npm install && NODE_OPTIONS=--max-old-space-size=512 npm run build"

echo "==== 6. Login password"
if [ -f "$SM_DIR/data/auth.json" ]; then
  echo "  existing password hash found in $SM_DIR/data/auth.json (keeping it)"
else
  if [ -t 0 ]; then
    echo "  Set the password you will use to sign in from the Cloudflare URL:"
    run_user bash -c "cd $(printf '%q' "$SM_DIR") && node dist/set-password.js"
  else
    echo "  non-interactive shell: server will generate a one-time password on first start"
    echo "  (check with: journalctl -u super-mouse -n 40, or run: cd $SM_DIR && npm run set-password)"
  fi
fi

echo "==== 7. Off-screen URL delivery config (/etc/super-mouse/config.env)"
run_root mkdir -p /etc/super-mouse
if [ -f /etc/super-mouse/config.env ]; then
  echo "  keeping existing /etc/super-mouse/config.env"
else
  NTFY_TOPIC=""
  WEBHOOK_URL=""
  if [ -t 0 ]; then
    echo "  Optional: push the new Cloudflare URL to your phone/PC every time the Pi boots."
    echo "  (Press Enter to skip; you can always edit /etc/super-mouse/config.env later.)"
    read -r -p "  ntfy.sh secret topic name (e.g. my-badge-9f4k2x) [skip]: " NTFY_TOPIC || true
    if [ -z "$NTFY_TOPIC" ]; then
      read -r -p "  Discord/Slack webhook URL [skip]: " WEBHOOK_URL || true
    fi
  fi
  # Strip quotes/newlines and single-quote so URLs with '&' or '$' stay safe in bash & systemd.
  q_ntfy="$(printf '%s' "$NTFY_TOPIC" | tr -d "\r\n'")"
  q_webhook="$(printf '%s' "$WEBHOOK_URL" | tr -d "\r\n'")"
  run_root tee /etc/super-mouse/config.env >/dev/null <<EOF
# Super Mouse Raspberry Pi runtime config
PORT=8765
SM_AUTOCONNECT=1
SM_SHOW_TTY=1
SM_TTY_DEV=/dev/tty1

# Optional off-screen push: subscribe to https://ntfy.sh/<topic> on your phone or browser.
SM_NTFY_TOPIC='${q_ntfy}'
# SM_NTFY_SERVER='https://ntfy.sh'

# Optional Discord or Slack incoming webhook URL.
SM_WEBHOOK_URL='${q_webhook}'

# Optional custom executable called with the URL as \$1 whenever a tunnel starts.
# SM_URL_HOOK='/home/${TARGET_USER}/my-url-hook.sh'

# Uncomment if your network blocks UDP/QUIC for cloudflared:
# SM_TUNNEL_PROTOCOL='http2'
EOF
  run_root chown "root:${TARGET_USER}" /etc/super-mouse/config.env
  run_root chmod 0640 /etc/super-mouse/config.env
  echo "  wrote /etc/super-mouse/config.env"
fi

echo "==== 8. Install systemd services & helper command"
run_root tee /etc/systemd/system/super-mouse.service >/dev/null <<EOF
[Unit]
Description=Super Mouse Web App (Waveshare USB -> BLE HID bridge)
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=${TARGET_USER}
SupplementaryGroups=dialout
WorkingDirectory=${SM_DIR}
EnvironmentFile=-/etc/super-mouse/config.env
ExecStart=${NODE_BIN} ${SM_DIR}/dist/server.js
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

run_root tee /etc/systemd/system/super-mouse-tunnel.service >/dev/null <<EOF
[Unit]
Description=Super Mouse Cloudflare Quick Tunnel
After=super-mouse.service network-online.target
Wants=super-mouse.service network-online.target

[Service]
Type=simple
User=${TARGET_USER}
SupplementaryGroups=tty
WorkingDirectory=${SM_DIR}
Environment=HOME=${TARGET_HOME}
EnvironmentFile=-/etc/super-mouse/config.env
ExecStart=${SCRIPT_DIR}/tunnel.sh
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
EOF

run_root ln -sf "${SCRIPT_DIR}/show-url.sh" /usr/local/bin/super-mouse-url

run_root tee /etc/profile.d/super-mouse-url.sh >/dev/null <<EOF
# Show active Super Mouse Cloudflare URL on interactive shell / SSH login.
if [ -n "\${PS1:-}" ] && [ -r "${SM_DIR}/data/tunnel-url.txt" ]; then
  _sm_url="\$(tr -d '\r\n' <"${SM_DIR}/data/tunnel-url.txt" 2>/dev/null || true)"
  if [ -n "\$_sm_url" ]; then
    printf '\n  Super Mouse URL: %s  (run "super-mouse-url" for QR & status)\n\n' "\$_sm_url"
  fi
  unset _sm_url
fi
EOF
run_root chmod 0644 /etc/profile.d/super-mouse-url.sh

run_root systemctl daemon-reload
run_root systemctl enable super-mouse.service super-mouse-tunnel.service
run_root systemctl restart super-mouse.service
run_root systemctl restart super-mouse-tunnel.service

echo "==== 9. Waiting for Cloudflare URL..."
for ((i = 1; i <= 30; i++)); do
  if [ -s "$SM_DIR/data/tunnel-url.txt" ]; then
    break
  fi
  sleep 1
done

echo
/usr/local/bin/super-mouse-url || true
echo
echo "Done! Both services start automatically whenever the Pi boots."
echo "Useful commands:"
echo "  super-mouse-url          # show current URL, QR code & Waveshare USB status"
echo "  super-mouse-url --new    # mint a fresh Cloudflare URL"
echo "  cat ~/super-mouse-url.txt"
echo "  journalctl -u super-mouse -f"
echo "  journalctl -u super-mouse-tunnel -f"
