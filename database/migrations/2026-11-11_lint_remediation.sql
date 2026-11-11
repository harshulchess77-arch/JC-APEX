-- ============================================================================
-- JC-APEX LINT REMEDIATION MIGRATION
-- Date: 2026-11-11
-- Purpose: Resolve Supabase database-linter findings on the live project:
--
--   auth_rls_initplan (0003)       - wrap auth.*()/current_setting() calls in
--                                    RLS policy expressions with (select ...)
--                                    so they are evaluated once per query,
--                                    not once per row.
--   function_search_path_mutable   - pin search_path on public functions.
--   rls_policy_always_true (0024)  - drop legacy permissive *_allow_* write
--                                    policies left over from pre-hardening
--                                    schema versions, then ensure the
--                                    intended hardened policies exist.
--   *_security_definer_executable - revoke EXECUTE on rls_auto_enable() from
--   (0028/0029)                      anon/authenticated/PUBLIC.
--
-- Idempotent: safe to re-run. Every statement is guarded or uses IF EXISTS /
-- OR REPLACE / DROP-then-CREATE. Does NOT touch firmware, gateway, or web
-- runtime behavior.
--
-- Section 2 intentionally mirrors database/migrations/2026-11-09_rls_hardening.sql
-- because the linter output proves that hardening was never applied to this
-- database (the legacy allow_* write policies are still live).
--
-- NOT fixable in SQL (do manually):
--   - auth_leaked_password_protection: enable in Supabase Dashboard ->
--     Authentication -> password security (HaveIBeenPwned check).
--   - unused_index (INFO): expected on small/fresh databases; pg_stat_user_
--     indexes only counts scans since stats reset. Keep the indexes.
-- ============================================================================

BEGIN;

-- ============================================================================
-- 1. auth_rls_initplan: rewrite every public RLS policy whose USING /
--    WITH CHECK expression calls auth.*() or current_setting() per-row.
--    Recreates the policy with the call wrapped in (select ...), which
--    Postgres evaluates once as an initplan. Preserves policy name, table,
--    PERMISSIVE/RESTRICTIVE, command, roles, USING and WITH CHECK.
-- ============================================================================
DO $$
DECLARE
    r         record;
    new_qual  text;
    new_check text;
    role_list text;
BEGIN
    FOR r IN
        SELECT schemaname, tablename, policyname, permissive, roles, cmd,
               qual, with_check
        FROM pg_policies
        WHERE schemaname = 'public'
          AND (COALESCE(qual, '') || ' ' || COALESCE(with_check, ''))
              ~* 'auth\.(role|uid|jwt|email|phone)\s*\(|current_setting\s*\('
    LOOP
        -- Wrap bare calls: auth.role() -> (select auth.role()), etc.
        -- current_setting('x') -> (select current_setting('x')).
        -- On re-run an already-wrapped call becomes (select (select auth.x()))
        -- which is still valid and remains linter-clean.
        new_qual := r.qual;
        IF new_qual IS NOT NULL THEN
            new_qual := regexp_replace(new_qual,
                '(auth\.(role|uid|jwt|email|phone)\s*\(\s*\))',
                '(select \1)', 'g');
            new_qual := regexp_replace(new_qual,
                '(current_setting\s*\([^()]*\))',
                '(select \1)', 'g');
        END IF;

        new_check := r.with_check;
        IF new_check IS NOT NULL THEN
            new_check := regexp_replace(new_check,
                '(auth\.(role|uid|jwt|email|phone)\s*\(\s*\))',
                '(select \1)', 'g');
            new_check := regexp_replace(new_check,
                '(current_setting\s*\([^()]*\))',
                '(select \1)', 'g');
        END IF;

        SELECT string_agg(
                   CASE WHEN x = 'public' THEN 'PUBLIC' ELSE quote_ident(x) END,
                   ', ' ORDER BY x)
        INTO role_list
        FROM unnest(r.roles) AS x;

        EXECUTE format('DROP POLICY %I ON %I.%I',
                       r.policyname, r.schemaname, r.tablename);
        EXECUTE format(
            'CREATE POLICY %I ON %I.%I AS %s FOR %s TO %s%s%s',
            r.policyname, r.schemaname, r.tablename,
            r.permissive, r.cmd, role_list,
            CASE WHEN new_qual  IS NOT NULL THEN ' USING ('      || new_qual  || ')' ELSE '' END,
            CASE WHEN new_check IS NOT NULL THEN ' WITH CHECK (' || new_check || ')' ELSE '' END
        );
        RAISE NOTICE 'initplan-fixed: %.% policy %',
                     r.schemaname, r.tablename, r.policyname;
    END LOOP;
