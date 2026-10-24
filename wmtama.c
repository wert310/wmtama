/*
 * wmtama - A Tamagotchi dockapp based on TamaLIB
 *
 * Copyright (C) 2021 Jean-Christophe Rona <jc@rona.fr> (TamaTool, from which
 * the HAL implementation and the key bindings are derived)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <getopt.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>

#include "lib/tamalib.h"

#include "state.h"
#include "icons.h"

#define APP_NAME			"wmtama"
#define APP_VERSION			"0.1"

#define ROM_NAME			"rom.bin"

#define DOCKAPP_SIZE			64

/* Layout of the 64x64 dockapp, like classic dockapps: a 3px transparent margin
 * showing the window manager tile, a 1px bevel, and inside it (56x56) a row of
 * 4 icons, the 32x16 LCD and another row of 4 icons. The LCD is scaled 1.75x to
 * 56x28 with a filter (area by default), see compute_taps().
 */
#define MARGIN				3
#define BEVEL_MIN			MARGIN
#define BEVEL_MAX			(DOCKAPP_SIZE - 1 - MARGIN)

#define LCD_X				4
#define LCD_Y				18
#define LCD_DEST_WIDTH			56
#define LCD_DEST_HEIGHT			28

#define ICON_TOP_Y			4
#define ICON_BOTTOM_Y			47
static const int icon_x[4] = { 4, 18, 32, 46 };

/* Number of colors between the unlit and lit pixel colors (both included)
 * used by the LCD filter
 */
#define LCD_SHADES			17

#define DEFAULT_COLOR_ON		"#40f040"
#define DEFAULT_COLOR_OFF		"#0c300c"
#define DEFAULT_COLOR_BG		"#000000"
#define COLOR_SHADOW			"#4a484a"
#define COLOR_HIGHLIGHT			"#c7c3c7"

/* The emulation is allowed to run ahead of real time by this amount before
 * sleeping, so that the dockapp wakes up ~50 times per second instead of
 * once per CPU instruction like TamaTool does.
 */
#define MAX_LEAD_US			20000
/* If the emulation lags behind by more than this (SIGSTOP, overloaded machine...),
 * it does not try to catch up.
 */
#define MAX_LAG_US			1000000

#define X_POLL_PERIOD_US		20000
/* Shorter clicks/key presses (e.g. touchpad taps) are stretched to this
 * duration, otherwise the ROM may not notice them
 */
#define MIN_PRESS_US			100000
#define AUTOSAVE_PERIOD_US		60000000

typedef enum {
	FILTER_NEAREST,
	FILTER_BILINEAR,
	FILTER_AREA,
} filter_t;

static const char *filter_names[] = {
	[FILTER_NEAREST] = "nearest",
	[FILTER_BILINEAR] = "bilinear",
	[FILTER_AREA] = "area",
};

/* A destination column/row blends 2 source columns/rows: src and src + 1,
 * the latter with weight w1 (out of 256)
 */
typedef struct {
	uint8_t src;
	uint16_t w1;
} tap_t;

typedef enum {
	SPEED_UNLIMITED = 0,
	SPEED_1X = 1,
	SPEED_10X = 10,
} emulation_speed_t;

static u12_t *g_program = NULL;
static uint32_t g_program_size = 0;

static char state_path[PATH_MAX] = "";

static Display *dpy;
static Window win, iconwin;
static Pixmap buffer;
static GC gc_bg, gc_on, gc_off, gc_shadow, gc_highlight;
static XImage *lcd_image;
static unsigned long lcd_shades[LCD_SHADES];
static filter_t filter = FILTER_AREA;
static tap_t taps_x[LCD_DEST_WIDTH], taps_y[LCD_DEST_HEIGHT];
static Atom wm_delete_window;
static int x_fd;
static Window prev_focus = None;

static bool_t windowed = 0;
static bool_t grab_focus = 1;
static bool_t use_bell = 0;

static bool_t matrix_buffer[LCD_HEIGHT][LCD_WIDTH] = {{0}};
static bool_t icon_buffer[ICON_NUM] = {0};
static bool_t is_audio_playing = 0;
static bool_t screen_dirty = 1;

static u8_t log_levels = LOG_ERROR;

static emulation_speed_t speed = SPEED_1X;

static timestamp_t last_x_poll_ts = 0;
static timestamp_t last_save_ts = 0;
static bool_t x_input_ready = 0;
static bool_t resync_needed = 0;

