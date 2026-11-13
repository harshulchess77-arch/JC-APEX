#!/usr/bin/env python3
"""
JC APEX FAKE RECEIVER - test the gateway and the web app with NO LoRa hardware.

It prints exactly what the real receiver prints over USB serial, including the fault cases,
so everything downstream (bridge, database, dashboards, alerts) can be exercised on a laptop.

FORMATS (--format)
  json       repo v3 receiver (voltage + GPS): {"id":..,"seq":..,"volts":..,"lat":..,...}  + {"type":"status",...}
  full-json  original JC APEX sensors (adds amps, watts, wh, speed_h)
  csv        simple base firmware: DATA,gpsValid,lat,lng,sats,speed,volts  (+ EXT,... + STATUS,...)

OUTPUT (--out)
  pty        (Linux/macOS) creates a virtual serial port and prints its path; point the gateway at it
  stdout     print lines (pipe them anywhere)
  file:PATH  append lines to a file
  COM7 | /dev/ttyUSB0 | /dev/pts/N   write to a real or virtual serial port (needs pyserial)
             Windows: install com0com to get a COM5<->COM6 pair, write here to COM5, gateway reads COM6.

SCENARIOS (--scenario)
  normal       healthy car, laps around an oval
  race         normal + a pit stop (speed 0) on lap 3
  signal-loss  no packets from t=20 s to t=40 s (link lost, then recovers)
  packet-loss  30% of packets randomly missing (sequence gaps)
  gps-stale    GPS lost from t=20 s to t=40 s (stale flag, zero coordinates)
  volt-clip    ADC clipping from t=20 s to t=35 s (reading ~61 V, clipped flag)
  low-voltage  pack sags quickly to ~38 V (low-voltage flag)
  adc-fault    voltage reads 0 with the ADC-fault flag from t=20 s to t=35 s
  tx-reboot    transmitter reboots at t=25 s (seq restarts, boot counter +1)
  garbage      injects junk, truncated and oversized lines between good ones
  chaos        random mix of all of the above

Examples
  python3 fake_receiver.py --out pty --scenario normal
  python3 fake_receiver.py --out COM5 --format csv --scenario signal-loss
  python3 fake_receiver.py --out stdout --scenario garbage --duration 30
"""
import argparse, math, os, random, sys, time

FLAG_GPS_VALID, FLAG_GPS_STALE, FLAG_CLIP, FLAG_ADC_FAULT, FLAG_CAL, FLAG_LOW_V, FLAG_SAFE, FLAG_SIM = (1 << i for i in range(8))


class Car:
    """Very small physical model: oval track, speed profile, pack voltage that sags with distance."""
    def __init__(self, lat, lon, lap_s=80.0, rng=None):
        self.lat0, self.lon0, self.lap_s, self.rng = lat, lon, lap_s, rng or random.Random()
        self.ry, self.rx = 0.0020, 0.0028          # ~220 m x ~260 m ellipse (degrees)
        self.dist_m, self.volts_base, self.amps = 0.0, 54.2, 0.0

    def step(self, t, dt, pit=False, force_v=None):
        ang = 2 * math.pi * (t / self.lap_s)
        speed_mph = 0.0 if pit else 24 + 9 * math.sin(ang * 3) + self.rng.gauss(0, 0.4)
        speed_mph = max(0.0, speed_mph)
        self.dist_m += speed_mph * 0.44704 * dt
        load = 0 if pit else 28 + 14 * math.sin(ang * 3 + 1) + self.rng.gauss(0, 2)
        self.amps = max(0.0, load)
        sag = 0.0018 * self.dist_m + 0.045 * self.amps       # slow discharge + instantaneous sag
        v = self.volts_base - sag + self.rng.gauss(0, 0.04)
        return dict(lat=self.lat0 + self.ry * math.sin(ang), lon=self.lon0 + self.rx * math.cos(ang),
                    speed=speed_mph, volts=v if force_v is None else force_v, amps=self.amps)


class Out:
    def __init__(self, spec):
        self.kind, self.fh, self.ser, self.master = None, None, None, None
        if spec == "stdout":
            self.kind = "stdout"
        elif spec.startswith("file:"):
            self.kind, self.fh = "file", open(spec[5:], "a", encoding="utf-8")
        elif spec == "pty":
            import pty, tty
            self.master, slave = pty.openpty()
            tty.setraw(slave)
            os.set_blocking(self.master, False)
            self.kind, self.slave_fd = "pty", slave          # keep the slave open so the port stays alive
            print(f"[fake-rx] VIRTUAL PORT: {os.ttyname(slave)}   (use  --port {os.ttyname(slave)}  in the gateway)", file=sys.stderr)
        else:
            import serial
            self.kind, self.ser = "serial", serial.Serial(spec, 115200, timeout=1, write_timeout=1)
            print(f"[fake-rx] writing to {spec}", file=sys.stderr)

    def write(self, line):
        data = (line if line.endswith("\n") else line + "\n").encode("utf-8", "replace")
        try:
            if self.kind == "stdout":
                sys.stdout.buffer.write(data); sys.stdout.flush()
            elif self.kind == "file":
                self.fh.write(data.decode("utf-8", "replace")); self.fh.flush()
            elif self.kind == "pty":
                os.write(self.master, data)
            else:
                self.ser.write(data)
        except (BlockingIOError, OSError):
            pass                                              # nobody is reading yet: drop, like a real USB port would


