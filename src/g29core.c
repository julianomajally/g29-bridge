// G29 Bridge core. See g29core.h.
#include "g29core.h"

#include <IOKit/hid/IOHIDLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <json-c/json.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint64_t g29_now_us(void)
{
	static mach_timebase_info_data_t tb;
	if(!tb.denom)
		mach_timebase_info(&tb);
	return mach_absolute_time() * tb.numer / tb.denom / 1000;
}

// =============================== HID ========================================

struct G29Device
{
	pthread_t thread;
	pthread_mutex_t mutex;
	CFRunLoopRef runloop;
	IOHIDManagerRef manager;
	IOHIDDeviceRef device; // guarded by mutex
	uint8_t report_buf[64];
	G29Raw raw;
	bool output_enabled;
	volatile bool ready;
};

static void decode_report(G29Raw *r, const uint8_t *b, size_t len)
{
	if(len < 12)
		return;
	uint32_t bits = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
	r->hat = bits & 0xf;
	r->buttons = (bits >> 4) & 0x1ffffff;
	r->wheel = (uint16_t)(b[4] | b[5] << 8);
	r->accel = b[6];
	r->brake = b[7];
	r->clutch = b[8];
	r->shifter_x = b[9];
	r->shifter_y = b[10];
	r->extra = b[11];
}

static void report_cb(void *ctx, IOReturn result, void *sender, IOHIDReportType type, uint32_t id, uint8_t *report, CFIndex len)
{
	(void)result; (void)sender; (void)type; (void)id;
	G29Device *d = ctx;
	pthread_mutex_lock(&d->mutex);
	d->raw.report_count++;
	d->raw.last_report_us = g29_now_us();
	d->raw.raw_len = (size_t)len < sizeof(d->raw.raw) ? (size_t)len : sizeof(d->raw.raw);
	memcpy(d->raw.raw, report, d->raw.raw_len);
	if(d->raw.product_id == G29_PID_PS3)
		decode_report(&d->raw, report, (size_t)len);
	pthread_mutex_unlock(&d->mutex);
}

static int32_t dev_int(IOHIDDeviceRef dev, CFStringRef key)
{
	int32_t v = 0;
	CFTypeRef p = IOHIDDeviceGetProperty(dev, key);
	if(p && CFGetTypeID(p) == CFNumberGetTypeID())
		CFNumberGetValue(p, kCFNumberSInt32Type, &v);
	return v;
}

// Read the current value of every element once, so we know the state before the first movement
// (the wheel only sends a report when something changes).
static void prime_state(G29Device *d, IOHIDDeviceRef dev)
{
	CFArrayRef els = IOHIDDeviceCopyMatchingElements(dev, NULL, kIOHIDOptionsTypeNone);
	if(!els)
		return;
	G29Raw *r = &d->raw;
	r->hat = 8; r->wheel = 32768; r->accel = r->brake = r->clutch = 255; r->buttons = 0;
	int misc = 0;
	for(CFIndex i = 0; i < CFArrayGetCount(els); i++)
	{
		IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(els, i);
		IOHIDElementType t = IOHIDElementGetType(e);
		if(t != kIOHIDElementTypeInput_Misc && t != kIOHIDElementTypeInput_Button && t != kIOHIDElementTypeInput_Axis)
			continue;
		IOHIDValueRef v = NULL;
		if(IOHIDDeviceGetValue(dev, e, &v) != kIOReturnSuccess || !v)
			continue;
		long val = IOHIDValueGetIntegerValue(v);
		uint32_t page = IOHIDElementGetUsagePage(e), usage = IOHIDElementGetUsage(e);
		if(page == 9 && usage >= 1 && usage <= G29_BUTTON_COUNT)
		{
			if(val)
				r->buttons |= 1u << (usage - 1);
		}
		else if(page == 1)
		{
			switch(usage)
			{
				case 0x39: r->hat = (uint8_t)(val > 7 || val < 0 ? 8 : val); break;
				case 0x30: r->wheel = (uint16_t)val; break;
				case 0x32: r->accel = (uint8_t)val; break;
				case 0x35: r->brake = (uint8_t)val; break;
				case 0x31: r->clutch = (uint8_t)val; break;
			}
		}
		else if(page == 0xff00 && misc++ == 0)
		{
			r->shifter_x = (uint8_t)(val & 0xff);
			r->shifter_y = (uint8_t)((val >> 8) & 0xff);
		}
	}
	CFRelease(els);
}

