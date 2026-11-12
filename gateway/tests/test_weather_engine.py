#!/usr/bin/env python3
"""Mocked unit tests for weather_engine. No network required.
Run: python -m unittest tests.test_weather_engine -v   (from gateway/)
"""
import os
import sys
import time
import unittest
from collections import deque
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
                "description": "x" * 500,
                "expires": (datetime.now(timezone.utc)
                            + timedelta(hours=2)).isoformat(),
                "senderName": "NWS Jacksonville",
            }}]}
        with patch.object(e, "_nws_get", return_value=payload):
            e._alerts_cache.pop("road_atlanta", None)
            out = e._fetch_alerts(e.venues()[0])
        self.assertEqual(out["status"], "ok")
        self.assertEqual(len(out["items"]), 1)
        self.assertEqual(out["items"][0]["event"],
                         "Severe Thunderstorm Warning")
        self.assertLessEqual(len(out["items"][0]["desc"]), 400)

    def test_nws_failure_is_unavailable_not_clear(self):
        """NWS outage must NOT look like 'no alerts'."""
        e = WeatherEngine()
        with patch.object(e, "_nws_get", return_value=None):
            e._alerts_cache.pop("jekyll_island", None)
            e._alerts_cache_ts.pop("jekyll_island", None)
            out = e._fetch_alerts(e.venues()[1])
        self.assertEqual(out["status"], "unavailable")
        self.assertEqual(out["items"], [])

    def test_expired_alerts_dropped(self):
        e = WeatherEngine()
        old = (datetime.now(timezone.utc) - timedelta(hours=1)).isoformat()
        payload = {"features": [{
            "properties": {
                "event": "Expired Warning", "severity": "Severe",
                "expires": old, "onset": old}}]}
        with patch.object(e, "_nws_get", return_value=payload):
            e._alerts_cache.pop("road_atlanta", None)
            e._alerts_cache_ts.pop("road_atlanta", None)
            out = e._fetch_alerts(e.venues()[0])
        self.assertEqual(out["status"], "none")
        self.assertEqual(out["items"], [])

    def test_nws_failure_keeps_stale_last_good(self):
        e = WeatherEngine()
        venue = e.venues()[0]
        good = {"features": [{"properties": {
            "event": "Tornado Warning", "severity": "Extreme",
            "expires": (datetime.now(timezone.utc) + timedelta(hours=1))
            .isoformat()}}]}
        with patch.object(e, "_nws_get", return_value=good):
            e._alerts_cache.pop(venue["slug"], None)
            e._alerts_cache_ts.pop(venue["slug"], None)
            first = e._fetch_alerts(venue)
        self.assertEqual(first["status"], "ok")
        # Force cache expiry then fail the feed
        e._alerts_cache_ts[venue["slug"]] = 0
        with patch.object(e, "_nws_get", return_value=None):
            second = e._fetch_alerts(venue)
        self.assertEqual(second["status"], "stale")
        self.assertEqual(len(second["items"]), 1)
        self.assertIsNotNone(second["age_seconds"])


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


class TestHourlyTimeIndex(unittest.TestCase):
    """Hourly arrays start at 00:00 LOCAL — 'next 60 min' must index from
    the current hour, not midnight (the original midnight bug)."""

    def _times(self, day_offset_hours, n=30):
        base = datetime(2026, 11, 9, 0, 0)  # local naive
        return [(base + timedelta(hours=i)).isoformat()
                for i in range(n)]

    def test_index_at_1400(self):
        times = self._times(0)
        # venue tz America/New_York; pick now_utc = 19:00 UTC = 14:00 EST
        now = datetime(2026, 11, 9, 19, 0, tzinfo=timezone.utc)
        idx = WeatherEngine._hourly_start_index(
            times, "America/New_York", now)
        self.assertEqual(idx, 14)

    def test_index_at_0230(self):
        times = self._times(0)
        now = datetime(2026, 11, 9, 7, 30, tzinfo=timezone.utc)  # 02:30 EST
        idx = WeatherEngine._hourly_start_index(
            times, "America/New_York", now)
        self.assertEqual(idx, 2)

    def test_index_at_2330(self):
        times = self._times(0)
        now = datetime(2026, 11, 10, 4, 30, tzinfo=timezone.utc)  # 23:30 EST
        # next day's hours aren't in a 30-slot array starting midnight
        idx = WeatherEngine._hourly_start_index(
            times, "America/New_York", now)
        self.assertEqual(idx, 23)  # 23:00 slot is first >= 23:00 floor

    def test_dst_spring_forward(self):
        # 2026-03-08 is US DST start; 02:00 doesn't exist locally.
        times = [(datetime(2026, 3, 8, h)).isoformat() for h in range(6)]
        now = datetime(2026, 3, 8, 12, 30, tzinfo=timezone.utc)  # ~07:30 EST->EDT
        idx = WeatherEngine._hourly_start_index(
            times, "America/New_York", now)
        self.assertGreaterEqual(idx, 0)

    def test_fetch_model_uses_now_window(self):
        import zoneinfo
        e = WeatherEngine()
        venue = e.venues()[0]
        # Build a 30h hourly array starting at the CURRENT venue-local hour
        # so the test is date-independent.
        local_now = datetime.now(zoneinfo.ZoneInfo("America/New_York"))
        base = local_now.replace(minute=0, second=0, microsecond=0,
                                 tzinfo=None)
        times = [(base + timedelta(hours=i)).isoformat() for i in range(30)]
        probs = [5] * 30
        probs[1] = 80   # rain one hour from now
        payload = _model_payload(rain60=10)
        payload["hourly"]["time"] = times
        payload["hourly"]["precipitation_probability"] = probs
        payload["hourly"]["precipitation"] = [0.0] * 30
        with patch.object(e._session, "get",
                          return_value=FakeResponse(200, payload)):
            snap = e._fetch_model(venue, "gfs_seamless")
        self.assertIsNotNone(snap)
        self.assertEqual(snap["rain_eta_min"], 60)
        self.assertGreaterEqual(snap["rain_prob_60max"], 80)
        self.assertEqual(snap["hourly_rain_prob"][0], 5)  # starts at now


