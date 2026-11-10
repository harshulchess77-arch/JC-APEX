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
    const poll = setInterval(fetchAll, 30000);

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

  const weather = {
    // legacy shape consumed by useAIOracle / AIOraclePanel
    ambientTemp: cons.temp_c ?? 25.0,
    trackTemp: cons.track_temp_est_c ?? cons.temp_c ?? 25.0,
    trackTempSource: cons.track_temp_source || 'estimate',
    trackTempRange: cons.track_temp_range_c || null,
    trackState: cons.track_state || null,
    rainProbability: (raw.rain_call?.next_60min != null
      ? (raw.rain_call.next_60min ? 65 : (cons.rain_prob_pct ?? 15))
      : (cons.rain_prob_pct ?? 15)),
    rainfallIntensity: cons.precip_mm ?? 0,
    windSpeed: cons.wind_kmh ?? 8.5,
    windGust: cons.wind_gust_kmh ?? null,
    windDirection: cons.wind_dir_deg ?? 0,
    pressureHpa: cons.pressure_hpa ?? null,
    dewPointC: cons.dewpoint_c ?? null,
    feelsLikeC: cons.apparent_c ?? null,
    humidity: cons.rh_pct ?? 65,
    cloudCover: cons.cloud_pct ?? 30,
    visibilityM: cons.visibility_m ?? null,
    gripCoefficient: 1.0, // computed below via helper at call time
    cape: cons.cape ?? null,
    liftedIndex: cons.lifted_index ?? null,
    // engine extras
    rainCall: raw.rain_call || null,
    hourlyRainProb: raw.hourly_rain_prob || null,
    confidence: raw.confidence || {},
    alerts: raw.alerts || [],
    lightning: raw.lightning || null,
    radar: raw.radar || null,
    obs: raw.obs || null,
    manualOverride: raw.manual_override || null,
    modelWeights: raw.model_weights || {},
    models: raw.models || {},
    source: meta.source || raw.source || 'none',
    lastUpdated: fetchedAt ? new Date(fetchedAt).getTime() : Date.now(),
    ageSeconds,
    stale: Boolean(stale),
    offline: Boolean(offline),
  };

  const updateWeather = useCallback(() => setRefreshTick(t => t + 1), []);

  const calculateGripCoefficient = useCallback((trackTemp, rainProb, humidity) => {
    let grip = 1.0;
    if (rainProb > 60) grip -= 0.35;
    else if (rainProb > 30) grip -= 0.15;
    if (trackTemp < 20) grip -= 0.1;
    else if (trackTemp > 45) grip -= 0.05;
    if (humidity > 80) grip -= 0.05;
    return Math.max(0.4, Math.min(1.0, grip));
  }, []);

  // keep computed grip in sync
  weather.gripCoefficient = calculateGripCoefficient(
    weather.trackTemp, weather.rainProbability, weather.humidity);

  const getWeatherRiskLevel = useCallback(() => {
    const { rainProbability, trackTemp, windSpeed } = weather;
    if (rainProbability > 70 || trackTemp > 50 || windSpeed > 25) return 'CRITICAL';
    if (rainProbability > 40 || trackTemp > 45 || windSpeed > 18) return 'HIGH';
    if (rainProbability > 20 || trackTemp > 40 || windSpeed > 12) return 'MODERATE';
    return 'OPTIMAL';
  }, [weather]);

  const getEnergyAdjustmentFactor = useCallback(() => {
    const { ambientTemp, trackTemp, gripCoefficient } = weather;
    let factor = 1.0;
    if (ambientTemp > 35) factor += 0.15;
    else if (ambientTemp < 15) factor += 0.1;
    if (trackTemp > 45) factor += 0.1;
    if (gripCoefficient < 0.7) factor += 0.2;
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