static void attach_cb(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev)
{
	(void)result; (void)sender;
	G29Device *d = ctx;
	pthread_mutex_lock(&d->mutex);
	d->device = dev;
	memset(&d->raw, 0, sizeof(d->raw));
	d->raw.connected = true;
	d->raw.product_id = (uint16_t)dev_int(dev, CFSTR(kIOHIDProductIDKey));
	if(d->raw.product_id == G29_PID_PS3)
		prime_state(d, dev);
	pthread_mutex_unlock(&d->mutex);
	IOHIDDeviceRegisterInputReportCallback(dev, d->report_buf, sizeof(d->report_buf), report_cb, d);
}

static void remove_cb(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev)
{
	(void)result; (void)sender;
	G29Device *d = ctx;
	pthread_mutex_lock(&d->mutex);
	if(d->device == dev)
	{
		d->device = NULL;
		d->raw.connected = false;
	}
	pthread_mutex_unlock(&d->mutex);
}

static CFDictionaryRef match_dict(int pid)
{
	CFMutableDictionaryRef m = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	int vals[4] = { G29_VENDOR_ID, pid, 1, 4 };
	CFStringRef keys[4] = { CFSTR(kIOHIDVendorIDKey), CFSTR(kIOHIDProductIDKey), CFSTR(kIOHIDPrimaryUsagePageKey), CFSTR(kIOHIDPrimaryUsageKey) };
	for(int i = 0; i < 4; i++)
	{
		CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &vals[i]);
		CFDictionarySetValue(m, keys[i], n);
		CFRelease(n);
	}
	return m;
}

static void *hid_thread(void *arg)
{
	G29Device *d = arg;
	d->runloop = CFRunLoopGetCurrent();
	d->manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
	CFDictionaryRef a = match_dict(G29_PID_PS3), b = match_dict(G29_PID_PS4);
	const void *both[2] = { a, b };
	CFArrayRef arr = CFArrayCreate(NULL, both, 2, &kCFTypeArrayCallBacks);
	IOHIDManagerSetDeviceMatchingMultiple(d->manager, arr);
	CFRelease(arr); CFRelease(a); CFRelease(b);
	IOHIDManagerRegisterDeviceMatchingCallback(d->manager, attach_cb, d);
	IOHIDManagerRegisterDeviceRemovalCallback(d->manager, remove_cb, d);
	IOHIDManagerScheduleWithRunLoop(d->manager, d->runloop, kCFRunLoopDefaultMode);
	IOHIDManagerOpen(d->manager, kIOHIDOptionsTypeNone);
	d->ready = true;
	CFRunLoopRun();
	IOHIDManagerClose(d->manager, kIOHIDOptionsTypeNone);
	CFRelease(d->manager);
	return NULL;
}

G29Device *g29_open(void)
{
	G29Device *d = calloc(1, sizeof(*d));
	pthread_mutex_init(&d->mutex, NULL);
	pthread_create(&d->thread, NULL, hid_thread, d);
	for(int i = 0; i < 200 && !d->ready; i++)
		usleep(5000);
	usleep(150000); // let the attach callback fire
	return d;
}

void g29_close(G29Device *d)
{
	if(!d)
		return;
	if(d->runloop)
		CFRunLoopStop(d->runloop);
	pthread_join(d->thread, NULL);
	pthread_mutex_destroy(&d->mutex);
	free(d);
}

void g29_read(G29Device *d, G29Raw *out)
{
	pthread_mutex_lock(&d->mutex);
	*out = d->raw;
	pthread_mutex_unlock(&d->mutex);
}

void g29_enable_output(G29Device *d, bool enable) { d->output_enabled = enable; }

bool g29_send_command(G29Device *d, const uint8_t cmd[7])
{
	if(!d->output_enabled)
		return false;
	bool ok = false;
	pthread_mutex_lock(&d->mutex);
	if(d->device && d->raw.product_id == G29_PID_PS3)
		ok = IOHIDDeviceSetReport(d->device, kIOHIDReportTypeOutput, 0, cmd, 7) == kIOReturnSuccess;
	pthread_mutex_unlock(&d->mutex);
	return ok;
}

