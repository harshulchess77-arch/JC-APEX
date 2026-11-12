import { useEffect, useRef } from 'react';
import { telemetryService } from '@/services/telemetryService';
import { logger } from '@/utils/logger';

// Optional local Flask bridge — only polls when VITE_BRIDGE_URL is explicitly
// set in .env. The primary path is Web Serial -> Supabase (serialReceiver.js).
export const BRIDGE_BASE_URL = (import.meta.env.VITE_BRIDGE_URL || '').replace(/\/$/, '');
const POLL_INTERVAL_MS = 1000;
const REQUEST_TIMEOUT_MS = 1500;

/**
 * Polls the local Python/Flask serial bridge at /api/telemetry (1s cadence).
 * Feeds the same telemetry/hardware/chart state setters used by the
 * Supabase Realtime path, so all dashboards update identically.
 *
 * Fails silently when the bridge is offline: isConnected flips false and
 * the watchdog drops metrics to zero — no crashes, no unhandled rejections.
 */
export function useBridgeTelemetry({
  enabled,
  setTelemetry,
  setHardwareData,
  setChartData,
  setTelemetryHistory,
  setLastUpdate,
  setIsConnected,
  setIsLive,
  setActiveSessionId,
}) {
  const timerRef = useRef(null);
  const mountedRef = useRef(true);

  useEffect(() => {
    mountedRef.current = true;
    if (!enabled || !BRIDGE_BASE_URL) return undefined;

    let consecutiveFailures = 0;

    const poll = async () => {
      const controller = new AbortController();
      const timeout = setTimeout(() => controller.abort(), REQUEST_TIMEOUT_MS);
      try {
        const res = await fetch(`${BRIDGE_BASE_URL}/api/telemetry`, {
          signal: controller.signal,
          headers: { Accept: 'application/json' },
        });
        if (!res.ok) throw new Error(`Bridge HTTP ${res.status}`);
        const data = await res.json();
        if (!mountedRef.current) return;
        consecutiveFailures = 0;

        // Accept both camelCase (Flask) and snake_case payloads
        const speedGpsVal = Number(data?.speed_gps ?? data?.speedGps ?? data?.speedMph ?? data?.speed_mph ?? 0);
        const speedHallVal = Number(data?.speed_hall ?? data?.speedHall ?? 0);
        const speedVal = speedHallVal > 0 ? speedHallVal : speedGpsVal;
        const voltageVal = Number(data?.voltage ?? data?.volts ?? data?.actualVoltage ?? data?.actual_voltage ?? 0);
        const currentVal = Number(data?.current ?? data?.amps ?? 0);
        const powerVal = Number(data?.power ?? data?.watts ?? (currentVal * voltageVal));
        const latVal = Number(data?.latitude ?? data?.lat ?? 0);
        const lngVal = Number(data?.longitude ?? data?.lng ?? 0);
        const satsVal = Number(data?.sats ?? data?.satellites ?? 0);
        const gpsFixRaw = data?.gpsFix ?? data?.gps_fix ?? data?.gpsValid ?? data?.gps_valid;
        const gpsFix = gpsFixRaw === true || gpsFixRaw === 1 || gpsFixRaw === '1' || gpsFixRaw === 'YES'
          ? true
          : latVal !== 0 && lngVal !== 0 && Math.abs(latVal) <= 90 && Math.abs(lngVal) <= 180 && satsVal >= 4;
        const batteryPct = telemetryService.calculateBatteryPercentage(voltageVal);

        setHardwareData({
          current: currentVal,
          voltage: voltageVal,
          power: powerVal,
          speedHall: speedHallVal,
          speedGps: speedGpsVal,
          speed: speedVal,
          latitude: latVal,
          longitude: lngVal,
          sats: satsVal,
          gpsFix,
          rssi: Number(data?.rssi ?? -80),
          snr: Number(data?.snr ?? 0),
          packetId: data?.packet_id ?? data?.packetId ?? data?.id,
          timestamp: data?.timestamp ?? data?.created_at,
          sessionId: data?.session_id ?? data?.sessionId,
        });

        setTelemetry(prev => ({
          ...prev,
          current: currentVal,
          voltage: voltageVal,
          power: powerVal,
          speed: speedVal,
          speed_hall: speedHallVal,
          speed_gps: speedGpsVal,
          latitude: latVal,
          longitude: lngVal,
          gpsFix,
          sats: satsVal,
          battery: batteryPct > 0 ? batteryPct : (voltageVal === 0 ? 0 : prev.battery),
          efficiency: telemetryService.calculateEfficiency(speedVal),
          temp: null,
          lap: null,
          raceTime: null,
        }));

        setActiveSessionId(data?.session_id ?? data?.sessionId ?? null);
        const now = new Date();
        setLastUpdate(now);
        setIsConnected(true);
        setIsLive(true);

        const timeStr = now.toLocaleTimeString([], { minute: '2-digit', second: '2-digit' });
        setChartData(prev => {
          const next = [...prev, {
            time: timeStr,
            current: currentVal,
            voltage: voltageVal,
            power: powerVal,
            speed: speedVal,
            speed_hall: speedHallVal,
            speed_gps: speedGpsVal,
            battery: batteryPct,
            temp: 0,
            efficiency: telemetryService.calculateEfficiency(speedVal),
          }];
          return next.length > 200 ? next.slice(-200) : next;
        });

        setTelemetryHistory(prev => {
          const row = { ...data, created_at: data?.created_at ?? now.toISOString() };
          const next = [...prev, row];
          return next.length > 200 ? next.slice(-200) : next;
        });
      } catch (err) {
        if (!mountedRef.current) return;
        consecutiveFailures += 1;
        // Only flip offline after repeated failures to avoid flicker on a single timeout
        if (consecutiveFailures >= 2) {
          setIsConnected(false);
        }
        logger.debug?.('[useBridgeTelemetry] poll failed:', err?.message || err);
      } finally {
        clearTimeout(timeout);
      }
    };

    poll();
    timerRef.current = setInterval(poll, POLL_INTERVAL_MS);

    return () => {
      mountedRef.current = false;
      if (timerRef.current) {
        clearInterval(timerRef.current);
        timerRef.current = null;
      }
    };
    // Setter props are stable; intentionally keyed only on `enabled`
  }, [enabled]);
}