END $$;

-- ============================================================================
-- 2. rls_policy_always_true: apply the hardened policy set. Mirrors
--    2026-11-09_rls_hardening.sql exactly, plus drops for race_telemetry_logs
--    anon-write policies flagged by the linter.
-- ============================================================================

-- 2a. telemetry_logs: SELECT for readers, NO anon writes (service_role bypasses)
DROP POLICY IF EXISTS "telemetry_logs_allow_all" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_insert" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_select" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_update" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_delete" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_insert_anon" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_insert_service" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_select_all" ON public.telemetry_logs;
DROP POLICY IF EXISTS "public_allow_anon_insert" ON public.telemetry_logs;
DROP POLICY IF EXISTS "public_allow_anon_read" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_select_anon" ON public.telemetry_logs;

CREATE POLICY "telemetry_logs_select_anon" ON public.telemetry_logs
    FOR SELECT TO anon, authenticated USING (true);

-- 2b. commands: anon writes REQUIRED (pit->driver comms, no Supabase Auth)
DROP POLICY IF EXISTS "commands_allow_all" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_insert" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_select" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_update" ON public.commands;
DROP POLICY IF EXISTS "commands_allow_delete" ON public.commands;
DROP POLICY IF EXISTS "commands_select_all" ON public.commands;
DROP POLICY IF EXISTS "commands_insert_anon" ON public.commands;
DROP POLICY IF EXISTS "commands_update_anon" ON public.commands;

CREATE POLICY "commands_select_all" ON public.commands
    FOR SELECT TO anon, authenticated USING (true);
CREATE POLICY "commands_insert_anon" ON public.commands
    FOR INSERT TO anon, authenticated WITH CHECK (true);
CREATE POLICY "commands_update_anon" ON public.commands
    FOR UPDATE TO anon, authenticated USING (true) WITH CHECK (true);

-- 2c. race_flags: anon SELECT+UPDATE REQUIRED (broadcastFlagChange from pit UI)
DROP POLICY IF EXISTS "race_flags_allow_all" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_allow_update" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_allow_select" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_select_all" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_update_anon" ON public.race_flags;

CREATE POLICY "race_flags_select_all" ON public.race_flags
    FOR SELECT TO anon, authenticated USING (true);
CREATE POLICY "race_flags_update_anon" ON public.race_flags
    FOR UPDATE TO anon, authenticated USING (true) WITH CHECK (true);

-- 2d. ai_recommendations: gateway writes (service_role), web reads (anon)
DROP POLICY IF EXISTS "ai_recommendations_allow_all" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_insert" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_select" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_update" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_allow_delete" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can view ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can insert ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can update ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "Authenticated users can delete ai_recommendations" ON public.ai_recommendations;
DROP POLICY IF EXISTS "ai_recommendations_select_anon" ON public.ai_recommendations;

CREATE POLICY "ai_recommendations_select_anon" ON public.ai_recommendations
    FOR SELECT TO anon, authenticated USING (true);

-- 2e. oracle_recommendations: web SELECT only; writes via service_role only
DROP POLICY IF EXISTS "oracle_recommendations_allow_all" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_insert" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_select" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_update" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_delete" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_select_anon" ON public.oracle_recommendations;

CREATE POLICY "oracle_recommendations_select_anon" ON public.oracle_recommendations
    FOR SELECT TO anon, authenticated USING (true);

-- 2f. race_commands: UNUSED by application code - SELECT only
DROP POLICY IF EXISTS "race_commands_allow_all" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_insert" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_select" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_update" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_delete" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_select_anon" ON public.race_commands;

CREATE POLICY "race_commands_select_anon" ON public.race_commands
    FOR SELECT TO anon, authenticated USING (true);

-- 2g. race_telemetry_logs: legacy table; linter flagged anon INSERT WITH
--     CHECK (true). No application code writes this table, so remove anon
--     writes; keep the SELECT read policy for the dashboard. Guarded because
--     the table does not exist on fresh JCAPEX deploys.
DO $$
BEGIN
    IF to_regclass('public.race_telemetry_logs') IS NOT NULL THEN
        EXECUTE 'DROP POLICY IF EXISTS "allow_anon_insert" ON public.race_telemetry_logs';
        EXECUTE 'DROP POLICY IF EXISTS "Allow anon insert and select" ON public.race_telemetry_logs';
        EXECUTE 'DROP POLICY IF EXISTS "race_telemetry_logs_allow_insert" ON public.race_telemetry_logs';
        EXECUTE 'DROP POLICY IF EXISTS "race_telemetry_logs_allow_all" ON public.race_telemetry_logs';
    END IF;