// ============================ force feedback =================================
// Classic Logitech wheel protocol as used by the Linux kernel driver (hid-lg4ff.c) and SDL3.

void g29_ffb_set_range(G29Device *d, int deg)
{
	if(deg < 40) deg = 40;
	if(deg > 900) deg = 900;
	uint8_t c[7] = { 0xf8, 0x81, (uint8_t)(deg & 0xff), (uint8_t)(deg >> 8), 0, 0, 0 };
	g29_send_command(d, c);
}

void g29_ffb_set_autocenter(G29Device *d, double s)
{
	if(s <= 0)
	{
		uint8_t off[7] = { 0xf5, 0, 0, 0, 0, 0, 0 };
		g29_send_command(d, off);
		return;
	}
	if(s > 1) s = 1;
	uint32_t mag = (uint32_t)(s * 0xffff), a, b;
	if(mag <= 0xaaaa) { a = 0x0c * mag; b = 0x80 * mag; }
	else { a = 0x0c * 0xaaaa + 0x06 * (mag - 0xaaaa); b = 0x80 * 0xaaaa + 0xff * (mag - 0xaaaa); }
	uint8_t set[7] = { 0xfe, 0x0d, (uint8_t)(a / 0xaaaa), (uint8_t)(a / 0xaaaa), (uint8_t)(b / 0xaaaa), 0, 0 };
	uint8_t on[7] = { 0x14, 0, 0, 0, 0, 0, 0 };
	g29_send_command(d, set);
	g29_send_command(d, on);
}

void g29_ffb_constant(G29Device *d, double f)
{
	if(f > 1) f = 1;
	if(f < -1) f = -1;
	int x = 0x80 + (int)lround(f * 127);
	if(x == 0x80)
	{
		uint8_t stop[7] = { 0x13, 0, 0, 0, 0, 0, 0 };
		g29_send_command(d, stop);
		return;
	}
	uint8_t c[7] = { 0x11, 0x08, (uint8_t)x, 0x80, 0, 0, 0 };
	g29_send_command(d, c);
}

void g29_ffb_stop_all(G29Device *d)
{
	uint8_t stop[7] = { 0xf3, 0, 0, 0, 0, 0, 0 }; // stop every force slot
	g29_send_command(d, stop);
}

// ============================== config =======================================

static const char *default_names[G29_BUTTON_COUNT] = {
	"cross", "square", "circle", "triangle", "right_paddle", "left_paddle", "r2", "l2", "share", "options",
	"r3", "l3", "gear_1", "gear_2", "gear_3", "gear_4", "gear_5", "gear_6", "gear_reverse",
	"plus", "minus", "dial_right", "dial_left", "enter", "ps"
};
static const char *default_actions[G29_BUTTON_COUNT] = {
	"cross", "square", "circle", "triangle", "r1", "l1", "r2", "l2", "share", "options",
	"r3", "l3", "none", "none", "none", "none", "none", "none", "none",
	"none", "none", "none", "none", "touchpad", "ps"
};

static void pedal_defaults(PedalCfg *p, const char *target)
{
	p->released_raw = 255; p->pressed_raw = 0; p->deadzone = 0.03; p->curve = 1.0; p->invert = false; p->threshold = 0.5;
	snprintf(p->target, sizeof(p->target), "%s", target);
}

void g29_config_defaults(G29Config *c)
{
	memset(c, 0, sizeof(*c));
	c->rotation_deg = 300; c->hardware_range_deg = 900; c->center_raw = 32768;
	c->steer_deadzone = 0.02; c->steer_curve = 1.0; c->steer_sensitivity = 1.0;
	c->steer_smoothing_ms = 0; c->steer_output_min = 0; c->steer_invert = false;
	pedal_defaults(&c->accel, "r2");
	pedal_defaults(&c->brake, "l2");
	pedal_defaults(&c->clutch, "none");
	for(int i = 0; i < G29_BUTTON_COUNT; i++)
	{
		snprintf(c->button_name[i], sizeof(c->button_name[i]), "%s", default_names[i]);
		snprintf(c->button_action[i], sizeof(c->button_action[i]), "%s", default_actions[i]);
	}
	c->dpad_enabled = true;
	snprintf(c->shifter_mode, sizeof(c->shifter_mode), "off");
	c->reverse_swaps_pedals = true;
	c->neutral_cuts_throttle = false;
	for(int i = 0; i < G29_GEARS; i++)
		c->gear_throttle_cap[i] = 1.0;
	c->polling_hz = 250;
	c->ffb_enabled = false; c->ffb_autocenter = 0.25; c->ffb_rumble_gain = 0; c->ffb_range_deg = 0;
	snprintf(c->ps5_host, sizeof(c->ps5_host), "auto");
}