static timestamp_t press_ts[4];
static bool_t release_pending[4] = {0};

static volatile sig_atomic_t quit_requested = 0;


static void * hal_malloc(u32_t size)
{
	return malloc(size);
}

static void hal_free(void *ptr)
{
	free(ptr);
}

static void hal_halt(void)
{
	exit(EXIT_SUCCESS);
}

static bool_t hal_is_log_enabled(log_level_t level)
{
	return !!(log_levels & level);
}

static void hal_log(log_level_t level, char *buff, ...)
{
	va_list arglist;

	if (!(log_levels & level)) {
		return;
	}

	va_start(arglist, buff);

	vfprintf((level == LOG_ERROR) ? stderr : stdout, buff, arglist);

	va_end(arglist);
}

static timestamp_t hal_get_timestamp(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (time.tv_sec * 1000000 + time.tv_nsec/1000);
}

static void hal_sleep_until(timestamp_t ts)
{
	struct pollfd pfd = { .fd = x_fd, .events = POLLIN };
	struct timespec t;
	int32_t remaining = (int32_t) (ts - hal_get_timestamp());

	if (remaining < -MAX_LAG_US || remaining > MAX_LAG_US) {
		resync_needed = 1;
		return;
	}

	if (remaining < MAX_LEAD_US || x_input_ready) {
		return;
	}

	/* Sleep, but wake up as soon as the user does something */
	t.tv_sec = remaining / 1000000;
	t.tv_nsec = (remaining % 1000000) * 1000;
	if (ppoll(&pfd, 1, &t, NULL) > 0) {
		x_input_ready = 1;
	}
}

static void draw_icon(unsigned int icon, int x0, int y0)
{
	XPoint points[ICON_SIZE * ICON_SIZE];
	int n = 0;
	int x, y;

	for (y = 0; y < ICON_SIZE; y++) {
		for (x = 0; x < ICON_SIZE; x++) {
			if (icon_art[icon][y][x] == '#') {
				points[n].x = x0 + x;
				points[n].y = y0 + y;
				n++;
			}
		}
	}

	XDrawPoints(dpy, buffer, icon_buffer[icon] ? gc_on : gc_off, points, n, CoordModeOrigin);
}

static void draw_bevel(void)
{
	/* Inset look, flashing while the buzzer is ringing */
	GC tl = is_audio_playing ? gc_on : gc_shadow;
	GC br = is_audio_playing ? gc_on : gc_highlight;

	XDrawLine(dpy, buffer, tl, BEVEL_MIN, BEVEL_MIN, BEVEL_MAX, BEVEL_MIN);
	XDrawLine(dpy, buffer, tl, BEVEL_MIN, BEVEL_MIN, BEVEL_MIN, BEVEL_MAX);
	XDrawLine(dpy, buffer, br, BEVEL_MIN + 1, BEVEL_MAX, BEVEL_MAX, BEVEL_MAX);
	XDrawLine(dpy, buffer, br, BEVEL_MAX, BEVEL_MIN + 1, BEVEL_MAX, BEVEL_MAX);
}

static void redraw_window(void)
{
	if (!windowed) {
		XCopyArea(dpy, buffer, iconwin, gc_bg, 0, 0, DOCKAPP_SIZE, DOCKAPP_SIZE, 0, 0);
	}
	XCopyArea(dpy, buffer, win, gc_bg, 0, 0, DOCKAPP_SIZE, DOCKAPP_SIZE, 0, 0);
	XFlush(dpy);
}

static void compute_taps(tap_t *taps, int src_size, int dest_size)
{
	double scale = (double) src_size / dest_size;
	double u, a, b, w1;
	int d, i0;

	for (d = 0; d < dest_size; d++) {
		switch (filter) {
			case FILTER_NEAREST:
				/* Source pixel under the center of the destination pixel */
				i0 = (int) ((d + 0.5) * scale);
				w1 = 0;
				break;

			case FILTER_BILINEAR:
			default:
				/* Linear interpolation between the centers of the 2 closest source pixels */
				u = (d + 0.5) * scale - 0.5;
				if (u < 0) {
					u = 0;
				}
				i0 = (int) u;
				w1 = u - i0;
				break;

			case FILTER_AREA:
				/* Fraction of the destination pixel covered by each source pixel */
				a = d * scale;
				b = (d + 1) * scale;
				i0 = (int) a;
				w1 = (b - (i0 + 1) > 1e-9) ? (b - (i0 + 1)) / scale : 0;
				break;
		}

		if (i0 >= src_size - 1) {
			i0 = src_size - 1;
			w1 = 0;
		}

		taps[d].src = i0;
		taps[d].w1 = (uint16_t) (w1 * 256 + 0.5);
	}
}

