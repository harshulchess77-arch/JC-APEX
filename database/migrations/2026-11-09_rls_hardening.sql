-- ============================================================================
-- JC-APEX RLS HARDENING MIGRATION
-- Date: 2026-11-09 | Branch: race-ready-fixes
-- Purpose: Replace open "allow everyone" policies with least-privilege policies
--          based on the verified read/write map (see RLS_TEST_CHECKLIST.md).
--
-- READ/WRITE MAP (verified in code):
--   telemetry_logs        : gateway INSERT (service_role), web SELECT+realtime (anon)
--   commands              : web INSERT/UPDATE/SELECT (anon)  <-- REQUIRED, no Supabase Auth
--   race_flags            : web SELECT/UPDATE (anon)         <-- REQUIRED, no Supabase Auth
--   ai_recommendations    : gateway INSERT (service_role), web SELECT+realtime (anon)
--   oracle_recommendations: web SELECT (anon); no current writer
--   race_commands         : UNUSED by application code (broadcast topic name only)
--
-- !! APPLY DURING A QUIET WINDOW - NOT ON RACE MORNING !!
-- !! TEST WITH A LIVE TELEMETRY RUN BEFORE THE RACE !!
--
-- IMPORTANT: Supabase `service_role` BYPASSES RLS entirely. All gateway writes
-- use the service_role key (gateway/.env), so removing anon write policies does
-- NOT affect the gateway - PROVIDED the service key is valid. If the service
-- key is missing/invalid the gateway falls back to the anon key and inserts
-- will fail (CSV backup still captures all data; sync_offline_data.py can
-- backfill afterwards).
--
-- RESIDUAL RISK (cannot fix without Supabase Auth - post-race work):
--   `commands` and `race_flags` MUST remain writable by `anon` because the web
--   app has no Supabase Auth session - passcode auth is client-side only.
--   These two tables stay open to anon INSERT/UPDATE by necessity.
-- ============================================================================

BEGIN;

-- ============================================================================
-- 1. telemetry_logs: SELECT for readers, NO anon writes (service_role bypasses)
-- ============================================================================
DROP POLICY IF EXISTS "telemetry_logs_allow_all" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_insert" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_allow_select" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_insert_anon" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_insert_service" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_select_all" ON public.telemetry_logs;
DROP POLICY IF EXISTS "public_allow_anon_insert" ON public.telemetry_logs;
DROP POLICY IF EXISTS "public_allow_anon_read" ON public.telemetry_logs;
DROP POLICY IF EXISTS "telemetry_logs_select_anon" ON public.telemetry_logs;

-- Web dashboard + realtime subscriptions read as anon
CREATE POLICY "telemetry_logs_select_anon" ON public.telemetry_logs
    FOR SELECT TO anon, authenticated USING (true);

-- Writes: service_role bypasses RLS, so no INSERT policy is required for the
-- gateway. Anon INSERT is intentionally absent = denied.
-- (If the gateway ever runs WITHOUT the service key, switch this migration's
--  fallback section ON - see rollback script notes.)

-- ============================================================================
-- 2. commands: anon writes REQUIRED (pit->driver comms, no Supabase Auth)
-- ============================================================================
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

-- Pit/Driver browser clients send commands and ACKs as anon - REQUIRED.
-- TODO(post-race): replace with Supabase Auth + authenticated-only policies.
CREATE POLICY "commands_insert_anon" ON public.commands
    FOR INSERT TO anon, authenticated WITH CHECK (true);

CREATE POLICY "commands_update_anon" ON public.commands
    FOR UPDATE TO anon, authenticated USING (true) WITH CHECK (true);

-- No DELETE policy = deletes denied for everyone except service_role.

-- ============================================================================
-- 3. race_flags: anon SELECT+UPDATE REQUIRED (broadcastFlagChange from pit UI)
-- ============================================================================
DROP POLICY IF EXISTS "race_flags_allow_all" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_allow_update" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_allow_select" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_select_all" ON public.race_flags;
DROP POLICY IF EXISTS "race_flags_update_anon" ON public.race_flags;

CREATE POLICY "race_flags_select_all" ON public.race_flags
    FOR SELECT TO anon, authenticated USING (true);

-- Pit UI updates active_flag as anon - REQUIRED for flag changes.
CREATE POLICY "race_flags_update_anon" ON public.race_flags
    FOR UPDATE TO anon, authenticated USING (true) WITH CHECK (true);

-- No INSERT/DELETE for anon (single seeded row id=1 managed by service_role).

