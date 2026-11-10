# RLS Hardening — Test Checklist

Apply `2026-11-09_rls_hardening.sql` in the Supabase SQL Editor, then run
through this checklist IN ORDER before race day. Rollback:
`2026-11-09_rls_hardening_rollback.sql`.

## Pre-flight (before applying)

- [ ] Confirm `gateway/.env` has a **valid** `SUPABASE_SERVICE_ROLE_KEY`
      (service_role bypasses RLS — gateway writes are unaffected by this
      migration, but only if the key is good).
- [ ] Confirm `web/.env` has `VITE_SUPABASE_URL` + `VITE_SUPABASE_ANON_KEY`.
- [ ] Note current row counts for sanity checks:
      `SELECT count(*) FROM telemetry_logs;`
      `SELECT count(*) FROM commands;`
      `SELECT count(*) FROM ai_recommendations;`

## Apply migration

- [ ] Paste `2026-11-09_rls_hardening.sql` into Supabase SQL Editor → Run.
- [ ] Expect: no errors. `auth_passcodes` table + `authenticate_passcode()`
      function created.

## Post-apply verification (do NOT skip)

### 1. Gateway telemetry ingest (CRITICAL)
- [ ] Start bridge: `python gateway/run_bridge.py --port COM7 --mode online`
- [ ] Confirm `[SUPABASE WORKER]` uploads succeed (no `[SUPABASE ERR 400/401]`)
- [ ] In Supabase Table Editor, `telemetry_logs` row count INCREASES.
- [ ] If rows do NOT increase → service key problem, NOT an RLS problem
      (service_role bypasses RLS). Check gateway/.env key validity FIRST,
      then consider rollback.

### 2. Web dashboard reads (anon SELECT)
- [ ] Open https://jc-apex.vercel.app/pit (login with pit passcode)
- [ ] Telemetry tiles show live values (proves anon SELECT on telemetry_logs
      + realtime subscription works).
- [ ] No `[AI ORACLE] Fetch error` spam in console.

### 3. Pit → Driver command path (anon INSERT/UPDATE on commands)
- [ ] On /pit send a quick command (e.g. PACE_DOWN).
- [ ] On /driver (second browser/incognito, driver passcode) confirm the
      command overlay appears.
- [ ] ACK the command on driver → confirm ACK registers on pit
      (CommandAckPanel / command history updates).
- [ ] NOTE: this path was previously BROKEN by missing anon policies in
      master.sql (INSERT was service_role-only, UPDATE had no policy).
      This migration FIXES it — verify it actually works now.

### 4. Flag change path (anon UPDATE on race_flags)
- [ ] On /pit or /director trigger a flag change (e.g. YELLOW).
- [ ] On /driver confirm flag overlay updates.
- [ ] In Supabase Table Editor, `race_flags.active_flag` = 'YELLOW'.
- [ ] NOTE: previously the DB UPDATE was denied (service_role-only policy);
      only the broadcast worked. Now both work.

### 5. AI Oracle reads
- [ ] Console shows `[AI ORACLE] Realtime connected` (no repeated fetch errors).
- [ ] `ai_recommendations` SELECT works for anon.

### 6. Passcode RPC (server-side auth)
- [ ] In Supabase SQL Editor run:
      `SELECT public.authenticate_passcode('DEMO@55');`
      → expect `{"success": true, "role": "demo", ...}`
- [ ] `SELECT public.authenticate_passcode('WRONG');` → `success: false`.
- [ ] `SELECT * FROM auth_passcodes;` as anon should return 0 rows / permission denied.

### 7. Negative tests (anon writes must be DENIED)
Run these in SQL Editor **as anon role** — easiest via the web app's anon
key with curl, or temporarily via Dashboard → Table Editor write attempt:

- [ ] Attempt anon INSERT into `telemetry_logs` via REST with anon key →
      expect `401/403` or RLS violation. (Gateway uses service_role so this
      does NOT affect ingest.)
- [ ] Attempt anon INSERT into `oracle_recommendations` → denied.
- [ ] Attempt anon INSERT into `race_commands` → denied.
- [ ] Attempt anon DELETE on any table → denied.

## If anything fails

1. FIRST check gateway/.env service key (most common cause of "telemetry
   stopped" — and it is NOT caused by this migration).
2. Run `2026-11-09_rls_hardening_rollback.sql` to restore prior policies.
3. Re-run gateway + dashboard smoke test.

## Known residual risks (documented, not fixed by this migration)

- `commands` and `race_flags` remain anon-writable — REQUIRED because the
  app has no Supabase Auth (passcode auth is client-side). Anyone with the
  anon key (public in JS bundle) can insert commands/update flags.
  Post-race fix: Supabase Auth + authenticated-only policies.
- `auth_passcodes` stores passcodes server-side, but the CLIENT still
  contains the same passcodes as a fallback (see PasscodeAuthContext.jsx).
  True fix = Supabase Auth email/password or magic links.
- `driver_profiles` / `drivers` tables referenced by driverService.js are
  NOT in master.sql — verify they exist in prod or that page degrades.
