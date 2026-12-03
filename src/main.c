// Copyright (c) 2026 Mike Brown
// SPDX-License-Identifier: GPL-3.0-or-later
// leosar-rx: Cospas-Sarsat LEOSAR 1544.5 MHz 2400 bps Biphase-L PDS receiver (C/S T.003).
#define _GNU_SOURCE
#include "dsp.h"
#include "fgb.h"
#include "input.h"
#include "leo_demod.h"
#include "out.h"
#include "pds.h"
#include "version.h"

#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

static volatile sig_atomic_t stop_req = 0;
static void on_sig(int sig) { (void)sig; stop_req = 1; }

static double wall_now_ms(void) {
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec / 1000.0;
}

typedef struct {
	double start_ms;         // epoch ms of sample 0 (0 if unknown)
	int live;                // 1 for live SDR (use wall-clock UTC so multi-day runs never drift)
	double downlink_hz;      // nominal LEOSAR downlink (1544.5e6)
	int emit_carrier;        // 1 to emit carrier telemetry records
	int quiet;
	long long n_pds_msgs;
	long long n_carrier_recs;
} app_ctx_t;

static void fmt_utc_ms(double ms, char out[64]) {
	time_t sec = (time_t)(ms / 1000.0);
	int rem = (int)llround(ms - (double)sec * 1000.0);
	if (rem < 0) { sec--; rem += 1000; }
	if (rem >= 1000) { sec++; rem -= 1000; }
	struct tm tm;
	gmtime_r(&sec, &tm);
	snprintf(out, 64, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
	         tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
	         tm.tm_hour, tm.tm_min, tm.tm_sec, rem);
}

static void on_msg(const pds_msg_t *m, const leo_telemetry_t *tel, void *vctx) {
	app_ctx_t *ctx = (app_ctx_t *)vctx;
	ctx->n_pds_msgs++;

	double rx_ms = ctx->live ? wall_now_ms()
	             : (ctx->start_ms > 0.0 ? ctx->start_ms + tel->sample_time_s * 1000.0 : 0.0);
	char utc[64] = "";
	if (rx_ms > 0.0) fmt_utc_ms(rx_ms, utc);

	const char *sarp_str = m->kind == SARP_SARSAT_3 ? "SARP-3"
	                     : m->kind == SARP_COSPAS_2 ? "COSPAS-SARP-2" : "UNKNOWN";

	jbuf_t jb = {0};
	jb_raw(&jb, "{");
	jb_key(&jb, "type"); jb_str(&jb, "pds_msg");
	if (utc[0]) { jb_key(&jb, "utc"); jb_str(&jb, utc); }
	jb_key(&jb, "t_s"); jb_printf(&jb, "%.3f", tel->sample_time_s);
	jb_key(&jb, "sarp"); jb_str(&jb, sarp_str);
	jb_key(&jb, "hex"); jb_str(&jb, m->hex);
	jb_key(&jb, "country"); jb_printf(&jb, "%d", m->country);
	jb_key(&jb, "long"); jb_raw(&jb, m->fgb.long_frame ? "true" : "false");
	jb_key(&jb, "orbitography"); jb_raw(&jb, m->orbitography ? "true" : "false");
	jb_key(&jb, "realtime"); jb_raw(&jb, m->realtime ? "true" : "false");
	jb_key(&jb, "latest"); jb_raw(&jb, m->latest ? "true" : "false");
	jb_key(&jb, "f_406_hz"); jb_printf(&jb, "%.3f", m->f_406_hz);
	jb_key(&jb, "dop_raw"); jb_printf(&jb, "%d", (int)m->dop_raw);
	jb_key(&jb, "dop_par_ok"); jb_raw(&jb, m->dop_par_ok ? "true" : "false");
	jb_key(&jb, "time_raw"); jb_printf(&jb, "%u", m->time_raw);
	jb_key(&jb, "time_par_ok"); jb_raw(&jb, m->time_par_ok ? "true" : "false");
	jb_key(&jb, "time_rel_s"); jb_printf(&jb, "%.3f", m->time_rel_s);
	if (m->cospas_utc_s >= 0.0) {
		jb_key(&jb, "cospas_utc_s"); jb_printf(&jb, "%.3f", m->cospas_utc_s);
	}
	jb_key(&jb, "pe_dbm"); jb_printf(&jb, "%.2f", m->pe_dbm);
	if (!isnan(m->sno_dbhz)) {
		jb_key(&jb, "sno_dbhz"); jb_printf(&jb, "%.1f", m->sno_dbhz);
	}
	if (m->dru > 0) { jb_key(&jb, "dru"); jb_printf(&jb, "%d", m->dru); }
	jb_key(&jb, "bch1_flips"); jb_printf(&jb, "%d", m->fgb.bch1_flips);
	jb_key(&jb, "bch2_flips"); jb_printf(&jb, "%d", m->fgb.bch2_flips);
	jb_key(&jb, "pdf2"); jb_printf(&jb, "%d", m->fgb.pdf2);
	jb_key(&jb, "sync_errs"); jb_printf(&jb, "%d", m->sync_errs);
	jb_key(&jb, "msg_sync_errs"); jb_printf(&jb, "%d", m->msg_sync_errs);
	jb_key(&jb, "inverted"); jb_raw(&jb, m->inverted ? "true" : "false");
	jb_key(&jb, "block"); jb_printf(&jb, "%d", m->block_num);
	jb_key(&jb, "slot"); jb_printf(&jb, "%d", m->slot);
	jb_key(&jb, "dl_doppler_hz"); jb_printf(&jb, "%.1f", tel->doppler_hz);
	jb_key(&jb, "dl_cn0_dbhz"); jb_printf(&jb, "%.2f", isnan(tel->cn0_dbhz) ? 0.0 : tel->cn0_dbhz);
	jb_key(&jb, "dl_ebn0_db"); jb_printf(&jb, "%.2f", isnan(tel->ebn0_db) ? 0.0 : tel->ebn0_db);
	jb_key(&jb, "mean_llr"); jb_printf(&jb, "%.2f", m->mean_bit_llr);
	jb_raw(&jb, "}");
	out_emit(jb.s);
	jb_free(&jb);
}

