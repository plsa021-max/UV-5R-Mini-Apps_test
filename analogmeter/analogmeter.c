//@file analogmeter.c
/* ANALOG METER: a signal meter for fox hunting, drawn as a needle dial (after the stock SIGNAL METER, F4HWN's Fox Hunt).
 * Enhanced UI edition: double-arc scale, status badges, framed S9-grid history graph & section dividers. */
#include "app/userapp.h"
#include "app/app.h"
#include "app/keys.h"
#include "radio/radio.h"
#include "ui/screen_apps.h"
#include "ui/screen_main.h"

#define METER_SAMPLE_MS 100u
#define METER_SAY_MS    2000u

/* Layout (the screen is 128 x 128) */
#define NAME_Y    16                      /* top corners beside the dial */
#define DIAL_X    64                      /* pivot of the needle */
#define DIAL_Y    75
#define NEEDLE0   5                       /* the needle runs from this radius ... */
#define NEEDLE1   38                      /* ... to this one */
#define MARK0     41                      /* peak mark sits inside the double-arc track */
#define MARK1     44
#define ARC_IN    40                      /* inner arc of the scale */
#define ARC_R     46                      /* outer arc of the scale */
#define LABEL_R   56
#define S9_STEP   38                      /* step (2 degrees each, 0 to 60) where S9 is */

#define BAR_SEGS  21                      /* dotted bar: 21 segments, 4 px each */
#define BAR_X     3
#define BAR_Y     84
#define BAR_H     11
#define VAL_X     91                      /* dBm now, and the peak under it */
#define VAL_Y     82

#define HY        100                     /* history graph box */
#define HH        15
#define HN        122                     /* samples in it: ~12.2 s at 100 ms */
#define BOTTOM_Y  119
#define TXTN      23

#define C_LINE    COLOR_ACCENT            /* history line */
#define C_HOT     COLOR_WARN              /* history line over S9 */
#define C_FILL    0x0194                  /* tmavě modrá průsvitná výplň pod grafem */


#define FILL(x, y, w, h, c) ST7735S_FillRect((uint8_t)(x), (uint8_t)(y), (uint8_t)(w), (uint8_t)(h), (c))

static int16_t   s_dbm, s_peak;
static bool      s_open, s_tx, s_tick_snd;
static char      s_left[8], s_right[16], s_bottom[22], s_sun[10];
static int16_t   s_hist[HN];
static uint16_t  s_hn, s_ms, s_tick_ms, s_say_ms;
static uint32_t  s_typed_v;
static uint8_t   s_typed;

/* screen state cache */
static int       s_nq;
static int       s_np = -1, s_pkd = -1;
static uint8_t   s_sg[BAR_SEGS];
static uint8_t   s_hl[HN], s_hhi[HN], s_hcc[HN];
static char      s_txt[9][TXTN + 1];
static uint16_t  s_txc[9], s_txbg[9];


/* sine and cosine of 0, 2, ... 60 degrees, times 256 */
static const uint16_t SIN8[31] = { 0, 9, 18, 27, 36, 44, 53, 62, 71, 79, 88, 96, 104, 112, 120, 128, 136, 143, 150, 158, 165, 171, 178, 184, 190, 196, 202, 207, 212, 217, 222 };
static const uint16_t COS8[31] = { 256, 256, 255, 255, 254, 252, 250, 248, 246, 243, 241, 237, 234, 230, 226, 222, 217, 212, 207, 202, 196, 190, 184, 178, 171, 165, 158, 150, 143, 136, 128 };

static int16_t dbm_now(void)
{
	uint16_t raw = RADIO_Rssi();
	return raw ? (int16_t)((int)(raw / 2u) - 160) : -160;
}

