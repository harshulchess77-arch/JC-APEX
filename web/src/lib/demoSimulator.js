/**
 * JC-APEX DEMO SIMULATOR — synthetic race data for the public /demo route.
 * NEVER touches Supabase writes or real credentials. Pure local simulation.
 */

export const SCENARIOS = {
  green: {
    label: 'GREEN FLAG RUN',
    targetSpeed: 42, lapTarget: 78, rain: 0, commsEvery: 9,
    notes: 'Clean racing, energy management focus',
  },
  attack: {
    label: 'ATTACK MODE',
    targetSpeed: 47, lapTarget: 74, rain: 0, commsEvery: 6,
    notes: 'Overtake attempt, higher energy draw',
  },
  safety: {
    label: 'SAFETY CAR',
    targetSpeed: 22, lapTarget: 95, rain: 10, commsEvery: 5,
    notes: 'Pace car deployed, conserve energy',
  },
  rain: {
    label: 'RAIN ARRIVES',
    targetSpeed: 34, lapTarget: 88, rain: 75, commsEvery: 4,
    notes: 'Wet track, switching to wets, lift-and-coast',
  },
  pit: {
    label: 'PIT STRATEGY CALL',
    targetSpeed: 30, lapTarget: 90, rain: 20, commsEvery: 4,
    notes: 'Box this lap, tire change + fuel',
  },
};

const COMMS_POOL = {
  green: [
    'Box box box — you are looking good, stay out.',
    'Sector 2 is yours, carry more speed onto the back straight.',
    'Energy at 62%, plan is holding. Nice and smooth.',
    'Blue flags ahead, let the faster car through.',
  ],
  attack: [
    'Car ahead is nervous — send it into T3.',
    'Draft detected, pull alongside on the back straight.',
    'Commit to the move, I have your gap covered.',
  ],
  safety: [
    'Safety car pace, no overtaking. Conserve everything.',
    'Yellow flags sector 2, stay calm and cool the tires.',
    'Pace car is controlling the field, gap is stable.',
  ],
  rain: [
    'Rain is arriving — switch to wets this lap.',
    'Track is dampening fast, lift and coast into the corners.',
    'Wipers on, visibility dropping. Follow the car ahead.',
  ],
  pit: [
    'Box box box — pit this lap, tires are fading.',
    'Fuel target is 8 liters, we have the margin.',
    'Crew is ready, two-stop confirmed. Bring it in clean.',
  ],
};

const ORACLE_POOL = {
  green: [
    { cat: 'ENERGY', pri: 'MEDIUM', msg: 'Energy reserve healthy. Consider +2% pace in sector 3.' },
    { cat: 'STRATEGY', pri: 'LOW', msg: 'Current stint on plan. No action required.' },
  ],
  attack: [
    { cat: 'ENERGY', pri: 'HIGH', msg: 'Attack drawing 8% more energy. Cap at 3 laps or pit earlier.' },
    { cat: 'STRATEGY', pri: 'MEDIUM', msg: 'Overtake window open for ~2 laps. Commit now.' },
  ],
  safety: [
    { cat: 'SAFETY', pri: 'HIGH', msg: 'Safety car deployed. Minimize energy use, protect tires.' },
    { cat: 'STRATEGY', pri: 'MEDIUM', msg: 'Under safety car, track position is king. Stay out.' },
  ],
  rain: [
    { cat: 'WEATHER', pri: 'CRITICAL', msg: 'Rain probability rising above 70%. Wet tires mandatory.' },
    { cat: 'SAFETY', pri: 'HIGH', msg: 'Grip coefficient dropping. Increase following distance 2s.' },
    { cat: 'ENERGY', pri: 'MEDIUM', msg: 'Wet pace uses 12% less energy. Use it to rebuild margin.' },
  ],
  pit: [
    { cat: 'STRATEGY', pri: 'CRITICAL', msg: 'Pit window confirmed this lap. Execute clean stop.' },
    { cat: 'ENERGY', pri: 'LOW', msg: 'Fuel save mode active. Short shift points recommended.' },
  ],
};

export function createDemoRace() {
  return {
    t: 0,
    running: true,
    speedMult: 1,
    scenario: 'green',
    // telemetry state
    speed: 0, voltage: 55.2, amps: 0, watts: 0, wh: 12.4,
    temp: 34.5, eff: 87, soc: 78,
    lap: 4, lapStartT: 0, lastLap: 0, bestLap: null,
    sector: 1, pos: 3, gapAhead: 1.8, gapBehind: 2.4,
    tireDeg: 22, fuelL: 6.8, trackState: 'dry',
    history: [],          // {t, speed, volts, amps, wh, lap}
    comms: [],
    incidents: [],
    oracle: [],
    flags: { green: true, yellow: false, safetyCar: false, rain: false },
    _nextComms: 4,
    _nextOracle: 8,
    _commsIdx: 0,
  };
}

