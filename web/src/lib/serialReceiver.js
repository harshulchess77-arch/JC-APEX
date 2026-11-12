import { supabase } from '@/lib/supabaseClient';
import { logger } from '@/utils/logger';

/**
 * JC-APEX Web Serial gateway (browser-based).
 *
 * The pit laptop with the Heltec receiver on USB acts as the "gateway":
 * this module reads the receiver's JSON telemetry lines at 115200 baud
 * (firmware/receiver emits one JSON object per line, plus {"type":"status"}
 * heartbeats and [TAG] debug lines which are ignored), mirrors packets to
 * localStorage for CSV export, updates local React state immediately, and
 * forwards each packet to Supabase via the ingest_telemetry RPC so all
 * other devices receive it through Realtime — no local server required.
 *
 * Module-level singleton so state survives component remounts.
 */

const BAUD_RATE = 115200;
const MAX_SESSION_LOG = 50000;
const LS_KEY = 'jc-apex-session-log';
const LS_MAX = 20000;

export const isWebSerialSupported = () => typeof navigator !== 'undefined' && 'serial' in navigator;

function loadPersistedLog() {
  try {
    const raw = localStorage.getItem(LS_KEY);
    if (!raw) return [];
    const parsed = JSON.parse(raw);
    return Array.isArray(parsed) ? parsed.slice(-LS_MAX) : [];
  } catch {
    return [];
  }
}

function persistLog() {
  try {
    localStorage.setItem(LS_KEY, JSON.stringify(state.sessionLog.slice(-LS_MAX)));
  } catch {
    try {
      state.sessionLog = state.sessionLog.slice(Math.floor(state.sessionLog.length / 2));
      localStorage.setItem(LS_KEY, JSON.stringify(state.sessionLog));
    } catch (err) {
      logger.warn('[serialReceiver] localStorage persist failed:', err?.message || err);
    }
  }
}

const state = {
  status: 'disconnected', // disconnected | connecting | connected | error
  packetCount: 0,
  lastError: null,
  linkStatus: null,       // latest {"type":"status"} heartbeat from receiver
  port: null,
  reader: null,
  sessionLog: loadPersistedLog(),
  latestPacket: null,
};
state.packetCount = state.sessionLog.length;

const listeners = new Set();

function emit() {
  listeners.forEach((fn) => {
    try { fn({ ...state }); } catch { /* listener errors are non-fatal */ }
  });
}

export function subscribeSerialState(fn) {
  listeners.add(fn);
  fn({ ...state });
  return () => listeners.delete(fn);
}

export function getSessionLog() {
  return state.sessionLog;
}

// ---------------------------------------------------------------------------
// Packet handling
// ---------------------------------------------------------------------------

function num(v, fallback = 0) {
  const n = Number(v);
  return Number.isFinite(n) ? n : fallback;
}

/** Normalize a receiver JSON frame into a telemetry_logs-shaped row. */
function normalizeFrame(frame, receivedAt) {
  const volts = num(frame.volts ?? frame.voltage);
  const amps = num(frame.amps ?? frame.current);
  const speedG = num(frame.speed_g ?? frame.speed_gps);
  const speedH = num(frame.speed_h ?? frame.speed_hall);
  return {
    timestamp: receivedAt,
    packet_id: num(frame.id ?? frame.packet_id ?? frame.seq),
    seq: num(frame.seq ?? frame.id),
    boot: num(frame.boot, 1),
    uptime_ms: num(frame.uptime_ms),
    utc: num(frame.utc),
    volts,
    amps,
    watts: num(frame.watts ?? frame.power, volts * amps),
    wh: num(frame.wh ?? frame.watt_hours),
    speed_h: speedH,
    speed_g: speedG,
    latitude: num(frame.latitude ?? frame.lat),
    longitude: num(frame.longitude ?? frame.lng),
    sats: num(frame.sats ?? frame.satellites),
    hdop: num(frame.hdop),
    fix_age_ms: num(frame.fix_age_ms),
    vmin: num(frame.vmin),
    vmax: num(frame.vmax),
    raw_mv: num(frame.raw_mv),
    cal_id: num(frame.cal_id),
    flags: num(frame.flags),
    quality: num(frame.quality),
    loss_pct: num(frame.loss_pct),
    rssi: num(frame.rssi, -80),
    snr: num(frame.snr),
    sim: Boolean(frame.sim),
  };
}

async function ingestToSupabase(row) {
  // Preferred path: security-definer RPC (works with hardened RLS where
  // anon has SELECT-only on telemetry_logs). Falls back to a direct insert
  // for databases that still allow anon writes.
  const { error } = await supabase.rpc('ingest_telemetry', { payload: row });
  if (!error) return;
  if (error.code === 'PGRST202' || String(error.message || '').includes('Could not find')) {
    const { error: insertError } = await supabase.from('telemetry_logs').insert(row);
    if (insertError) throw insertError;
    return;
  }
  throw error;
}