static void jd(json_object *o, const char *k, double *v)
{
	json_object *x;
	if(o && json_object_object_get_ex(o, k, &x)) *v = json_object_get_double(x);
}
static void jb(json_object *o, const char *k, bool *v)
{
	json_object *x;
	if(o && json_object_object_get_ex(o, k, &x)) *v = json_object_get_boolean(x);
}
static void ji(json_object *o, const char *k, int *v)
{
	json_object *x;
	if(o && json_object_object_get_ex(o, k, &x)) *v = json_object_get_int(x);
}
static void js(json_object *o, const char *k, char *v, size_t n)
{
	json_object *x;
	if(o && json_object_object_get_ex(o, k, &x) && json_object_get_string(x)) snprintf(v, n, "%s", json_object_get_string(x));
}
static json_object *jo(json_object *o, const char *k)
{
	json_object *x;
	return o && json_object_object_get_ex(o, k, &x) ? x : NULL;
}

static void pedal_load(json_object *o, PedalCfg *p)
{
	jd(o, "released_raw", &p->released_raw); jd(o, "pressed_raw", &p->pressed_raw);
	jd(o, "deadzone", &p->deadzone); jd(o, "curve", &p->curve); jb(o, "invert", &p->invert);
	js(o, "target", p->target, sizeof(p->target)); jd(o, "digital_threshold", &p->threshold);
}

bool g29_config_load(G29Config *c, const char *path, char *err, size_t err_len)
{
	json_object *root = json_object_from_file(path);
	if(!root)
	{
		if(err) snprintf(err, err_len, "%s", json_util_get_last_err() ? json_util_get_last_err() : "cannot read file");
		return false;
	}
	json_object *s = jo(root, "steering");
	jd(s, "rotation_deg", &c->rotation_deg); jd(s, "hardware_range_deg", &c->hardware_range_deg);
	jd(s, "center_raw", &c->center_raw); jd(s, "deadzone", &c->steer_deadzone); jd(s, "curve", &c->steer_curve);
	jd(s, "sensitivity", &c->steer_sensitivity); jd(s, "smoothing_ms", &c->steer_smoothing_ms);
	jd(s, "output_min", &c->steer_output_min); jb(s, "invert", &c->steer_invert);
	pedal_load(jo(root, "accelerator"), &c->accel);
	pedal_load(jo(root, "brake"), &c->brake);
	pedal_load(jo(root, "clutch"), &c->clutch);
	json_object *btn = jo(root, "buttons");
	if(btn && json_object_is_type(btn, json_type_array))
	{
		for(size_t i = 0; i < json_object_array_length(btn); i++)
		{
			json_object *b = json_object_array_get_idx(btn, i);
			int hid = 0;
			ji(b, "hid", &hid);
			if(hid < 1 || hid > G29_BUTTON_COUNT) continue;
			js(b, "name", c->button_name[hid - 1], sizeof(c->button_name[0]));
			js(b, "action", c->button_action[hid - 1], sizeof(c->button_action[0]));
		}
	}
	jb(root, "dpad_enabled", &c->dpad_enabled);
	json_object *sh = jo(root, "shifter");
	js(sh, "mode", c->shifter_mode, sizeof(c->shifter_mode));
	jb(sh, "reverse_swaps_pedals", &c->reverse_swaps_pedals);
	jb(sh, "neutral_cuts_throttle", &c->neutral_cuts_throttle);
	json_object *caps = jo(sh, "gear_throttle_cap");
	if(caps && json_object_is_type(caps, json_type_array))
		for(size_t i = 0; i < json_object_array_length(caps) && i < G29_GEARS; i++)
			c->gear_throttle_cap[i] = json_object_get_double(json_object_array_get_idx(caps, i));
	ji(root, "polling_hz", &c->polling_hz);
	json_object *f = jo(root, "force_feedback");
	jb(f, "enabled", &c->ffb_enabled); jd(f, "autocenter", &c->ffb_autocenter);
	jd(f, "rumble_gain", &c->ffb_rumble_gain); ji(f, "range_deg", &c->ffb_range_deg);
	js(jo(root, "ps5"), "host", c->ps5_host, sizeof(c->ps5_host));
	json_object_put(root);
	if(c->polling_hz < 30) c->polling_hz = 30;
	if(c->polling_hz > 500) c->polling_hz = 500;
	if(c->rotation_deg < 40) c->rotation_deg = 40;
	return true;
}

