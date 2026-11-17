import { useEffect, useRef } from 'react';
import { supabase } from '@/lib/supabaseClient';
import { logger } from '@/utils/logger';
import { ZERO_TELEMETRY } from '@/lib/constants';
import { applyTelemetryRow } from './telemetry-ingest';

const INITIAL_LOAD_LIMIT = 50;
const FALLBACK_POLL_MS = 3000;

/**
 * Live telemetry via Supabase Realtime + REST.
 *
 * - On enable: fetches the latest INITIAL_LOAD_LIMIT rows so every device
 *   immediately shows current gauges and recent chart history.
 * - Subscribes to postgres_changes INSERT on telemetry_logs for live push.
 * - Fallback: polls for rows newer than the last applied created_at every
 *   3s, covering networks where Realtime WebSockets are blocked.
 */
export function useLiveTelemetry({ enabled, sessionId, setTelemetry, setHardwareData, setChartData, setTelemetryHistory, setLastUpdate, setIsConnected, setIsLive, setActiveSessionId }) {
  const settersRef = useRef({});
  settersRef.current = {
    setTelemetry, setHardwareData, setChartData, setTelemetryHistory,
    setLastUpdate, setIsConnected, setIsLive, setActiveSessionId,
  };
  const lastSeenRef = useRef(null);

  useEffect(() => {
    // If hook disabled, DO NOT subscribe to Supabase Realtime
    if (!enabled) {
      return;
    }

    // Initialize to zero baseline when starting Live Hardware Mode
    setTelemetry(ZERO_TELEMETRY);
    setIsLive(false);
    lastSeenRef.current = null;

    const apply = (row) => {
      applyTelemetryRow(row, settersRef.current);
      const ts = row?.created_at;
      if (ts && (!lastSeenRef.current || ts > lastSeenRef.current)) {
        lastSeenRef.current = ts;
      }
    };

    let cancelled = false;

    // --- Initial load: latest 50 rows (oldest -> newest so charts build up) ---
    (async () => {
      try {
        let query = supabase
          .from('telemetry_logs')
          .select('*')
          .order('created_at', { ascending: false })
          .limit(INITIAL_LOAD_LIMIT);
        if (sessionId) query = query.eq('session_id', sessionId);
        const { data, error } = await query;
        if (cancelled || error || !data?.length) return;
        // Apply newest first for gauge state, then replay oldest->newest for history/charts
        apply(data[0]);
        [...data].reverse().slice(0, -1).forEach((row) => {
          applyTelemetryRow(row, settersRef.current);
          const ts = row?.created_at;
          if (ts && (!lastSeenRef.current || ts > lastSeenRef.current)) lastSeenRef.current = ts;
        });
        logger.log('[useTelemetry] Initial load applied', data.length, 'rows');
      } catch (err) {
        logger.warn('[useTelemetry] Initial load failed:', err?.message || err);
      }
    })();

    // --- Fallback poll: newest row every 3s (covers blocked WebSockets) ---
    const pollTimer = setInterval(async () => {
      if (document.hidden) return; // background tab: Realtime + next tick cover it
      try {
        let query = supabase
          .from('telemetry_logs')
          .select('*')
          .order('created_at', { ascending: false })
          .limit(1);
        if (sessionId) query = query.eq('session_id', sessionId);
        const { data, error } = await query;
        if (cancelled || error || !data?.length) return;
        const row = data[0];
        if (!lastSeenRef.current || row.created_at > lastSeenRef.current) {
          apply(row);
        }
      } catch (err) {
        logger.debug?.('[useTelemetry] Fallback poll failed:', err?.message || err);
      }
    }, FALLBACK_POLL_MS);

    // Subscribe to Supabase Realtime postgres_changes on telemetry_logs
    // Use unique channel name per instance to avoid collisions
    const channelName = `live-hardware-telemetry-${sessionId || 'all'}-${Date.now()}`;
    const channel = supabase
      .channel(channelName)
      .on(
        'postgres_changes',
        {
          event: 'INSERT',
          schema: 'public',
          table: 'telemetry_logs',
          filter: sessionId ? `session_id=eq.${sessionId}` : undefined,
        },
        (payload) => {
          logger.log('[useTelemetry] Received payload:', payload);
          apply(payload.new);
        }
      )
      .subscribe((status) => {
        logger.log('[useTelemetry] Supabase Realtime subscription status:', status);
        if (status === 'SUBSCRIBED') {
          logger.log('[useTelemetry] Successfully subscribed to telemetry_logs table');
          setIsConnected(true);
        } else if (status === 'CLOSED' || status === 'CHANNEL_ERROR') {
          logger.error('[useTelemetry] Subscription closed or error:', status);
          setIsConnected(false);
        }
      });

    return () => {
      cancelled = true;
      clearInterval(pollTimer);
      supabase.removeChannel(channel);
    };
  }, [enabled, sessionId]);
}
