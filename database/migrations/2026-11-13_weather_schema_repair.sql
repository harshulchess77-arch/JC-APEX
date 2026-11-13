-- ============================================================================
-- JC-APEX WEATHER SCHEMA REPAIR
-- Date: 2026-11-13
--
-- The live database drifted from 2026-11-09_weather_engine.sql: weather_current
-- was created before the migration (CREATE TABLE IF NOT EXISTS skipped it, so
-- the `source` column was never added) and weather_history / weather_manual /
-- weather_model_weights were never created. persist() upserts failed silently,
-- leaving weather_current empty -> frontend weather panel showed nothing.
--
-- This migration is idempotent and safe to re-run. It only ADDS missing
-- columns/tables/policies; it never drops or alters existing data.
-- Rollback: not needed (additive only). To revert, drop the new tables.
-- ============================================================================

BEGIN;

-- ------------------------------------------------- race_flags.active_mode ----
-- Persists pit strategy mode so drivers receive it via polling even when
-- Realtime broadcast is unavailable.
ALTER TABLE public.race_flags
    ADD COLUMN IF NOT EXISTS active_mode TEXT NOT NULL DEFAULT 'BALANCED';

-- ------------------------------------------------- weather_current.source ----
ALTER TABLE public.weather_current
    ADD COLUMN IF NOT EXISTS source TEXT NOT NULL DEFAULT 'none';

-- -------------------------------------------------------- weather_history ----
CREATE TABLE IF NOT EXISTS public.weather_history (
    id           BIGSERIAL PRIMARY KEY,
    venue_slug   TEXT NOT NULL REFERENCES public.venues(slug) ON DELETE CASCADE,
    models       JSONB NOT NULL DEFAULT '{}'::jsonb,
    consensus    JSONB NOT NULL DEFAULT '{}'::jsonb,
    confidence   JSONB NOT NULL DEFAULT '{}'::jsonb,
    obs          JSONB,
    manual       JSONB,
    rain_eta_min INTEGER,
    created_at   TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_weather_history_venue_time
    ON public.weather_history(venue_slug, created_at DESC);

ALTER TABLE public.weather_history ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS "weather_history_select_all" ON public.weather_history;
CREATE POLICY "weather_history_select_all" ON public.weather_history
    FOR SELECT TO anon, authenticated USING (true);

-- --------------------------------------------------------- weather_manual ----
CREATE TABLE IF NOT EXISTS public.weather_manual (
    id           BIGSERIAL PRIMARY KEY,
    venue_slug   TEXT NOT NULL REFERENCES public.venues(slug) ON DELETE CASCADE,
    air_temp_c   DOUBLE PRECISION,
    track_temp_c DOUBLE PRECISION,
    track_state  TEXT,
    note         TEXT,
    source       TEXT NOT NULL DEFAULT 'manual',
    created_by   TEXT,
    created_at   TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_weather_manual_venue_time
    ON public.weather_manual(venue_slug, created_at DESC);

ALTER TABLE public.weather_manual ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS "weather_manual_select_all" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_manual_insert_anon" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_manual_select_anon" ON public.weather_manual;
CREATE POLICY "weather_manual_select_anon" ON public.weather_manual
    FOR SELECT TO anon, authenticated USING (true);
CREATE POLICY "weather_manual_insert_anon" ON public.weather_manual
    FOR INSERT TO anon, authenticated WITH CHECK (source = 'manual');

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

NOTIFY pgrst, 'reload schema';

COMMIT;
