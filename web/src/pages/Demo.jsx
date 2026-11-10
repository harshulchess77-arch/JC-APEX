import React, { useEffect, useRef, useState } from 'react';
import { Play, Pause, Maximize2, Minimize2, Flag, CloudRain, AlertTriangle, Radio, BarChart3, LayoutGrid, ChevronRight } from 'lucide-react';
import { createDemoRace, stepDemo, setScenario, SCENARIOS } from '@/lib/demoSimulator';
import { useWeather } from '@/lib/WeatherContext';
import WeatherStrip from '@/components/pit/WeatherStrip';

const TABS = [
  { id: 'dash', label: 'TELEMETRY', icon: BarChart3 },
  { id: 'strategy', label: 'STRATEGY', icon: LayoutGrid },
  { id: 'comms', label: 'COMMS', icon: Radio },
  { id: 'incidents', label: 'INCIDENTS', icon: AlertTriangle },
];

function Sparkline({ data, field, color, h = 56 }) {
  if (!data || data.length < 2) return null;
  const vals = data.map(d => d[field]);
  const min = Math.min(...vals), max = Math.max(...vals);
  const span = max - min || 1;
  const pts = data.map((d, i) =>
    `${(i / (data.length - 1)) * 100},${h - ((d[field] - min) / span) * (h - 4) - 2}`).join(' ');
  return (
    <svg viewBox={`0 0 100 ${h}`} preserveAspectRatio="none" className="w-full" style={{ height: h }}>
      <polyline points={pts} fill="none" stroke={color} strokeWidth="1.5" vectorEffect="non-scaling-stroke" />
    </svg>
  );
}

const Gauge = ({ label, value, unit, color = '#fff', sub }) => (
  <div className="rounded border border-white/[0.08] bg-white/[0.03] p-3">
    <div className="text-[8px] font-mono text-white/30 tracking-widest uppercase mb-1">{label}</div>
    <div className="text-2xl font-display font-black" style={{ color }}>{value}<span className="text-xs text-white/40 ml-1">{unit}</span></div>
    {sub && <div className="text-[9px] font-mono text-white/30 mt-0.5">{sub}</div>}
  </div>
);

