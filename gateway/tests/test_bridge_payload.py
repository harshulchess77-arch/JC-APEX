#!/usr/bin/env python3
"""Unit tests for the Supabase upload payload schema contract.
Run: python -m unittest tests.test_bridge_payload -v   (from gateway/)
"""
import os
import sys
import unittest
from unittest.mock import MagicMock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from run_bridge import UnifiedTelemetryBridge  # noqa: E402


V3_PACKET = {
    "id": 42, "seq": 42, "boot": 1, "uptime_ms": 12345,
    "volts": 48.25, "lat": 34.149, "lng": -83.818, "sats": 9,
    "speed_g": 55.2, "hdop": 1.2, "fix_age_ms": 100,
    "vmin": 47.9, "vmax": 48.6, "raw_mv": 48250, "cal_id": 1,
    "flags": 0, "quality": 90, "loss_pct": 1.5,
    "rssi": -55.0, "snr": 7.5,
}

LEGACY_PACKET = {
    "packet_id": 7, "voltage": 47.8, "current": 12.4, "power": 593.0,
    "watt_hours": 3.2, "speed_hall": 40.1, "speed_gps": 41.0,
    "latitude": 34.0, "longitude": -83.9, "satellites": 8,
    "rssi": -60, "snr": 6.0,
}


def _bridge():
    b = UnifiedTelemetryBridge.__new__(UnifiedTelemetryBridge)
    b.session_id = "SES_TEST"
    return b


class TestPayloadSchema(unittest.TestCase):
    def test_v3_keys_subset_of_columns(self):
        b = _bridge()
        p = b._make_upload_payload(V3_PACKET, 42, 1, 0, 1.5,
                                   "2026-11-12T00:00:00+00:00")
        extra = set(p) - UnifiedTelemetryBridge.TELEMETRY_LOG_COLUMNS
        self.assertEqual(extra, set(),
                         f"payload has columns not in telemetry_logs: {extra}")

    def test_legacy_keys_subset_of_columns(self):
        b = _bridge()
        p = b._make_upload_payload(LEGACY_PACKET, 7, 1, 0, 0.0,
                                   "2026-11-12T00:00:00+00:00")
        extra = set(p) - UnifiedTelemetryBridge.TELEMETRY_LOG_COLUMNS
        self.assertEqual(extra, set())

    def test_no_packet_id_or_lat_lng(self):
        """Regression: old payload used packet_id/lat/lng which PostgREST
        rejected — every insert 400'd and the frontend stayed empty."""
        b = _bridge()
        p = b._make_upload_payload(V3_PACKET, 42, 1, 0, 1.5, "t")
        for bad in ("packet_id", "lat", "lng", "id"):
            self.assertNotIn(bad, p)
        self.assertIn("latitude", p)
        self.assertIn("longitude", p)
        self.assertIn("seq", p)

    def test_values_mapped(self):
        b = _bridge()
        p = b._make_upload_payload(V3_PACKET, 42, 1, 0, 1.5, "t")
        self.assertEqual(p["volts"], 48.25)
        self.assertEqual(p["latitude"], 34.149)
        self.assertEqual(p["longitude"], -83.818)
        self.assertEqual(p["sats"], 9)
        self.assertEqual(p["session_id"], "SES_TEST")

    def test_legacy_field_aliases(self):
        b = _bridge()
        p = b._make_upload_payload(LEGACY_PACKET, 7, 1, 0, 0.0, "t")
        self.assertEqual(p["volts"], 47.8)
        self.assertEqual(p["amps"], 12.4)
        self.assertEqual(p["wh"], 3.2)
        self.assertEqual(p["latitude"], 34.0)


class TestStripRejectedColumns(unittest.TestCase):
    def test_strips_unknown_column(self):
        payload = {"volts": 48.0, "bogus_col": 1}
        out = UnifiedTelemetryBridge._strip_rejected_columns(
            payload, "Could not find the 'bogus_col' column of "
                    "'telemetry_logs' in the schema cache")
        self.assertNotIn("bogus_col", out)
        self.assertIn("volts", out)

    def test_no_match_returns_same(self):
        payload = {"volts": 48.0}
        out = UnifiedTelemetryBridge._strip_rejected_columns(
            payload, "some other error")
        self.assertIs(out, payload)


if __name__ == "__main__":
    unittest.main()