/* S-units from dBm: S9 = -93, 6 dB each below; "S9+10" above */
static void sunits(char *b, int16_t dbm)
{
	if (dbm >= -93) {
		int over = (dbm + 93) / 10 * 10;
		*b++ = 'S'; *b++ = '9';
		if (over > 0) {
			*b++ = '+';
			b = APPS_PutInt(b, over > 60 ? 60 : over);
		}
		*b = 0;
		return;
	}
	{
		int s = 9 - (-93 - dbm + 5) / 6;
		if (s < 0)
			s = 0;
		*b++ = 'S';
		*b++ = (char)('0' + s);
		*b = 0;
	}
}

static uint8_t hist_h(int16_t dbm)        /* -130..-40 dBm -> 0..HH-1 */
{
	int v = dbm < -130 ? -130 : dbm > -40 ? -40 : dbm;
	return (uint8_t)((v + 130) * (HH - 1) / 90);
}

static void copy(char *d, const char *s, unsigned n)
{
	while (n-- > 1 && *s)
		*d++ = *s++;
	*d = 0;
}

/* ---- the dial ---------------------------------------------------------------- */

static int pos(int dbm)
{
	if (dbm <= -141) {
		int p = 6 - (-141 - dbm) / 2;
		return p < 0 ? 0 : p;
	}
	if (dbm <= -93)
		return 6 + (dbm + 141) * 2 / 3;
	if (dbm >= -33)
		return 60;
	return S9_STEP + (dbm + 93) * 22 / 60;
}

static void pt(int step, int r, int *x, int *y)
{
	int k = step >= 30 ? step - 30 : 30 - step;
	int s = (int)(((unsigned)SIN8[k] * (unsigned)r + 128u) >> 8);
	int c = (int)(((unsigned)COS8[k] * (unsigned)r + 128u) >> 8);

	*x = DIAL_X + (step >= 30 ? s : -s);
	*y = DIAL_Y - c;
}

static void radial(int step, int r0, int r1, uint16_t col)
{
	for (int r = r0; r <= r1; r++) {
		int x, y;
		pt(step, r, &x, &y);
		FILL(x, y, 1, 1, col);
	}
}

static void needle(int step, uint16_t col)
{
	radial(step, NEEDLE0, NEEDLE1, col);
	/* slightly thicker base for a realistic needle taper */
	for (int r = NEEDLE0; r <= NEEDLE0 + 12; r++) {
		int x, y;
		pt(step, r, &x, &y);
		FILL(x - 1, y, 2, 1, col);
	}
}

static void mark(int step, uint16_t col)
{
	for (int r = MARK0; r <= MARK1; r++) {
		int x, y;
		pt(step, r, &x, &y);
		FILL(x, y, 2, 1, col);
	}
}

static void label(int dbm, const char *t, uint16_t col)
{
	int x, y, n = 0;

	while (t[n])
		n++;
	pt(pos(dbm), LABEL_R, &x, &y);
	UI_PrintString(t, (uint8_t)(x - 3 * n), (uint8_t)(y - 4), col, COLOR_BG, 1);
}

static void draw_hub(void)
{
	/* mechanical pivot screw look */
	FILL(DIAL_X - 3, DIAL_Y - 2, 7, 5, COLOR_DIM);
	FILL(DIAL_X - 2, DIAL_Y - 3, 5, 7, COLOR_DIM);
	FILL(DIAL_X - 2, DIAL_Y - 2, 5, 5, COLOR_TEXT);
	FILL(DIAL_X - 1, DIAL_Y - 1, 3, 3, COLOR_ACCENT);
}

