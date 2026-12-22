//@file glass2.c
// GLASS 2: hundreds of MHz on one screen, with the strongest signal of each part kept. After Looking Glass on the PortaPack. Receive only.
// v6: chunky gradient bars with floating peak caps, AUTO peak, falling old peaks, the next strongest signals under the frequency,
//     and ZOOM (8 in, 9 out) to look at a small piece of the band with much finer bars.
//(Modified version with better looking graphics, zoom: 8_9 and autosearch search: *)
#include "app/userapp.h"

#define PITCH 2                   // distance between bars in px: 3 = 41 bars, 2 = 61 bars (then set BARW 1 or 2)
#define BARW  1                   // bar width, the rest is the gap
#define COLS  (123 / PITCH)       // number of bars
#define X0    2
#define BX(c) (X0 + (c) * PITCH)
#define STEP 2500u               // 25 kHz, in 10 Hz
static const struct { uint32_t lo, hi; char name[9]; } BAND[] = {
	{  1800000u,  66000000u, "18-660" }, { 10800000u, 17400000u, "108-174" }, { 14400000u, 14800000u, "2M" },
	{ 22000000u, 22500000u, "1.25M" },   { 40000000u, 47000000u, "400-470" }, { 43000000u, 45000000u, "70CM" },
	{ 84000000u, 130000000u, "840-1300" },
};
#define BANDS ((int)(sizeof BAND / sizeof BAND[0]))   // digits 1 to BANDS choose a band; 8 and 9 are zoom, so keep BANDS at 7 or less

// Layout: title | big frequency + AUTO/SNR | HIST lines | spectrum | baseline + marker | band edges and level
#define FREQ_Y   16
#define FREQ_MAX 8                        // characters of the big frequency
#define INFO_X   98                       // column right of the frequency: AUTO / MAN and SNR
#define HIST     3                        // lines under the frequency, 0 to 3. Fewer lines = a taller spectrum (each line is 8 px)
#define HIST_Y   (FREQ_Y + 18)
#define TOP      (HIST_Y + HIST * 8 + 2)  // first row of the spectrum
#define BASE_Y   112                      // baseline
#define TALL     (BASE_Y - TOP)           // height of the spectrum, rows TOP .. BASE_Y-1
#define MARK_Y   (BASE_Y + 1)             // cursor arrow and scale ticks, 5 rows
#define RANGE_Y  119                      // band edges and dBm
#define SIDE_X   84                       // right column of the HIST lines
#define T_MID    (TALL * 30 / 100)        // colour changes with the height: low, middle, top
#define T_HI     (TALL * 54 / 100)

// AUTO peak: how calm it is
#define SIGNAL   16                       // a peak must stand this far over the average to count (8 dB, in half dB)
#define BETTER   8                        // and be this much stronger than where the cursor is now (4 dB)
#define JUMP     20                       // a signal this much stronger (10 dB), or one where there was nothing, is taken at once
#define DWELL    4                        // a slightly stronger one has to stay on top for this many looks before the cursor goes there
#define TRACK    4                        // AUTO looks at the picture every TRACK ticks
#define LOOKS    4                        // frequencies measured per tick: more = a faster sweep, but the keys answer a bit later
#define LOOK_US  2800u                    // time spent on each frequency: less = faster, but noisier

// Falling peaks: each bar is checked again at its best frequency, one bar per tick.
// A peak that is no longer heard there falls by 1/FALL of the way to what is heard now (bigger = slower).
// The cap above the bar falls much slower: half a dB per check.
#define FALL     4

#define FILL(x, y, w, h, c) ST7735S_FillRect((uint8_t)(x), (uint8_t)(y), (uint8_t)(w), (uint8_t)(h), (c))

static uint8_t  s_band, s_peak[COLS], s_cap[COLS], s_drawn[COLS], s_capd[COLS];
static uint16_t s_off[COLS];     // where in its column the peak was, in steps
static uint16_t s_at, s_round;
static uint8_t  s_cursor, s_cand, s_candn, s_chk, s_trk;
static bool     s_redraw, s_auto;
static uint32_t s_lo, s_hi;      // the part of the band on the screen (all of it, or a zoomed piece)
static int      s_hist[3];       // the next strongest bars, -1 for none

// what is on the screen now, so that only changes are drawn
static uint8_t  s_curd = 255, s_bandd = 255, s_autod = 255;
static uint32_t s_fd, s_lod, s_hid;
static int      s_dd, s_sd;
static char     s_txt[6][14];
static uint16_t s_txc[6];

