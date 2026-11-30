# leosar-rx & LEOSAR Observatory

Pure C11 + FFTW3F + pthreads **Cospas-Sarsat LEOSAR 1544.5 MHz 2400 bps PDS** receiver and web/3D-globe observatory, built in the style of `meosar-rx` and implementing **C/S T.003 (Issue 5 Rev 1)**.

## What It Receives

* **1544.5 MHz L-band LEOSAR downlink** (LHCP, linear phase modulation, residual carrier):
  * **Sarsat SARP-3** on **MetOp-B** (`38771`) and **MetOp-C** (`43689`) — 2399.8 bps Biphase-L, `m = 0.39 rad`
  * **Cospas SARP-2** on **Meteor-M2 2/3/4** (`44387`, `57166`, `59051`) — 2400 bps Biphase-L, `m = 0.28–0.92 rad`
* **Global Store-and-Forward + Local Real-Time 406 MHz Beacons:**
  * Decodes the 25-word (600-bit) `0x42BB1F` PDS blocks containing 3 × 8-word (`0xD60`) beacon slots.
  * Feeds soft 2400 bps Biphase-L bit LLRs straight into Chase-II soft BCH-1/BCH-2 FGB decoding (`src/fgb.c`), plus bundled `dec406_hex` for full C/S T.001 field & GPS position decoding.
  * Extracts onboard 406 MHz Doppler frequency (`0.015 Hz/LSB` on SARP-3), onboard time-tags, received beacon power (`Pe dBm`), `S/N0`, and real-time (`RT`) vs. global memory playback (`PB`) flags.

## DSP Pipeline

1. **Stage-1 Channeliser (`src/dsp.c`):** Mixes 1544.5 MHz (supporting offset tuning such as `-c 1544.25e6` to keep HackRF's DC spike clear of the carrier) to DC and decimates to `~125 kS/s`.
2. **FFT Acquisition + Type-III Residual-Carrier PLL (`src/leo_demod.c`):** Acquires across `±45 kHz` LEO Doppler and tracks zenith Doppler rates up to `±450 Hz/s` with zero steady-state ramp lag using an exact 2-bit (`1/1200 s`) pre-detection integrate-and-dump discriminator (eliminating Biphase-L modulation self-noise).
3. **2400 bps Biphase-L Matched Filter & Clock Recovery:** Fractional-sample matched filter (`half_1 - half_2`) with 2nd-order PI Early-Late tracking (`2364–2436 bps`) and Manchester half-bit ambiguity guard.
4. **C/S T.003 PDS Deframer (`src/pds.c`):** Polarity-invariant `0x42BB1F`/`0xBD44E0` sync lock, idle/HK filtering, auto-discrimination between SARP-3 and Cospas SARP-2, and soft Chase-II BCH verification.

## Build & Test

```bash
cmake -B build && cmake --build build -j$(nproc)
./build/test_leosar
```

## Usage

### Live SDR
```bash
# Airspy R2 (offset-tuned 250 kHz below 1544.5 MHz)
./build/leosar-rx -i airspy -c 1544.25e6 -s 2.5e6 -g 18 -b --archive /var/lib/leosar-rx/archive

# HackRF (offset-tuned 250 kHz below 1544.5 MHz)
./build/leosar-rx -i hackrf -c 1544.25e6 -s 2.5e6 -g 32,20 -b --archive /var/lib/leosar-rx/archive
```

### Offline IQ File
```bash
./build/leosar-rx -i capture.cs16 -f cs16 -s 2.5e6 -c 1544.25e6 \
  --start-utc 2026-11-30T02:45:00Z > pass.jsonl
```

### LEOSAR Observatory
```bash
python3 observatory/rollup.py --db leosar.db --dec406 build/dec406_hex \
  --where 31.414,-86.067 --tle-dir ./tle -v pass.jsonl

python3 observatory/server.py --db leosar.db --port 8894 \
  --station MYSTATION --where 31.414,-86.067
```
Then open `http://localhost:8894/` (Tables + Pass C/N0 & Doppler S-curves + Doppler Geolocation) and `http://localhost:8894/globe` (3D Globe).
