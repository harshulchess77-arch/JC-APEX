import { supabase } from '@/lib/supabaseClient';
import { logger } from '@/utils/logger';

import { telemetryService } from '@/services/telemetryService';

/**
 * JC-APEX BINARY PROTOCOL FLAG BITS (firmware/common/jcapex_protocol.h)
 * flags is a uint8_t bitmask emitted by the receiver as "flags":N
 */
export const JCAPEX_FLAG_GPS_VALID = 1 << 0;

/**
 * Shared telemetry row -> UI state ingest.
 * Used by the Supabase Realtime path (telemetry-live.js) and the
 * in-browser Web Serial gateway path (telemetry-serial.js) so every
 * device renders identical gauges/charts regardless of data source.
 *
 * Accepts rows from telemetry_logs and local serial session rows.
 * Supports v3.0 field names (volts, speed_g, lat/lng) and legacy aliases.
 */
export function applyTelemetryRow(data, {
  setTelemetry,
  setHardwareData,
  setChartData,
  setTelemetryHistory,
  setLastUpdate,
  setIsConnected,
  setIsLive,
  setActiveSessionId,
}) {
  if (!data) return;

  // Parse live hardware fields with defensive numeric fallbacks
  const currentVal = Number(data?.amps ?? data?.current ?? 0);
  const voltageVal = Number(data?.volts ?? data?.voltage ?? data?.actual_voltage ?? data?.actualVoltage ?? 0);
  const powerVal = Number(
    data?.watts ?? data?.power ?? (currentVal * voltageVal)
  );
  const speedHallVal = Number(data?.speed_h ?? data?.speed_hall ?? 0);
  const speedGpsVal = Number(data?.speed_g ?? data?.speed_gps ?? data?.speed_mph ?? data?.speedMph ?? 0);
  // Live vehicle speed: prefer Hall sensor, fall back to GPS speed
  const speedVal = speedHallVal > 0 ? speedHallVal : speedGpsVal;
  const latVal = Number(data?.latitude ?? data?.lat ?? 0);
  const lngVal = Number(data?.longitude ?? data?.lng ?? 0);
  const satsVal = Number(data?.sats ?? data?.satellites ?? 0);
  const rssiVal = Number(data?.rssi ?? -80);
  const snrVal = Number(data?.snr ?? 0);

  // gpsFix: prefer firmware GPS_VALID flag bit, fall back to fix heuristics
  const flagsVal = data?.flags != null ? Number(data.flags) : null;
  const gpsValidFlag = data?.gps_valid ?? data?.gpsValid;
  const gpsFix = flagsVal != null
    ? (flagsVal & JCAPEX_FLAG_GPS_VALID) !== 0 && latVal !== 0 && lngVal !== 0
    : gpsValidFlag === 1 || gpsValidFlag === true
      ? latVal !== 0 && lngVal !== 0
      : latVal !== 0 && lngVal !== 0 && Math.abs(latVal) <= 90 && Math.abs(lngVal) <= 180 && satsVal >= 4;

  // 48V Li-ion pack estimation: ~42.0V (0%) to ~54.6V (100%)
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
    gpsFix: gpsFix,
    rssi: rssiVal,
    snr: snrVal,
    packetId: data?.packet_id ?? data?.seq ?? data?.id,
    timestamp: data?.created_at ?? data?.timestamp,
    sessionId: data?.session_id,
    quality: data?.quality,
    hdop: data?.hdop,
    lossPct: data?.loss_pct,
    flags: flagsVal,
  });

  // Live incoming hardware updates metrics from baseline
  // Note: lap, temp, raceTime are not available from hardware - show null for "--" display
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
    gpsFix: gpsFix,
    sats: satsVal,
    battery: batteryPct > 0 ? batteryPct : (voltageVal === 0 ? 0 : prev.battery),
    efficiency: telemetryService.calculateEfficiency(speedVal),
    temp: null, // Not from hardware
    lap: null,  // Not from hardware
    raceTime: null, // Not from hardware
  }));

  setActiveSessionId(data?.session_id ?? null);
  const now = new Date();
  setLastUpdate(now);
  setIsConnected(true);
  setIsLive(true);

  // Update chartData with live hardware point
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

  // Cap telemetry history
  setTelemetryHistory(prev => {
    const newHistory = [...prev, data];
    return newHistory.length > 200 ? newHistory.slice(-200) : newHistory;
  });
}