static uint32_t width(void) { return (s_hi - s_lo) / COLS; }
static uint32_t start(int c) { return s_lo + (uint32_t)c * width(); }
static uint16_t steps(void) { return (uint16_t)(width() / STEP + 1u); }
static bool zoomed(void) { return s_lo != BAND[s_band].lo || s_hi != BAND[s_band].hi; }
static uint32_t col_freq(int c)                          // best frequency heard in a column
{
	uint32_t f = (start(c) + STEP - 1u) / STEP * STEP + s_off[c] * STEP;

	return f > s_hi ? s_hi : f;
}
static uint32_t peak_freq(void) { return col_freq(s_cursor); }

static int lvl(int raw)
{
	int h = (raw / 2 - 25) * TALL / 80;                 // -135 to -55 dBm

	return h < 0 ? 0 : h > TALL ? TALL : h;
}
static int level(int c) { return lvl(s_peak[c]); }
static int cap_level(int c) { return lvl(s_cap[c]); }

// ---- AUTO peak --------------------------------------------------------------

static int strongest(int *base)                         // strongest bar, and the average level
{
	int sum = 0, b = 0;

	for (int i = 0; i < COLS; i++) {
		sum += s_peak[i];
		if (s_peak[i] > s_peak[b])
			b = i;
	}
	*base = sum / COLS;
	return b;
}

static void go(int c)                                   // the cursor goes to bar c
{
	s_cursor = (uint8_t)c;
	s_redraw = true;
}

static void track(void)                                 // called every TRACK ticks
{
	int base, best = strongest(&base), cur = s_peak[s_cursor];
	int dist = best > s_cursor ? best - s_cursor : s_cursor - best;
	int cd = best > s_cand ? best - s_cand : s_cand - best;

	if (s_peak[best] < base + SIGNAL) {                 // only noise, stay where we are
		s_candn = 0;
		return;
	}
	if (dist <= 1) {                                    // the same signal, drifting a little: follow it
		if (s_peak[best] > cur)
			go(best);
		s_candn = 0;
	} else if (s_peak[best] >= cur + JUMP) {            // much stronger, or nothing here yet: go there at once
		go(best);
		s_candn = 0;
	} else if (s_peak[best] >= cur + BETTER) {          // slightly stronger: it has to stay on top for a while
		if (s_candn && cd <= 1)
			s_candn++;
		else {
			s_cand = (uint8_t)best;
			s_candn = 1;
		}
		if (s_candn >= DWELL) {
			go(best);
			s_candn = 0;
		}
	} else
		s_candn = 0;
}

static void wipe(void)
{
	for (int i = 0; i < COLS; i++) {
		s_peak[i] = 0;
		s_cap[i] = 0;
		s_drawn[i] = 255;                         // drawn again, empty
	}
	s_at = s_round = 0;
	s_candn = 0;
	s_redraw = true;
}

static void set_view(uint32_t lo, uint32_t hi)          // look at lo..hi, start again, cursor in the middle
{
	s_lo = lo;
	s_hi = hi;
	s_cursor = COLS / 2;
	wipe();
}

static void zoom(bool in)                               // in: a quarter of the span around the cursor. out: four times the span.
{
	uint32_t blo = BAND[s_band].lo, bhi = BAND[s_band].hi;
	uint32_t span = s_hi - s_lo, mid, lo, hi;

	if (in) {
		mid = s_peak[s_cursor] ? peak_freq() : start(s_cursor) + width() / 2u;
		span /= 4u;
		if (span < COLS * STEP)                         // not finer than one 25 kHz step per bar
			span = COLS * STEP;
	} else {
		mid = s_lo + span / 2u;
		span *= 4u;
	}
	if (span >= bhi - blo) {                            // all of the band again
		lo = blo;
		hi = bhi;
	} else {
		lo = mid > span / 2u ? mid - span / 2u : 0u;
		if (lo < blo)
			lo = blo;
		if (lo + span > bhi)
			lo = bhi - span;
		hi = lo + span;
	}
	if (lo != s_lo || hi != s_hi)
		set_view(lo, hi);
}

static void enter(void)
{
	RADIO_ProbeBegin();
	s_auto = true;
	set_view(BAND[s_band].lo, BAND[s_band].hi);
}

static void leave(void) { RADIO_ProbeEnd(); }