static void on_tel(const leo_telemetry_t *tel, void *vctx) {
	app_ctx_t *ctx = (app_ctx_t *)vctx;
	if (!ctx->emit_carrier) return;
	ctx->n_carrier_recs++;

	double rx_ms = ctx->live ? wall_now_ms()
	             : (ctx->start_ms > 0.0 ? ctx->start_ms + tel->sample_time_s * 1000.0 : 0.0);
	char utc[64] = "";
	if (rx_ms > 0.0) fmt_utc_ms(rx_ms, utc);

	jbuf_t jb = {0};
	jb_raw(&jb, "{");
	jb_key(&jb, "type"); jb_str(&jb, "carrier");
	if (utc[0]) { jb_key(&jb, "utc"); jb_str(&jb, utc); }
	jb_key(&jb, "t_s"); jb_printf(&jb, "%.3f", tel->sample_time_s);
	jb_key(&jb, "locked"); jb_raw(&jb, tel->carrier_locked ? "true" : "false");
	jb_key(&jb, "pds_locked"); jb_raw(&jb, tel->pds_locked ? "true" : "false");
	jb_key(&jb, "doppler_hz"); jb_printf(&jb, "%.2f", tel->doppler_hz);
	jb_key(&jb, "rate_hz_s"); jb_printf(&jb, "%.2f", tel->doppler_rate_hz_s);
	if (!isnan(tel->cn0_dbhz)) { jb_key(&jb, "cn0_dbhz"); jb_printf(&jb, "%.2f", tel->cn0_dbhz); }
	if (!isnan(tel->ebn0_db)) { jb_key(&jb, "ebn0_db"); jb_printf(&jb, "%.2f", tel->ebn0_db); }
	if (!isnan(tel->mod_idx_rad)) { jb_key(&jb, "mod_idx_rad"); jb_printf(&jb, "%.3f", tel->mod_idx_rad); }
	jb_key(&jb, "bit_rate_hz"); jb_printf(&jb, "%.2f", tel->bit_rate_hz);
	jb_key(&jb, "blocks_ok"); jb_printf(&jb, "%lld", tel->blocks_ok);
	jb_key(&jb, "msgs_ok"); jb_printf(&jb, "%lld", tel->msgs_ok);
	jb_key(&jb, "msgs_fail"); jb_printf(&jb, "%lld", tel->msgs_fail);
	jb_key(&jb, "slots_idle"); jb_printf(&jb, "%lld", tel->slots_idle);
	jb_key(&jb, "slots_hk"); jb_printf(&jb, "%lld", tel->slots_hk);
	jb_raw(&jb, "}");
	out_emit(jb.s);
	jb_free(&jb);
}