static void scale(void)
{
	/* double arc forming a track for the peak marker */
	for (int s = 0; s <= 60; s++) {
		int x, y;
		uint16_t col = s >= S9_STEP ? COLOR_WARN : COLOR_DIM;
		pt(s, ARC_R, &x, &y);
		FILL(x, y, 1, 1, col);
		if (s % 2 == 0 || s >= S9_STEP) {
			pt(s, ARC_IN, &x, &y);
			FILL(x, y, 1, 1, col);
		}
	}
	/* end caps of the double arc */
	radial(0, ARC_IN, ARC_R, COLOR_DIM);
	radial(60, ARC_IN, ARC_R, COLOR_WARN);

	/* S1 to S9 ticks */
	for (int k = 0; k <= 8; k++)
		radial(pos(-141 + 6 * k), ARC_R + 1, ARC_R + (k % 2 == 0 ? 5 : 3), COLOR_TEXT);
	/* +10 to +60 ticks */
	for (int j = 1; j <= 6; j++)
		radial(pos(-93 + 10 * j), ARC_R + 1, ARC_R + (j % 2 == 0 ? 5 : 3), COLOR_WARN);

	label(-141, "1", COLOR_TEXT);
	label(-129, "3", COLOR_TEXT);
	label(-117, "5", COLOR_TEXT);
	label(-105, "7", COLOR_TEXT);
	label(-93, "9", COLOR_TEXT);
	label(-73, "20", COLOR_WARN);
	label(-53, "40", COLOR_WARN);
	label(-33, "60", COLOR_WARN);
}

static void swing(void)
{
	int d = pos(s_dbm) * 16 - s_nq;
	s_nq += d > 0 ? (d + 2) / 3 : -((-d + 7) / 8);
}

static void dial(bool full)
{
	int np = (s_nq + 8) >> 4;
	int pk = pos(s_peak);

	if (full) {
		scale();
		draw_hub();
		s_np = s_pkd = -1;
	}
	if (pk != s_pkd) {
		if (s_pkd >= 0)
			mark(s_pkd, COLOR_BG);
		mark(pk, COLOR_WARN);
		s_pkd = pk;
	}
	if (np != s_np) {
		if (s_np >= 0)
			needle(s_np, COLOR_BG);
		needle(np, COLOR_TEXT);
		draw_hub(); /* keep pivot clean over needle tail */
		s_np = np;
	}
}

/* ---- the dotted bar ----------------------------------------------------------- */

static uint16_t zone_col(int seg)
{
	int st = (seg * 60 + 30) / BAR_SEGS;
	return st < 22 ? COLOR_ACCENT : st < S9_STEP ? COLOR_RX : COLOR_WARN;
}

static void bar(void)
{
	int n = pos(s_dbm) * BAR_SEGS / 60;
	int pk = pos(s_peak) * BAR_SEGS / 60 - 1;

	for (int i = 0; i < BAR_SEGS; i++) {
		uint8_t st = i < n ? 1 : i == pk ? 2 : 0;
		int x = BAR_X + i * 4;

		if (st == s_sg[i])
			continue;
		if (st == 1)
			FILL(x, BAR_Y, 3, BAR_H, zone_col(i));
		else {
			FILL(x, BAR_Y, 3, BAR_H, COLOR_BG);
			if (st == 2)
				FILL(x + 1, BAR_Y, 1, BAR_H, COLOR_TEXT);
			else
				FILL(x, BAR_Y + BAR_H / 2 - 1, 3, 2, COLOR_DIM);
		}
		s_sg[i] = st;
	}
}

/* ---- history: framed chart with S9 reference line ----------------------------- */

static int hy(int i) { return HY + HH - 1 - hist_h(s_hist[i]); }

static void history(void)
{
	int y_s9 = HY + HH - 1 - hist_h(-93);

	for (int i = 0; i < HN; i++) {
		int x = 3 + i, lo = 255, hi = 255, cc = 2;

		if (i < s_hn) {
			int y = hy(i);
			int a = (y + (i > 0 ? hy(i - 1) : y)) / 2;
			int b = (y + (i + 1 < s_hn ? hy(i + 1) : y)) / 2;

			lo = y < a ? y : a;
			if (b < lo) lo = b;
			hi = y > a ? y : a;
			if (b > hi) hi = b;
			cc = s_hist[i] > -93;
		}
		if (s_hl[i] == lo && s_hhi[i] == hi && s_hcc[i] == cc)
			continue;

		/* clear background column */
		FILL(x, HY, 1, HH, COLOR_BG);

		/* subtle vertical time grid every 30 samples (3s) & S9 horizontal dotted line */
		if (i % 30 == 0 && i > 0) {
			for (int gy = HY + 1; gy < HY + HH; gy += 3)
				FILL(x, gy, 1, 1, COLOR_DIM);
		}
		if (i % 2 == 0)
			FILL(x, y_s9, 1, 1, COLOR_DIM);

		if (cc != 2) {
			if (hi < HY + HH - 1)
				FILL(x, hi + 1, 1, HY + HH - 1 - hi, C_FILL);
			FILL(x, lo, 1, hi - lo + 1, cc ? C_HOT : C_LINE);
			if (cc)
				FILL(x, lo, 1, 1, COLOR_TEXT); /* bright white crest when over S9 */
		}
		s_hl[i] = (uint8_t)lo;
		s_hhi[i] = (uint8_t)hi;
		s_hcc[i] = (uint8_t)cc;
	}
}

