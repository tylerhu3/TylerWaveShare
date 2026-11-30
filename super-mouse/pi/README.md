# Super Mouse on Raspberry Pi 2 (Headless or Monitor)

Turn a Raspberry Pi 2 into an always-on **Waveshare USB -> BLE HID** bridge with an automatic **Cloudflare Quick Tunnel** URL.

```
[any browser] --Cloudflare HTTPS/WSS--> [Raspberry Pi 2: super-mouse] --USB--> [Waveshare badge] --BLE HID--> [target]
```

## What `setup.sh` Automates
1. **Node.js v20 LTS (`linux-armv7l` on Pi 2):** Installs Node `>= 20.11` with SHA-256 verification (Raspberry Pi OS `apt` ships Node 18, which is too old, and Node 22+ dropped official 32-bit `armv7l` builds).
2. **`cloudflared` (`armhf` on Pi 2 / `arm64` on 64-bit):** Downloads and installs the official Cloudflare Tunnel client.
3. **Waveshare USB access:** Adds your user to `dialout` and installs `/etc/udev/rules.d/99-waveshare-badge.rules` for Espressif VID `303a` (creates `/dev/waveshare-badge` and blocks `ModemManager` from probing the badge).
4. **Web app build & password:** Runs `npm install && npm run build` and prompts you to set a login password (`super-mouse/data/auth.json`).
5. **Auto-start on boot (`systemd`):**
   - `super-mouse.service` — runs the web app on `127.0.0.1:8765` and auto-connects to the Waveshare badge over USB.
   - `super-mouse-tunnel.service` — runs `cloudflared` to create a fresh `https://<random>.trycloudflare.com` URL and publishes it on-screen and off-screen.

## Quick Setup

1. Flash **Raspberry Pi OS (32-bit Lite or Desktop)** with SSH and Wi-Fi/Ethernet enabled, then plug a **data-capable** USB cable from the Pi 2 to the Waveshare badge (open **Super Mouse** on the badge and pair Bluetooth with your target device).
2. Copy or clone this repo onto the Pi, then run the setup script:

```bash
cd ~/TylerWaveShare
bash super-mouse/pi/setup.sh
```

During setup you will be asked for:
- A **Super Mouse login password** (minimum 12 characters).
- *(Optional)* an **off-screen push target** (`ntfy.sh` topic name or Discord/Slack webhook URL) so the Pi automatically sends the new Cloudflare URL to your phone/laptop on every boot.

When setup finishes, it prints the live Cloudflare URL and a scannable QR code.

## Where to Find the Cloudflare URL

Because Quick Tunnels generate a new `*.trycloudflare.com` URL each time the tunnel starts, `tunnel.sh` publishes it everywhere automatically:

### On-Screen (Monitor or Terminal)
- **HDMI console (`/dev/tty1`):** Banner + scannable QR code printed straight to the Pi's display (even without logging in).
- **Desktop (if using Pi OS Desktop):** Written to `~/Desktop/SuperMouse-URL.txt` (+ desktop notification if active).
- **Terminal command:** Run `super-mouse-url` anytime to view the URL, QR code, and Waveshare USB status.

### Off-Screen (Headless / Remote)
- **Phone / browser push (`ntfy.sh`):** Set `SM_NTFY_TOPIC` during setup (or in `/etc/super-mouse/config.env`) to any secret name like `my-badge-9f4k2x`, then subscribe to `https://ntfy.sh/my-badge-9f4k2x` in the free ntfy app or a browser. Every boot pushes a clickable notification with the new URL.
- **Discord / Slack webhook:** Set `SM_WEBHOOK_URL` in `/etc/super-mouse/config.env`.
- **Custom script hook:** Set `SM_URL_HOOK` in `/etc/super-mouse/config.env` to any executable script (called with the URL as `$1`).
- **Saved files:** `~/super-mouse-url.txt`, `super-mouse/data/tunnel-url.txt`, and `super-mouse/data/tunnel-url.json`.
- **SSH login banner:** Automatically printed whenever you SSH into the Pi, or fetch in one command from another computer:
  ```bash
  ssh pi@raspberrypi.local super-mouse-url --raw
  ```

## Everyday Commands

```bash
super-mouse-url                          # show current URL, QR code & Waveshare status
super-mouse-url --raw                    # print bare URL only
super-mouse-url --new                    # mint a brand-new Cloudflare URL right now
sudo systemctl status super-mouse super-mouse-tunnel
journalctl -u super-mouse -f             # live web app & Waveshare USB logs
journalctl -u super-mouse-tunnel -f      # live Cloudflare tunnel logs
cd ~/TylerWaveShare/super-mouse && npm run set-password && sudo systemctl restart super-mouse
```

## Editing Off-Screen Delivery Later

```bash
sudo nano /etc/super-mouse/config.env
sudo systemctl restart super-mouse-tunnel
```

## Notes for Raspberry Pi 2
- **Power & cable:** Use a solid 5 V / 2.5 A Pi power supply and a USB **data** cable (charge-only cables power the badge but never enumerate `/dev/ttyACM0`).
- **UDP/QUIC blocked networks:** If `cloudflared` fails to connect on a restricted network, uncomment `SM_TUNNEL_PROTOCOL='http2'` in `/etc/super-mouse/config.env` and restart `super-mouse-tunnel`.
- **Fixed URL alternative:** Quick Tunnels (`*.trycloudflare.com`) require zero Cloudflare account and change on every restart. If you ever want a permanent hostname, configure a free Cloudflare Named Tunnel pointing to `http://127.0.0.1:8765`.