static AppsResult_t key(KEY_Code_t k)
{
	int d = KEY_Digit(k);

	if (k == KEY_ACT_EXIT)
		return APPS_EXIT;
	if (d >= 1 && d <= BANDS) {
		s_band = (uint8_t)(d - 1);
		set_view(BAND[s_band].lo, BAND[s_band].hi);
	} else if (d == 8)
		zoom(true);
	else if (d == 9)
		zoom(false);
	else if (k == KEY_HASH)
		wipe();
	else if (k == KEY_ACT_UP) {
		s_cursor = (uint8_t)((s_cursor + 1) % COLS);
		s_auto = false;                              // moved by hand: AUTO stops
	} else if (k == KEY_ACT_DOWN) {
		s_cursor = (uint8_t)((s_cursor + COLS - 1) % COLS);
		s_auto = false;
	} else if (k == KEY_STAR) {                  // AUTO on, and straight to the strongest one
		int base, best = strongest(&base);

		s_auto = true;
		s_candn = 0;
		if (s_peak[best] >= base + SIGNAL)
			s_cursor = (uint8_t)best;
	} else if (k == KEY_ACT_MENU && s_peak[s_cursor]) {
		gAppsTune = peak_freq();
		return APPS_TUNE;
	}
	s_redraw = true;
	return APPS_STAY;
}

// ---- the lines under the frequency -------------------------------------------

static void show_line(int n, int x, int y, const char *s, uint16_t col, int w)   // draws a line only when it changed
{
	char *t = s_txt[n];
	int i;

	for (i = 0; s[i] && i < 13; i++)
		if (t[i] != s[i])
			break;
	if (s[i] == 0 && t[i] == 0 && s_txc[n] == col)
		return;
	for (i = 0; s[i] && i < 13; i++)
		t[i] = s[i];
	t[i] = 0;
	s_txc[n] = col;
	UI_PrintPadded(s, (uint8_t)x, (uint8_t)y, col, COLOR_BG, w);
}

static void top3(int base)                              // the next strongest signals, not the one under the cursor
{
	for (int r = 0; r < 3; r++) {
		int best = -1;

		for (int i = 0; i < COLS; i++) {
			bool ok = s_peak[i] >= base + SIGNAL && (i > s_cursor ? i - s_cursor : s_cursor - i) > 1;

			for (int q = 0; q < r && ok; q++)
				if (s_hist[q] >= 0 && (i > s_hist[q] ? i - s_hist[q] : s_hist[q] - i) <= 1)
					ok = false;
			if (ok && (best < 0 || s_peak[i] > s_peak[best]))
				best = i;
		}
		s_hist[r] = best;
	}
}

static int count_sig(int base)                          // how many separate peaks stand out
{
	int n = 0;

	for (int i = 0; i < COLS; i++)
		if (s_peak[i] >= base + SIGNAL && (i == 0 || s_peak[i] >= s_peak[i - 1]) && (i == COLS - 1 || s_peak[i] > s_peak[i + 1]))
			n++;
	return n;
}

static void rows(int base)
{
	char b[22], *o;

	top3(base);
	for (int r = 0; r < HIST; r++) {
		int i = s_hist[r], y = HIST_Y + r * 8;

		if (i < 0)
			show_line(r, 2, y, "", COLOR_DIM, 13);
		else {
			int h = level(i);

			o = APPS_FormatMhz(b, col_freq(i));
			if (o - b > FREQ_MAX)
				o = b + FREQ_MAX;
			o = Put(o, " ");
			o = PutInt(o, (int)s_peak[i] / 2 - 160);
			*o = 0;
			show_line(r, 2, y, b, h > T_HI ? COLOR_RX : h > T_MID ? COLOR_WARN : COLOR_ACCENT, 13);
		}
		if (r == 0) {                                   // noise floor
			o = Put(b, "FLR");
			o = PutInt(o, base / 2 - 160);
		} else if (r == 1) {                            // how many peaks
			o = Put(b, "SIG ");
			o = PutInt(o, count_sig(base));
		} else {                                        // frequency span of one bar
			int w = (int)(width() / 100u);              // in kHz

			o = Put(b, "BAR");
			if (w >= 10000) {
				o = PutInt(o, w / 1000);
				o = Put(o, "M");
			} else if (w >= 1000) {
				o = PutInt(o, w / 1000);
				o = Put(o, ".");
				o = PutInt(o, w % 1000 / 100);
				o = Put(o, "M");
			} else {
				o = PutInt(o, w);
				o = Put(o, "K");
			}
		}
		*o = 0;
		show_line(3 + r, SIDE_X, y, b, COLOR_DIM, 7);
	}
}

// ---- drawing ----------------------------------------------------------------