static void draw_lcd(void)
{
	int x, y;

	for (y = 0; y < LCD_DEST_HEIGHT; y++) {
		const bool_t *row0 = matrix_buffer[taps_y[y].src];
		const bool_t *row1 = matrix_buffer[taps_y[y].w1 ? taps_y[y].src + 1 : taps_y[y].src];
		uint32_t wy1 = taps_y[y].w1, wy0 = 256 - wy1;

		for (x = 0; x < LCD_DEST_WIDTH; x++) {
			unsigned int i0 = taps_x[x].src;
			unsigned int i1 = taps_x[x].w1 ? i0 + 1 : i0;
			uint32_t wx1 = taps_x[x].w1, wx0 = 256 - wx1;
			/* Lit fraction of the pixel, out of 65536 */
			uint32_t v = (row0[i0] * wx0 + row0[i1] * wx1) * wy0 + (row1[i0] * wx0 + row1[i1] * wx1) * wy1;

			XPutPixel(lcd_image, x, y, lcd_shades[(v * (LCD_SHADES - 1) + 32768) >> 16]);
		}
	}

	XPutImage(dpy, buffer, gc_bg, lcd_image, 0, 0, LCD_X, LCD_Y, LCD_DEST_WIDTH, LCD_DEST_HEIGHT);
}

static void render(void)
{
	unsigned int i;

	XFillRectangle(dpy, buffer, gc_bg, 0, 0, DOCKAPP_SIZE, DOCKAPP_SIZE);
	draw_bevel();

	/* Dot matrix */
	draw_lcd();

	/* Icons */
	for (i = 0; i < ICON_NUM; i++) {
		draw_icon(i, icon_x[i % 4], (i < 4) ? ICON_TOP_Y : ICON_BOTTOM_Y);
	}

	redraw_window();
}

static void hal_update_screen(void)
{
	if (screen_dirty) {
		screen_dirty = 0;
		render();
	}
}

static void hal_set_lcd_matrix(u8_t x, u8_t y, bool_t val)
{
	if (matrix_buffer[y][x] != val) {
		matrix_buffer[y][x] = val;
		screen_dirty = 1;
	}
}

static void hal_set_lcd_icon(u8_t icon, bool_t val)
{
	if (icon_buffer[icon] != val) {
		icon_buffer[icon] = val;
		screen_dirty = 1;
	}
}

static void hal_set_frequency(u32_t freq)
{
}

static void hal_play_frequency(bool_t en)
{
	if (is_audio_playing != en) {
		is_audio_playing = en;
		screen_dirty = 1;

		if (en && use_bell) {
			XBell(dpy, 0);
		}
	}
}

static void save(void)
{
	char tmp_path[PATH_MAX + 4];

	if (!state_path[0]) {
		return;
	}

	/* Never leave a half-written save behind */
	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", state_path);
	if (state_save(tmp_path) == 0 && rename(tmp_path, state_path) != 0) {
		fprintf(stderr, "Cannot rename \"%s\" to \"%s\": %s\n", tmp_path, state_path, strerror(errno));
	}
}

static void set_button(button_t btn, btn_state_t state)
{
	timestamp_t ts = hal_get_timestamp();

	if (state == BTN_STATE_PRESSED) {
		press_ts[btn] = ts;
		release_pending[btn] = 0;
	} else if (ts - press_ts[btn] < MIN_PRESS_US) {
		release_pending[btn] = 1;
		return;
	}

	tamalib_set_button(btn, state);
}

static void handle_pending_releases(timestamp_t ts)
{
	unsigned int i;

	for (i = 0; i < 4; i++) {
		if (release_pending[i] && ts - press_ts[i] >= MIN_PRESS_US) {
			release_pending[i] = 0;
			tamalib_set_button(i, BTN_STATE_RELEASED);
		}
	}
}

static void release_all_buttons(void)
{
	unsigned int i;

	for (i = 0; i < 4; i++) {
		set_button(i, BTN_STATE_RELEASED);
	}
}

static void set_button_from_key(KeySym key, btn_state_t state)
{
	switch (key) {
		case XK_Left:
			set_button(BTN_LEFT, state);
			break;

		case XK_Down:
			set_button(BTN_MIDDLE, state);
			break;

		case XK_Right:
			set_button(BTN_RIGHT, state);
			break;

		case XK_space:
			set_button(BTN_TAP, state);
			break;
	}
}