-- ============================================================================
-- 4. ai_recommendations: gateway writes (service_role), web reads (anon)
-- ============================================================================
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

-- gateway/ai_oracle.py inserts via service_role (bypasses RLS).
-- No anon write policies = anon writes denied.

-- ============================================================================
-- 5. oracle_recommendations: web SELECT only; writes via service_role only
-- ============================================================================
DROP POLICY IF EXISTS "oracle_recommendations_allow_all" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_insert" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_select" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_update" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_allow_delete" ON public.oracle_recommendations;
DROP POLICY IF EXISTS "oracle_recommendations_select_anon" ON public.oracle_recommendations;

CREATE POLICY "oracle_recommendations_select_anon" ON public.oracle_recommendations
    FOR SELECT TO anon, authenticated USING (true);

-- No anon write policies. NOTE: no current code writes this table - the
-- gateway AI oracle writes to `ai_recommendations` instead. If a future
-- writer needs anon access, add a scoped policy deliberately.

-- ============================================================================
-- 6. race_commands: table is UNUSED by application code (only a broadcast
--    topic shares the name). Lock it down entirely except reads.
-- ============================================================================
DROP POLICY IF EXISTS "race_commands_allow_all" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_insert" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_select" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_allow_update" ON public.race_commands;
DROP POLICY IF EXISTS "race_commands_select_anon" ON public.race_commands;

CREATE POLICY "race_commands_select_anon" ON public.race_commands
    FOR SELECT TO anon, authenticated USING (true);

-- No anon INSERT/UPDATE/DELETE. service_role retains full access.

-- ============================================================================
-- 7. auth_passcodes + authenticate_passcode() - server-side passcode verify
--    (supports Task 1b; see PasscodeAuthContext.jsx)
-- ============================================================================
CREATE TABLE IF NOT EXISTS public.auth_passcodes (
    passcode   TEXT PRIMARY KEY,
    user_role  TEXT NOT NULL,
    route      TEXT NOT NULL,
    is_demo    BOOLEAN NOT NULL DEFAULT FALSE,
    label      TEXT NOT NULL,
    active     BOOLEAN NOT NULL DEFAULT TRUE,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

ALTER TABLE public.auth_passcodes ENABLE ROW LEVEL SECURITY;
-- NO policies = anon/authenticated cannot read or write. Only the
-- SECURITY DEFINER function below can see the rows.

INSERT INTO public.auth_passcodes (passcode, user_role, route, is_demo, label) VALUES
    ('DEMO@55',      'demo',     '/pit',   TRUE,  'DEMO OPERATOR'),
    ('PEGATSA@55',   'pit',      '/pit',   FALSE, 'PIT ENGINEER'),
    ('DGATSA@55',    'driver',   '/driver',FALSE, 'DRIVER'),
    ('RDGATSA@55',   'director', '/pit',   FALSE, 'RACE DIRECTOR')
ON CONFLICT (passcode) DO NOTHING;

-- Legacy test passcodes kept for backwards compatibility (demo-only).
INSERT INTO public.auth_passcodes (passcode, user_role, route, is_demo, label) VALUES
    ('2026', 'demo', '/pit', TRUE, 'DEMO MODE'),
    ('2025', 'demo', '/pit', TRUE, 'DEMO MODE')
ON CONFLICT (passcode) DO NOTHING;

CREATE OR REPLACE FUNCTION public.authenticate_passcode(p_passcode TEXT)
RETURNS JSONB
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = public
AS $$
DECLARE
    rec RECORD;
BEGIN
    IF p_passcode IS NULL OR length(trim(p_passcode)) = 0 THEN
        RETURN jsonb_build_object('success', false, 'error', 'Empty passcode');
    END IF;

    SELECT user_role, route, is_demo, label INTO rec
    FROM public.auth_passcodes
    WHERE passcode = trim(p_passcode)
      AND active = TRUE
    LIMIT 1;

    IF NOT FOUND THEN
        RETURN jsonb_build_object('success', false, 'error', 'Invalid passcode');
    END IF;

    RETURN jsonb_build_object(
        'success', true,
        'role', rec.user_role,
        'userRole', rec.user_role,
        'route', rec.route,
        'isDemoMode', rec.is_demo,
        'label', rec.label
    );
END;
$$;

-- Allow anon to EXECUTE the function (it reveals nothing but success/role).
REVOKE ALL ON FUNCTION public.authenticate_passcode(TEXT) FROM PUBLIC;
GRANT EXECUTE ON FUNCTION public.authenticate_passcode(TEXT) TO anon, authenticated;

COMMIT;
