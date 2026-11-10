#!/usr/bin/env python3
"""Mocked unit tests for weather_engine. No network required.
Run: python -m unittest tests.test_weather_engine -v   (from gateway/)
"""
import os
import sys
import time
import unittest
from datetime import datetime, timedelta, timezone
from unittest.mock import MagicMock, patch

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from weather_engine import WeatherEngine, MANUAL_OVERRIDE_MINUTES


def _model_payload(temp=20.0, wind=10.0, rain60=20.0, **kw):
    return {
        "current": {
            "temperature_2m": temp, "apparent_temperature": temp - 1,
            "relative_humidity_2m": 60, "dew_point_2m": 10,
            "precipitation_probability": rain60, "precipitation": 0.0,
            "weather_code": 1, "pressure_msl": 1015, "cloud_cover": 30,
            "visibility": 20000, "wind_speed_10m": wind,
            "wind_direction_10m": 270, "wind_gusts_10m": wind + 8,
            "cape": 500, "lifted_index": 0, "shortwave_radiation": 400,
            "soil_temperature_0cm": 15,
        },
        "hourly": {
            "time": ["2026-11-09T12:00", "2026-11-09T13:00"],
            "precipitation_probability": [rain60, rain60],
            "precipitation": [0.0, 0.0],
            "temperature_2m": [temp, temp],
        },
    }


class FakeResponse:
    def __init__(self, status=200, payload=None, text=""):
        self.status_code = status
        self._payload = payload or {}
        self.text = text
        self.ok = status == 200

    def json(self):
        return self._payload

    def raise_for_status(self):
        if self.status_code >= 400:
            raise Exception("HTTP error")


class TestModelFetch(unittest.TestCase):
    def setUp(self):
        self.e = WeatherEngine()
        self.venue = self.e.venues()[0]

    def _run(self, responses):
        """responses: list of FakeResponse/Exception consumed per GET."""
        it = iter(responses)

        def fake_get(url, params=None, headers=None, timeout=None):
            item = next(it)
            if isinstance(item, Exception):
                raise item
            return item

        with patch.object(self.e._session, "get", side_effect=fake_get):
            return self.e._fetch_model(self.venue, "gfs_seamless")

    def test_normal(self):
        snap = self._run([FakeResponse(200, _model_payload(temp=22.5))])
        self.assertIsNotNone(snap)
        self.assertEqual(snap["temp_c"], 22.5)
        self.assertEqual(snap["model"], "gfs_seamless")

    def test_http_error_returns_none(self):
        snap = self._run([FakeResponse(500)])
        self.assertIsNone(snap)

    def test_timeout_returns_none(self):
        import requests
        snap = self._run([requests.Timeout("timed out")])
        self.assertIsNone(snap)

    def test_malformed_json_returns_none(self):
        class BadResp(FakeResponse):
            def json(self):
                raise ValueError("bad json")
        snap = self._run([BadResp(200)])
        self.assertIsNone(snap)

    def test_empty_current_returns_none(self):
        snap = self._run([FakeResponse(200, {"current": {}, "hourly": {}})])
        self.assertIsNone(snap)


class TestConsensus(unittest.TestCase):
    def setUp(self):
        self.e = WeatherEngine()

    def _snap(self, model, temp, wind, rain60):
        return {"model": model, "temp_c": temp, "wind_kmh": wind,
                "rain_prob_60max": rain60, "rain_prob_pct": rain60,
                "apparent_c": temp, "rh_pct": 60, "dewpoint_c": 10,
                "pressure_hpa": 1015, "cloud_pct": 30, "visibility_m": 20000,
                "wind_gust_kmh": wind + 5, "wind_dir_deg": 270, "cape": 500,
                "lifted_index": 0, "shortwave_wm2": 400, "soil_temp_c": 15,
                "rain_eta_min": 60 if rain60 >= 50 else None,
                "hourly_rain_prob": [rain60] * 24}

    def test_agreement_high(self):
        snaps = [self._snap(f"m{i}", 20.0, 10.0, 20.0) for i in range(4)]
        cons = self.e._consensus("road_atlanta", snaps)
        self.assertEqual(cons["confidence"]["temp_c"], "HIGH")
        self.assertAlmostEqual(cons["values"]["temp_c"], 20.0)

    def test_disagreement_low(self):
        snaps = [self._snap("a", 10.0, 5.0, 10.0),
                 self._snap("b", 30.0, 40.0, 90.0)]
        cons = self.e._consensus("road_atlanta", snaps)
        self.assertEqual(cons["confidence"]["temp_c"], "LOW")

    def test_rain_majority_vote(self):
        snaps = [self._snap("a", 20, 10, 80), self._snap("b", 20, 10, 70),
                 self._snap("c", 20, 10, 20), self._snap("d", 20, 10, 15)]
        cons = self.e._consensus("road_atlanta", snaps)
        self.assertTrue(cons["values"]["rain_call_60"])
        self.assertEqual(cons["values"]["rain_votes"], "2/4")