static void set_button_from_mouse(unsigned int button, btn_state_t state)
{
	switch (button) {
		case Button1:
			set_button(BTN_LEFT, state);
			break;

		case Button2:
			set_button(BTN_MIDDLE, state);
			break;

		case Button3:
			set_button(BTN_RIGHT, state);
			break;
	}
}

static void toggle_speed(void)
{
	switch (speed) {
		case SPEED_1X:
			speed = SPEED_10X;
			break;

		case SPEED_10X:
			speed = SPEED_UNLIMITED;
			break;

		case SPEED_UNLIMITED:
			speed = SPEED_1X;
			break;
	}

	tamalib_set_speed((u8_t) speed);
	/* Do not try to catch up with the time spent at the previous speed */
	resync_needed = 1;
}

static int handle_x_event(XEvent *event)
{
	Window focus;
	int revert;

	switch (event->type) {
		case Expose:
			if (event->xexpose.count == 0) {
				redraw_window();
			}
			break;

		case ClientMessage:
			if ((Atom) event->xclient.data.l[0] == wm_delete_window) {
				return 1;
			}
			break;

		case DestroyNotify:
			return 1;

		case ButtonPress:
			set_button_from_mouse(event->xbutton.button, BTN_STATE_PRESSED);
			break;

		case ButtonRelease:
			set_button_from_mouse(event->xbutton.button, BTN_STATE_RELEASED);
			break;

		case KeyPress:
			switch (XLookupKeysym(&event->xkey, 0)) {
				case XK_f:
					toggle_speed();
					break;

				default:
					set_button_from_key(XLookupKeysym(&event->xkey, 0), BTN_STATE_PRESSED);
					break;
			}
			break;

		case KeyRelease:
			set_button_from_key(XLookupKeysym(&event->xkey, 0), BTN_STATE_RELEASED);
			break;

		case EnterNotify:
			/* Dock windows never get the keyboard focus from the window manager,
			 * so take it while the pointer is over the dockapp
			 */
			if (grab_focus && !windowed && event->xcrossing.mode != NotifyGrab) {
				XGetInputFocus(dpy, &prev_focus, &revert);
				XSetInputFocus(dpy, event->xcrossing.window, RevertToPointerRoot, CurrentTime);
			}
			break;

		case LeaveNotify:
			/* Ignore the window manager grabbing the pointer (e.g. Alt+drag) */
			if (event->xcrossing.mode != NotifyNormal) {
				break;
			}

			if (grab_focus && !windowed) {
				XGetInputFocus(dpy, &focus, &revert);
				if (focus == event->xcrossing.window) {
					XSetInputFocus(dpy, (prev_focus != None) ? prev_focus : PointerRoot, RevertToPointerRoot, CurrentTime);
				}
				prev_focus = None;
			}

			/* Do not leave a button stuck if the pointer leaves while it is pressed */
			release_all_buttons();
			break;
	}

	return 0;
}

static int hal_handler(void)
{
	XEvent event;
	timestamp_t ts = hal_get_timestamp();

	if (quit_requested) {
		return 1;
	}

	if (resync_needed) {
		resync_needed = 0;
		tamalib_set_exec_mode(EXEC_MODE_RUN);
	}

	if (x_input_ready || ts - last_x_poll_ts >= X_POLL_PERIOD_US) {
		x_input_ready = 0;
		last_x_poll_ts = ts;

		while (XPending(dpy)) {
			XNextEvent(dpy, &event);
			if (handle_x_event(&event)) {
				return 1;
			}
		}
	}

	handle_pending_releases(ts);

	if (ts - last_save_ts >= AUTOSAVE_PERIOD_US) {
		last_save_ts = ts;
		save();
	}

	return 0;
}

static hal_t hal = {
	.malloc = &hal_malloc,
	.free = &hal_free,
	.halt = &hal_halt,
	.is_log_enabled = &hal_is_log_enabled,
	.log = &hal_log,
	.sleep_until = &hal_sleep_until,
	.get_timestamp = &hal_get_timestamp,
	.update_screen = &hal_update_screen,
	.set_lcd_matrix = &hal_set_lcd_matrix,
	.set_lcd_icon = &hal_set_lcd_icon,
	.set_frequency = &hal_set_frequency,
	.play_frequency = &hal_play_frequency,
	.handler = &hal_handler,
};