export function stepDemo(r, dtMs) {
  if (!r.running) return r;
  const dt = (dtMs / 1000) * r.speedMult;
  r.t += dt;
  const sc = SCENARIOS[r.scenario];

  // speed: accelerate toward target with noise
  const target = sc.targetSpeed * (0.92 + 0.16 * Math.sin(r.t * 0.11) + 0.05 * Math.sin(r.t * 0.53));
  r.speed += (target - r.speed) * Math.min(1, dt * 0.8);
  r.speed = Math.max(0, r.speed + (Math.random() - 0.5) * 1.5);

  // electrical: amps follows speed^2-ish + regen on lift
  const lift = Math.sin(r.t * 0.31) > 0.92 ? -0.4 : 1;
  const ampsTarget = 8 + (r.speed / 50) * 42 * lift + (Math.random() - 0.5) * 3;
  r.amps += (ampsTarget - r.amps) * Math.min(1, dt * 2.5);
  if (r.amps < 0) r.amps = Math.abs(r.amps) * 0.3; // regen capped
  r.voltage = 55.4 - r.amps * 0.012 - (r.scenario === 'pit' ? 0.4 : 0) + (Math.random() - 0.5) * 0.05;
  r.watts = r.voltage * r.amps;
  r.wh += (r.watts * dt) / 3600; // Wh = W * s / 3600
  r.wh = Math.round(r.wh * 10) / 10;
  r.temp = 34 + r.amps * 0.05 + (Math.random() - 0.5) * 0.4;
  r.eff = Math.min(94, 82 + Math.sin(r.t * 0.07) * 6 + (Math.random() - 0.5) * 2);
  r.soc = Math.max(5, r.soc - (r.watts / 3600) * dt * 0.02);
  r.tireDeg = Math.min(100, r.tireDeg + dt * (r.speed > 40 ? 0.12 : 0.05) * (r.scenario === 'rain' ? 0.5 : 1));
  r.fuelL = Math.max(0.5, r.fuelL - (r.amps / 60) * dt * 0.004);

  // laps: oval ~ speed-dependent lap time
  const lapTime = sc.lapTarget / Math.max(10, r.speed) * 100 + 55 + (Math.random() - 0.5) * 2;
  if (r.t - r.lapStartT >= lapTime) {
    const lt = r.t - r.lapStartT;
    r.lastLap = lt;
    const isBest = !r.bestLap || lt < r.bestLap;
    if (isBest) r.bestLap = lt;
    r.lap += 1;
    r.lapStartT = r.t;
    r.incidents.push({ t: r.t, text: `Lap ${r.lap} — ${lt.toFixed(2)}s${isBest ? ' ★ BEST' : ''}` });
    if (r.incidents.length > 30) r.incidents.shift();
    // pit scenario: fuel/tire reset on pit lap
    if (r.scenario === 'pit' && r.lap % 6 === 0) {
      r.fuelL = 8.0; r.tireDeg = 8;
      r.incidents.push({ t: r.t, text: 'PIT STOP COMPLETE — fresh tires, +8L fuel' });
    }
  }
  r.sector = Math.floor(((r.t - r.lapStartT) / Math.max(1, lapTime)) * 3) % 3 + 1;

  // positions drift
  r.pos = Math.max(1, Math.min(6, r.pos + (Math.random() > 0.985 ? (Math.random() > 0.5 ? -1 : 1) : 0)));
  r.gapAhead = Math.max(0.4, r.gapAhead + (Math.random() - 0.5) * 0.15);
  r.gapBehind = Math.max(0.4, r.gapBehind + (Math.random() - 0.5) * 0.15);

  // flags from scenario
  r.flags = {
    green: r.scenario === 'green' || r.scenario === 'attack',
    yellow: r.scenario === 'safety',
    safetyCar: r.scenario === 'safety',
    rain: r.scenario === 'rain' || sc.rain > 30,
  };
  r.trackState = r.scenario === 'rain' ? 'wet' : r.scenario === 'safety' ? 'damp' : 'dry';

  // comms
  if (r.t >= r._nextComms) {
    r._nextComms = r.t + sc.commsEvery * (0.7 + Math.random() * 0.6);
    const pool = COMMS_POOL[r.scenario];
    r.comms.push({
      t: r.t, from: 'PIT',
      text: pool[r._commsIdx++ % pool.length],
      ack: Math.random() > 0.25,
    });
    if (r.comms.length > 40) r.comms.shift();
  }

  // oracle recs
  if (r.t >= r._nextOracle) {
    r._nextOracle = r.t + 12 + Math.random() * 8;
    const pool = ORACLE_POOL[r.scenario];
    const rec = pool[Math.floor(Math.random() * pool.length)];
    r.oracle.push({ t: r.t, ...rec });
    if (r.oracle.length > 15) r.oracle.shift();
  }

  // history (cap 240 pts ~ 48s at 5Hz)
  r.history.push({ t: r.t, speed: +r.speed.toFixed(1), volts: +r.voltage.toFixed(2),
                   amps: +r.amps.toFixed(1), wh: r.wh, lap: r.lap });
  if (r.history.length > 240) r.history.shift();
  return r;
}

export function setScenario(r, key) {
  if (!SCENARIOS[key]) return r;
  r.scenario = key;
  r.incidents.push({ t: r.t, text: `SCENARIO: ${SCENARIOS[key].label}` });
  return r;
}
