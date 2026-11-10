-- Rollback for 2026-11-09_weather_engine.sql
BEGIN;

DROP POLICY IF EXISTS "venues_select_all" ON public.venues;
DROP POLICY IF EXISTS "weather_current_select_all" ON public.weather_current;
DROP POLICY IF EXISTS "weather_current_select_anon" ON public.weather_current;
DROP POLICY IF EXISTS "weather_history_select_all" ON public.weather_history;
DROP POLICY IF EXISTS "weather_manual_select_all" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_manual_select_anon" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_manual_insert_anon" ON public.weather_manual;
DROP POLICY IF EXISTS "weather_model_weights_select_all" ON public.weather_model_weights;

DO $$
DECLARE
    t TEXT;
BEGIN
    FOREACH t IN ARRAY ARRAY['weather_current','weather_history','weather_manual','venues']
    LOOP
        IF EXISTS (
            SELECT 1 FROM pg_publication_tables
            WHERE pubname = 'supabase_realtime'
            AND schemaname = 'public'
            AND tablename = t
        ) THEN
            EXECUTE format('ALTER PUBLICATION supabase_realtime DROP TABLE public.%I', t);
        END IF;
    END LOOP;
END $$;

DROP TABLE IF EXISTS public.weather_model_weights;
DROP TABLE IF EXISTS public.weather_manual;
DROP TABLE IF EXISTS public.weather_history;
DROP TABLE IF EXISTS public.weather_current;
DROP TABLE IF EXISTS public.venues;
DROP FUNCTION IF EXISTS public.cleanup_weather_history_older_than(INT);

NOTIFY pgrst, 'reload schema';

COMMIT;