static void on_signal(int sig)
{
	quit_requested = 1;
}

static int on_x_error(Display *d, XErrorEvent *e)
{
	char msg[256];

	/* Errors are not fatal (e.g. restoring the focus to a window that is gone) */
	XGetErrorText(d, e->error_code, msg, sizeof(msg));
	hal_log(LOG_INFO, "X error: %s\n", msg);
	return 0;
}

static int on_x_io_error(Display *d)
{
	/* The X server is gone, this is our last chance to save the pet */
	save();
	exit(EXIT_FAILURE);
}

static void log_shape(Window w)
{
	int event_base, error_base;
	Bool b_shaped, c_shaped;
	int bx, by, cx, cy;
	unsigned int bw, bh, cw, ch;

	if (!XShapeQueryExtension(dpy, &event_base, &error_base)) {
		fprintf(stderr, "The X server has no SHAPE extension, the dock tile will not show around the dockapp\n");
		return;
	}

	XShapeQueryExtents(dpy, w, &b_shaped, &bx, &by, &bw, &bh, &c_shaped, &cx, &cy, &cw, &ch);
	hal_log(LOG_INFO, "Icon window 0x%lx: bounding shape %s %ux%u%+d%+d\n", w, b_shaped ? "set" : "NOT set", bw, bh, bx, by);
}

static GC create_gc(const char *color_name, XColor *color)
{
	XGCValues values;
	Colormap cmap = DefaultColormap(dpy, DefaultScreen(dpy));

	if (!XParseColor(dpy, cmap, color_name, color) || !XAllocColor(dpy, cmap, color)) {
		fprintf(stderr, "Cannot allocate color \"%s\", using white\n", color_name);
		color->pixel = WhitePixel(dpy, DefaultScreen(dpy));
		color->red = color->green = color->blue = 0xFFFF;
	}

	values.foreground = color->pixel;
	values.graphics_exposures = False;
	return XCreateGC(dpy, buffer, GCForeground | GCGraphicsExposures, &values);
}

static void alloc_lcd_shades(const XColor *off, const XColor *on)
{
	Colormap cmap = DefaultColormap(dpy, DefaultScreen(dpy));
	XColor color;
	int i;

	for (i = 0; i < LCD_SHADES; i++) {
		color.red = off->red + ((int) on->red - off->red) * i / (LCD_SHADES - 1);
		color.green = off->green + ((int) on->green - off->green) * i / (LCD_SHADES - 1);
		color.blue = off->blue + ((int) on->blue - off->blue) * i / (LCD_SHADES - 1);
		color.flags = DoRed | DoGreen | DoBlue;

		if (XAllocColor(dpy, cmap, &color)) {
			lcd_shades[i] = color.pixel;
		} else {
			/* Out of colors (8-bit display), fall back to the closest end */
			lcd_shades[i] = (i < LCD_SHADES / 2) ? off->pixel : on->pixel;
		}
	}
}