/* ---- text & badges ----------------------------------------------------------- */

static void show_badge(int n, int x, int y, const char *s, uint16_t fg, uint16_t bg, int w)
{
	char *t = s_txt[n];
	int i;

	for (i = 0; s[i] && i < TXTN; i++)
		if (t[i] != s[i])
			break;
	if (s[i] == 0 && t[i] == 0 && s_txc[n] == fg && s_txbg[n] == bg)
		return;
	for (i = 0; s[i] && i < TXTN; i++)
		t[i] = s[i];
	t[i] = 0;
	s_txc[n] = fg;
	s_txbg[n] = bg;
	UI_PrintPadded(s, (uint8_t)x, (uint8_t)y, fg, bg, w);
}

static void chan_line(char *b)
{
	char *o = b;
	const char *s = s_left;
	int n = 0;

	while (*s && n++ < 8)
		*o++ = *s++;
	*o++ = ' ';
	s = s_right;
	n = 0;
	while (*s && n++ < 12)
		*o++ = *s++;
	*o = 0;
}

static void draw_chrome(void)
{
	/* main section dividers */
	FILL(0, 14, 128, 1, COLOR_DIM);       /* under title bar */
	FILL(0, 80, 128, 1, COLOR_DIM);       /* between dial and bar */
	FILL(89, 81, 1, 17, COLOR_DIM);       /* vertical divider before dBm readout */
	FILL(0, 98, 128, 1, COLOR_DIM);       /* above history frame */

	/* history graph frame */
	FILL(2, HY - 1, 124, 1, COLOR_DIM);
	FILL(2, HY + HH, 124, 1, COLOR_DIM);
	FILL(2, HY, 1, HH, COLOR_DIM);
	FILL(125, HY, 1, HH, COLOR_DIM);

	/* bottom bar divider */
	FILL(0, 117, 128, 1, COLOR_DIM);
}

