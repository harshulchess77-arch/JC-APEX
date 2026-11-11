-- ============================================================================
-- JC-APEX DATABASE MIGRATION: v3.0 Telemetry Extended Fields
-- ============================================================================
-- Adds optional diagnostics columns to public.telemetry_logs
-- Fully backward compatible: all new columns are NULLable with safe defaults.
-- ============================================================================

ALTER TABLE public.telemetry_logs
    ADD COLUMN IF NOT EXISTS seq INT DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS boot INT DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS uptime_ms BIGINT DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS utc BIGINT DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS hdop NUMERIC(3,1) DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS flags INT DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS loss_pct NUMERIC(4,1) DEFAULT NULL,
    ADD COLUMN IF NOT EXISTS rx_ms BIGINT DEFAULT NULL;

COMMENT ON COLUMN public.telemetry_logs.seq IS 'Transmitter sequence number';
COMMENT ON COLUMN public.telemetry_logs.boot IS 'Transmitter boot/brownout counter';
COMMENT ON COLUMN public.telemetry_logs.flags IS 'v3.0 status bitmask (GPS valid, clipping, zero, etc.)';
COMMENT ON COLUMN public.telemetry_logs.loss_pct IS 'Packet loss percentage calculated by receiver';

