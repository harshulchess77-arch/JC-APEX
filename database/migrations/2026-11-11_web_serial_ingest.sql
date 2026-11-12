-- ============================================================================
-- JC-APEX MIGRATION: Web Serial ingest RPC (2026-11-11)
-- ============================================================================
-- The in-browser Web Serial gateway (web/src/lib/serialReceiver.js) runs on
-- the pit laptop with only the anon key. telemetry_logs RLS intentionally
-- allows anon SELECT + Realtime but NOT INSERT (see
-- 2026-11-09_rls_hardening.sql — writes are service_role only).
--
-- This migration adds a SECURITY DEFINER RPC that validates and whitelists
-- fields before inserting, preserving the hardened table policy while
-- enabling browser-based ingest. Apply AFTER master.sql + the
-- 2026-11-10_telemetry_v3_extended_fields.sql migration.
-- ============================================================================

create or replace function public.ingest_telemetry(payload jsonb)
returns void
language plpgsql
security definer
set search_path = public
as $$
begin
  -- Reject obviously malformed payloads early
  if payload is null or jsonb_typeof(payload) <> 'object' then
    raise warning 'ingest_telemetry: payload is not an object';
    return;
  end if;

  insert into public.telemetry_logs (
    session_id, volts, amps, watts, wh,
    speed_h, speed_g,
    latitude, longitude, sats,
    rssi, snr,
    seq, boot, uptime_ms, utc, hdop, flags, loss_pct
  ) values (
    coalesce(nullif(payload->>'session_id', ''), 'race-session-48v'),
    coalesce((payload->>'volts')::numeric, 0),
    coalesce((payload->>'amps')::numeric, 0),
    coalesce((payload->>'watts')::numeric, 0),
    coalesce((payload->>'wh')::double precision, 0),
    coalesce((payload->>'speed_h')::numeric, 0),
    coalesce((payload->>'speed_g')::numeric, 0),
    coalesce((payload->>'latitude')::numeric, 0),
    coalesce((payload->>'longitude')::numeric, 0),
    coalesce((payload->>'sats')::int, 0),
    coalesce((payload->>'rssi')::int, 0),
    coalesce((payload->>'snr')::numeric, 0),
    nullif(payload->>'seq', '')::int,
    nullif(payload->>'boot', '')::int,
    nullif(payload->>'uptime_ms', '')::bigint,
    nullif(payload->>'utc', '')::bigint,
    nullif(payload->>'hdop', '')::numeric,
    nullif(payload->>'flags', '')::int,
    nullif(payload->>'loss_pct', '')::numeric
  );
exception
  when others then
    -- Never let a bad packet break the client read loop; log and drop.
    raise warning 'ingest_telemetry dropped packet: %', sqlerrm;
end;
$$;

revoke all on function public.ingest_telemetry(jsonb) from public;
grant execute on function public.ingest_telemetry(jsonb) to anon, authenticated;

comment on function public.ingest_telemetry(jsonb) is
  'Security-definer ingest for the in-browser Web Serial gateway. Whitelists telemetry_logs columns; safe to call with the anon key.';
