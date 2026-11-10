-- ============================================================================
-- JC-APEX RLS HARDENING - ROLLBACK
-- Restores the EXACT policies that existed before
-- 2026-11-09_rls_hardening.sql (as defined in database/master.sql).
-- Run this ENTIRE file in the Supabase SQL Editor to revert.
-- ============================================================================

BEGIN;

-- ---------------------------------------------------------------------------
-- telemetry_logs (original: anon+authenticated INSERT and SELECT)
-- ---------------------------------------------------------------------------
DROP POLICY IF EXISTS "telemetry_logs_select_anon" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_insert" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_select" ON public.telemetry_logs;

CREATE POLICY "telemetry_logs_allow_insert" ON public.telemetry_logs
    FOR INSERT TO anon, authenticated WITH CHECK (true);
CREATE POLICY "telemetry_logs_allow_select" ON public.telemetry_logs
    FOR SELECT TO anon, authenticated USING (true);

-- ---------------------------------------------------------------------------
-- commands (original: INSERT service_role, SELECT anon+authenticated;
-- NO update/delete policies - driver ACK updates were silently failing)
-- ---------------------------------------------------------------------------
DROP POLICY IF EXISTS "commands_select_all" ON public.commands;
DROP POLICY IF EXISTS "commands_insert_anon" ON public.commands;
DROP POLICY IF EXISTS "commands_update_anon" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_insert" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_select" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_update" ON public.commands;

CREATE POLICY "commands_allow_insert" ON public.commands
    FOR INSERT TO service_role WITH CHECK (true);
CREATE POLICY "commands_allow_select" ON public.commands
    FOR SELECT TO anon, authenticated USING (true);

-- ---------------------------------------------------------------------------
-- race_flags (original: UPDATE service_role, SELECT anon+authenticated;
-- pit flag-change updates as anon were silently failing)
-- ---------------------------------------------------------------------------
DROP POLICY IF EXISTS "race_flags_select_all" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_update_anon" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_allow_update" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_allow_select" ON public.race_flags;

CREATE POLICY "race_flags_allow_update" ON public.race_flags
    FOR UPDATE TO service_role WITH CHECK (true);
CREATE POLICY "race_flags_allow_select" ON public.race_flags
    FOR SELECT TO anon, authenticated USING (true);

-- ---------------------------------------------------------------------------
-- ai_recommendations (original: authenticated-only CRUD, NO anon access)
-- ---------------------------------------------------------------------------
DROP POLICY IF EXISTS "ai_recommendations_select_anon" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_select" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_insert" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_update" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_delete" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can view ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can insert ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can update ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can delete ai_recommendations" ON public.ai_recommendations;

CREATE POLICY "Authenticated users can view ai_recommendations"
  ON public.ai_recommendations FOR SELECT TO authenticated USING (true);
CREATE POLICY "Authenticated users can insert ai_recommendations"
  ON public.ai_recommendations FOR INSERT TO authenticated WITH CHECK (true);
CREATE POLICY "Authenticated users can update ai_recommendations"
  ON public.ai_recommendations FOR UPDATE TO authenticated USING (true);
CREATE POLICY "Authenticated users can delete ai_recommendations"
  ON public.ai_recommendations FOR DELETE TO authenticated USING (true);

-- ---------------------------------------------------------------------------
-- oracle_recommendations (original: SELECT anon+authenticated,
-- INSERT/UPDATE/DELETE authenticated only)
-- ---------------------------------------------------------------------------
DROP POLICY IF EXISTS "oracle_recommendations_select_anon" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_select" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_insert" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_update" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_delete" ON public.oracle_recommendations;

CREATE POLICY "oracle_recommendations_allow_select" ON public.oracle_recommendations
    FOR SELECT TO anon, authenticated USING (true);
CREATE POLICY "oracle_recommendations_allow_insert" ON public.oracle_recommendations
    FOR INSERT TO authenticated WITH CHECK (true);
CREATE POLICY "oracle_recommendations_allow_update" ON public.oracle_recommendations
    FOR UPDATE TO authenticated USING (true);
CREATE POLICY "oracle_recommendations_allow_delete" ON public.oracle_recommendations
    FOR DELETE TO authenticated USING (true);

-- ---------------------------------------------------------------------------
-- race_commands (original: SELECT anon+authenticated,
-- INSERT/UPDATE authenticated only)
-- ---------------------------------------------------------------------------
DROP POLICY IF EXISTS "race_commands_select_anon" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_select" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_insert" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_update" ON public.race_commands;

CREATE POLICY "race_commands_allow_select" ON public.race_commands
    FOR SELECT TO anon, authenticated USING (true);
CREATE POLICY "race_commands_allow_insert" ON public.race_commands
    FOR INSERT TO authenticated WITH CHECK (true);
CREATE POLICY "race_commands_allow_update" ON public.race_commands
    FOR UPDATE TO authenticated USING (true);

COMMIT;