def fmt(args, st):
    """Render one packet in the selected format."""
    gps = st["flags"] & FLAG_GPS_VALID
    lat, lng = (st["lat"], st["lon"]) if gps else (0.0, 0.0)
    if args.format == "csv":
        out = [f"DATA,{1 if gps else 0},{lat:.6f},{lng:.6f},{st['sats']},{st['speed'] if gps else 0.0:.2f},{st['volts']:.3f}"]
        out.append(f"EXT,{st['seq']},{st['rssi']:.1f},{st['snr']:.1f},{st['hdop']:.1f},{st['fix_age']},{st['vmin']:.2f},{st['vmax']:.2f},"
                   f"{st['raw_mv']:.1f},{st['quality']},{st['flags']},{st['loss']:.1f},{st['boot']},{st['uptime']},0,{int(st['odo'])},0,250")
        return out
    sim = ',"sim":true' if args.mark_sim else ""
    base = (f'{{"id":{st["seq"]},"seq":{st["seq"]},"boot":{st["boot"]},"uptime_ms":{st["uptime"]},"utc":{st["utc"]},"t_ms":{st["uptime"]},'
            f'"volts":{st["volts"]:.2f},"lat":{lat:.7f},"lng":{lng:.7f},"sats":{st["sats"]},"speed_g":{st["speed"] if gps else 0.0:.2f},'
            f'"hdop":{st["hdop"]:.1f},"fix_age_ms":{st["fix_age"]},"vmin":{st["vmin"]:.2f},"vmax":{st["vmax"]:.2f},"raw_mv":{int(st["raw_mv"])},'
            f'"cal_id":0,"flags":{st["flags"]},"quality":{st["quality"]},"loss_pct":{st["loss"]:.1f},"rssi":{st["rssi"]:.1f},"snr":{st["snr"]:.1f}')
    if args.format == "full-json":
        base += (f',"amps":{st["amps"]:.2f},"watts":{st["volts"] * st["amps"]:.1f},"wh":{st["wh"]:.2f},'
                 f'"speed_h":{st["speed"] + random.gauss(0, 0.2):.2f}')
    return [base + sim + "}"]


def heartbeat(args, link, age_ms, ok, bad, loss, rssi, snr):
    if args.format == "csv":
        return f"STATUS,{1 if link else 0},{age_ms},{ok},0,{bad},0,0,0,{loss:.1f},{rssi:.1f},{snr:.1f},0,3.0.0"
    return (f'{{"type":"status","link":{"true" if link else "false"},"last_rx_age_ms":{age_ms},"ok":{ok},"bad":{bad},'
            f'"loss_pct":{loss:.1f},"rssi":{rssi:.1f},"snr":{snr:.1f},"reinits":0}}')