static double parse_start_utc(const char *s) {
	// Accepts unix epoch seconds (float) OR ISO-8601 "YYYY-MM-DDTHH:MM:SS[.fff]Z"
	if (!s || !*s) return 0.0;
	if (strchr(s, 'T') || strchr(s, '-')) {
		struct tm tm = {0};
		double frac = 0.0;
		char *rest = strptime(s, "%Y-%m-%dT%H:%M:%S", &tm);
		if (rest) {
			if (*rest == '.') frac = atof(rest);
			return ((double)timegm(&tm) + frac) * 1000.0;
		}
	}
	return atof(s) * 1000.0;
}

static void usage(void) {
	fprintf(stderr,
		"leosar-rx %s — Cospas-Sarsat LEOSAR 1544.5 MHz 2400 bps PDS receiver (C/S T.003)\n"
		"Usage: leosar-rx -i SOURCE [options]\n"
		"  -i SOURCE        File, .sigmf-meta, '-', airspy[:SN], hackrf[:SN], rtl_tcp:H:P, spyserver:H:P\n"
		"  -f FORMAT        Sample format for raw files: cu8, cs8, cs16, cf32\n"
		"  -s RATE          Input sample rate (Hz), e.g. 2.5e6\n"
		"  -c FREQ          SDR centre frequency (Hz), default 1544.5e6 (use 1544.25e6 for offset tuning)\n"
		"  -d FREQ          Target LEOSAR downlink frequency (Hz), default 1544.5e6\n"
		"  -g GAIN          Live SDR gain (airspy 0-21; hackrf LNA,VGA e.g. 32,20)\n"
		"  -b               Enable live SDR bias-tee\n"
		"  --amp            Enable HackRF RF amplifier\n"
		"  --ppm PPM        Frequency correction (ppm)\n"
		"  --dc-notch HZ    Acquisition DC notch half-width (Hz), default 0 (auto 400 when center==downlink)\n"
		"  --max-dop HZ     Max acquisition Doppler search (Hz), default 45000\n"
		"  --acq-snr DB     Acquisition FFT SNR threshold (dB), default 12.0\n"
		"  --pll-bw HZ      Steady-state Type-III PLL bandwidth (Hz), default 35.0\n"
		"  --chase L        Chase-II order for soft BCH decoding (0..12), default 8\n"
		"  --start-utc VAL  Start time for file input (ISO-8601 or unix epoch seconds)\n"
		"  --carrier-iv S   Carrier telemetry interval when locked (s), default 1.0 (0 = off)\n"
		"  --archive DIR    Write daily DIR/leosar-YYYY-MM-DD.jsonl\n"
		"  -u, --udp H:P    Send JSONL records via UDP (comma-separated, up to 8)\n"
		"  -q               Suppress JSONL to stdout (use with --archive / --udp)\n"
		"  -V, --version    Print version and exit\n",
		LEOSAR_VERSION);
}