static void bar(int c)
{
	int x = BX(c), h = level(c), hc = cap_level(c), yt = BASE_Y - h, gap = yt - TOP, ycap;

	if (gap) {                                        // the empty part above the bar
		FILL(x, TOP, PITCH, gap, COLOR_BG);
		if (!(c & 1))                                 // dashed grid at 25, 50, 75 %
			for (int k = 1; k <= 3; k++) {
				int y = TOP + TALL * k / 4;

				if (y < TOP + gap)
					FILL(x, y, PITCH, 1, COLOR_DIM);
			}
		if (c == s_cursor)                            // dashed guide line above the cursor
			for (int y = TOP; y < TOP + gap; y += 2)
				FILL(x, y, BARW, 1, COLOR_DIM);
	}
	if (h) {                                          // gradient: the higher, the hotter
		int a = h < T_MID ? h : T_MID;
		int b = h < T_HI ? h : T_HI;

		FILL(x, BASE_Y - a, BARW, a, COLOR_ACCENT);
		if (b > a)
			FILL(x, BASE_Y - b, BARW, b - a, COLOR_WARN);
		if (h > b)
			FILL(x, BASE_Y - h, BARW, h - b, COLOR_RX);
	}
	ycap = hc >= h + 2 ? BASE_Y - hc : c == s_cursor ? yt - 2 : -1;   // the cap floats above the bar; the cursor always has one
	if (ycap >= TOP)
		FILL(x, ycap, BARW, 1, COLOR_TEXT);
	s_drawn[c] = (uint8_t)h;
	s_capd[c] = (uint8_t)hc;
}

static void marker(void)
{
	int x = BX(s_cursor);

	FILL(0, MARK_Y, LCD_WIDTH, 5, COLOR_BG);
	for (int k = 0; k <= 4; k++)                                    // scale ticks: 0, 25, 50, 75, 100 %
		FILL(X0 + COLS * PITCH * k / 4, MARK_Y + 3, 1, 2, COLOR_DIM);
	FILL(x, MARK_Y, BARW, 1, COLOR_TEXT);                           // arrow under the cursor
	FILL(x - 1, MARK_Y + 1, BARW + 2, 1, COLOR_TEXT);
	FILL(x - 2, MARK_Y + 2, BARW + 4, 1, COLOR_TEXT);
}

static char *edge(char *b, uint32_t v)                              // an edge in MHz; with decimals when zoomed in
{
	char *o = PutInt(b, (int)(v / 100000u));

	if (zoomed()) {
		bool big = v >= 100000000u;                                 // 1000 MHz and up: one decimal keeps it short
		int fr = (int)(v % 100000u / (big ? 10000u : 1000u));

		o = Put(o, ".");
		if (!big && fr < 10)
			o = Put(o, "0");
		o = PutInt(o, fr);
	}
	*o = 0;
	return o;
}

static void range(void)                                             // left and right edge of what is on the screen
{
	char b[10], *o;

	FILL(0, RANGE_Y, 40, 8, COLOR_BG);
	FILL(90, RANGE_Y, LCD_WIDTH - 90, 8, COLOR_BG);
	edge(b, s_lo);
	UI_PrintString(b, 2, RANGE_Y, COLOR_DIM, COLOR_BG, 1);
	o = edge(b, s_hi);
	UI_PrintString(b, (uint8_t)(126 - 6 * (int)(o - b)), RANGE_Y, COLOR_DIM, COLOR_BG, 1);
}

