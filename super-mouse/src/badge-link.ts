// The one USB serial link to the badge, owned by this server so every browser
// (local tabs and remote ones through the tunnel) shares it over a WebSocket.
// Clients send raw frames without the sync byte; the server validates, gates on
// badge liveness, coalesces mouse frames under backpressure and adds the sync.
import { execFile } from "node:child_process";
import type http from "node:http";
import { SerialPort, ReadlineParser } from "serialport";
import { WebSocketServer, WebSocket, type RawData } from "ws";

const SYNC = 0xa5;
const OP_MOUSE = 0x01;
const OP_RELEASE = 0x04;
const OP_HEARTBEAT = 0x05;
// Payload length (opcode included) per opcode; must match ../main/super_mouse_usb.c frame_len.
const FRAME_LEN: Record<number, number> = { 0x01: 7, 0x02: 8, 0x03: 6, 0x04: 1, 0x05: 1 };
const ESPRESSIF_VID = "303a";
const BADGE_LIVE_MS = 3000;
const MAX_INFLIGHT = 2;
const MAX_LOG_ENTRIES = 250;
const WIN_DIAG_COOLDOWN_MS = 15000;

export type LogLevel = "debug" | "info" | "warn" | "error";
export interface DebugLogEntry {
  id: number;
  ts: string;
  level: LogLevel;
  src: string;
  msg: string;
}

interface BadgeStatus { ble?: boolean; peer?: string; batt?: number; rx?: number }
interface PortSummary { path: string; vid: string; pid: string; name: string }

let port: SerialPort | null = null;
let portPath = "";
let opening = false;
let autoConnect = process.env.SM_AUTOCONNECT !== "0";
let lastError = "";
let lastStatusMs = 0;
let status: BadgeStatus = {};
let inflight = 0;
let inflightStallTicks = 0;
let pendingMouse: Buffer | null = null;

// Diagnostic counters & change-detection state (prevents 1 s polling log spam).
let logSeq = 0;
const logBuf: DebugLogEntry[] = [];
let lastPorts: PortSummary[] = [];
let lastScanSig: string | null = null;
let lastLive = false;
let lastBle: boolean | null = null;
let lastPeer = "";
let rxLineCount = 0;
let smLineCount = 0;
let otherLineCount = 0;
let lastRawLineLogMs = 0;
let droppedNotLive = 0;
let lastDropLogMs = 0;
let winDiagInflight = false;
let lastWinDiagMs = 0;

const clients = new Set<WebSocket>();
const dirty = new WeakSet<WebSocket>(); // clients that sent input since their last release

export function addLog(level: LogLevel, src: string, msg: string): void {
  const entry: DebugLogEntry = {
    id: ++logSeq,
    ts: new Date().toISOString(),
    level,
    src,
    msg,
  };
  logBuf.push(entry);
  if (logBuf.length > MAX_LOG_ENTRIES) logBuf.shift();

  const line = `[${entry.ts.slice(11, 23)}] [${level.toUpperCase()}] [${src}] ${msg}`;
  if (level === "error") console.error(line);
  else if (level === "warn") console.warn(line);
  else console.log(line);

  const wire = JSON.stringify({ type: "log", entry });
  for (const ws of clients) if (ws.readyState === WebSocket.OPEN) ws.send(wire);
}

function summarizePorts(list: Awaited<ReturnType<typeof SerialPort.list>>): PortSummary[] {
  return list.map((p) => {
    const ext = p as unknown as { friendlyName?: string };
    return {
      path: p.path,
      vid: (p.vendorId || "").toLowerCase(),
      pid: (p.productId || "").toLowerCase(),
      name: ext.friendlyName || p.manufacturer || p.pnpId || "",
    };
  });
}

function formatPortSummary(ports: PortSummary[]): string {
  if (ports.length === 0) return "none";
  return ports.map((p) => {
    const ids = p.vid || p.pid ? ` (${p.vid || "?"}:${p.pid || "?"})` : "";
    const name = p.name ? ` "${p.name}"` : "";
    return `${p.path}${ids}${name}`;
  }).join(", ");
}