class TestTrackTemp(unittest.TestCase):
    def test_cold_overcast_close_to_air(self):
        cons = {"temp_c": 10.0, "shortwave_wm2": 50, "cloud_pct": 90,
                "wind_kmh": 10, "rain_prob_60max": 0, "soil_temp_c": 8}
        out = WeatherEngine.estimate_track_temp(cons, {})
        self.assertIsNotNone(out["track_temp_est_c"])
        self.assertGreaterEqual(out["track_temp_est_c"], 5.0)
        self.assertLessEqual(out["track_temp_est_c"], 25.0)

    def test_hot_sunny_higher_than_air(self):
        cons = {"temp_c": 30.0, "shortwave_wm2": 900, "cloud_pct": 10,
                "wind_kmh": 5, "rain_prob_60max": 0, "soil_temp_c": 25}
        out = WeatherEngine.estimate_track_temp(cons, {})
        self.assertGreater(out["track_temp_est_c"], 30.0)

    def test_wet_penalty(self):
        cons = {"temp_c": 25.0, "shortwave_wm2": 800, "cloud_pct": 20,
                "wind_kmh": 5, "rain_prob_60max": 80, "soil_temp_c": 22}
        out = WeatherEngine.estimate_track_temp(cons, {})
        dry = dict(cons, rain_prob_60max=0)
        out_dry = WeatherEngine.estimate_track_temp(dry, {})
        self.assertLess(out["track_temp_est_c"], out_dry["track_temp_est_c"])

    def test_none_air_returns_unavailable(self):
        out = WeatherEngine.estimate_track_temp({"temp_c": None}, {})
        self.assertEqual(out["track_temp_source"], "unavailable")


class TestLightningProxy(unittest.TestCase):
    def test_high_cape_low_li_is_high(self):
        r = WeatherEngine.lightning_risk(
            {"cape": 3000, "lifted_index": -7, "rain_prob_60max": 80}, {})
        self.assertEqual(r["level"], "EXTREME")
        self.assertTrue(r["proxy"])

    def test_calm_conditions_low(self):
        r = WeatherEngine.lightning_risk(
            {"cape": 200, "lifted_index": 5, "rain_prob_60max": 5}, {})
        self.assertEqual(r["level"], "LOW")


class TestNWSAlertsParse(unittest.TestCase):
    def test_parse_alerts(self):
        e = WeatherEngine()
        payload = {"features": [{
            "properties": {
                "event": "Severe Thunderstorm Warning",
                "severity": "Severe", "urgency": "Immediate",
                "headline": "Severe t-storm for county",
                "description": "x" * 500, "expires": "2026-11-09T18:00:00-05:00",
                "senderName": "NWS Jacksonville",
            }}]}
        with patch.object(e, "_nws_get", return_value=payload):
            e._alerts_cache.pop("road_atlanta", None)
            alerts = e._fetch_alerts(e.venues()[0])
        self.assertEqual(len(alerts), 1)
        self.assertEqual(alerts[0]["event"], "Severe Thunderstorm Warning")
        self.assertLessEqual(len(alerts[0]["desc"]), 400)

    def test_nws_failure_returns_empty(self):
        e = WeatherEngine()
        with patch.object(e, "_nws_get", return_value=None):
            e._alerts_cache.pop("jekyll_island", None)
            alerts = e._fetch_alerts(e.venues()[1])
        self.assertEqual(alerts, [])


class TestManualOverride(unittest.TestCase):
    def test_fresh_manual_returned(self):
        e = WeatherEngine()
        venue = e.venues()[0]
        recent = datetime.now(timezone.utc) - timedelta(minutes=5)
        e._manual_cache[venue["slug"]] = {
            "air_temp_c": 30.0, "track_temp_c": 45.0,
            "track_state": "damp", "note": "IR gun",
            "created_by": "crew", "_ts": recent.timestamp()}
        m = e._fetch_manual(venue)
        self.assertIsNotNone(m)
        self.assertEqual(m["track_state"], "damp")

    def test_expired_manual_ignored(self):
        e = WeatherEngine()
        venue = e.venues()[0]
        old = datetime.now(timezone.utc) - timedelta(
            minutes=MANUAL_OVERRIDE_MINUTES + 5)
        e._manual_cache[venue["slug"]] = {
            "air_temp_c": 30.0, "_ts": old.timestamp()}
        self.assertIsNone(e._fetch_manual(venue))

    def test_no_supabase_no_manual(self):
        e = WeatherEngine()
        venue = e.venues()[0]
        e._manual_cache.pop(venue["slug"], None)
        # no supabase creds -> returns None without HTTP
        with patch.object(e._session, "get") as g:
            self.assertIsNone(e._fetch_manual(venue))
            g.assert_not_called()


class TestStatusWrap(unittest.TestCase):
    def test_offline_payload_shape(self):
        e = WeatherEngine()
        p = e._status_wrap("road_atlanta", None)
        self.assertTrue(p["offline"])
        self.assertIn("consensus", p)
        self.assertIn("alerts", p)

    def test_stale_flag(self):
        e = WeatherEngine()
        old_ts = (datetime.now(timezone.utc) - timedelta(minutes=10)).isoformat()
        payload = {"fetched_at": old_ts, "consensus": {}}
        p = e._status_wrap("road_atlanta", payload)
        self.assertTrue(p["stale"])
        self.assertTrue(p["offline"])


class TestVenueSelection(unittest.TestCase):
    def test_only_venue_filter(self):
        e = WeatherEngine(only_venue="jekyll_island")
        venues = e.venues()
        self.assertEqual(len(venues), 1)
        self.assertEqual(venues[0]["slug"], "jekyll_island")

    def test_fallback_venues_present(self):
        e = WeatherEngine()
        slugs = {v["slug"] for v in e.venues()}
        self.assertEqual(slugs, {"road_atlanta", "jekyll_island"})


class TestDSTSafety(unittest.TestCase):
    def test_timezone_passthrough(self):
        e = WeatherEngine()
        venue = e.venues()[0]
        self.assertEqual(venue["timezone"], "America/New_York")


if __name__ == "__main__":
    unittest.main()