END $$;

-- ============================================================================
-- 3. function_search_path_mutable: pin search_path = public on the flagged
--    functions. ALTER FUNCTION ... SET works without knowing each function's
--    argument list and is a no-op when the function is absent.
-- ============================================================================
DO $$
DECLARE
    f record;
BEGIN
    FOR f IN
        SELECT p.oid::regprocedure AS sig
        FROM pg_proc p
        JOIN pg_namespace n ON n.oid = p.pronamespace
        WHERE n.nspname = 'public'
          AND p.proname IN (
              'update_updated_at_column',
              'calculate_session_metrics',
              'cleanup_old_telemetry'
          )
    LOOP
        EXECUTE format('ALTER FUNCTION %s SET search_path = public', f.sig);
        RAISE NOTICE 'search_path pinned: %', f.sig;
    END LOOP;
END $$;

-- calculate_session_metrics: the live copy may be the legacy body that reads
-- a non-existent `current` column. Replace it with the current schema version
-- (amps-based) and pin search_path in one shot. Safe: CREATE OR REPLACE.
CREATE OR REPLACE FUNCTION public.calculate_session_metrics(session_id_param TEXT)
RETURNS TABLE (
  session_id TEXT,
  total_records BIGINT,
  peak_current NUMERIC,
  avg_current NUMERIC,
  min_current NUMERIC,
  duration_seconds NUMERIC,
  avg_rssi NUMERIC,
  avg_snr NUMERIC
) AS $$
BEGIN
  RETURN QUERY
  SELECT
    tl.session_id,
    COUNT(*) as total_records,
    MAX(tl.amps) as peak_current,
    AVG(tl.amps) as avg_current,
    MIN(tl.amps) as min_current,
    EXTRACT(EPOCH FROM (MAX(tl.created_at) - MIN(tl.created_at))) as duration_seconds,
    AVG(tl.rssi) as avg_rssi,
    AVG(tl.snr) as avg_snr
  FROM public.telemetry_logs tl
  WHERE tl.session_id = session_id_param
  GROUP BY tl.session_id;
END;
$$ LANGUAGE plpgsql SET search_path = public;

-- update_updated_at_column: standard trigger function, body is trivial and
-- known. Recreate with pinned search_path (covers DBs where it exists).
CREATE OR REPLACE FUNCTION public.update_updated_at_column()
RETURNS TRIGGER AS $$
BEGIN
  NEW.updated_at = NOW();
  RETURN NEW;
END;
$$ LANGUAGE plpgsql SET search_path = public;

-- cleanup_old_telemetry: body unknown (live-only object) - search_path was
-- already pinned via ALTER FUNCTION above; do not recreate.

-- ============================================================================
-- 4. anon/authenticated SECURITY DEFINER executable: revoke EXECUTE on
--    rls_auto_enable() (and any sibling overloads) from API roles.
--    service_role and the function owner retain access.
-- ============================================================================
DO $$
DECLARE
    f record;
BEGIN
    FOR f IN
        SELECT p.oid::regprocedure AS sig
        FROM pg_proc p
        JOIN pg_namespace n ON n.oid = p.pronamespace
        WHERE n.nspname = 'public'
          AND p.proname = 'rls_auto_enable'
          AND p.prosecdef = true
    LOOP
        EXECUTE format(
            'REVOKE ALL ON FUNCTION %s FROM PUBLIC, anon, authenticated', f.sig);
        RAISE NOTICE 'revoked execute: %', f.sig;
    END LOOP;
END $$;

COMMIT;

-- ============================================================================
-- Post-run verification (run manually in SQL Editor):
--
--   -- initplan lints should return zero rows:
--   SELECT policyname, tablename, qual, with_check
--   FROM pg_policies
--   WHERE schemaname='public'
--     AND (COALESCE(qual,'') || COALESCE(with_check,''))
--         ~* 'auth\.|current_setting';
--
--   -- remaining always-true write policies should be only the intentional
--   -- commands/race_flags ones documented in the hardening migration:
--   SELECT policyname, tablename, cmd, qual, with_check
--   FROM pg_policies
--   WHERE schemaname='public' AND cmd IN ('INSERT','UPDATE','DELETE')
--     AND (qual = 'true' OR with_check = 'true');
--
--   SELECT proname, proconfig FROM pg_proc p
--   JOIN pg_namespace n ON n.oid=p.pronamespace
--   WHERE n.nspname='public' AND proname IN
--     ('update_updated_at_column','calculate_session_metrics','cleanup_old_telemetry');
-- ============================================================================