function runWindowsUsbDiag(force = false): void {
  if (process.platform !== "win32" || winDiagInflight) return;
  const now = Date.now();
  if (!force && now - lastWinDiagMs < WIN_DIAG_COOLDOWN_MS) return;
  winDiagInflight = true;
  lastWinDiagMs = now;

  // Inspect currently connected USB / Ports devices that are in an Error state
  // (e.g. ESP32-S3 failing enumeration as Code 43 Device Descriptor Request Failed).
  const script = [
    "$devs = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.Status -ne 'OK' -or $_.Class -eq 'Ports' -or $_.InstanceId -match '303A' } | Select-Object Status, Class, FriendlyName, InstanceId, Problem);",
    "if ($devs.Count -eq 0) { '[]' } else { $devs | ConvertTo-Json -Compress }",
  ].join(" ");

  execFile(
    "powershell.exe",
    ["-NoProfile", "-NonInteractive", "-Command", script],
    { timeout: 6000, windowsHide: true },
    (err, stdout) => {
      winDiagInflight = false;
      if (err) {
        addLog("debug", "usb", `Windows USB diag skipped: ${err.message}`);
        return;
      }
      const raw = (stdout || "").trim();
      if (!raw) return;
      let parsed: unknown;
      try { parsed = JSON.parse(raw); } catch {
        addLog("debug", "usb", `Windows USB diag unparseable output (${raw.slice(0, 120)})`);
        return;
      }
      const arr = Array.isArray(parsed) ? parsed : [parsed];
      const errors = arr.filter((d): d is Record<string, unknown> => !!d && typeof d === "object" && (d as Record<string, unknown>).Status !== "OK");
      const espressif = arr.filter((d): d is Record<string, unknown> => !!d && typeof d === "object" && String((d as Record<string, unknown>).InstanceId || "").toUpperCase().includes("303A"));

      if (errors.length > 0) {
        for (const d of errors) {
          const name = String(d.FriendlyName || "Unknown device");
          const id = String(d.InstanceId || "");
          const prob = String(d.Problem || d.Status || "");
          addLog("error", "usb", `Windows PnP error: ${name} [${id}] (${prob})`);
          if (name.includes("Device Descriptor Request Failed") || id.includes("VID_0000&PID_0002")) {
            addLog("warn", "usb", "USB enumeration failed (Code 43). Wake the badge / open Super Mouse first, then unplug and replug the USB cable (or try a different data cable/port).");
          }
        }
      } else if (espressif.length > 0) {
        for (const d of espressif) {
          addLog("info", "usb", `Windows PnP Espressif device: ${String(d.FriendlyName || "")} [${String(d.InstanceId || "")}] status=${String(d.Status || "")}`);
        }
      } else if (force) {
        addLog("info", "usb", "Windows PnP check: no present Espressif (303A) or errored USB devices found.");
      }
    },
  );
}

function live(): boolean {
  return port !== null && Date.now() - lastStatusMs < BADGE_LIVE_MS;
}

function snapshot() {
  const isLive = live();
  return {
    type: "state",
    usb: port !== null,
    path: portPath,
    live: isLive,
    ble: !!status.ble,
    peer: status.peer || "",
    batt: typeof status.batt === "number" ? status.batt : -1,
    clients: clients.size,
    auto: autoConnect,
    error: lastError,
    rxLines: rxLineCount,
    smLines: smLineCount,
    lastStatusMs,
    inflight,
    ports: lastPorts,
  };
}

let lastSent = "";
function broadcast(force = false): void {
  const s = snapshot();
  if (s.live !== lastLive) {
    lastLive = s.live;
    if (!s.live && port !== null) {
      const ageMs = lastStatusMs ? Date.now() - lastStatusMs : -1;
      addLog("warn", "badge", `Badge status timed out (${ageMs} ms since last @SM; rxLines=${rxLineCount}, smLines=${smLineCount}, otherLines=${otherLineCount})`);
    }
  }
  const msg = JSON.stringify(s);
  if (!force && msg === lastSent) return;
  lastSent = msg;
  for (const ws of clients) if (ws.readyState === WebSocket.OPEN) ws.send(msg);
}

