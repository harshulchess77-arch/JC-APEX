import React, { useState } from 'react';
import { CloudRain, Wind, ChevronDown, ChevronUp, Zap, Radar, AlertTriangle, Eye } from 'lucide-react';
import { useWeather } from '@/lib/WeatherContext';

const CONF_COLOR = { HIGH: '#10B981', MEDIUM: '#FFB300', LOW: '#FF1E42', NONE: '#666' };

function ageLabel(sec) {
  if (sec == null) return '—';
  if (sec < 60) return `${Math.round(sec)}s`;
  return `${Math.floor(sec / 60)}m${Math.round(sec % 60)}s`;
}

function dirText(deg) {
  if (deg == null) return '—';
  const dirs = ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'];
  return `${dirs[Math.round(deg / 45) % 8]} ${Math.round(deg)}°`;
}

function windComponents(windKmh, dirDeg, headingDeg) {
  // wind_direction is FROM. headwind = wind blowing against heading.
  if (windKmh == null || dirDeg == null || headingDeg == null) return null;
  // wind_direction is FROM; wind vector points TOWARD dirDeg+180
  const toward = dirDeg + 180;
  const rel = ((toward - headingDeg + 540) % 360) - 180; // -180..180 vs heading
  const head = windKmh * Math.cos((rel * Math.PI) / 180);
  const cross = windKmh * Math.sin((rel * Math.PI) / 180);
  return { headwind: Math.round(head * 10) / 10, crosswind: Math.round(cross * 10) / 10 };
}

