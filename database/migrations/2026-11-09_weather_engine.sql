-- ============================================================================
-- JC-APEX WEATHER ENGINE MIGRATION (two venues, multi-model, radar, alerts)
-- Date: 2026-11-09
--
-- Tables:
--   venues               - configurable venue registry (lat/lon/elev/heading)
--   weather_current      - latest per-venue snapshot (JSONB payload) from gateway
--   weather_history      - per-cycle forecast+obs archive for bias correction
--   weather_manual       - crew manual observations (override ~20 min)
--   weather_model_weights- rolling per-model error weights
--
-- Rollback: 2026-11-09_weather_engine_rollback.sql
-- Idempotent: safe to re-run.
-- ============================================================================

BEGIN;

-- ---------------------------------------------------------------- venues ----
CREATE TABLE IF NOT EXISTS public.venues (
    slug          TEXT PRIMARY KEY,
    name          TEXT NOT NULL,
    lat           DOUBLE PRECISION NOT NULL,
    lon           DOUBLE PRECISION NOT NULL,
    elevation_m   DOUBLE PRECISION,
    heading_deg   DOUBLE PRECISION,          -- track heading for wind decomposition
    timezone      TEXT NOT NULL DEFAULT 'America/New_York',
    radar_sites   JSONB NOT NULL DEFAULT '[]',
    obs_stations  JSONB NOT NULL DEFAULT '[]',
    notes         TEXT,
    active        BOOLEAN NOT NULL DEFAULT TRUE,
    created_at    TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

ALTER TABLE public.venues ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS "venues_select_all" ON public.venues;
CREATE POLICY "venues_select_all" ON public.venues
    FOR SELECT TO anon, authenticated USING (true);
-- No anon writes: venue config is managed by service_role/migrations only.

-- TODO(race-day): confirm exact paddock coordinates before the event.
-- Values below are approximate venue-center pins.
INSERT INTO public.venues (slug, name, lat, lon, elevation_m, heading_deg, timezone, radar_sites, obs_stations, notes) VALUES
('road_atlanta', 'Michelin Raceway Road Atlanta', 34.149, -83.818, 300, NULL, 'America/New_York',
 '["KFFC"]', '[]',
 'Pop-up convective storms; weight HRRR/radar heavily.'),
('jekyll_island', 'Jekyll Island', 31.07, -81.42, 5, NULL, 'America/New_York',
 '["KJAX","KCLX"]', '[]',
 'Coastal fog, sea-breeze shifts, high humidity; watch visibility + dewpoint spread.')
ON CONFLICT (slug) DO NOTHING;

-- ------------------------------------------------------- weather_current ----
CREATE TABLE IF NOT EXISTS public.weather_current (
    venue_slug    TEXT PRIMARY KEY REFERENCES public.venues(slug) ON DELETE CASCADE,
    payload       JSONB NOT NULL DEFAULT '{}'::jsonb,
    source        TEXT NOT NULL DEFAULT 'none',
    stale         BOOLEAN NOT NULL DEFAULT FALSE,
    offline       BOOLEAN NOT NULL DEFAULT FALSE,
    age_seconds   DOUBLE PRECISION,
    fetched_at    TIMESTAMPTZ,
    updated_at    TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

ALTER TABLE public.weather_current ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS "weather_current_select_all" ON public.weather_current;
DROP POLICY IF EXISTS "weather_current_select_anon" ON public.weather_current;
CREATE POLICY "weather_current_select_anon" ON public.weather_current
    FOR SELECT TO anon, authenticated USING (true);
-- Writes: gateway only (service_role bypasses RLS).

INSERT INTO public.weather_current (venue_slug, source, offline, stale)
SELECT slug, 'none', TRUE, TRUE FROM public.venues
ON CONFLICT (venue_slug) DO NOTHING;

-- -------------------------------------------------------- weather_history ----
CREATE TABLE IF NOT EXISTS public.weather_history (
    id           BIGSERIAL PRIMARY KEY,
    venue_slug   TEXT NOT NULL REFERENCES public.venues(slug) ON DELETE CASCADE,
    models       JSONB NOT NULL DEFAULT '{}'::jsonb,   -- per-model current values
    consensus    JSONB NOT NULL DEFAULT '{}'::jsonb,   -- weighted/blended values
    confidence   JSONB NOT NULL DEFAULT '{}'::jsonb,   -- agreement metrics
    obs          JSONB,                                 -- nearest-station obs + deltas
    manual       JSONB,                                 -- active manual override if any
    rain_eta_min INTEGER,
    created_at   TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_weather_history_venue_time
    ON public.weather_history(venue_slug, created_at DESC);

ALTER TABLE public.weather_history ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS "weather_history_select_all" ON public.weather_history;
CREATE POLICY "weather_history_select_all" ON public.weather_history
    FOR SELECT TO anon, authenticated USING (true);
-- No anon writes.

-- --------------------------------------------------------- weather_manual ----
CREATE TABLE IF NOT EXISTS public.weather_manual (
    id           BIGSERIAL PRIMARY KEY,
    venue_slug   TEXT NOT NULL REFERENCES public.venues(slug) ON DELETE CASCADE,
    air_temp_c   DOUBLE PRECISION,
    track_temp_c DOUBLE PRECISION,
    track_state  TEXT,                 -- dry | damp | wet | drying
    note         TEXT,
    source       TEXT NOT NULL DEFAULT 'manual',
    created_by   TEXT,
    created_at   TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_weather_manual_venue_time
    ON public.weather_manual(venue_slug, created_at DESC);

ALTER TABLE public.weather_manual ENABLE ROW LEVEL SECURITY;
-- RESIDUAL RISK: no Supabase Auth exists, so INSERT cannot be truly role-scoped.
-- Mitigation: app only exposes entry on pit/command screens; rows carry
-- created_by for audit. True restriction needs Supabase Auth (post-race).
DROP POLICY IF EXISTS "weather_manual_select_all" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_manual_insert_anon" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_manual_select_anon" ON public.weather_manual;
CREATE POLICY "weather_manual_select_anon" ON public.weather_manual
    FOR SELECT TO anon, authenticated USING (true);
CREATE POLICY "weather_manual_insert_anon" ON public.weather_manual
    FOR INSERT TO anon, authenticated WITH CHECK (source = 'manual');
-- No UPDATE/DELETE for anon.

-- --------------------------------------------------- model weight table -----
CREATE TABLE IF NOT EXISTS public.weather_model_weights (
    venue_slug   TEXT NOT NULL REFERENCES public.venues(slug) ON DELETE CASCADE,
    model        TEXT NOT NULL,
    weight       DOUBLE PRECISION NOT NULL DEFAULT 1.0,
    mae_7d       DOUBLE PRECISION,
    samples      INTEGER NOT NULL DEFAULT 0,
    updated_at   TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY (venue_slug, model)
);

ALTER TABLE public.weather_model_weights ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS "weather_model_weights_select_all" ON public.weather_model_weights;
CREATE POLICY "weather_model_weights_select_all" ON public.weather_model_weights
    FOR SELECT TO anon, authenticated USING (true);

-- ---------------------------------------------------------- realtime ---------
DO $$
DECLARE
    t TEXT;
BEGIN
    FOREACH t IN ARRAY ARRAY['weather_current','weather_history','weather_manual','venues']
    LOOP
        IF NOT EXISTS (
            SELECT 1 FROM pg_publication_tables
            WHERE pubname = 'supabase_realtime'
            AND schemaname = 'public'
            AND tablename = t
        ) THEN
            EXECUTE format('ALTER PUBLICATION supabase_realtime ADD TABLE public.%I', t);
        END IF;
    END LOOP;
END $$;

-- ------------------------------------------- retention helper (manual use) ---
CREATE OR REPLACE FUNCTION public.cleanup_weather_history_older_than(p_days INT DEFAULT 14)
RETURNS BIGINT
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = public
AS $$
DECLARE
    deleted_count BIGINT;
BEGIN
    DELETE FROM public.weather_history
    WHERE created_at < NOW() - (p_days || ' days')::INTERVAL;
    GET DIAGNOSTICS deleted_count = ROW_COUNT;
    RETURN deleted_count;
END;
$$;

REVOKE ALL ON FUNCTION public.cleanup_weather_history_older_than(INT) FROM PUBLIC;
GRANT EXECUTE ON FUNCTION public.cleanup_weather_history_older_than(INT) TO service_role;

NOTIFY pgrst, 'reload schema';

COMMIT;
