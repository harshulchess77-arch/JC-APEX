import React, { createContext, useContext, useState, useEffect, useCallback, useRef } from 'react';
import { supabase } from '@/lib/supabaseClient';
import { logger } from '@/utils/logger';

const WeatherContext = createContext(null);

const FALLBACK_VENUES = [
  { slug: 'road_atlanta', name: 'Michelin Raceway Road Atlanta', lat: 34.149, lon: -83.818, timezone: 'America/New_York', notes: '' },
  { slug: 'jekyll_island', name: 'Jekyll Island', lat: 31.07, lon: -81.42, timezone: 'America/New_York', notes: '' },
];

const LS_VENUE = 'jc_apex_weather_venue';
const LS_UNITS = 'jc_apex_weather_units';

function useUnits() {
  const [units, setUnitsState] = useState(() => {
    try { return JSON.parse(localStorage.getItem(LS_UNITS)) || { temp: 'C', wind: 'kmh', pressure: 'hPa' }; }
    catch { return { temp: 'C', wind: 'kmh', pressure: 'hPa' }; }
  });
  const setUnits = useCallback((patch) => {
    setUnitsState(prev => {
      const next = { ...prev, ...patch };
      try { localStorage.setItem(LS_UNITS, JSON.stringify(next)); } catch {}
      return next;
    });
  }, []);
  return [units, setUnits];
}

