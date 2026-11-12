import React, { useEffect, useState } from 'react';
import { Usb, Download, Unplug, Trash2, Eye } from 'lucide-react';
import { toast } from '@/components/ui/use-toast';
import {
  isWebSerialSupported,
  subscribeSerialState,
  connectSerial,
  disconnectSerial,
  exportSessionCsv,
  clearSessionLog,
} from '@/lib/serialReceiver';

const STATUS_META = {
  disconnected: { label: 'DISCONNECTED', cls: 'bg-white/[0.04] border-white/10 text-white/30' },
  connecting:   { label: 'CONNECTING',   cls: 'bg-yellow-500/10 border-yellow-500/30 text-yellow-400' },
  connected:    { label: 'LIVE USB',     cls: 'bg-green-500/10 border-green-500/30 text-green-400' },
  error:        { label: 'USB ERROR',    cls: 'bg-red-500/10 border-red-500/30 text-red-400' },
};

const btnBase = 'flex items-center gap-1 px-2 py-0.5 rounded border text-[8px] font-mono font-bold tracking-widest transition-colors';

/**
 * Gateway controls for the laptop that has the Heltec LoRa receiver on USB.
 * Reads the serial stream in-browser and pushes packets to Supabase.
 * On unsupported browsers (mobile, Safari, Firefox) the USB button is
 * replaced by a "Viewer Mode" badge — those devices consume the Supabase
 * Realtime stream with zero setup.
 */
export default function SerialControls() {
  const [state, setState] = useState({ status: 'disconnected', packetCount: 0, lastError: null });
  const supported = isWebSerialSupported();

  useEffect(() => subscribeSerialState(setState), []);

  const handleConnect = async () => {
    const ok = await connectSerial();
    if (ok) {
      toast({ title: 'LoRa receiver connected', description: 'Packets are streaming to Supabase at 115200 baud.' });
    } else {
      toast({
        title: 'Could not connect receiver',
        description: state.lastError || 'Check the USB cable and port, then try again.',
        variant: 'destructive',
      });
    }
  };

  const handleDisconnect = async () => {
    await disconnectSerial();
    toast({ title: 'Receiver disconnected' });
  };

  const handleCsv = () => {
    if (exportSessionCsv()) {
      toast({ title: 'CSV exported', description: `${state.packetCount} packets saved.` });
    } else {
      toast({ title: 'No data yet', description: 'Connect the receiver and wait for packets first.', variant: 'destructive' });
    }
  };

  const handleClear = () => {
    clearSessionLog();
    toast({ title: 'Session log cleared' });
  };

  const meta = STATUS_META[state.status] || STATUS_META.disconnected;
  const isActive = state.status === 'connected' || state.status === 'connecting';

  // Unsupported browser (iPhone/iPad/Safari/Firefox): viewer mode only
  if (!supported) {
    return (
      <div className={`${btnBase} border-white/10 bg-white/[0.04] text-white/40 cursor-default`} title="This device views live telemetry via Supabase Realtime">
        <Eye className="w-3 h-3" /> VIEWER MODE
      </div>
    );
  }

  return (
    <div className="flex items-center gap-1.5">
      <div
        className={`flex items-center gap-1 px-2 py-0.5 rounded border text-[8px] font-mono font-bold tracking-widest ${meta.cls}`}
        title={state.lastError || undefined}
      >
        <Usb className="w-3 h-3" />
        {meta.label}
      </div>

      {state.packetCount > 0 && (
        <span className="text-[8px] font-mono text-white/40 tracking-widest">
          {state.packetCount} packets logged
        </span>
      )}

      {isActive ? (
        <button
          onClick={handleDisconnect}
          className={`${btnBase} border-red-500/30 bg-red-500/10 text-red-400 hover:bg-red-500/20`}
        >
          <Unplug className="w-3 h-3" /> DISCONNECT
        </button>
      ) : (
        <button
          onClick={handleConnect}
          className={`${btnBase} border-cyan-400/30 bg-cyan-400/10 text-cyan-300 hover:bg-cyan-400/20`}
        >
          <Usb className="w-3 h-3" /> CONNECT LORA
        </button>
      )}

      <button
        onClick={handleCsv}
        disabled={state.packetCount === 0}
        className={`${btnBase} border-white/10 bg-white/[0.04] text-white/50 hover:bg-white/[0.08] hover:text-white/80 disabled:opacity-30 disabled:cursor-not-allowed`}
      >
        <Download className="w-3 h-3" /> CSV
      </button>

      <button
        onClick={handleClear}
        disabled={state.packetCount === 0}
        className={`${btnBase} border-white/10 bg-white/[0.04] text-white/50 hover:bg-white/[0.08] hover:text-red-400 disabled:opacity-30 disabled:cursor-not-allowed`}
        title="Clear session log"
      >
        <Trash2 className="w-3 h-3" />
      </button>
    </div>
  );
}