class TestCircularWind(unittest.TestCase):
    def test_wraparound_350_10(self):
        e = WeatherEngine()
        snaps = [
            {"model": "a", "wind_dir_deg": 350.0, "wind_kmh": 20.0},
            {"model": "b", "wind_dir_deg": 10.0, "wind_kmh": 20.0},
        ]
        mean, conf = e._circular_wind_mean(snaps, lambda m: 1.0)
        # arithmetic mean would give 180; circular gives ~0/360
        self.assertTrue(mean < 20 or mean > 340)

    def test_dir_delta_wrap(self):
        self.assertAlmostEqual(
            WeatherEngine._dir_delta(10, 350), 20.0)
        self.assertAlmostEqual(
            WeatherEngine._dir_delta(350, 10), -20.0)


class TestNWSUnits(unittest.TestCase):
    def test_kmh_not_multiplied(self):
        # NWS windSpeed unitCode is wmoUnit:km_h-1 — already km/h.
        prop = {"value": 25.0, "unitCode": "wmoUnit:km_h-1"}
        self.assertEqual(WeatherEngine._nws_value(prop), 25.0)

    def test_ms_converted(self):
        prop = {"value": 10.0, "unitCode": "wmoUnit:m_s-1"}
        self.assertAlmostEqual(WeatherEngine._nws_value(prop), 36.0)

    def test_pa_to_hpa(self):
        prop = {"value": 101500.0, "unitCode": "wmoUnit:Pa"}
        self.assertAlmostEqual(WeatherEngine._nws_value(prop), 1015.0)

    def test_degF_to_C(self):
        prop = {"value": 68.0, "unitCode": "wmoUnit:degF"}
        self.assertAlmostEqual(WeatherEngine._nws_value(prop), 20.0)

    def test_bad_qc_rejected(self):
        for qc in ("X", "B"):
            prop = {"value": 25.0, "unitCode": "wmoUnit:km_h-1",
                    "qualityControl": qc}
            self.assertIsNone(WeatherEngine._nws_value(prop))

    def test_unknown_unit_returns_none(self):
        prop = {"value": 5.0, "unitCode": "wmoUnit:furlongs"}
        self.assertIsNone(WeatherEngine._nws_value(prop))

    def test_null_value(self):
        self.assertIsNone(WeatherEngine._nws_value(
            {"value": None, "unitCode": "wmoUnit:degC"}))
        self.assertIsNone(WeatherEngine._nws_value(None))