static bool_t x_init(const char *display_name, const char *color_on, const char *color_off, const char *color_bg, int argc, char **argv)
{
	XSizeHints size_hints;
	XWMHints wm_hints;
	XClassHint class_hint;
	XTextProperty name;
	char *app_name = APP_NAME;
	XColor on, off, color;
	Window root;
	int screen;
	long mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask |
		EnterWindowMask | LeaveWindowMask | StructureNotifyMask;

	dpy = XOpenDisplay(display_name);
	if (dpy == NULL) {
		fprintf(stderr, "Cannot open display \"%s\"\n", XDisplayName(display_name));
		return 1;
	}

	XSetErrorHandler(on_x_error);
	XSetIOErrorHandler(on_x_io_error);

	screen = DefaultScreen(dpy);
	root = RootWindow(dpy, screen);
	x_fd = ConnectionNumber(dpy);

	/* Key repeat would otherwise send fake button releases */
	XkbSetDetectableAutoRepeat(dpy, True, NULL);

	size_hints.flags = USSize | PMinSize | PMaxSize;
	size_hints.width = size_hints.min_width = size_hints.max_width = DOCKAPP_SIZE;
	size_hints.height = size_hints.min_height = size_hints.max_height = DOCKAPP_SIZE;

	win = XCreateSimpleWindow(dpy, root, 0, 0, DOCKAPP_SIZE, DOCKAPP_SIZE, 0, BlackPixel(dpy, screen), BlackPixel(dpy, screen));
	buffer = XCreatePixmap(dpy, win, DOCKAPP_SIZE, DOCKAPP_SIZE, DefaultDepth(dpy, screen));

	gc_bg = create_gc(color_bg, &color);
	gc_on = create_gc(color_on, &on);
	gc_off = create_gc(color_off, &off);
	gc_shadow = create_gc(COLOR_SHADOW, &color);
	gc_highlight = create_gc(COLOR_HIGHLIGHT, &color);

	alloc_lcd_shades(&off, &on);
	compute_taps(taps_x, LCD_WIDTH, LCD_DEST_WIDTH);
	compute_taps(taps_y, LCD_HEIGHT, LCD_DEST_HEIGHT);

	lcd_image = XCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen), ZPixmap, 0, NULL,
		LCD_DEST_WIDTH, LCD_DEST_HEIGHT, 32, 0);
	lcd_image->data = malloc(lcd_image->bytes_per_line * LCD_DEST_HEIGHT);

	XSetWMNormalHints(dpy, win, &size_hints);
	XStringListToTextProperty(&app_name, 1, &name);
	XSetWMName(dpy, win, &name);
	XSetWMIconName(dpy, win, &name);
	XFree(name.value);

	class_hint.res_name = APP_NAME;
	class_hint.res_class = windowed ? APP_NAME : "DockApp";
	XSetClassHint(dpy, win, &class_hint);
	XSetCommand(dpy, win, argv, argc);

	wm_hints.flags = InputHint | StateHint | WindowGroupHint;
	wm_hints.input = True;
	wm_hints.window_group = win;

	if (windowed) {
		wm_hints.initial_state = NormalState;
	} else {
		/* The usual dockapp dance: a withdrawn window whose icon window is docked */
		iconwin = XCreateSimpleWindow(dpy, win, 0, 0, DOCKAPP_SIZE, DOCKAPP_SIZE, 0, BlackPixel(dpy, screen), BlackPixel(dpy, screen));
		XSetWMNormalHints(dpy, iconwin, &size_hints);
		XSetClassHint(dpy, iconwin, &class_hint);
		XSelectInput(dpy, iconwin, mask);

		wm_hints.flags |= IconWindowHint | IconPositionHint;
		wm_hints.initial_state = WithdrawnState;
		wm_hints.icon_window = iconwin;
		wm_hints.icon_x = wm_hints.icon_y = 0;
	}

	/* Shape before the hints, like wmgeneral based dockapps */
	if (!windowed) {
		/* Let the window manager tile show around the bevel: the shape mask
		 * cuts out the margin, and the ParentRelative background shows the
		 * tile in case the dock ignores the shape
		 */
		Pixmap mask = XCreatePixmap(dpy, win, DOCKAPP_SIZE, DOCKAPP_SIZE, 1);
		GC gc_mask = XCreateGC(dpy, mask, 0, NULL);

		XSetForeground(dpy, gc_mask, 0);
		XFillRectangle(dpy, mask, gc_mask, 0, 0, DOCKAPP_SIZE, DOCKAPP_SIZE);
		XSetForeground(dpy, gc_mask, 1);
		XFillRectangle(dpy, mask, gc_mask, MARGIN, MARGIN, DOCKAPP_SIZE - 2 * MARGIN, DOCKAPP_SIZE - 2 * MARGIN);

		XShapeCombineMask(dpy, win, ShapeBounding, 0, 0, mask, ShapeSet);
		XShapeCombineMask(dpy, iconwin, ShapeBounding, 0, 0, mask, ShapeSet);

		XFreeGC(dpy, gc_mask);
		XFreePixmap(dpy, mask);

		XSetWindowBackgroundPixmap(dpy, win, ParentRelative);
		XSetWindowBackgroundPixmap(dpy, iconwin, ParentRelative);

		log_shape(iconwin);
	}

	XSetWMHints(dpy, win, &wm_hints);

	XSelectInput(dpy, win, mask);

	wm_delete_window = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	XSetWMProtocols(dpy, win, &wm_delete_window, 1);

	render();
	XMapWindow(dpy, win);
	XFlush(dpy);

	return 0;
}

static void x_release(void)
{
	XDestroyImage(lcd_image);
	XFreeGC(dpy, gc_bg);
	XFreeGC(dpy, gc_on);
	XFreeGC(dpy, gc_off);
	XFreeGC(dpy, gc_shadow);
	XFreeGC(dpy, gc_highlight);
	XFreePixmap(dpy, buffer);
	XCloseDisplay(dpy);
}