export default function Demo() {
  const raceRef = useRef(createDemoRace());
  const [, force] = useState(0);
  const [tab, setTab] = useState('dash');
  const [present, setPresent] = useState(false);
  const { weather } = useWeather();
  const rotateRef = useRef(null);

  useEffect(() => {
    const id = setInterval(() => {
      stepDemo(raceRef.current, 200);
      force(x => x + 1);
    }, 200);
    return () => clearInterval(id);
  }, []);

  // presentation auto-rotate every 12s
  useEffect(() => {
    if (!present) { clearInterval(rotateRef.current); return; }
    rotateRef.current = setInterval(() => {
      setTab(t => TABS[(TABS.findIndex(x => x.id === t) + 1) % TABS.length].id);
    }, 12000);
    return () => clearInterval(rotateRef.current);
  }, [present]);

  const togglePresent = () => {
    if (document.fullscreenElement) document.exitFullscreen?.();
    else document.documentElement.requestFullscreen?.().catch(() => {});
  };

  useEffect(() => {
    const onFs = () => setPresent(!!document.fullscreenElement);
    document.addEventListener('fullscreenchange', onFs);
    return () => document.removeEventListener('fullscreenchange', onFs);
  }, []);

  const r = raceRef.current;
  const sc = SCENARIOS[r.scenario];
  const battColor = r.voltage > 54 ? '#10B981' : r.voltage > 50 ? '#FFB300' : '#FF1E42';

  return (
    <div className="min-h-screen bg-[#08090C] text-white flex flex-col">
      {/* DEMO banner */}
      <div className="flex-shrink-0 flex items-center justify-between px-4 py-1.5 bg-[#FFB300]/15 border-b border-[#FFB300]/30">
        <div className="flex items-center gap-2">
          <Flag className="w-3.5 h-3.5 text-[#FFB300]" />
          <span className="text-[10px] font-display font-black tracking-[0.25em] text-[#FFB300]">DEMO DATA — SIMULATED RACE · JC APEX v0.3.0</span>
        </div>
        <div className="flex items-center gap-2">
          {Object.keys(SCENARIOS).map(k => (
            <button key={k} onClick={() => setScenario(raceRef.current, k)}
              className={`px-2 py-0.5 rounded text-[8px] font-display font-bold tracking-wider border transition-colors ${
                r.scenario === k ? 'border-[#FFB300] bg-[#FFB300]/20 text-[#FFB300]' : 'border-white/10 text-white/40 hover:text-white/70'}`}>
              {SCENARIOS[k].label}
            </button>
          ))}
        </div>
      </div>

      {/* Controls */}
      <div className="flex-shrink-0 flex items-center gap-2 px-4 py-2 border-b border-white/[0.06] bg-[#101217]">
        <button onClick={() => { r.running = !r.running; force(x => x + 1); }}
          className="flex items-center gap-1.5 px-3 py-1.5 rounded bg-primary text-white text-[10px] font-display font-bold tracking-wider hover:bg-primary/80">
          {r.running ? <Pause className="w-3.5 h-3.5" /> : <Play className="w-3.5 h-3.5" />}
          {r.running ? 'PAUSE' : 'PLAY'}
        </button>
        {[1, 4, 8].map(s => (
          <button key={s} onClick={() => { r.speedMult = s; force(x => x + 1); }}
            className={`px-2.5 py-1.5 rounded text-[10px] font-mono border ${r.speedMult === s ? 'border-primary/50 bg-primary/15 text-primary' : 'border-white/10 text-white/40'}`}>
            {s}x
          </button>
        ))}
        <button onClick={togglePresent}
          className="ml-auto flex items-center gap-1.5 px-3 py-1.5 rounded border border-white/10 text-white/50 text-[10px] font-mono hover:text-white/80">
          {present ? <Minimize2 className="w-3.5 h-3.5" /> : <Maximize2 className="w-3.5 h-3.5" />}
          {present ? 'EXIT PRESENT' : 'PRESENT'}
        </button>
        <span className="text-[9px] font-mono text-white/25 hidden md:block">{sc.notes}</span>
      </div>

      {/* Weather strip (live venue data when available) */}
      <WeatherStrip />

      {/* Flag state */}
      <div className="flex-shrink-0 flex items-center gap-3 px-4 py-1.5 text-[9px] font-mono">
        {r.flags.green && <span className="text-[#10B981]">🟢 GREEN</span>}
        {r.flags.yellow && <span className="text-[#FFB300]">🟡 YELLOW</span>}
        {r.flags.safetyCar && <span className="text-[#FF1E42]">🚗 SAFETY CAR</span>}
        {r.flags.rain && <span className="text-[#60A5FA] flex items-center gap-1"><CloudRain className="w-3 h-3" /> WET TRACK</span>}
        <span className="text-white/30 ml-auto">Lap {r.lap} · P{r.pos} · Gap +{r.gapAhead.toFixed(1)}s/-{r.gapBehind.toFixed(1)}s · Sector {r.sector}</span>
      </div>

      {/* Tabs */}
      {!present && (
        <div className="flex-shrink-0 flex gap-1 px-4 pt-2">
          {TABS.map(t => (
            <button key={t.id} onClick={() => setTab(t.id)}
              className={`flex items-center gap-1.5 px-3 py-1.5 rounded-t text-[9px] font-display font-bold tracking-widest ${
                tab === t.id ? 'bg-white/[0.06] text-white' : 'text-white/30 hover:text-white/60'}`}>
              <t.icon className="w-3 h-3" />{t.label}
            </button>
          ))}
        </div>
      )}

      {/* Content */}
      <div className="flex-1 overflow-y-auto p-4">
        {(present || tab === 'dash') && (
          <div className="grid grid-cols-2 md:grid-cols-4 gap-3 mb-4">
            <Gauge label="Speed" value={r.speed.toFixed(0)} unit="km/h" color="#FF1E42" sub={`target ${SCENARIOS[r.scenario].targetSpeed} km/h`} />
            <Gauge label="Pack Voltage" value={r.voltage.toFixed(1)} unit="V" color={battColor} sub="48V tractive pack" />
            <Gauge label="Current" value={r.amps.toFixed(1)} unit="A" color="#FFD166" sub={`${r.watts.toFixed(0)} W draw`} />
            <Gauge label="Energy Used" value={r.wh.toFixed(1)} unit="Wh" color="#10B981" sub={`SOC ${r.soc.toFixed(0)}%`} />
            <Gauge label="Battery Temp" value={r.temp.toFixed(1)} unit="°C" color={r.temp > 50 ? '#FF1E42' : '#9aa4b8'} />
            <Gauge label="Efficiency" value={r.eff.toFixed(0)} unit="%" color="#10B981" />
            <Gauge label="Tire Deg" value={r.tireDeg.toFixed(0)} unit="%" color={r.tireDeg > 70 ? '#FF1E42' : r.tireDeg > 40 ? '#FFB300' : '#10B981'} />
            <Gauge label="Fuel" value={r.fuelL.toFixed(1)} unit="L" color={r.fuelL < 2 ? '#FF1E42' : '#9aa4b8'} />
          </div>
        )}

        {(present || tab === 'dash') && (
          <div className="grid grid-cols-1 md:grid-cols-2 gap-3">
            {[
              { label: 'SPEED', field: 'speed', color: '#FF1E42' },
              { label: 'PACK VOLTAGE', field: 'volts', color: '#10B981' },
              { label: 'CURRENT', field: 'amps', color: '#FFD166' },
              { label: 'ENERGY (Wh)', field: 'wh', color: '#60A5FA' },
            ].map(s => (
              <div key={s.field} className="rounded border border-white/[0.06] bg-white/[0.02] p-3">
                <div className="text-[8px] font-mono text-white/30 tracking-widest mb-1">{s.label}</div>
                <Sparkline data={r.history} field={s.field} color={s.color} />
              </div>
            ))}
          </div>
        )}

        {(present || tab === 'strategy') && (
          <div className="space-y-2 max-w-3xl">
            <div className="text-[9px] font-mono text-white/30 tracking-widest uppercase mb-2">AI STRATEGY BOARD — SIMULATED</div>
            {['CRITICAL', 'HIGH', 'MEDIUM', 'LOW'].map(pri => {
              const items = r.oracle.filter(o => o.pri === pri);
              if (!items.length) return null;
              const col = { CRITICAL: '#FF1E42', HIGH: '#FFB300', MEDIUM: '#60A5FA', LOW: '#10B981' }[pri];
              return (
                <div key={pri} className="rounded border border-white/[0.06] bg-white/[0.02] p-3">
                  <div className="text-[8px] font-mono tracking-widest mb-2" style={{ color: col }}>{pri}</div>
                  {items.slice(-3).reverse().map((o, i) => (
                    <div key={i} className="flex items-start gap-2 py-1 border-t border-white/[0.04] first:border-0">
                      <span className="text-[8px] font-mono text-white/25 w-10 flex-shrink-0">{o.cat}</span>
                      <span className="text-[11px] font-mono text-white/70">{o.msg}</span>
                    </div>
                  ))}
                </div>
              );
            })}
            {!r.oracle.length && <div className="text-white/30 font-mono text-xs">Waiting for oracle output…</div>}
          </div>
        )}

        {(present || tab === 'comms') && (
          <div className="max-w-2xl space-y-2">
            <div className="text-[9px] font-mono text-white/30 tracking-widest uppercase mb-2">PIT-TO-DRIVER COMMS — SIMULATED</div>
            {[...r.comms].reverse().map((m, i) => (
              <div key={i} className={`rounded border p-2.5 ${m.ack ? 'border-[#10B981]/25 bg-[#10B981]/5' : 'border-[#FFB300]/25 bg-[#FFB300]/5'}`}>
                <div className="flex items-center gap-2 text-[8px] font-mono text-white/30 mb-1">
                  <Radio className="w-3 h-3" /> {m.from} · T+{m.t.toFixed(0)}s
                  {m.ack ? <span className="text-[#10B981]">✓ ACK</span> : <span className="text-[#FFB300]">pending</span>}
                </div>
                <div className="text-xs font-mono text-white/80">{m.text}</div>
              </div>
            ))}
          </div>
        )}

        {(present || tab === 'incidents') && (
          <div className="max-w-2xl">
            <div className="text-[9px] font-mono text-white/30 tracking-widest uppercase mb-2">LAP LOG & INCIDENTS — SIMULATED</div>
            <div className="rounded border border-white/[0.06] bg-white/[0.02]">
              {r.incidents.slice(-15).reverse().map((inc, i) => (
                <div key={i} className="flex items-center gap-3 px-3 py-1.5 border-t border-white/[0.04] first:border-0 text-[11px] font-mono">
                  <span className="text-white/25 w-16">T+{inc.t.toFixed(0)}s</span>
                  <span className="text-white/70">{inc.text}</span>
                  {inc.text.includes('BEST') && <span className="text-[#FFD166]">★</span>}
                </div>
              ))}
            </div>
            <div className="grid grid-cols-3 gap-2 mt-3">
              <div className="rounded border border-white/[0.06] p-3 text-center">
                <div className="text-xl font-display font-black text-[#FF1E42]">{r.bestLap ? r.bestLap.toFixed(2) : '—'}</div>
                <div className="text-[8px] font-mono text-white/30">BEST LAP (s)</div>
              </div>
              <div className="rounded border border-white/[0.06] p-3 text-center">
                <div className="text-xl font-display font-black text-white/80">{r.lastLap ? r.lastLap.toFixed(2) : '—'}</div>
                <div className="text-[8px] font-mono text-white/30">LAST LAP (s)</div>
              </div>
              <div className="rounded border border-white/[0.06] p-3 text-center">
                <div className="text-xl font-display font-black text-white/80">P{r.pos}</div>
                <div className="text-[8px] font-mono text-white/30">POSITION</div>
              </div>
            </div>
          </div>
        )}
      </div>

      {/* Footer */}
      <div className="flex-shrink-0 px-4 py-1.5 border-t border-white/[0.06] bg-[#101217] flex items-center justify-between text-[8px] font-mono text-white/25">
        <span>JC APEX DEMO · simulated telemetry · weather{'{'}live when online{'}'}</span>
        <span className="flex items-center gap-1"><ChevronRight className="w-3 h-3" /> <a href="/login" className="text-primary/70 hover:text-primary">Enter real system →</a></span>
      </div>
    </div>
  );
}