class TestOracleWeatherInput(unittest.TestCase):
    """Bridge must pass a REAL rain probability and suppress advice offline."""

    def _bridge(self, payloads):
        import run_bridge  # noqa
        # instantiate minimal object exposing the method's deps
        from run_bridge import UnifiedTelemetryBridge
        b = UnifiedTelemetryBridge.__new__(UnifiedTelemetryBridge)
        b.weather_payloads = payloads
        b.weather_engine = MagicMock()
        b.weather_engine.only_venue = ""
        return b

    def test_real_rain_probability_used(self):
        import os
        os.environ.pop("WEATHER_VENUE", None)
        payloads = {"road_atlanta": {
            "venue_slug": "road_atlanta", "offline": False, "stale": False,
            "consensus": {"temp_c": 25.0, "track_temp_est_c": 35.0,
                          "rain_prob_60_pct": 72.5, "wind_kmh": 12.0,
                          "wind_dir_deg": 270.0, "rh_pct": 60.0},
            "rain_call": {"next_60min": True, "eta_min": 60,
                          "confidence": "MEDIUM"},
            "models": {"gfs_hrrr": {"rain_prob_60max": 70.0}},
        }}
        b = self._bridge(payloads)
        ws = b._weather_state_for_oracle()
        self.assertAlmostEqual(ws["rain_probability"], 72.5)
        self.assertFalse(ws["weather_offline"])

    def test_offline_returns_nulls(self):
        payloads = {"road_atlanta": {
            "venue_slug": "road_atlanta", "offline": True, "stale": True,
            "consensus": {}, "rain_call": {}, "models": {}}}
        b = self._bridge(payloads)
        ws = b._weather_state_for_oracle()
        self.assertTrue(ws["weather_offline"])
        self.assertIsNone(ws["rain_probability"])
        self.assertIsNone(ws["ambient_temp"])

    def test_active_venue_selected_not_first(self):
        """Oracle must use the ACTIVE venue, not dict-order first."""
        import os
        os.environ["WEATHER_VENUE"] = "jekyll_island"
        try:
            payloads = {
                "road_atlanta": {"venue_slug": "road_atlanta",
                                 "offline": False, "stale": False,
                                 "consensus": {"temp_c": 30.0},
                                 "rain_call": {}, "models": {}},
                "jekyll_island": {"venue_slug": "jekyll_island",
                                  "offline": False, "stale": False,
                                  "consensus": {"temp_c": 14.0},
                                  "rain_call": {}, "models": {}},
            }
            b = self._bridge(payloads)
            b.weather_engine.only_venue = "jekyll_island"
            ws = b._weather_state_for_oracle()
            self.assertAlmostEqual(ws["ambient_temp"], 14.0)
        finally:
            os.environ.pop("WEATHER_VENUE", None)

    def test_oracle_suppresses_offline_weather(self):
        from ai_oracle import WeatherState, WeatherStrategyEngine
        oe = WeatherStrategyEngine.__new__(WeatherStrategyEngine)
        off = WeatherState.from_dict({"weather_offline": True})
        self.assertIsNone(
            oe.generate_weather_recommendation(off))
        # null fields also suppress
        nulls = WeatherState.from_dict({})
        self.assertIsNone(
            oe.generate_weather_recommendation(nulls))
        # real data still produces advice
        live = WeatherState.from_dict(
            {"rain_probability": 80.0, "grip_coefficient": 0.6})
        rec = oe.generate_weather_recommendation(live)
        self.assertIsNotNone(rec)


class TestBiasCorrection(unittest.TestCase):
    def test_bias_subtracted_after_min_samples(self):
        e = WeatherEngine()
        slug = "road_atlanta"
        # Seed 6 samples of model reading +2C high vs obs
        for _ in range(6):
            e._bias_history.setdefault(
                f"{slug}|m1|temp_c", deque(maxlen=200)).append(2.0)
        snaps = [{"model": "m1", "temp_c": 22.0, "wind_kmh": 10.0}]
        obs = {"temp_c": 20.0, "wind_kmh": 10.0}
        e._apply_bias_correction(slug, snaps, obs)
        # shrink = 6/16 = 0.375 -> correction ~0.75C
        self.assertAlmostEqual(snaps[0]["temp_c"], 21.25, places=2)

    def test_bias_ignored_below_min_samples(self):
        e = WeatherEngine()
        slug = "road_atlanta"
        for _ in range(3):
            e._bias_history.setdefault(
                f"{slug}|m1|temp_c", deque(maxlen=200)).append(5.0)
        snaps = [{"model": "m1", "temp_c": 22.0}]
        e._apply_bias_correction(slug, snaps, {"temp_c": 20.0})
        self.assertEqual(snaps[0]["temp_c"], 22.0)

    def test_weights_track_multiple_variables(self):
        e = WeatherEngine()
        slug = "road_atlanta"
        snaps = [{"model": "m1", "temp_c": 22.0, "wind_kmh": 10.0,
                  "dewpoint_c": 10.0, "rh_pct": 50.0, "pressure_hpa": 1015.0}]
        obs = {"temp_c": 20.0, "wind_kmh": 12.0, "dewpoint_c": 9.0,
               "rh_pct": 55.0, "pressure_hpa": 1014.0}
        for _ in range(4):
            e._update_weights(slug, snaps, obs)
        self.assertIn("m1", e._weights.get(slug, {}))
        # per-variable error keys exist
        self.assertTrue(e._err_history.get(f"{slug}|m1|temp_c"))
        self.assertTrue(e._err_history.get(f"{slug}|m1|wind_kmh"))


class TestDSTSafety(unittest.TestCase):
    def test_timezone_passthrough(self):
        e = WeatherEngine()
        venue = e.venues()[0]
        self.assertEqual(venue["timezone"], "America/New_York")


if __name__ == "__main__":
    unittest.main()