static AppsResult_t tick(bool full)
{
	char b[22], *o;

	for (int i = 0; i < LOOKS; i++) {             // a few looks per tick
		uint32_t f = (start(s_at) + STEP - 1u) / STEP * STEP;
		uint16_t off = (uint16_t)((s_round * 37u + s_at * 11u) % steps());
		f += off * STEP;
		if (f <= s_hi) {
			unsigned v = RADIO_ProbeRssi(f, LOOK_US);
			v = v > 255u ? 255u : v;
			if (v >= s_peak[s_at]) {
				s_peak[s_at] = (uint8_t)v;
				s_off[s_at] = off;
				if (v > s_cap[s_at])
					s_cap[s_at] = (uint8_t)v;
			}
		}
		if (++s_at == COLS) {
			s_at = 0;
			s_round++;
			s_redraw = true;
		}
	}
	if (s_auto && ++s_trk >= TRACK) {             // AUTO looks at the picture often, not only once per sweep
		s_trk = 0;
		track();
	}
	if (s_cap[s_chk]) {                           // one more look, at the best frequency of one bar: a gone signal falls
		unsigned v = RADIO_ProbeRssi(col_freq(s_chk), LOOK_US);

		v = v > 255u ? 255u : v;
		if (v >= s_peak[s_chk])
			s_peak[s_chk] = (uint8_t)v;
		else {
			unsigned dn = (s_peak[s_chk] - v) / FALL;

			s_peak[s_chk] = (uint8_t)(s_peak[s_chk] - (dn ? dn : 1u));
		}
		if (s_peak[s_chk] > s_cap[s_chk])
			s_cap[s_chk] = s_peak[s_chk];
		else if (s_cap[s_chk] > s_peak[s_chk])      // the cap falls slowly
			s_cap[s_chk]--;
	}
	if (++s_chk == COLS)
		s_chk = 0;
	if (full) {
		Clear("GLASS2", "");
		FILL(0, BASE_Y, LCD_WIDTH, 1, COLOR_DIM);
		for (int i = 0; i < COLS; i++)
			s_drawn[i] = 255;
		for (int i = 0; i < 6; i++)
			s_txt[i][0] = 1;                       // text lines are drawn again
		s_curd = s_bandd = s_autod = 255;          // everything below is drawn again
		s_fd = 0;
		s_dd = s_sd = 1000;
	}
	if (s_curd != s_cursor) {                      // cursor moved: its bar changes
		if (s_curd < COLS)
			s_drawn[s_curd] = 255;
		s_drawn[s_cursor] = 255;
		marker();
		s_curd = s_cursor;
	}
	for (int c = 0; c < COLS; c++)
		if (s_drawn[c] != level(c) || s_capd[c] != cap_level(c))
			bar(c);
	if (s_bandd != s_band || s_lod != s_lo || s_hid != s_hi) {
		UI_TitleRight(BAND[s_band].name, COLOR_INFO);
		range();
		s_bandd = s_band;
		s_lod = s_lo;
		s_hid = s_hi;
	}
	if (s_autod != (uint8_t)s_auto) {
		FILL(INFO_X, FREQ_Y, LCD_WIDTH - INFO_X, 8, COLOR_BG);
		UI_PrintString(s_auto ? "AUTO" : "MAN", INFO_X, FREQ_Y, s_auto ? COLOR_RX : COLOR_INFO, COLOR_BG, 1);
		s_autod = (uint8_t)s_auto;
	}
	if (full || s_redraw) {
		uint32_t f = peak_freq();
		int d = (int)s_peak[s_cursor] / 2 - 160, base, sv;

		s_redraw = false;
		strongest(&base);
		sv = s_peak[s_cursor] ? ((int)s_peak[s_cursor] - base) / 2 : -100;     // how far over the average, in dB
		sv = sv > 99 ? 99 : sv < -99 && sv != -100 ? -99 : sv;
		if (f != s_fd) {
			FILL(0, FREQ_Y, INFO_X, 16, COLOR_BG);
			o = APPS_FormatMhz(b, f);
			*o = 0;
			if (o - b > FREQ_MAX)
				b[FREQ_MAX] = 0;
			UI_PrintString(b, 2, FREQ_Y, COLOR_TEXT, COLOR_BG, 2);
			s_fd = f;
		}
		if (sv != s_sd) {
			FILL(INFO_X, FREQ_Y + 8, LCD_WIDTH - INFO_X, 8, COLOR_BG);
			if (sv == -100)
				Put(b, "--");
			else {
				o = Put(b, sv >= 0 ? "+" : "");
				o = PutInt(o, sv);
				Put(o, "DB");
			}
			UI_PrintString(b, INFO_X, FREQ_Y + 8, sv == -100 ? COLOR_DIM : sv >= 20 ? COLOR_RX : sv >= 10 ? COLOR_WARN : sv >= 0 ? COLOR_ACCENT : COLOR_DIM, COLOR_BG, 1);
			s_sd = sv;
		}
		if (d != s_dd) {
			int h = level(s_cursor);

			o = PutInt(b, d);
			Put(o, " DBM");
			UI_PrintPadded(b, 40, RANGE_Y, !s_peak[s_cursor] ? COLOR_DIM : h > T_HI ? COLOR_RX : h > T_MID ? COLOR_WARN : COLOR_ACCENT, COLOR_BG, 8);
			s_dd = d;
		}
		rows(base);
	}
	return APPS_STAY;
}

USER_APP("GLASS V2", enter, key, tick, leave, "1-7  BAND\n8  ZOOM IN\n9  ZOOM OUT\n*  AUTO PEAK\nUP/DN  CURSOR BY HAND\nMENU  TUNE THERE\n#  START AGAIN\nEXIT  LEAVE");
