# leosar-rx & LEOSAR Observatory

Pure C11 + FFTW3F + pthreads **Cospas-Sarsat LEOSAR 1544.5 MHz 2400 bps PDS** receiver and web/3D-globe/sky-coverage observatory, built in the style of [`meosar-observatory`](https://github.com/mebrown47/meosar-observatory) and implementing **C/S T.003 (Issue 5 Rev 1)**.

## What It Receives

* **1544.5 MHz L-band LEOSAR Processed Data Stream (PDS)** — LHCP, linear phase modulation with residual carrier:
  * **Sarsat SARP-3** on **MetOp-B** (`SARSAT-13`, NORAD `38771`) — 2399.8 bps Biphase-L, `m = 0.39 rad`
  * **Cospas SARP-2** on **Meteor-M2 3** (`COSPAS-15`, NORAD `57166`) and **Meteor-M2 4** (`COSPAS-16`, NORAD `59051`) — 2400 bps Biphase-L, `m = 0.28–0.92 rad`
  * *(Note: MetOp-C does not carry a SARSAT payload, and Meteor-M2 2's 1544.5 MHz SARP is inactive as of 2026.)*
* **Global Store-and-Forward + Local Real-Time 406 MHz Beacons:**
  * Decodes the 25-word (600-bit) `0x42BB1F` PDS blocks containing 3 × 8-word (`0xD60`) beacon slots, filtering idle (`0x000001`) and housekeeping (`0xCE3E00`) traffic.
  * Feeds soft 2400 bps Biphase-L bit LLRs straight into Chase-II soft BCH-1/BCH-2 FGB decoding (`src/fgb.c`), plus bundled `dec406_hex` for full C/S T.001 beacon field & GPS position decoding.
  * Extracts onboard 406 MHz Doppler frequency (`0.015 Hz/LSB` on SARP-3), onboard time-tags, received beacon power (`Pe dBm`), `S/N0`, and real-time (`RT`) vs. global memory playback (`PB`) flags.
* **Single-Satellite LEOLUT Doppler Geolocation:**
  * Solves worldwide beacon positions (even for beacons without GPS) from single-pass 406 MHz Doppler S-curves (`>= 4` bursts over `>= 120 s`), verified at **~6.4 km median error** against GPS-equipped beacons (`86% <= 25 km`).

## Antenna & Hardware Notes

* **Polarization (LHCP):** Unlike Inmarsat and MEOSAR (RHCP), all 1544.5 MHz LEOSAR downlinks are **LHCP** (C/S T.003 §5.1.2 / §5.3.2).
  * An existing **RHCP** L-band patch + LNA still receives overhead and mid-elevation passes cleanly (hitting 50–60 dB-Hz on MetOp-B / Meteor-M2), but takes a ~10–15 dB cross-polarization penalty near the horizon.
  * A dedicated **LHCP** antenna (e.g., 3–4 turn L-band helix or LHCP patch + 1544 MHz LNA/SAW filter) recovers that margin for full horizon-to-horizon passes.
* **Supported SDRs:** Airspy R2 / Mini (`airspy`), HackRF (`hackrf`), RTL-SDR (`rtlsdr`, managed via a local `leosar-rtltcp` service, or remote `rtl_tcp:HOST:PORT`), and SpyServer (`spyserver:HOST:PORT`).
* **CPU footprint:** ~6–7% of one CPU core at `2.5 MS/s` — runs comfortably on x86_64 or Raspberry Pi.

## Quick Install (Linux / systemd)

```bash
git clone https://github.com/mebrown47/leosar-observatory.git
cd leosar-observatory
./install.sh
```

`install.sh` installs dependencies, compiles `leosar-rx` and `dec406_hex`, runs the unit tests, writes `/etc/leosar-rx.conf`, and sets up systemd services:

* `leosar-rx.service` — 24/7 receiver writing daily JSONL archives to `/var/lib/leosar-rx/archive` (offset-tuned to `1544.25 MHz` by default so SDR DC spikes sit 250 kHz away from the `1544.5 MHz` carrier)
* `leosar-observatory.service` — web dashboard on **`:8894`**
* `leosar-rollup.timer` — incremental archive ingest, pass attribution, TLE refresh, and Doppler geolocation every minute
* `leosar-tidy.timer` — daily gzip & retention cleanup (`KEEP_DAYS=30` by default)
* `leosar-rtltcp.service` — local `rtl_tcp` feeder on `127.0.0.1:7356` when using an RTL-SDR dongle

Other installer modes:

```bash
./install.sh --update        # git pull, rebuild, test, reinstall, restart (preserves config & DB)
./install.sh --reconfigure   # re-run setup prompts
./install.sh --uninstall     # remove services & /opt/leosar-rx (keeps config & data)
./install.sh --dry-run       # preview every change without touching the system
```

If this machine shares an SDR with `meosar-rx`, `iridium-sniffer`, or `inmarsat-rx`, `install.sh` detects them and configures systemd `Conflicts=` so starting one cleanly hands off the SDR from the others.

## Observatory Views

Once running, open:

* **`http://<host>:8894/`** — Live satellite tracker, upcoming pass predictions, decoded beacon table, pass C/N0 & Doppler S-curves, and single-satellite Doppler geolocation table
* **`http://<host>:8894/globe`** — Interactive 3D globe showing global SARP memory-dump beacons (GPS and Doppler-geolocated) and satellite pass tracks
* **`http://<host>:8894/coverage`** — Polar `10° Az × 5° El` sky coverage heatmap showing lock density, C/N0, and antenna horizon/azimuth performance

## DSP Pipeline

1. **Stage-1 Channeliser (`src/dsp.c`):** Mixes `1544.5 MHz` (supporting offset tuning such as `-c 1544.25e6 -d 1544.5e6`) to DC and decimates to `~120–125 kS/s` for any standard SDR sample rate (`2.4`, `2.5`, `2.56`, `3`, `6`, `10 MS/s`).
2. **FFT Acquisition + Type-III Residual-Carrier PLL (`src/leo_demod.c`):** Acquires across `±45 kHz` LEO Doppler and tracks zenith Doppler rates up to `±450 Hz/s` with zero steady-state ramp lag using an exact 2-bit (`1/1200 s`) pre-detection integrate-and-dump discriminator (eliminating Biphase-L modulation self-noise), leaky-integrator lock supervisor, background stronger-carrier handoff, and stationary-spur/GEOSAR cooldown.
3. **2400 bps Biphase-L Matched Filter & Clock Recovery:** Fractional-sample 8-point midpoint matched filter (`half_1 - half_2`) with 2nd-order PI Early-Late tracking (`2364–2436 bps`), Manchester half-bit ambiguity guard, and calibrated soft LLRs.
4. **C/S T.003 PDS Deframer (`src/pds.c`):** Polarity-invariant `0x42BB1F`/`0xBD44E0` sync lock, idle/HK filtering, scored auto-discrimination between Sarsat SARP-3 and Cospas SARP-2, and soft Chase-II BCH verification.

## Manual Build & Offline File Usage

```bash
cmake -B build && cmake --build build -j$(nproc)
./build/test_leosar
```

### Live SDR (manual)
```bash
# Airspy R2 (offset-tuned 250 kHz below 1544.5 MHz)
./build/leosar-rx -i airspy -c 1544.25e6 -d 1544.5e6 -s 2.5e6 -g 18 -b --archive /var/lib/leosar-rx/archive

# HackRF
./build/leosar-rx -i hackrf -c 1544.25e6 -d 1544.5e6 -s 2.5e6 -g 32,20 -b --archive /var/lib/leosar-rx/archive

# RTL-SDR via rtl_tcp
./build/leosar-rx -i rtl_tcp:127.0.0.1:7356 -c 1544.25e6 -d 1544.5e6 -s 2.56e6 -g 40 -b --archive /var/lib/leosar-rx/archive
```

### Offline IQ File
```bash
./build/leosar-rx -i capture.cs16 -f cs16 -s 2.5e6 -c 1544.25e6 -d 1544.5e6 \
  --start-utc 2026-11-30T02:45:00Z > pass.jsonl

python3 observatory/rollup.py --db leosar.db --dec406 build/dec406_hex \
  --where 31.414,-86.067 --tle-dir ./tle -v pass.jsonl

python3 observatory/server.py --db leosar.db --port 8894 \
  --station MYSTATION --where 31.414,-86.067
```

## License

GPL-3.0-or-later — see [LICENSE](LICENSE) and [NOTICE](NOTICE).
