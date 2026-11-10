import React, { useEffect, useState } from 'react';
import { supabase } from '@/lib/supabaseClient';
import { useWeather } from '@/lib/WeatherContext';

/**
 * Global CONNECTION STATUS bar — firmware link (latest telemetry_logs age),
 * gateway heartbeat (weather_current.updated_at written by gateway worker),
 * database reachability, weather freshness. Polls every 15s.
 * Fixed bottom strip; hidden on the public landing page.
 */
export default function ConnectionStatusBar() {
  const { weather } = useWeather();
  const [telemetryAge, setTelemetryAge] = useState(null);
  const [dbOk, setDbOk] = useState(null);
  const [gwAge, setGwAge] = useState(null);

  useEffect(() => {
    let mounted = true;
    const poll = async () => {
      try {
        const { data: tel, error: e1 } = await supabase
          .from('telemetry_logs')
          .select('created_at')
          .order('created_at', { ascending: false })
          .limit(1)
          .maybeSingle();
        if (mounted) {
          setDbOk(!e1);
          setTelemetryAge(tel?.created_at
            ? (Date.now() - new Date(tel.created_at).getTime()) / 1000 : null);
        }
        const { data: wc } = await supabase
          .from('weather_current')
          .select('updated_at')
          .order('updated_at', { ascending: false })
          .limit(1)
          .maybeSingle();
        if (mounted) {
          setGwAge(wc?.updated_at
            ? (Date.now() - new Date(wc.updated_at).getTime()) / 1000 : null);
        }
      } catch {
        if (mounted) setDbOk(false);
      }
    };
    poll();
    const t = setInterval(poll, 15000);
    return () => { mounted = false; clearInterval(t); };
  }, []);

  const dot = (ok) => ok === null ? '#666' : ok ? '#10B981' : '#FF1E42';
  const ageTxt = (s) => s == null ? '—' : s < 60 ? `${Math.round(s)}s` : `${Math.floor(s / 60)}m`;
  const telOk = telemetryAge != null && telemetryAge < 30;
  const gwOk = gwAge != null && gwAge < 180;

  return (
    <div className="fixed bottom-0 left-0 right-0 z-40 h-5 flex items-center gap-4 px-3 bg-[#08090C]/95 border-t border-white/[0.06] text-[8px] font-mono tracking-wider">
      <span className="flex items-center gap-1 text-white/40">
        <span className="w-1.5 h-1.5 rounded-full" style={{ background: dot(dbOk) }} />
        DB {dbOk === null ? '…' : dbOk ? 'OK' : 'DOWN'}
      </span>
      <span className="flex items-center gap-1 text-white/40">
        <span className="w-1.5 h-1.5 rounded-full" style={{ background: dot(telOk) }} />
        FIRMWARE {telemetryAge == null ? '—' : ageTxt(telemetryAge)}
      </span>
      <span className="flex items-center gap-1 text-white/40">
        <span className="w-1.5 h-1.5 rounded-full" style={{ background: dot(gwOk) }} />
        GATEWAY {gwAge == null ? '—' : ageTxt(gwAge)}
      </span>
      <span className="flex items-center gap-1 text-white/40">
        <span className="w-1.5 h-1.5 rounded-full" style={{ background: dot(!weather.offline) }} />
        WEATHER {weather.offline ? 'OFFLINE' : `${ageTxt(weather.ageSeconds)}${weather.stale ? ' STALE' : ''}`}
      </span>
    </div>
  );
}