function rawWrite(payload: Buffer): void {
  const activePort = port;
  if (!activePort) return;
  const out = Buffer.allocUnsafe(payload.length + 1);
  out[0] = SYNC;
  payload.copy(out, 1);
  inflight += 1;
  activePort.write(out, (err) => {
    if (port === activePort) inflight = Math.max(0, inflight - 1);
    if (err) {
      addLog("error", "tx", `Serial write failed (op=0x${payload[0].toString(16).padStart(2, "0")}, len=${out.length}): ${err.message}`);
      return;
    }
    if (port === activePort && pendingMouse && inflight < MAX_INFLIGHT) {
      const m = pendingMouse;
      pendingMouse = null;
      rawWrite(m);
    }
  });
}

// Merge a mouse frame into the queued one while USB drains; a button change
// flushes the queued frame first so clicks are never merged away.
function writeMouse(f: Buffer): void {
  if (inflight < MAX_INFLIGHT && !pendingMouse) { rawWrite(f); return; }
  if (!pendingMouse) { pendingMouse = Buffer.from(f); return; }
  if (pendingMouse[1] !== f[1]) {
    rawWrite(pendingMouse);
    pendingMouse = Buffer.from(f);
    return;
  }
  const clamp = (v: number, lo: number, hi: number) => Math.max(lo, Math.min(hi, v));
  pendingMouse.writeInt16LE(clamp(pendingMouse.readInt16LE(2) + f.readInt16LE(2), -2048, 2048), 2);
  pendingMouse.writeInt16LE(clamp(pendingMouse.readInt16LE(4) + f.readInt16LE(4), -2048, 2048), 4);
  pendingMouse.writeInt8(clamp(pendingMouse.readInt8(6) + f.readInt8(6), -127, 127), 6);
}

// Input is only forwarded while the badge reports status: frames written while
// the badge app is closed would sit in the USB pipe and replay later.
function handleFrame(ws: WebSocket, data: Buffer): void {
  const op = data[0];
  if (FRAME_LEN[op] !== data.length || op === OP_HEARTBEAT) {
    addLog("warn", "tx", `Ignored invalid frame op=0x${(op ?? 0).toString(16)} len=${data.length}`);
    return;
  }
  if (!live()) {
    droppedNotLive += 1;
    const now = Date.now();
    if (now - lastDropLogMs >= 5000) {
      lastDropLogMs = now;
      addLog("debug", "tx", `Dropped ${droppedNotLive} frame(s) while badge not live (usb=${port !== null}, lastStatusAgeMs=${lastStatusMs ? now - lastStatusMs : -1})`);
      droppedNotLive = 0;
    }
    return;
  }
  if (op === OP_RELEASE) {
    dirty.delete(ws);
    pendingMouse = null;
    rawWrite(data);
    return;
  }
  dirty.add(ws);
  if (op === OP_MOUSE) writeMouse(data);
  else rawWrite(data);
}