int main(int argc, char **argv) {
	const char *in_spec = NULL;
	const char *gain = NULL;
	const char *archive_dir = NULL;
	const char *start_utc_str = NULL;
	int fmt = -1;
	double rate = 0.0;
	double center_hz = 1544.5e6;
	double downlink_hz = 1544.5e6;
	int bias = 0, amp = 0, quiet = 0;
	double ppm = 0.0;
	double dc_notch_hz = -1.0;
	double max_dop_hz = 45000.0;
	double acq_snr_db = 12.0;
	double pll_bw_hz = 35.0;
	double carrier_iv = 1.0;
	int chase_L = 8;

	enum {
		OPT_AMP = 256, OPT_PPM, OPT_DC_NOTCH, OPT_MAX_DOP, OPT_ACQ_SNR,
		OPT_PLL_BW, OPT_CHASE, OPT_START_UTC, OPT_CARRIER_IV, OPT_ARCHIVE
	};
	static const struct option longopts[] = {
		{"amp",        no_argument,       NULL, OPT_AMP},
		{"ppm",        required_argument, NULL, OPT_PPM},
		{"dc-notch",   required_argument, NULL, OPT_DC_NOTCH},
		{"max-dop",    required_argument, NULL, OPT_MAX_DOP},
		{"acq-snr",    required_argument, NULL, OPT_ACQ_SNR},
		{"pll-bw",     required_argument, NULL, OPT_PLL_BW},
		{"chase",      required_argument, NULL, OPT_CHASE},
		{"start-utc",  required_argument, NULL, OPT_START_UTC},
		{"carrier-iv", required_argument, NULL, OPT_CARRIER_IV},
		{"archive",    required_argument, NULL, OPT_ARCHIVE},
		{"udp",        required_argument, NULL, 'u'},
		{"version",    no_argument,       NULL, 'V'},
		{"help",       no_argument,       NULL, 'h'},
		{0, 0, 0, 0}
	};

	int opt;
	while ((opt = getopt_long(argc, argv, "i:f:s:c:d:g:u:bqVh", longopts, NULL)) != -1) {
		switch (opt) {
		case 'i': in_spec = optarg; break;
		case 'f': fmt = iq_format_parse(optarg); if (fmt < 0) { fprintf(stderr, "Unknown format: %s\n", optarg); return 1; } break;
		case 's': rate = atof(optarg); break;
		case 'c': center_hz = atof(optarg); break;
		case 'd': downlink_hz = atof(optarg); break;
		case 'g': gain = optarg; break;
		case 'b': bias = 1; break;
		case 'q': quiet = 1; break;
		case 'V': printf("leosar-rx %s\n", LEOSAR_VERSION); return 0;
		case 'h': usage(); return 0;
		case OPT_AMP: amp = 1; break;
		case OPT_PPM: ppm = atof(optarg); break;
		case OPT_DC_NOTCH: dc_notch_hz = atof(optarg); break;
		case OPT_MAX_DOP: max_dop_hz = atof(optarg); break;
		case OPT_ACQ_SNR: acq_snr_db = atof(optarg); break;
		case OPT_PLL_BW: pll_bw_hz = atof(optarg); break;
		case OPT_CHASE: chase_L = atoi(optarg); break;
		case OPT_START_UTC: start_utc_str = optarg; break;
		case OPT_CARRIER_IV: carrier_iv = atof(optarg); break;
		case OPT_ARCHIVE: archive_dir = optarg; break;
		case 'u': if (out_add_udp(optarg)) return 1; break;
		default: usage(); return 1;
		}
	}

	if (!in_spec) { usage(); return 1; }
	if (archive_dir && out_set_archive(archive_dir)) return 1;
	out_init(!quiet);
	fgb_init();

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	input_t *in = NULL;
	if (input_is_live(in_spec)) {
		live_opts_t lo = {
			.center_hz = center_hz,
			.rate = rate,
			.half_span = fabs(downlink_hz - center_hz) + max_dop_hz + 30000.0,
			.gain = gain,
			.bias = bias,
			.amp = amp,
			.ppm = ppm
		};
		in = input_open_live(in_spec, &lo);
	} else {
		in = input_open_file(in_spec, fmt);
		if (in) {
			if (rate > 0.0) in->rate = rate;
			if (center_hz > 0.0 && in->center_hz <= 0.0) in->center_hz = center_hz;
		}
	}
	if (!in) return 1;
	if (in->rate <= 0.0) {
		fprintf(stderr, "leosar-rx: sample rate required (-s)\n");
		in->close(in);
		return 1;
	}
	if (in->center_hz <= 0.0) in->center_hz = center_hz;

	double f_off = downlink_hz - in->center_hz;
	if (dc_notch_hz < 0.0) {
		// Automatically notch SDR DC spike only if the target downlink sits right at DC
		dc_notch_hz = fabs(f_off) < 1000.0 ? 400.0 : 0.0;
	}

	// Stage-1 channeliser: mix f_off to DC and decimate to ~125 kS/s (covers +/-45 kHz Doppler + PDS + noise ref)
	int D1 = (int)floor(in->rate / 120000.0);
	if (D1 < 1) D1 = 1;
	double fs_w = in->rate / (double)D1;
	chan_stream_t *ch = NULL;
	if (D1 > 1 || fabs(f_off) > 1.0) {
		double bw = fmin(105000.0, 0.84 * fs_w);
		ch = chan_stream_new(in->rate, f_off, D1, bw);
	}

	app_ctx_t ctx = {
		.start_ms = start_utc_str ? parse_start_utc(start_utc_str) : in->start_ms,
		.live = in->live,
		.downlink_hz = downlink_hz,
		.emit_carrier = carrier_iv > 0.0,
		.quiet = quiet
	};

	leo_demod_cfg_t dcfg = {
		.fs = fs_w,
		.max_doppler_hz = max_dop_hz,
		.dc_notch_hz = dc_notch_hz,
		.acq_snr_db = acq_snr_db,
		.pll_bw_hz = pll_bw_hz,
		.tel_interval_s = carrier_iv > 0.0 ? carrier_iv : 1.0,
		.tel_idle_s = carrier_iv > 0.0 ? fmax(30.0, carrier_iv) : 30.0,
		.chase_L = chase_L,
		.on_msg = on_msg,
		.on_tel = on_tel,
		.cb_ctx = &ctx
	};
	leo_demod_t *demod = leo_demod_new(&dcfg);

	fprintf(stderr, "leosar-rx %s: %s, %.0f S/s at %.4f MHz -> target %.4f MHz (off %+.1f kHz, D1=%d -> %.1f kS/s, dc_notch=%.0f Hz)\n",
	        LEOSAR_VERSION, in->name, in->rate, in->center_hz / 1e6, downlink_hz / 1e6,
	        f_off / 1e3, D1, fs_w / 1e3, dc_notch_hz);

	const int CHUNK = 65536;
	float *raw_iq = malloc(sizeof(float) * 2 * (size_t)CHUNK);
	cf_t *in_cf = malloc(sizeof(cf_t) * (size_t)CHUNK);
	cf_t *bb_cf = malloc(sizeof(cf_t) * (size_t)(CHUNK / D1 + 256));

	long long total_in = 0;
	while (!stop_req) {
		int got = in->read(in, raw_iq, CHUNK);
		if (got <= 0) break;
		total_in += got;
		for (int i = 0; i < got; i++) in_cf[i] = raw_iq[2 * i] + raw_iq[2 * i + 1] * I;
		if (ch) {
			size_t nw = chan_stream_push(ch, in_cf, (size_t)got, bb_cf, (size_t)(CHUNK / D1 + 256));
			if (nw > 0) leo_demod_push(demod, bb_cf, nw);
		} else {
			leo_demod_push(demod, in_cf, (size_t)got);
		}
	}

	leo_telemetry_t fin;
	leo_demod_get_telemetry(demod, &fin);
	fprintf(stderr, "leosar-rx done: %.2f s processed, blocks_ok=%lld, msgs_ok=%lld, msgs_fail=%lld, idle=%lld, hk=%lld\n",
	        (double)total_in / in->rate, fin.blocks_ok, fin.msgs_ok, fin.msgs_fail, fin.slots_idle, fin.slots_hk);

	free(raw_iq);
	free(in_cf);
	free(bb_cf);
	leo_demod_free(demod);
	if (ch) chan_stream_free(ch);
	in->close(in);
	out_close();
	return 0;
}