def main():
    ap = argparse.ArgumentParser(description="JC APEX fake receiver", formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("--out", default="pty" if os.name == "posix" else "stdout")
    ap.add_argument("--format", choices=["json", "full-json", "csv"], default="json")
    ap.add_argument("--scenario", default="normal",
                    choices=["normal", "race", "signal-loss", "packet-loss", "gps-stale", "volt-clip", "low-voltage", "adc-fault", "tx-reboot", "garbage", "chaos"])
    ap.add_argument("--rate", type=float, default=1.0, help="packets per second (default 1)")
    ap.add_argument("--duration", type=float, default=0, help="seconds, 0 = run forever")
    ap.add_argument("--seed", type=int, default=None)
    ap.add_argument("--lat", type=float, default=34.1490)
    ap.add_argument("--lon", type=float, default=-83.8180)
    ap.add_argument("--lap", type=float, default=80.0, help="lap time in seconds")
    ap.add_argument("--no-sim-flag", dest="mark_sim", action="store_false", help="do not add sim:true to JSON lines")
    ap.add_argument("--speedup", type=float, default=1.0, help="run faster than real time (e.g. 10)")
    args = ap.parse_args()

    rng = random.Random(args.seed)
    out = Out(args.out)
    car = Car(args.lat, args.lon, args.lap, rng)
    sc = args.scenario
    dt = 1.0 / args.rate
    start = time.monotonic()
    t, seq, boot, ok, bad, wh, odo, last_hb = 0.0, 0, 1, 0, 0, 0.0, 0.0, -1.0
    last_rx_t, rebooted, nxt = None, False, 0.0
    chaos_events = {}

    print(f"[fake-rx] scenario={sc} format={args.format} rate={args.rate}/s  Ctrl+C to stop", file=sys.stderr)
    try:
        while True:
            t = (time.monotonic() - start) * args.speedup
            if args.duration and t >= args.duration:
                break
            if t >= nxt:
                nxt += dt
                # ----- scenario switches -----
                if sc == "chaos":
                    k = int(t // 15)
                    chaos_events.setdefault(k, rng.choice(["ok", "loss", "gps", "clip", "adc", "garbage", "loss2", "ok"]))
                    ev = chaos_events[k]
                else:
                    ev = {"signal-loss": "loss" if 20 <= t < 40 else "ok", "gps-stale": "gps" if 20 <= t < 40 else "ok",
                          "volt-clip": "clip" if 20 <= t < 35 else "ok", "adc-fault": "adc" if 20 <= t < 35 else "ok",
                          "garbage": "garbage", "packet-loss": "loss2"}.get(sc, "ok")
                pit = sc == "race" and 3 * args.lap <= t < 3 * args.lap + 20
                if sc == "tx-reboot" and t >= 25 and not rebooted:
                    rebooted, boot, seq, odo = True, boot + 1, 0, 0.0
                v_force = 61.5 if ev == "clip" else (0.0 if ev == "adc" else None)
                s = car.step(t, dt, pit=pit, force_v=v_force)
                if sc == "low-voltage":
                    s["volts"] = max(36.5, 54.0 - 0.45 * t)
                wh += s["volts"] * s["amps"] * dt / 3600.0
                odo += s["speed"] * 0.44704 * dt
                flags = FLAG_CAL | (FLAG_SIM if args.mark_sim else 0)
                sats, hdop, fix_age = 9, 1.2, 100
                if ev == "gps":
                    flags |= FLAG_GPS_STALE; sats, hdop, fix_age = 0, 99.9, 6500
                else:
                    flags |= FLAG_GPS_VALID
                if ev == "clip": flags |= FLAG_CLIP
                if ev == "adc": flags |= FLAG_ADC_FAULT
                if s["volts"] < 40 and ev != "adc": flags |= FLAG_LOW_V
                quality = 100 - (30 if ev == "gps" else 0) - (40 if ev == "clip" else 0) - (60 if ev == "adc" else 0)
                rssi, snr = -68 + rng.gauss(0, 3), 8 + rng.gauss(0, 1.5)
                # ----- packet delivery -----
                deliver = not (ev == "loss" or (ev == "loss2" and rng.random() < 0.30))
                seq_now = seq
                seq += 1
                if deliver:
                    ok += 1; last_rx_t = t
                    lossp = 100.0 * (seq - ok) / max(1, seq)
                    st = dict(seq=seq_now, boot=boot, uptime=int(t * 1000) + 8000, utc=123000 + int(t) % 3600, lat=s["lat"], lon=s["lon"],
                              sats=sats, hdop=hdop, fix_age=fix_age, speed=s["speed"], volts=max(0.0, s["volts"]),
                              vmin=max(0.0, s["volts"] - 0.3), vmax=s["volts"] + 0.3, raw_mv=2778 * s["volts"] / 51.2 if s["volts"] else 0,
                              flags=flags, quality=max(0, quality), loss=lossp, rssi=rssi, snr=snr, amps=s["amps"], wh=wh, odo=odo)
                    for line in fmt(args, st):
                        out.write(line)
                    if ev == "garbage" or (sc == "chaos" and ev == "garbage"):
                        junk = [b"\x00\xff\xfe garbage \x01\x02", '{"id":12,"volts":5', '{"id":"x","volts":"abc"}', "}{", "DATA,1,34.1", "DATA,,,,,,",
                                "ERR something", "x" * 6000, '{"type":"status"}', "", "\r", "{'single':'quotes'}",
                                '{"id":1,"volts":NaN,"lat":Infinity}', "DATA,1,34.149,-83.818,9,22.4,52.3,EXTRA,FIELDS"]
                        for _ in range(rng.randint(1, 3)):
                            j = rng.choice(junk)
                            out.write(j.decode("latin-1") if isinstance(j, bytes) else j)
            # ----- 1 Hz heartbeat, always, even with no packets -----
            if t - last_hb >= 1.0:
                last_hb = t
                age = int((t - last_rx_t) * 1000) if last_rx_t is not None else 0
                link = last_rx_t is not None and (t - last_rx_t) < 5.0
                loss = 100.0 * (seq - ok) / max(1, seq)
                out.write(heartbeat(args, link, age, ok, bad, loss, -68.0, 8.0))
            time.sleep(0.01 / max(1.0, args.speedup))
    except KeyboardInterrupt:
        pass
    print(f"[fake-rx] stopped after {t:.0f}s, sent {ok} packets", file=sys.stderr)


if __name__ == "__main__":
    main()