static json_object *num(double v) { return json_object_new_double(round(v * 10000) / 10000); }

static json_object *pedal_save(const PedalCfg *p)
{
	json_object *o = json_object_new_object();
	json_object_object_add(o, "target", json_object_new_string(p->target));
	json_object_object_add(o, "released_raw", num(p->released_raw));
	json_object_object_add(o, "pressed_raw", num(p->pressed_raw));
	json_object_object_add(o, "deadzone", num(p->deadzone));
	json_object_object_add(o, "curve", num(p->curve));
	json_object_object_add(o, "invert", json_object_new_boolean(p->invert));
	json_object_object_add(o, "digital_threshold", num(p->threshold));
	return o;
}

bool g29_config_save(const G29Config *c, const char *path)
{
	json_c_set_serialization_double_format("%.6g", JSON_C_OPTION_GLOBAL);
	json_object *root = json_object_new_object(), *s = json_object_new_object();
	json_object_object_add(s, "rotation_deg", num(c->rotation_deg));
	json_object_object_add(s, "hardware_range_deg", num(c->hardware_range_deg));
	json_object_object_add(s, "center_raw", num(c->center_raw));
	json_object_object_add(s, "deadzone", num(c->steer_deadzone));
	json_object_object_add(s, "curve", num(c->steer_curve));
	json_object_object_add(s, "sensitivity", num(c->steer_sensitivity));
	json_object_object_add(s, "smoothing_ms", num(c->steer_smoothing_ms));
	json_object_object_add(s, "output_min", num(c->steer_output_min));
	json_object_object_add(s, "invert", json_object_new_boolean(c->steer_invert));
	json_object_object_add(root, "steering", s);
	json_object_object_add(root, "accelerator", pedal_save(&c->accel));
	json_object_object_add(root, "brake", pedal_save(&c->brake));
	json_object_object_add(root, "clutch", pedal_save(&c->clutch));
	json_object *btn = json_object_new_array();
	for(int i = 0; i < G29_BUTTON_COUNT; i++)
	{
		json_object *b = json_object_new_object();
		json_object_object_add(b, "hid", json_object_new_int(i + 1));
		json_object_object_add(b, "name", json_object_new_string(c->button_name[i]));
		json_object_object_add(b, "action", json_object_new_string(c->button_action[i]));
		json_object_array_add(btn, b);
	}
	json_object_object_add(root, "buttons", btn);
	json_object_object_add(root, "dpad_enabled", json_object_new_boolean(c->dpad_enabled));
	json_object *sh = json_object_new_object(), *caps = json_object_new_array();
	json_object_object_add(sh, "mode", json_object_new_string(c->shifter_mode));
	json_object_object_add(sh, "reverse_swaps_pedals", json_object_new_boolean(c->reverse_swaps_pedals));
	json_object_object_add(sh, "neutral_cuts_throttle", json_object_new_boolean(c->neutral_cuts_throttle));
	for(int i = 0; i < G29_GEARS; i++)
		json_object_array_add(caps, num(c->gear_throttle_cap[i]));
	json_object_object_add(sh, "gear_throttle_cap", caps);
	json_object_object_add(root, "shifter", sh);
	json_object_object_add(root, "polling_hz", json_object_new_int(c->polling_hz));
	json_object *f = json_object_new_object();
	json_object_object_add(f, "enabled", json_object_new_boolean(c->ffb_enabled));
	json_object_object_add(f, "autocenter", num(c->ffb_autocenter));
	json_object_object_add(f, "rumble_gain", num(c->ffb_rumble_gain));
	json_object_object_add(f, "range_deg", json_object_new_int(c->ffb_range_deg));
	json_object_object_add(root, "force_feedback", f);
	json_object *p = json_object_new_object();
	json_object_object_add(p, "host", json_object_new_string(c->ps5_host));
	json_object_object_add(root, "ps5", p);
	int rc = json_object_to_file_ext(path, root, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_SPACED);
	json_object_put(root);
	return rc == 0;
}