export function WeatherProvider({ children }) {
  const [venues, setVenues] = useState(FALLBACK_VENUES);
  const [venueSlug, setVenueSlugState] = useState(() => localStorage.getItem(LS_VENUE) || 'road_atlanta');
  const [units, setUnits] = useUnits();

  // Raw per-venue payloads keyed by slug
  const [payloads, setPayloads] = useState({});
  const channelRef = useRef(null);

  const setVenue = useCallback((slug) => {
    setVenueSlugState(slug);
    try { localStorage.setItem(LS_VENUE, slug); } catch {}
  }, []);

  // ---- load venue registry ----
  useEffect(() => {
    let cancelled = false;
    (async () => {
      try {
        const { data, error } = await supabase
          .from('venues').select('*').eq('active', true).order('slug');
        if (!cancelled && !error && Array.isArray(data) && data.length) {
          setVenues(data.map(v => ({
            slug: v.slug, name: v.name, lat: v.lat, lon: v.lon,
            elevation_m: v.elevation_m, heading_deg: v.heading_deg,
            timezone: v.timezone, notes: v.notes,
          })));
        }
      } catch (e) {
        if (process.env.NODE_ENV === 'development') logger.warn('[Weather] venues fetch failed, using fallback:', e?.message);
      }
    })();
    return () => { cancelled = true; };
  }, []);

  // ---- subscribe + poll weather_current ----
  const [refreshTick, setRefreshTick] = useState(0);
  useEffect(() => {
    let mounted = true;

    const applyRow = (row) => {
      if (!mounted || !row?.venue_slug) return;
      setPayloads(prev => ({ ...prev, [row.venue_slug]: { ...(row.payload || {}), _meta: row } }));
    };

    const fetchAll = async () => {
      try {
        const { data, error } = await supabase
          .from('weather_current').select('venue_slug,payload,stale,offline,age_seconds,fetched_at,updated_at');
        if (!mounted || error || !Array.isArray(data)) return;
        data.forEach(r => setPayloads(prev => ({
          ...prev,
          [r.venue_slug]: { ...(r.payload || {}), _meta: r },
        })));
      } catch { /* offline state handled by staleness */ }
    };

    fetchAll();
    const poll = setInterval(() => { if (!document.hidden) fetchAll(); }, 30000);

    // Realtime: unique channel name, removeChannel cleanup (learned lifecycle rules)
    const chName = `weather_current_${Date.now()}`;
    try {
      const ch = supabase.channel(chName)
        .on('postgres_changes',
          { event: '*', schema: 'public', table: 'weather_current' },
          (payload) => applyRow(payload.new))
        .subscribe();
      channelRef.current = ch;
    } catch (e) {
      if (process.env.NODE_ENV === 'development') logger.warn('[Weather] realtime subscribe failed:', e?.message);
    }

    return () => {
      mounted = false;
      clearInterval(poll);
      try { if (channelRef.current) supabase.removeChannel(channelRef.current); } catch {}
    };
  }, [refreshTick]);

  // ---- derived weather object for selected venue ----
  const venue = venues.find(v => v.slug === venueSlug) || venues[0] || FALLBACK_VENUES[0];
  const raw = payloads[venue.slug] || {};
  const meta = raw._meta || {};
  const cons = raw.consensus || {};

  const fetchedAt = meta.fetched_at || raw.fetched_at;
  const ageSeconds = meta.age_seconds != null
    ? meta.age_seconds
    : (fetchedAt ? (Date.now() - new Date(fetchedAt).getTime()) / 1000 : null);
  const stale = meta.stale ?? (ageSeconds != null && ageSeconds > 120);
  const offline = meta.offline ?? (ageSeconds != null && ageSeconds > 300) ?? !fetchedAt;

  // Never fabricate weather values: missing data stays null and renders
  // as "--" with an age/source badge. gripCoefficient is computed below
  // only when real inputs exist.
  const weather = {
    // legacy shape consumed by useAIOracle / AIOraclePanel
    ambientTemp: cons.temp_c ?? null,
    trackTemp: cons.track_temp_est_c ?? cons.temp_c ?? null,
    trackTempSource: cons.track_temp_source || null,
    trackTempRange: cons.track_temp_range_c || null,
    trackState: cons.track_state || null,
    rainProbability: cons.rain_prob_60_pct ?? cons.rain_prob_pct ?? null,
    rainfallIntensity: cons.precip_mm ?? null,
    windSpeed: cons.wind_kmh ?? null,
    windGust: cons.wind_gust_kmh ?? null,
    windDirection: cons.wind_dir_deg ?? null,
    pressureHpa: cons.pressure_hpa ?? null,
    dewPointC: cons.dewpoint_c ?? null,
    feelsLikeC: cons.apparent_c ?? null,
    humidity: cons.rh_pct ?? null,
    cloudCover: cons.cloud_pct ?? null,
    visibilityM: cons.visibility_m ?? null,
    gripCoefficient: null, // computed below via helper at call time
    cape: cons.cape ?? null,
    liftedIndex: cons.lifted_index ?? null,
    // engine extras
    rainCall: raw.rain_call || null,
    rainVotes: cons.rain_votes || null,
    nowcastEtaMin: raw.rain_call?.nowcast_eta_min ?? null,
    nowcastProb60: raw.rain_call?.nowcast_prob_60max ?? null,
    dryWindowMin: raw.rain_call?.nowcast_dry_window_min ?? null,
    min15Strip: raw.min15_strip || null,
    hourlyRainProb: raw.hourly_rain_prob || null,
    confidence: raw.confidence || {},
    spread: raw.spread || {},
    dataSource: cons.ambient_override ? 'manual'
      : (raw.station_obs ? 'station' : raw.obs ? 'model+obs' : 'model'),
    alerts: raw.alerts || [],
    alertsMeta: raw.alerts_meta || null,
    lightning: raw.lightning || null,
    radar: raw.radar || null,
    obs: raw.obs || null,
    manualOverride: raw.manual_override || null,
    modelWeights: raw.model_weights || {},
    models: raw.models || {},
    source: meta.source || raw.source || 'none',
    lastUpdated: fetchedAt ? new Date(fetchedAt).getTime() : null,
    ageSeconds,
    stale: Boolean(stale),
    offline: Boolean(offline),
  };

  const updateWeather = useCallback(() => setRefreshTick(t => t + 1), []);

  const calculateGripCoefficient = useCallback((trackTemp, rainProb, humidity) => {
    // Insufficient data -> null (UI shows "--"), never a fake 1.0/100%.
    if (rainProb == null && trackTemp == null) return null;
    let grip = 1.0;
    if (rainProb != null) {
      if (rainProb > 60) grip -= 0.35;
      else if (rainProb > 30) grip -= 0.15;
    }
    if (trackTemp != null) {
      if (trackTemp < 20) grip -= 0.1;
      else if (trackTemp > 45) grip -= 0.05;
    }
    if (humidity != null && humidity > 80) grip -= 0.05;
    return Math.max(0.4, Math.min(1.0, grip));
  }, []);

  // keep computed grip in sync
  weather.gripCoefficient = calculateGripCoefficient(
    weather.trackTemp, weather.rainProbability, weather.humidity);

  const getWeatherRiskLevel = useCallback(() => {
    const { rainProbability, trackTemp, windSpeed, offline } = weather;
    if (offline) return 'NO DATA';
    const hasData = [rainProbability, trackTemp, windSpeed]
      .some(v => v != null);
    if (!hasData) return 'NO DATA';
    if ((rainProbability ?? 0) > 70 || (trackTemp ?? 0) > 50 || (windSpeed ?? 0) > 25) return 'CRITICAL';
    if ((rainProbability ?? 0) > 40 || (trackTemp ?? 0) > 45 || (windSpeed ?? 0) > 18) return 'HIGH';
    if ((rainProbability ?? 0) > 20 || (trackTemp ?? 0) > 40 || (windSpeed ?? 0) > 12) return 'MODERATE';
    return 'OPTIMAL';
  }, [weather]);

  const getEnergyAdjustmentFactor = useCallback(() => {
    const { ambientTemp, trackTemp, gripCoefficient } = weather;
    if (ambientTemp == null && trackTemp == null && gripCoefficient == null) {
      return 1.0; // neutral only when literally no weather data exists
    }
    let factor = 1.0;
    if (ambientTemp != null) {
      if (ambientTemp > 35) factor += 0.15;
      else if (ambientTemp < 15) factor += 0.1;
    }
    if (trackTemp != null && trackTemp > 45) factor += 0.1;
    if (gripCoefficient != null && gripCoefficient < 0.7) factor += 0.2;
    return Math.min(1.5, Math.max(0.8, factor));
  }, [weather]);

  const value = {
    weather, forecast: [], venues, venue, venueSlug, setVenue,
    units, setUnits,
    updateWeather, calculateGripCoefficient,
    getWeatherRiskLevel, getEnergyAdjustmentFactor,
  };

  return <WeatherContext.Provider value={value}>{children}</WeatherContext.Provider>;
}

export function useWeather() {
  const ctx = useContext(WeatherContext);
  if (!ctx) throw new Error('useWeather must be used within WeatherProvider');
  return ctx;
}