static void draw(bool full)
{
	char b[24], *o;
	uint16_t col;

	if (full) {
		Clear("ANALOG METER", "");
		draw_chrome();
		for (int i = 0; i < 9; i++) {
			s_txt[i][0] = 1;
			s_txbg[i] = 0xFFFF;
		}
		for (int i = 0; i < BAR_SEGS; i++)
			s_sg[i] = 255;
		for (int i = 0; i < HN; i++)
			s_hcc[i] = 255;
	}
	dial(full);
	bar();
	history();

	/* Top-left stacked tactical badges: TICK and SQL/RX */
	if (s_tick_snd)
		show_badge(1, 2, NAME_Y, "TICK", COLOR_BG, COLOR_ACCENT, 4);
	else
		show_badge(1, 2, NAME_Y, "MUTE", COLOR_DIM, COLOR_BG, 4);

	if (s_tx)
		show_badge(5, 2, NAME_Y + 9, "BUSY", COLOR_WARN, COLOR_BG, 4);
	else if (s_open)
		show_badge(5, 2, NAME_Y + 9, "SQL ", COLOR_BG, COLOR_RX, 4);
	else
		show_badge(5, 2, NAME_Y + 9, "MON ", COLOR_DIM, COLOR_BG, 4);

	/* Top-right stacked mode badges: VFO/MEM & RSSI */
	if (APP_ChannelMode())
		show_badge(6, 102, NAME_Y, "MEM ", COLOR_ACCENT, COLOR_BG, 4);
	else
		show_badge(6, 102, NAME_Y, "VFO ", COLOR_INFO, COLOR_BG, 4);
	
	/* Bottom-left of dial: Delta dB from peak */
	if (s_tx) {
		show_badge(8, 2, 69, "TX ON", COLOR_WARN, COLOR_BG, 5);
	} else if (s_dbm >= s_peak) {
		show_badge(8, 2, 69, "PEAK!", COLOR_RX, COLOR_BG, 5);
	} else {
		o = PutInt(b, s_dbm - s_peak);
		o = Put(o, "dB");
		*o = 0;
		show_badge(8, 2, 69, b, COLOR_DIM, COLOR_BG, 5);
	}

	/* Bottom-right of dial (above dBm/PK): S-units or TX */
	if (s_tx)
		show_badge(0, 96, 69, " TX  ", COLOR_BG, COLOR_WARN, 5);
	else
		show_badge(0, 96, 69, s_sun, COLOR_INFO, COLOR_BG, 5);

	/* Right digital readout box: current dBm & peak */
	col = s_tx ? COLOR_WARN : s_open ? COLOR_RX : COLOR_TEXT;
	o = PutInt(b, s_dbm);
	*o = 0;
	show_badge(2, VAL_X, VAL_Y, b, col, COLOR_BG, 6);

	o = Put(b, "PK");
	o = PutInt(o, s_peak);
	*o = 0;
	show_badge(3, VAL_X, VAL_Y + 8, b, COLOR_DIM, COLOR_BG, 6);

	/* Bottom channel / status line */
	if (s_bottom[0])
		show_badge(4, 2, BOTTOM_Y, s_bottom, COLOR_TEXT, COLOR_BG, 21);
	else {
		chan_line(b);
		show_badge(4, 2, BOTTOM_Y, b, COLOR_DIM, COLOR_BG, 21);
	}
}

/* ---- radio logic ------------------------------------------------------------- */

static void title(void)
{
	int ch = APP_Channel();
	const char *n = APP_ChannelName();

	if (ch >= 0) {
		unsigned k = (unsigned)ch + 1u;
		char *p = s_left;
		*p++ = 'M'; *p++ = 'R'; *p++ = ' ';
		*p++ = (char)('0' + k / 100u);
		*p++ = (char)('0' + k / 10u % 10u);
		*p++ = (char)('0' + k % 10u);
		*p = 0;
		if (n && n[0] && n[0] != ' ') {
			copy(s_right, n, sizeof s_right);
			return;
		}
	} else
		copy(s_left, "VFO", sizeof s_left);
	UI_FormatFreq(s_right, gVfo.freq);
}

static void fresh(void)
{
	title();
	s_dbm = dbm_now();
	s_peak = s_dbm;
	s_hn = 0;
	sunits(s_sun, s_dbm);
	s_nq = pos(s_dbm) * 16;
}

static void say(const char *t)
{
	copy(s_bottom, t, sizeof s_bottom);
	s_say_ms = METER_SAY_MS;
}

static void typed_text(void)
{
	char *p = s_bottom;
	uint32_t v = s_typed_v;
	bool ch = APP_ChannelMode();
	int n = ch ? 3 : 7;

	copy(p, ch ? "TUNE CH " : "TUNE ", sizeof s_bottom);
	while (*p)
		p++;
	for (int k = 0; k < n; k++)
		p[k] = (!ch && k == 3) ? '.' : '_';
	for (int k = s_typed - 1; k >= 0; k--) {
		p[(ch || k < 3) ? k : k + 1] = (char)('0' + v % 10u);
		v /= 10u;
	}
	p[n] = 0;
	s_say_ms = 0;
}