// ============================== mapping ======================================

uint32_t pad_action_from_name(const char *n)
{
	static const struct { const char *n; uint32_t v; } t[] = {
		{ "cross", PAD_CROSS }, { "circle", PAD_CIRCLE }, { "square", PAD_SQUARE }, { "triangle", PAD_TRIANGLE },
		{ "dpad_left", PAD_DPAD_LEFT }, { "dpad_right", PAD_DPAD_RIGHT }, { "dpad_up", PAD_DPAD_UP }, { "dpad_down", PAD_DPAD_DOWN },
		{ "l1", PAD_L1 }, { "r1", PAD_R1 }, { "l3", PAD_L3 }, { "r3", PAD_R3 }, { "options", PAD_OPTIONS },
		{ "share", PAD_SHARE }, { "create", PAD_SHARE }, { "touchpad", PAD_TOUCHPAD }, { "ps", PAD_PS },
		{ "l2", PAD_L2 }, { "r2", PAD_R2 }
	};
	for(size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		if(!strcmp(n, t[i].n))
			return t[i].v;
	return 0;
}

void pad_idle(PadState *p) { memset(p, 0, sizeof(*p)); }

static double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static double pedal_value(const PedalCfg *p, uint8_t raw)
{
	double span = p->released_raw - p->pressed_raw;
	if(fabs(span) < 1) return 0;
	double t = clamp((p->released_raw - raw) / span, 0, 1);
	if(p->invert) t = 1 - t;
	double dz = clamp(p->deadzone, 0, 0.9);
	t = t <= dz ? 0 : (t - dz) / (1 - dz);
	if(p->curve > 0 && p->curve != 1.0) t = pow(t, p->curve);
	return t;
}

static void apply_target(const char *target, double v, double threshold, PadState *out, uint32_t *digital)
{
	if(!strcmp(target, "r2")) { uint8_t x = (uint8_t)lround(v * 255); if(x > out->r2) out->r2 = x; }
	else if(!strcmp(target, "l2")) { uint8_t x = (uint8_t)lround(v * 255); if(x > out->l2) out->l2 = x; }
	else if(v > threshold) *digital |= pad_action_from_name(target);
}

void g29_map(const G29Config *c, G29MapState *st, const G29Raw *raw, PadState *out, G29MapInfo *info)
{
	pad_idle(out);
	G29MapInfo li;
	if(!info) info = &li;
	memset(info, 0, sizeof(*info));
	info->gear = -1;
	if(!raw->connected || raw->product_id != G29_PID_PS3)
	{
		st->steer_init = false; // safe neutral: nothing pressed, stick centred
		return;
	}
	uint64_t now = g29_now_us();

	// --- steering
	double deg = (raw->wheel - c->center_raw) / 65535.0 * c->hardware_range_deg;
	info->steer_deg = deg;
	double n = clamp(deg / (c->rotation_deg / 2.0) * c->steer_sensitivity, -1, 1);
	double mag = fabs(n), dz = clamp(c->steer_deadzone, 0, 0.9);
	mag = mag <= dz ? 0 : (mag - dz) / (1 - dz);
	if(c->steer_curve > 0 && c->steer_curve != 1.0) mag = pow(mag, c->steer_curve);
	if(mag > 0 && c->steer_output_min > 0) mag = c->steer_output_min + (1 - c->steer_output_min) * mag;
	n = (n < 0 ? -mag : mag) * (c->steer_invert ? -1 : 1);
	if(c->steer_smoothing_ms > 0 && st->steer_init)
	{
		double dt = (now - st->last_us) / 1000.0;
		double a = 1 - exp(-dt / c->steer_smoothing_ms);
		st->steer_filtered += (n - st->steer_filtered) * a;
	}
	else
		st->steer_filtered = n;
	st->steer_init = true;
	st->last_us = now;
	info->steer_out = st->steer_filtered;

	// --- walk mode, switched by any button whose action is "walk_toggle"
	bool walk_btn = false;
	for(int i = 0; i < G29_BUTTON_COUNT; i++)
		if((raw->buttons & (1u << i)) && !strcmp(c->button_action[i], "walk_toggle")) walk_btn = true;
	if(walk_btn && !st->walk_btn_held) st->walk = !st->walk;
	st->walk_btn_held = walk_btn;
	// pressing the accelerator pedal means "I am driving", so walk mode can never leave the wheel dead in a car
	// (on foot, R2 stays available on the wheel's own R2 button)
	if(st->walk && pedal_value(&c->accel, raw->accel) > 0.10) st->walk = false;
	info->walk = st->walk;
	if(st->walk)
	{
		// the wheel does not return exactly to centre, so the camera needs a wide dead zone
		double cam = clamp(st->steer_filtered, -1, 1), m = fabs(cam);
		m = m <= 0.12 ? 0 : (m - 0.12) / 0.88;
		out->right_x = (int16_t)lround((cam < 0 ? -m : m) * 32767);
	}
	else
		out->left_x = (int16_t)lround(clamp(st->steer_filtered, -1, 1) * 32767);

	// --- buttons and gear
	uint32_t digital = 0;
	int gear = 0;
	for(int i = 0; i < G29_BUTTON_COUNT; i++)
	{
		if(!(raw->buttons & (1u << i))) continue;
		digital |= pad_action_from_name(c->button_action[i]);
		const char *nm = c->button_name[i];
		if(!strncmp(nm, "gear_", 5))
			gear = !strcmp(nm + 5, "reverse") ? 7 : atoi(nm + 5);
	}
	bool sim = !strcmp(c->shifter_mode, "simulated");
	info->gear = sim ? gear : -1;

	// --- pedals
	double a = pedal_value(&c->accel, raw->accel), b = pedal_value(&c->brake, raw->brake), cl = pedal_value(&c->clutch, raw->clutch);
	info->accel = a; info->brake = b; info->clutch = cl;
	const char *accel_target = c->accel.target, *brake_target = c->brake.target;
	if(sim)
	{
		if(gear == 0 && c->neutral_cuts_throttle) a = 0;
		if(gear >= 0 && gear < G29_GEARS) a *= clamp(c->gear_throttle_cap[gear], 0, 1);
		if(gear == 7 && c->reverse_swaps_pedals) { accel_target = c->brake.target; brake_target = c->accel.target; }
	}
	apply_target(accel_target, a, c->accel.threshold, out, &digital);
	apply_target(brake_target, b, c->brake.threshold, out, &digital);
	apply_target(c->clutch.target, cl, c->clutch.threshold, out, &digital);

	// --- d-pad
	if(st->walk && raw->hat < 8)
	{
		// stick: x + = right, y + = down (toward the player)
		static const int8_t dx[8] = { 0, 1, 1, 1, 0, -1, -1, -1 }, dy[8] = { -1, -1, 0, 1, 1, 1, 0, -1 };
		int amp = dx[raw->hat] && dy[raw->hat] ? 23170 : 32767;
		out->left_x = (int16_t)(dx[raw->hat] * amp);
		out->left_y = (int16_t)(dy[raw->hat] * amp);
	}
	else if(c->dpad_enabled && raw->hat < 8)
	{
		static const uint32_t hat[8] = {
			PAD_DPAD_UP, PAD_DPAD_UP | PAD_DPAD_RIGHT, PAD_DPAD_RIGHT, PAD_DPAD_RIGHT | PAD_DPAD_DOWN,
			PAD_DPAD_DOWN, PAD_DPAD_DOWN | PAD_DPAD_LEFT, PAD_DPAD_LEFT, PAD_DPAD_LEFT | PAD_DPAD_UP };
		digital |= hat[raw->hat];
	}
	if(digital & PAD_L2) out->l2 = 255;
	if(digital & PAD_R2) out->r2 = 255;
	out->buttons = digital & 0xffff;
}