static u12_t * program_load(const char *path, uint32_t *size)
{
	FILE *f;
	uint32_t i;
	uint8_t buf[2];
	u12_t *program;
	long len;

	f = fopen(path, "rb");
	if (f == NULL) {
		return NULL;
	}

	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);

	*size = len / 2;
	program = (u12_t *) malloc(*size * sizeof(u12_t));
	if (program == NULL) {
		fclose(f);
		return NULL;
	}

	/* 16 bits in big-endian per instruction */
	for (i = 0; i < *size; i++) {
		if (fread(buf, 2, 1, f) != 1) {
			free(program);
			fclose(f);
			return NULL;
		}

		program[i] = buf[1] | ((buf[0] & 0xF) << 8);
	}

	fclose(f);
	return program;
}

static void xdg_path(char *path, size_t len, const char *env, const char *fallback, const char *name)
{
	const char *base = getenv(env);

	if (base != NULL && base[0] == '/') {
		snprintf(path, len, "%s/"APP_NAME"%s%s", base, name[0] ? "/" : "", name);
	} else {
		snprintf(path, len, "%s/%s/"APP_NAME"%s%s", getenv("HOME") ? getenv("HOME") : ".", fallback, name[0] ? "/" : "", name);
	}
}

static void mkdir_parents(const char *path)
{
	char tmp[PATH_MAX];
	char *p;

	snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			mkdir(tmp, 0755);
			*p = '/';
		}
	}
}

static void usage(FILE *fp, char **argv)
{
	char rom_path[PATH_MAX], state_dir[PATH_MAX];

	xdg_path(rom_path, sizeof(rom_path), "XDG_DATA_HOME", ".local/share", ROM_NAME);
	xdg_path(state_dir, sizeof(state_dir), "XDG_STATE_HOME", ".local/state", "");

	fprintf(fp,
		APP_NAME" v"APP_VERSION" - A Tamagotchi dockapp based on TamaLIB\n\n"
		"Usage: %s [options]\n\n"
		"Options:\n"
		"\t-r | --rom <path>             The ROM file to use (default is %s, then ./"ROM_NAME")\n"
		"\t-s | --state <path>           State file, loaded at startup and saved every minute and on exit\n"
		"\t                              (default is %s/<rom name>.state)\n"
		"\t-n | --no-state               Do not load nor save any state (a new egg every time)\n"
		"\t-d | --display <name>         X display to use\n"
		"\t-w | --windowed               Run in a normal window instead of a dockapp\n"
		"\t-F | --no-focus               Do not grab the keyboard focus when the pointer is over the dockapp\n"
		"\t-b | --bell                   Ring the X bell when the Tamagotchi beeps\n"
		"\t     --on <color>             Color of the lit pixels (default is "DEFAULT_COLOR_ON")\n"
		"\t     --off <color>            Color of the unlit pixels (default is "DEFAULT_COLOR_OFF")\n"
		"\t     --filter <name>          LCD scaling filter: area (default), bilinear or nearest\n"
		"\t     --bg <color>             Background color (default is "DEFAULT_COLOR_BG")\n"
		"\t-v | --verbose                Show information messages\n"
		"\t-h | --help                   Print this message\n\n"
		"Controls:\n"
		"\tLeft/Down/Right arrows or left/middle/right mouse buttons: A/B/C buttons\n"
		"\tSpace: tap sensor, f: toggle speed (1x, 10x, unlimited)\n",
		argv[0], rom_path, state_dir);
}

static const char short_options[] = "r:s:nd:wFbvh";

enum {
	OPT_ON = 256,
	OPT_FILTER,
	OPT_OFF,
	OPT_BG,
};

static const struct option long_options[] = {
	{"rom", required_argument, NULL, 'r'},
	{"state", required_argument, NULL, 's'},
	{"no-state", no_argument, NULL, 'n'},
	{"display", required_argument, NULL, 'd'},
	{"windowed", no_argument, NULL, 'w'},
	{"no-focus", no_argument, NULL, 'F'},
	{"bell", no_argument, NULL, 'b'},
	{"on", required_argument, NULL, OPT_ON},
	{"filter", required_argument, NULL, OPT_FILTER},
	{"off", required_argument, NULL, OPT_OFF},
	{"bg", required_argument, NULL, OPT_BG},
	{"verbose", no_argument, NULL, 'v'},
	{"help", no_argument, NULL, 'h'},
	{0, 0, 0, 0}
};

