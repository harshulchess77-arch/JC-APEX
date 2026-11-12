import { useEffect, useRef } from 'react';
import { subscribeSerialState } from '@/lib/serialReceiver';
import { applyTelemetryRow } from './telemetry-ingest';

/**
 * Zero-latency local feed for the gateway laptop.
 *
 * When this browser is the one reading the USB serial receiver, each parsed
 * packet is pushed straight into the UI state here — no round-trip through
 * Supabase Realtime required for the pit laptop's own gauges. The same row
 * is also inserted into Supabase by serialReceiver, so all other devices
 * receive it via the normal Realtime path.
 */
export function useSerialGatewayFeed({ enabled, setTelemetry, setHardwareData, setChartData, setTelemetryHistory, setLastUpdate, setIsConnected, setIsLive, setActiveSessionId }) {
  const settersRef = useRef({});
  settersRef.current = {
    setTelemetry, setHardwareData, setChartData, setTelemetryHistory,
    setLastUpdate, setIsConnected, setIsLive, setActiveSessionId,
  };
  const lastTimestampRef = useRef(null);

  useEffect(() => {
    if (!enabled) return undefined;

    const unsubscribe = subscribeSerialState((snap) => {
      const row = snap?.latestPacket;
      if (!row || row.timestamp === lastTimestampRef.current) return;
      lastTimestampRef.current = row.timestamp;
      applyTelemetryRow(row, settersRef.current);
    });

    return unsubscribe;
  }, [enabled]);
}