static void typed_tune(void)
{
	bool ch = APP_ChannelMode(), ok;

	if (ch)
		ok = APP_TuneChannel((int)s_typed_v - 1);
	else {
		uint32_t khz = s_typed_v;
		for (int k = s_typed; k < 6; k++)
			khz *= 10u;
		ok = APP_TuneFreq(khz * 100u);
	}
	s_typed = 0;
	s_bottom[0] = 0;
	if (ok)
		fresh();
	else
		say(ch ? "NO SUCH CHANNEL" : "NOT RECEIVED");
}

static void enter(void)
{
	s_tick_snd = false;
	s_bottom[0] = 0;
	s_tx = false;
	s_open = false;
	s_typed = 0;
	s_say_ms = 0;
	s_ms = s_tick_ms = 0;
	fresh();
}

static void leave(void) {}

static AppsResult_t key(KEY_Code_t k)
{
	int d = KEY_Digit(k);

	if (d >= 0) {
		s_typed_v = s_typed ? s_typed_v * 10u + (uint32_t)d : (uint32_t)d;
		s_typed++;
		if (s_typed >= (APP_ChannelMode() ? 3u : 6u))
			typed_tune();
		else
			typed_text();
	} else if (s_typed && k == KEY_ACT_MENU)
		typed_tune();
	else if (s_typed && k == KEY_ACT_EXIT) {
		s_typed = 0;
		s_bottom[0] = 0;
	} else if (k == KEY_ACT_EXIT)
		return APPS_EXIT;
	else if (k == KEY_VM) {
		s_typed = 0;
		s_bottom[0] = 0;
		APP_SetChannelMode(!APP_ChannelMode());
		fresh();
	} else if (k == KEY_ACT_UP || k == KEY_ACT_DOWN) {
		APP_Step(k == KEY_ACT_UP ? +1 : -1);
		fresh();
	} else if (k == KEY_STAR)
		s_tick_snd = !s_tick_snd;
	else if (k == KEY_HASH)
		s_peak = s_dbm;
	draw(false);
	return APPS_STAY;
}

static AppsResult_t tick(bool full)
{
	const char *why = APP_TxRefused();
	bool tx = RADIO_State() == RADIO_TX;

	if (tx != s_tx) {
		s_tx = tx;
		full = full || !tx;
	}
	if (why && !s_typed)
		say(why);
	if (s_say_ms && (s_say_ms = s_say_ms > APP_TICK_MS ? (uint16_t)(s_say_ms - APP_TICK_MS) : 0) == 0)
		s_bottom[0] = 0;
	s_ms = (uint16_t)(s_ms + APP_TICK_MS);
	if (s_ms >= METER_SAMPLE_MS) {
		s_ms = 0;
		if (!tx) {
			s_dbm = dbm_now();
			if (s_dbm > s_peak)
				s_peak = s_dbm;
			sunits(s_sun, s_dbm);
			s_open = RADIO_State() == RADIO_RX_OPEN;
			if (s_hn < HN)
				s_hist[s_hn++] = s_dbm;
			else {
				for (int i = 1; i < HN; i++)
					s_hist[i - 1] = s_hist[i];
				s_hist[HN - 1] = s_dbm;
			}
		}
	}
	if (!tx)
		swing();
	draw(full);
	if (s_tick_snd && !tx) {
		int v = s_dbm < -130 ? -130 : s_dbm > -50 ? -50 : s_dbm;
		uint16_t every = (uint16_t)(1000 - (v + 130) * 940 / 80);
		s_tick_ms = (uint16_t)(s_tick_ms + APP_TICK_MS);
		if (s_tick_ms >= every) {
			s_tick_ms = 0;
			RADIO_Beep(1800, 15);
		}
	}
	return APPS_STAY;
}

USER_APP_FULL("ANALOG METER", enter, key, tick, leave, false, true, "UP/DN  CH OR STEP\n0-9  FREQ OR CH\nMENU  USE TYPED FREQ\nV/M  VFO/MR\n*  TICK SOUND\n#  PEAK RESET\nPTT  TRANSMIT\nEXIT  LEAVE", 0);