function handleStatusLine(line: string): void {
  rxLineCount += 1;
  const trimmed = line.replace(/\r$/, "");
  const at = trimmed.indexOf("@SM ");
  if (at === -1) {
    otherLineCount += 1;
    if (trimmed) {
      const important = /(ESP-ROM|rst:0x|super_mouse|hid|ble|panic|assert|guru meditation|\bE \(|\bW \()/i.test(trimmed);
      const now = Date.now();
      if (important) {
        addLog("info", "badge", `console: ${trimmed.slice(0, 180)}`);
      } else if (now - lastRawLineLogMs >= 2000) {
        lastRawLineLogMs = now;
        addLog("debug", "badge", `console: ${trimmed.slice(0, 180)}`);
      }
    }
    return;
  }
  const wasLive = live();
  let next: BadgeStatus;
  try {
    next = JSON.parse(trimmed.slice(at + 4));
  } catch (err) {
    addLog("warn", "badge", `Malformed @SM JSON (${(err as Error).message}): ${trimmed.slice(at, at + 140)}`);
    return;
  }
  status = next;
  smLineCount += 1;
  lastStatusMs = Date.now();
  const bleNow = !!status.ble;
  const peerNow = status.peer || "";
  if (!wasLive) {
    lastLive = true;
    addLog("info", "badge", `Badge LIVE via ${portPath} (ble=${bleNow ? "connected" : "advertising"}, peer="${peerNow}", batt=${status.batt ?? "?"}%, rx=${status.rx ?? 0})`);
  } else if (bleNow !== lastBle || peerNow !== lastPeer) {
    addLog("info", "badge", `BLE changed: ${bleNow ? `connected to "${peerNow || "unknown"}"` : "advertising"}`);
  }
  lastBle = bleNow;
  lastPeer = peerNow;
  broadcast();
}

async function openBadge(manual = false): Promise<void> {
  if (port || opening) {
    if (manual) addLog("debug", "usb", `Connect ignored (port=${portPath || "none"}, opening=${opening})`);
    return;
  }
  opening = true;
  try {
    const list = await SerialPort.list();
    lastPorts = summarizePorts(list);
    const sig = lastPorts.map((p) => `${p.path}:${p.vid}:${p.pid}`).join("|");
    const scanChanged = sig !== lastScanSig;
    lastScanSig = sig;

    const info = list.find((p) => (p.vendorId || "").toLowerCase() === ESPRESSIF_VID);
    if (manual || scanChanged) {
      addLog("info", "usb", `Serial scan (${lastPorts.length} port${lastPorts.length === 1 ? "" : "s"}): ${formatPortSummary(lastPorts)}`);
    }
    if (!info) {
      lastError = "Badge not found on the host computer's USB. Plug it in; the server picks it up by itself.";
      if (manual || scanChanged) {
        addLog("warn", "usb", `No Espressif (VID ${ESPRESSIF_VID}) serial port found.`);
        runWindowsUsbDiag(manual);
      }
      return;
    }
    // macOS lists both /dev/tty.* and /dev/cu.*; cu.* does not wait for carrier detect.
    const p = info.path.replace(/^\/dev\/tty\./, "/dev/cu.");
    addLog("info", "usb", `Opening ${p} @ 115200 (vid=${info.vendorId || "?"} pid=${info.productId || "?"})...`);
    const sp = new SerialPort({ path: p, baudRate: 115200, autoOpen: false });
    await new Promise<void>((resolve, reject) => sp.open((err) => (err ? reject(err) : resolve())));
    port = sp;
    portPath = p;
    inflight = 0;
    inflightStallTicks = 0;
    pendingMouse = null;
    lastStatusMs = 0;
    lastLive = false;
    lastBle = null;
    lastPeer = "";
    rxLineCount = 0;
    smLineCount = 0;
    otherLineCount = 0;
    lastError = "";
    addLog("info", "usb", `Opened ${p}; waiting for @SM status lines from badge...`);
    const lines = sp.pipe(new ReadlineParser({ delimiter: "\n" }));
    lines.on("data", (l: string) => handleStatusLine(l));
    sp.on("close", () => dropPort("closed"));
    sp.on("error", (e) => dropPort(`serial error: ${e.message}`));
  } catch (err) {
    const e = err as NodeJS.ErrnoException;
    const detail = e.code ? `${e.message} (${e.code})` : e.message;
    lastError = `Could not open the badge: ${detail}. Close idf.py monitor or other serial apps.`;
    addLog("error", "usb", lastError);
  } finally {
    opening = false;
    broadcast();
  }
}

function dropPort(reason: string): void {
  if (!port) return;
  const p = port;
  const prevPath = portPath;
  port = null;
  portPath = "";
  lastStatusMs = 0;
  lastLive = false;
  lastBle = null;
  lastPeer = "";
  status = {};
  inflight = 0;
  inflightStallTicks = 0;
  pendingMouse = null;
  if (reason !== "closed") lastError = reason;
  addLog(reason === "closed" ? "info" : "error", "usb", `Link down on ${prevPath}: ${reason} (rxLines=${rxLineCount}, smLines=${smLineCount})`);
  if (p.isOpen) p.close(() => {});
  broadcast();
}

function closeBadge(): void {
  if (!port) return;
  if (live()) rawWrite(Buffer.from([OP_RELEASE]));
  const p = port;
  addLog("info", "usb", `Closing ${portPath} by user request`);
  // Give the release frame a moment to reach the badge.
  setTimeout(() => { if (port === p) dropPort("closed"); }, 150);
}

async function runDiagnostics(): Promise<void> {
  addLog("info", "usb", `Running diagnostics (platform=${process.platform}, port=${portPath || "none"}, live=${live()}, auto=${autoConnect}, inflight=${inflight}, clients=${clients.size})`);
  try {
    const list = await SerialPort.list();
    lastPorts = summarizePorts(list);
    addLog("info", "usb", `SerialPort.list() -> ${lastPorts.length} port(s): ${formatPortSummary(lastPorts)}`);
  } catch (err) {
    addLog("error", "usb", `SerialPort.list() failed: ${(err as Error).message}`);
  }
  runWindowsUsbDiag(true);
  broadcast(true);
}

function handleControl(text: string): void {
  let msg: { cmd?: unknown };
  try { msg = JSON.parse(text); } catch { return; }
  if (msg.cmd === "connect") {
    autoConnect = true;
    lastError = "";
    addLog("info", "ws", "Client requested connect");
    void openBadge(true);
  } else if (msg.cmd === "disconnect") {
    autoConnect = false;
    lastError = "";
    addLog("info", "ws", "Client requested disconnect");
    closeBadge();
  } else if (msg.cmd === "diag") {
    void runDiagnostics();
  }
  broadcast(true);
}

/** Attaches the shared link to `server` at /ws. `allow` returns null to allow, or a reason string to reject. */
export function attachBadgeLink(server: http.Server, allow: (req: http.IncomingMessage) => string | null): void {
  const wss = new WebSocketServer({ noServer: true, maxPayload: 4096 });

  server.on("upgrade", (req, socket, head) => {
    const p = new URL(req.url || "/", "http://localhost").pathname;
    if (p !== "/ws") {
      addLog("warn", "ws", `Rejected WS upgrade on unexpected path "${p}" from ${req.socket.remoteAddress || "?"}`);
      socket.write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
      socket.destroy();
      return;
    }
    const denyReason = allow(req);
    if (denyReason) {
      addLog("warn", "ws", `Rejected /ws upgrade from ${req.socket.remoteAddress || "?"} (origin=${req.headers.origin || "none"}): ${denyReason}`);
      socket.write("HTTP/1.1 401 Unauthorized\r\nConnection: close\r\n\r\n");
      socket.destroy();
      return;
    }
    wss.handleUpgrade(req, socket, head, (ws) => wss.emit("connection", ws, req));
  });

  wss.on("connection", (ws, req) => {
    clients.add(ws);
    const peer = req.socket.remoteAddress || "?";
    addLog("info", "ws", `Client connected (${peer}; total=${clients.size})`);
    let alive = true;
    ws.on("pong", () => { alive = true; });
    const ping = setInterval(() => {
      if (!alive) {
        addLog("warn", "ws", `Client ${peer} missed WS ping; terminating`);
        ws.terminate();
        return;
      }
      alive = false;
      ws.ping();
    }, 20000);
    ws.on("message", (data: RawData, isBinary: boolean) => {
      const buf = Array.isArray(data) ? Buffer.concat(data) : Buffer.from(data as Buffer);
      if (isBinary) handleFrame(ws, buf);
      else handleControl(buf.toString("utf8"));
    });
    ws.on("close", (code, reason) => {
      clearInterval(ping);
      clients.delete(ws);
      const sentRel = dirty.has(ws) && live();
      // A tab that vanished mid-chord must not leave keys or buttons held.
      if (sentRel) rawWrite(Buffer.from([OP_RELEASE]));
      const r = reason.toString("utf8");
      addLog("info", "ws", `Client disconnected (${peer}; code=${code}${r ? ` reason="${r}"` : ""}${sentRel ? "; sent releaseAll" : ""}; total=${clients.size})`);
      broadcast();
    });
    ws.send(JSON.stringify({ type: "logs", entries: logBuf }));
    ws.send(JSON.stringify(snapshot()));
    broadcast();
  });

  // Heartbeat keeps the badge's "web app live" state while anyone is watching;
  // with no clients the badge times out and releases everything on its own.
  setInterval(() => {
    if (port && clients.size > 0) {
      if (inflight === 0) {
        inflightStallTicks = 0;
        rawWrite(Buffer.from([OP_HEARTBEAT]));
      } else {
        inflightStallTicks += 1;
        if (inflightStallTicks === 3 || inflightStallTicks % 10 === 0) {
          addLog("warn", "tx", `USB write stalled: inflight=${inflight} for ${inflightStallTicks}s on ${portPath} (heartbeats paused)`);
        }
      }
    }
    if (!port && autoConnect) void openBadge(false);
    broadcast();
  }, 1000);
}