async function handleJsonLine(line, receivedAt) {
  let frame;
  try {
    frame = JSON.parse(line);
  } catch {
    return false; // malformed JSON — skip without killing the reader
  }
  if (!frame || typeof frame !== 'object') return false;

  // Receiver 1 Hz link heartbeat — update status, don't log as telemetry
  if (frame.type === 'status') {
    state.linkStatus = { ...frame, received_at: receivedAt };
    emit();
    return true;
  }

  // Telemetry frame: must carry at least one measurement field
  const hasData = ['volts', 'voltage', 'speed_g', 'speed_gps', 'latitude', 'lat', 'sats']
    .some((k) => frame[k] !== undefined);
  if (!hasData) return false;

  const row = normalizeFrame(frame, receivedAt);

  state.sessionLog.push(row);
  if (state.sessionLog.length > MAX_SESSION_LOG) {
    state.sessionLog.splice(0, state.sessionLog.length - MAX_SESSION_LOG);
  }
  persistLog();
  state.packetCount += 1;
  state.latestPacket = row;
  emit();

  // Fire-and-forget Supabase upload; never blocks the serial read loop
  try {
    await ingestToSupabase(row);
    if (state.lastError?.startsWith('Supabase:')) {
      state.lastError = null;
      emit();
    }
  } catch (err) {
    state.lastError = `Supabase: ${err?.message || err}`;
    logger.warn('[serialReceiver] Supabase ingest failed:', err?.message || err);
  }

  return true;
}

// ---------------------------------------------------------------------------
// Serial read loop (buffered: only complete \n-terminated lines are parsed)
// ---------------------------------------------------------------------------

async function readLoop(port) {
  const decoder = new TextDecoder();
  let buffer = '';
  try {
    const readable = port.readable;
    if (!readable) throw new Error('Serial port is not readable');
    const reader = readable.getReader();
    state.reader = reader;

    while (true) {
      const { value, done } = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, { stream: true });
      let nl;
      while ((nl = buffer.indexOf('\n')) >= 0) {
        const line = buffer.slice(0, nl).replace(/\r$/, '').trim();
        buffer = buffer.slice(nl + 1);
        // Only JSON lines are telemetry; [TAG] debug lines are ignored
        if (line.startsWith('{')) {
          await handleJsonLine(line, new Date().toISOString());
        }
      }
    }
  } catch (err) {
    // Port closed / unplugged / permission revoked
    logger.warn('[serialReceiver] read loop ended:', err?.message || err);
  } finally {
    try { state.reader?.releaseLock(); } catch { /* noop */ }
    state.reader = null;
    state.port = null;
    if (state.status === 'connected' || state.status === 'connecting') {
      state.status = 'disconnected';
      emit();
    }
  }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

export async function connectSerial() {
  if (!isWebSerialSupported()) {
    state.status = 'error';
    state.lastError = 'Web Serial API is not supported in this browser. Use Chrome or Edge on the laptop connected to the receiver.';
    emit();
    return false;
  }
  if (state.status === 'connected' || state.status === 'connecting') return true;

  state.status = 'connecting';
  state.lastError = null;
  emit();

  try {
    const port = await navigator.serial.requestPort();
    await port.open({ baudRate: BAUD_RATE });
    state.port = port;
    state.status = 'connected';
    emit();
    // Read loop runs in background; do not await
    readLoop(port);
    return true;
  } catch (err) {
    state.status = 'error';
    state.lastError = err?.message || 'Failed to open serial port';
    state.port = null;
    emit();
    return false;
  }
}

export async function disconnectSerial() {
  try {
    await state.reader?.cancel();
  } catch { /* noop */ }
  try {
    await state.port?.close();
  } catch { /* noop */ }
  state.port = null;
  state.reader = null;
  state.status = 'disconnected';
  emit();
}

export function clearSessionLog() {
  state.sessionLog = [];
  state.packetCount = 0;
  state.latestPacket = null;
  try { localStorage.removeItem(LS_KEY); } catch { /* noop */ }
  emit();
}

/** CSV columns match gateway/run_bridge.py backup format for log analysis. */
const CSV_HEADER = 'timestamp,id,volts,amps,watts,wh,speed_h,speed_g,latitude,longitude,sats,rssi,snr';

export function exportSessionCsv() {
  if (state.sessionLog.length === 0) return false;

  const lines = state.sessionLog.map((r) =>
    [
      r.timestamp, r.packet_id, r.volts, r.amps, r.watts, r.wh,
      r.speed_h, r.speed_g, r.latitude, r.longitude, r.sats, r.rssi, r.snr,
    ].join(',')
  );
  const csv = [CSV_HEADER, ...lines].join('\n');

  const blob = new Blob([csv], { type: 'text/csv;charset=utf-8' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  // jc-apex-telemetry-YYYY-MM-DD-HHmm.csv (local time)
  const d = new Date();
  const pad = (n) => String(n).padStart(2, '0');
  const stamp = `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}-${pad(d.getHours())}${pad(d.getMinutes())}`;
  a.href = url;
  a.download = `jc-apex-telemetry-${stamp}.csv`;
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  URL.revokeObjectURL(url);
  return true;
}