int main(int argc, char **argv)
{
	char rom_path[PATH_MAX] = "";
	char rom_basename[PATH_MAX];
	char *display_name = NULL;
	char *color_on = DEFAULT_COLOR_ON;
	char *color_off = DEFAULT_COLOR_OFF;
	char *color_bg = DEFAULT_COLOR_BG;
	bool_t no_state = 0;
	char *dot;
	struct sigaction sa;

	/* Logs usually end up in a file when started by the window manager */
	setvbuf(stdout, NULL, _IOLBF, 0);

	tamalib_register_hal(&hal);

	for (;;) {
		int index;
		int c;

		c = getopt_long(argc, argv, short_options, long_options, &index);

		if (-1 == c)
			break;

		switch (c) {
			case 'r':
				snprintf(rom_path, sizeof(rom_path), "%s", optarg);
				break;

			case 's':
				snprintf(state_path, sizeof(state_path), "%s", optarg);
				break;

			case 'n':
				no_state = 1;
				break;

			case 'd':
				display_name = optarg;
				break;

			case 'w':
				windowed = 1;
				break;

			case 'F':
				grab_focus = 0;
				break;

			case 'b':
				use_bell = 1;
				break;

			case OPT_ON:
				color_on = optarg;
				break;

			case OPT_OFF:
				color_off = optarg;
				break;

			case OPT_FILTER:
				for (filter = 0; filter < sizeof(filter_names)/sizeof(filter_names[0]); filter++) {
					if (!strcmp(optarg, filter_names[filter])) {
						break;
					}
				}
				if (filter == sizeof(filter_names)/sizeof(filter_names[0])) {
					fprintf(stderr, "Unknown filter \"%s\"\n", optarg);
					usage(stderr, argv);
					exit(EXIT_FAILURE);
				}
				break;

			case OPT_BG:
				color_bg = optarg;
				break;

			case 'v':
				log_levels |= LOG_INFO;
				break;

			case 'h':
				usage(stdout, argv);
				exit(EXIT_SUCCESS);

			default:
				usage(stderr, argv);
				exit(EXIT_FAILURE);
		}
	}

	if (!rom_path[0]) {
		xdg_path(rom_path, sizeof(rom_path), "XDG_DATA_HOME", ".local/share", ROM_NAME);
		if (access(rom_path, R_OK) != 0) {
			snprintf(rom_path, sizeof(rom_path), "%s", ROM_NAME);
		}
	}

	g_program = program_load(rom_path, &g_program_size);
	if (g_program == NULL) {
		fprintf(stderr, "Cannot load the Tamagotchi ROM \"%s\": %s\n"
			"Use -r to point to a ROM, or place it in ", rom_path, errno ? strerror(errno) : "too short");
		xdg_path(rom_path, sizeof(rom_path), "XDG_DATA_HOME", ".local/share", ROM_NAME);
		fprintf(stderr, "%s\n", rom_path);
		return EXIT_FAILURE;
	}

	if (no_state) {
		state_path[0] = '\0';
	} else if (!state_path[0]) {
		snprintf(rom_basename, sizeof(rom_basename), "%s", basename(rom_path));
		dot = strrchr(rom_basename, '.');
		if (dot != NULL && dot != rom_basename) {
			*dot = '\0';
		}
		strncat(rom_basename, ".state", sizeof(rom_basename) - strlen(rom_basename) - 1);
		xdg_path(state_path, sizeof(state_path), "XDG_STATE_HOME", ".local/state", rom_basename);
	}

	if (state_path[0]) {
		mkdir_parents(state_path);
	}

	if (x_init(display_name, color_on, color_off, color_bg, argc, argv)) {
		free(g_program);
		return EXIT_FAILURE;
	}

	if (tamalib_init(g_program, NULL, 1000000)) {
		fprintf(stderr, "Error while initializing tamalib !\n");
		x_release();
		free(g_program);
		return EXIT_FAILURE;
	}

	if (state_path[0]) {
		if (state_load(state_path) == 0) {
			hal_log(LOG_INFO, "Loaded state from %s\n", state_path);
		} else {
			hal_log(LOG_INFO, "No state loaded from %s, starting with a new egg\n", state_path);
		}
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	last_save_ts = hal_get_timestamp();
	tamalib_set_exec_mode(EXEC_MODE_RUN);

	tamalib_mainloop();

	save();

	tamalib_release();

	x_release();

	free(g_program);

	return EXIT_SUCCESS;
}
