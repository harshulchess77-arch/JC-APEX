import React, { useEffect, useMemo, useRef, useState } from 'react';
import { Download, FileSpreadsheet } from 'lucide-react';

/**
 * Live CSV viewport — renders the same rows the bridge writes to its
 * session CSV and the browser writes on export, updating in real time.
 *
 * telemetryHistory is fed by applyTelemetryRow() on every ingestion path
 * (Web Serial direct, Python bridge -> Supabase Realtime, polling), so
 * this view works no matter which source is live.
 *
 * Accepts both row shapes:
 *   - serialReceiver rows:  timestamp, packet_id, volts, amps, ...
 *   - telemetry_logs rows:  created_at, seq, volts, amps, ...
 */

const COLUMNS = [
  { key: 'timestamp', label: 'timestamp' },
  { key: 'id',        label: 'id' },
  { key: 'volts',     label: 'volts' },
  { key: 'amps',      label: 'amps' },
  { key: 'watts',     label: 'watts' },
  { key: 'wh',        label: 'wh' },
  { key: 'speed_h',   label: 'speed_h' },
  { key: 'speed_g',   label: 'speed_g' },
  { key: 'latitude',  label: 'latitude' },
  { key: 'longitude', label: 'longitude' },
  { key: 'sats',      label: 'sats' },
  { key: 'rssi',      label: 'rssi' },
  { key: 'snr',       label: 'snr' },
];

const CSV_HEADER = COLUMNS.map((c) => c.label).join(',');

function num(v, digits = null) {
  const n = Number(v);
  if (!Number.isFinite(n)) return '';
  return digits == null ? n : n.toFixed(digits);
}

function normalizeRow(row) {
  const timestamp = row?.created_at ?? row?.timestamp ?? '';
  const id = row?.packet_id ?? row?.seq ?? row?.id ?? '';
  return {
    timestamp,
    id,
    volts: num(row?.volts ?? row?.voltage, 2),
    amps: num(row?.amps ?? row?.current, 2),
    watts: num(row?.watts ?? row?.power, 1),
    wh: num(row?.wh ?? row?.watt_hours, 1),
    speed_h: num(row?.speed_h ?? row?.speed_hall, 1),
    speed_g: num(row?.speed_g ?? row?.speed_gps, 1),
    latitude: num(row?.latitude ?? row?.lat, 6),
    longitude: num(row?.longitude ?? row?.lng, 6),
    sats: num(row?.sats, 0),
    rssi: num(row?.rssi, 0),
    snr: num(row?.snr, 1),
  };
}

function rowToCsv(r) {
  return COLUMNS.map((c) => r[c.key]).join(',');
}

export default function LiveCsvTab({ telemetryHistory = [], sessionId }) {
  const [autoScroll, setAutoScroll] = useState(true);
  const scrollRef = useRef(null);

  const rows = useMemo(
    () => (telemetryHistory || []).map(normalizeRow),
    [telemetryHistory]
  );

  // Auto-scroll to newest row (bottom) like `tail -f` on the CSV file
  useEffect(() => {
    if (autoScroll && scrollRef.current) {
      scrollRef.current.scrollTop = scrollRef.current.scrollHeight;
    }
  }, [rows.length, autoScroll]);

  const downloadCsv = () => {
    if (rows.length === 0) return;
    const csv = [CSV_HEADER, ...rows.map(rowToCsv)].join('\n');
    const blob = new Blob([csv], { type: 'text/csv;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    const d = new Date();
    const pad = (n) => String(n).padStart(2, '0');
    const stamp = `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}-${pad(d.getHours())}${pad(d.getMinutes())}`;
    a.href = url;
    a.download = `jc-apex-live-${sessionId || 'session'}-${stamp}.csv`;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    URL.revokeObjectURL(url);
  };

  return (
    <div className="flex flex-col h-full min-h-0">
      {/* Toolbar */}
      <div className="flex items-center gap-3 mb-2 flex-shrink-0">
        <div className="flex items-center gap-1.5">
          <FileSpreadsheet className="w-3.5 h-3.5 text-[#FF1E42]" />
          <span className="text-[9px] font-mono tracking-widest text-white/30 uppercase">
            Live CSV Feed
          </span>
        </div>
        <span className="text-[9px] font-mono text-white/20">
          {rows.length} row{rows.length === 1 ? '' : 's'}
          {sessionId ? ` · ${sessionId}` : ''}
        </span>
        <span className={`w-1.5 h-1.5 rounded-full ${rows.length ? 'bg-[#10B981] animate-pulse' : 'bg-white/20'}`} />
        <div className="ml-auto flex items-center gap-2">
          <button
            onClick={() => setAutoScroll((v) => !v)}
            className={`px-2 py-1 rounded text-[8px] font-mono tracking-wider uppercase border transition-colors cursor-pointer ${
              autoScroll
                ? 'border-[#FF1E42]/40 text-[#FF1E42] bg-[#FF1E42]/10'
                : 'border-white/10 text-white/30 hover:text-white/50'
            }`}
          >
            {autoScroll ? 'Auto-scroll ON' : 'Auto-scroll OFF'}
          </button>
          <button
            onClick={downloadCsv}
            disabled={rows.length === 0}
            className="flex items-center gap-1 px-2 py-1 rounded text-[8px] font-mono tracking-wider uppercase border border-white/10 text-white/40 hover:text-white/70 hover:border-white/25 transition-colors cursor-pointer disabled:opacity-30 disabled:cursor-not-allowed"
          >
            <Download className="w-3 h-3" /> CSV
          </button>
        </div>
      </div>

      {/* CSV viewport */}
      <div
        ref={scrollRef}
        className="flex-1 overflow-auto rounded border border-white/[0.06] bg-black/40 min-h-0"
      >
        {rows.length === 0 ? (
          <div className="h-full flex items-center justify-center text-[10px] font-mono text-white/20">
            No telemetry yet — start the bridge or connect serial to see rows stream here.
          </div>
        ) : (
          <table className="w-full text-[10px] font-mono border-collapse">
            <thead className="sticky top-0 z-10">
              <tr className="bg-[#101217] text-white/30">
                {COLUMNS.map((c) => (
                  <th
                    key={c.key}
                    className="px-2 py-1.5 text-left font-normal whitespace-nowrap border-b border-white/[0.06]"
                  >
                    {c.label}
                  </th>
                ))}
              </tr>
            </thead>
            <tbody>
              {rows.map((r, i) => (
                <tr
                  key={`${r.timestamp}-${r.id}-${i}`}
                  className={`border-b border-white/[0.03] ${
                    i === rows.length - 1 ? 'bg-[#FF1E42]/[0.06] text-white/80' : 'text-white/50'
                  }`}
                >
                  {COLUMNS.map((c) => (
                    <td key={c.key} className="px-2 py-1 whitespace-nowrap">
                      {c.key === 'timestamp'
                        ? String(r.timestamp).replace('T', ' ').slice(0, 23)
                        : r[c.key]}
                    </td>
                  ))}
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </div>
    </div>
  );
}