export default function WeatherStrip() {
  const { weather, venues, venue, venueSlug, setVenue, units, setUnits,
          getWeatherRiskLevel } = useWeather();
  const [open, setOpen] = useState(false);

  // All displayed times in VENUE-LOCAL time (not browser-local).
  const fmtTime = (iso) => {
    if (!iso) return '';
    try {
      return new Date(iso).toLocaleTimeString([], {
        hour: '2-digit', minute: '2-digit',
        timeZone: venue?.timezone || undefined,
        timeZoneName: 'short',
      });
    } catch { return ''; }
  };

  const w = weather;
  const riskLevel = getWeatherRiskLevel();
  const riskColor = { CRITICAL: '#FF1E42', HIGH: '#FFB300', MODERATE: '#FFA500', OPTIMAL: '#10B981', 'NO DATA': '#666' }[riskLevel];
  const gripColor = w.gripCoefficient == null ? '#666'
    : w.gripCoefficient > 0.85 ? '#10B981' : w.gripCoefficient > 0.7 ? '#FFB300' : '#FF1E42';
  const ageColor = w.offline ? '#FF1E42' : w.stale ? '#FFB300' : '#10B981';
  const rainConf = w.rainCall?.confidence || 'LOW';
  const wc = windComponents(w.windSpeed, w.windDirection, venue?.heading_deg);
  const tempUnit = units.temp === 'F' ? '°F' : '°C';
  const t = (c) => c == null ? '—' : units.temp === 'F' ? `${Math.round(c * 9 / 5 + 32)}` : c.toFixed(1);
  const windUnit = units.wind === 'mph' ? 'mph' : 'km/h';
  const wspd = (k) => k == null ? '—' : units.wind === 'mph' ? (k * 0.621371).toFixed(0) : k.toFixed(0);

  const spreadLabel = (key, unit = '') => {
    const s = w.spread?.[key];
    if (!s || s.min == null || s.max == null) return null;
    return `${s.min}–${s.max}${unit}`;
  };
  const confReason = (key) => {
    const c = w.confidence?.[key] || '—';
    const s = w.spread?.[key];
    const reason = s ? `spread ${s.min}–${s.max}` : 'single model';
    return `${c} (${reason})`;
  };

  const cell = (label, value, color = '#fff', title) => (
    <div className="rounded border border-white/[0.06] bg-white/[0.02] px-2 py-1.5 min-w-[64px]" title={title}>
      <div className="text-[7px] font-mono text-white/25 tracking-wider uppercase">{label}</div>
      <div className="text-xs font-display font-black" style={{ color }}>{value}</div>
    </div>
  );

  return (
    <div className="border-b border-white/[0.06] bg-[#0d0f14]">
      {/* Strip row */}
      <div className="flex items-center gap-2 px-3 py-2 flex-wrap">
        {/* Venue selector */}
        <div className="flex gap-1 mr-1">
          {venues.map(v => (
            <button key={v.slug} onClick={() => setVenue(v.slug)}
              className={`px-2 py-1 rounded text-[8px] font-display font-bold tracking-wider border transition-colors ${
                venueSlug === v.slug
                  ? 'border-[#FF1E42]/50 bg-[#FF1E42]/15 text-[#FF1E42]'
                  : 'border-white/[0.08] text-white/35 hover:text-white/60'}`}>
              {v.name.includes('Atlanta') ? 'ATL' : 'JEK'}
            </button>
          ))}
        </div>

        {w.offline ? (
          <div className="flex items-center gap-1.5 px-2 py-1 rounded border border-[#FF1E42]/40 bg-[#FF1E42]/10">
            <AlertTriangle className="w-3 h-3 text-[#FF1E42]" />
            <span className="text-[9px] font-display font-bold tracking-widest text-[#FF1E42]">WEATHER OFFLINE</span>
          </div>
        ) : (
          <>
            {cell('AIR', w.ambientTemp == null ? '—' : `${t(w.ambientTemp)}${tempUnit}`,
                  riskColor, spreadLabel('temp_c') ? `model range ${spreadLabel('temp_c')}°C · src ${w.dataSource}` : `src ${w.dataSource}`)}
            {cell('TRACK', w.trackTemp == null ? '—'
                  : `${t(w.trackTemp)}${tempUnit}${w.trackTempSource === 'manual_ir' ? ' IR' : ' est'}`,
                  w.trackTempSource === 'manual_ir' ? '#FFD166' : riskColor)}
            {cell('FEELS', w.feelsLikeC == null ? '—' : `${t(w.feelsLikeC)}${tempUnit}`, '#9aa4b8')}
            {cell('RAIN 60m', w.rainProbability == null ? '—'
                  : w.rainCall?.next_60min != null
                    ? (w.rainCall.next_60min ? 'YES' : 'no')
                    : `${Math.round(w.rainProbability)}%`,
                  w.rainCall?.next_60min ? '#FF1E42' : '#10B981')}
            {cell('WIND', `${wspd(w.windSpeed)} ${windUnit} ${dirText(w.windDirection)}`, '#9aa4b8',
                  spreadLabel('wind_kmh') ? `model range ${spreadLabel('wind_kmh')} km/h` : undefined)}
            {cell('GUST', `${wspd(w.windGust)} ${windUnit}`, '#9aa4b8')}
            {cell('HUMID', w.humidity == null ? '—' : `${Math.round(w.humidity)}%`, '#9aa4b8')}
            {cell('DEWPT', w.dewPointC == null ? '—' : `${t(w.dewPointC)}${tempUnit}`, '#9aa4b8')}
            {cell('GRIP', w.gripCoefficient == null ? '—' : `${Math.round(w.gripCoefficient * 100)}%`, gripColor)}
            {cell('RISK', riskLevel, riskColor)}
          </>
        )}

        {/* Staleness + source */}
        <div className="ml-auto flex items-center gap-2 text-[8px] font-mono">
          {w.manualOverride?.active && (
            <span className="px-1.5 py-0.5 rounded border border-[#FFD166]/40 bg-[#FFD166]/10 text-[#FFD166] tracking-wider">
              MANUAL {w.manualOverride.expires_in_min}m
            </span>
          )}
          {w.alertsMeta?.status === 'unavailable' && (
            <span className="px-1.5 py-0.5 rounded border border-[#FFB300]/50 bg-[#FFB300]/15 text-[#FFB300] tracking-wider"
              title="NWS alert feed unreachable — alert status UNKNOWN, not clear">
              ALERTS ?
            </span>
          )}
          {w.alertsMeta?.status === 'stale' && (
            <span className="px-1.5 py-0.5 rounded border border-[#FFB300]/40 bg-[#FFB300]/10 text-[#FFB300] tracking-wider"
              title={`Showing last-good alerts, age ${ageLabel(w.alertsMeta.age_seconds)}`}>
              ALERTS STALE
            </span>
          )}
          {(w.alerts?.length > 0) && w.alertsMeta?.status !== 'unavailable' && (
            <span className="px-1.5 py-0.5 rounded border border-[#FFB300]/40 bg-[#FFB300]/10 text-[#FFB300] tracking-wider flex items-center gap-1">
              <AlertTriangle className="w-2.5 h-2.5" />{w.alerts.length} NWS
            </span>
          )}
          {w.lightning && w.lightning.level !== 'LOW' && w.lightning.level !== 'UNKNOWN' && (
            <span className="px-1.5 py-0.5 rounded border border-[#FF1E42]/40 bg-[#FF1E42]/10 text-[#FF1E42] tracking-wider flex items-center gap-1">
              <Zap className="w-2.5 h-2.5" />{w.lightning.level}
            </span>
          )}
          <span style={{ color: ageColor }} title={w.source === 'none' ? 'No data' : `source: ${w.source}`}>
            {w.offline ? 'OFFLINE' : w.manualOverride?.active ? 'MANUAL' : w.stale ? `STALE ${ageLabel(w.ageSeconds)}` : w.ageSeconds != null ? `LIVE ${ageLabel(w.ageSeconds)}` : 'NO DATA'}
          </span>
          <button onClick={() => setUnits({ temp: units.temp === 'C' ? 'F' : 'C', wind: units.wind === 'kmh' ? 'mph' : 'kmh' })}
            className="px-1.5 py-0.5 rounded border border-white/[0.08] text-white/40 hover:text-white/70 tracking-wider">
            {units.temp}/{units.wind === 'kmh' ? 'kmh' : 'mph'}
          </button>
          <button onClick={() => setOpen(o => !o)} className="text-white/30 hover:text-white/60 p-0.5">
            {open ? <ChevronUp className="w-3.5 h-3.5" /> : <ChevronDown className="w-3.5 h-3.5" />}
          </button>
        </div>
      </div>

      {/* Expanded detail panel */}
      {open && (
        <div className="px-3 pb-3 grid grid-cols-2 md:grid-cols-4 gap-2">
          {/* Rain call detail */}
          <div className="rounded border border-white/[0.06] bg-white/[0.02] p-2.5">
            <div className="text-[8px] font-mono text-white/30 tracking-widest uppercase mb-1.5 flex items-center gap-1">
              <CloudRain className="w-3 h-3" /> Rain Next 60 min
            </div>
            <div className="text-lg font-display font-black" style={{ color: w.rainCall?.next_60min ? '#FF1E42' : '#10B981' }}>
              {w.rainCall?.next_60min == null ? '—' : w.rainCall.next_60min ? 'RAIN LIKELY' : 'DRY'}
            </div>
            <div className="text-[9px] font-mono text-white/40 mt-0.5">
              {w.rainVotes ? `${w.rainVotes} models agreeing` : ''}
              {w.rainCall?.votes ? ` · vote ${w.rainCall.votes}` : ''}
              {rainConf !== 'NONE' && ` · ${rainConf} conf`}
              {w.rainCall?.eta_min != null && ` · ETA ~${w.rainCall.eta_min}m`}
              {w.nowcastEtaMin != null && ` · now ~${w.nowcastEtaMin}m`}
              {w.dryWindowMin != null && w.dryWindowMin > 0 && ` · dry ≥${w.dryWindowMin}m`}
            </div>
            {/* 15-min nowcast strip (3 h, starts NOW) then hourly */}
            {w.min15Strip?.length > 0 && (
              <div className="flex gap-px mt-2 h-4 items-end" title="15-min precipitation probability, next 3h">
                {w.min15Strip.map((s, i) => (
                  <div key={i} className="flex-1 rounded-sm"
                    style={{ height: `${Math.max(8, (s.prob_pct || 0) * 0.32)}px`,
                             background: (s.prob_pct || 0) >= 50 ? '#FF1E42' : (s.prob_pct || 0) >= 25 ? '#FFB300' : 'rgba(255,255,255,0.12)' }}
                    title={`${s.time}: ${s.prob_pct ?? '—'}%`} />
                ))}
              </div>
            )}
            {w.hourlyRainProb && (
              <div className="flex gap-px mt-1 h-4 items-end" title="Hourly precipitation probability, next 24h from now">
                {w.hourlyRainProb.slice(0, 12).map((p, i) => (
                  <div key={i} className="flex-1 rounded-sm"
                    style={{ height: `${Math.max(8, (p || 0) * 0.32)}px`,
                             background: (p || 0) >= 50 ? '#FF1E42' : (p || 0) >= 25 ? '#FFB300' : 'rgba(255,255,255,0.12)' }}
                    title={`H+${i}: ${p ?? '—'}%`} />
                ))}
              </div>
            )}
          </div>

          {/* Wind + pressure */}
          <div className="rounded border border-white/[0.06] bg-white/[0.02] p-2.5">
            <div className="text-[8px] font-mono text-white/30 tracking-widest uppercase mb-1.5 flex items-center gap-1">
              <Wind className="w-3 h-3" /> Wind & Pressure
            </div>
            <div className="text-lg font-display font-black text-white/80">
              {wspd(w.windSpeed)} {windUnit} <span className="text-white/40 text-xs">{dirText(w.windDirection)} FROM</span>
            </div>
            <div className="text-[9px] font-mono text-white/40 mt-0.5">
              gust {wspd(w.windGust)} · {w.pressureHpa != null ? `${w.pressureHpa.toFixed(0)} hPa` : '—'}
            </div>
            {wc && venue?.heading_deg != null && (() => {
              const f = units.wind === 'mph' ? 0.621371 : 1;
              const wu = units.wind === 'mph' ? 'mph' : 'km/h';
              return (
                <div className="text-[9px] font-mono mt-1" style={{ color: Math.abs(wc.headwind) > 8 ? '#FFB300' : '#10B981' }}>
                  head {wc.headwind > 0 ? '+' : ''}{(wc.headwind * f).toFixed(1)} · cross {wc.crosswind > 0 ? '+' : ''}{(wc.crosswind * f).toFixed(1)} {wu}
                </div>
              );
            })()}
          </div>

          {/* Confidence + obs */}
          <div className="rounded border border-white/[0.06] bg-white/[0.02] p-2.5">
            <div className="text-[8px] font-mono text-white/30 tracking-widest uppercase mb-1.5 flex items-center gap-1">
              <Eye className="w-3 h-3" /> Confidence & Obs
            </div>
            <div className="text-[9px] font-mono text-white/40 mt-0.5" title="model agreement (spread across models)">
              src: {w.dataSource} · age {ageLabel(w.ageSeconds)}
            </div>
            <div className="flex flex-col gap-0.5 text-[9px] font-mono mt-1.5">
              {['temp_c', 'rain_prob_pct', 'wind_kmh'].map(k => (
                <span key={k} style={{ color: CONF_COLOR[w.confidence?.[k]] || '#666' }} title={confReason(k)}>
                  {k === 'temp_c' ? 'TEMP' : k === 'rain_prob_pct' ? 'RAIN' : 'WIND'}:{' '}
                  {confReason(k)}
                </span>
              ))}
            </div>
            {w.obs ? (
              <div className="text-[9px] font-mono text-white/40 mt-1.5">
                obs[{w.obs.station}{w.obs.station_source === 'station' ? '·PWS' : ''}]: {w.obs.temp_c}°C
                {w.obs.delta_temp_c != null && (
                  <span style={{ color: Math.abs(w.obs.delta_temp_c) > 3 ? '#FFB300' : '#10B981' }}>
                    {' '}Δ{w.obs.delta_temp_c > 0 ? '+' : ''}{w.obs.delta_temp_c}°C
                  </span>
                )}
                {w.obs.obs_time && ` · ${fmtTime(w.obs.obs_time)}`}
              </div>
            ) : <div className="text-[9px] font-mono text-white/25 mt-1.5">no station obs</div>}
            {w.modelWeights && Object.keys(w.modelWeights).length > 0 && (
              <div className="text-[8px] font-mono text-white/25 mt-1">
                trusted: {Object.entries(w.modelWeights).sort((a, b) => b[1] - a[1])[0]?.[0]}
              </div>
            )}
          </div>

          {/* Alerts + lightning + radar */}
          <div className="rounded border border-white/[0.06] bg-white/[0.02] p-2.5">
            <div className="text-[8px] font-mono text-white/30 tracking-widest uppercase mb-1.5 flex items-center gap-1">
              <AlertTriangle className="w-3 h-3" /> Alerts & Radar
            </div>
            <div className="text-[9px] font-mono mt-1.5">
              {w.alertsMeta?.status === 'unavailable' && !w.alerts?.length && (
                <span className="text-[#FFB300]">alert status UNKNOWN (NWS unreachable)</span>
              )}
              {w.alertsMeta?.status === 'stale' && (
                <span className="text-[#FFB300]">stale alerts (age {ageLabel(w.alertsMeta.age_seconds)})</span>
              )}
              {w.alerts?.length ? w.alerts.slice(0, 3).map((a, i) => (
                <div key={i} className="text-[9px] font-mono text-[#FFB300] truncate" title={a.headline}>
                  {a.event}{a.expires ? ` → ${fmtTime(a.expires)}` : ''}
                </div>
              )) : (w.alertsMeta?.status === 'ok' || w.alertsMeta?.status === 'none') && (
                <span className="text-[#10B981]">no active NWS alerts</span>
              )}
            </div>
            {w.lightning && (
              <div className="text-[9px] font-mono mt-1" style={{ color: ['LOW'].includes(w.lightning.level) ? '#10B981' : '#FF1E42' }}>
                lightning(proxy): {w.lightning.level}
              </div>
            )}
            <div className="text-[9px] font-mono text-white/30 mt-1 flex items-center gap-1">
              <Radar className="w-3 h-3" />
              {w.radar?.status === 'tiles_only' ? `NEXRAD tiles · ${w.radar.sites?.join('/')}` : 'radar unavailable'}
            </div>
          </div>
        </div>
      )}

      {/* Venue note */}
      {venue?.notes && (
        <div className="px-3 pb-1.5 text-[8px] font-mono text-white/25 italic">{venue.notes}</div>
      )}
    </div>
  );
}
