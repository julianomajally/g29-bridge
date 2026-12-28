// G29 Bridge core: wheel HID input, configuration, mapping to a PlayStation controller state.
// No dependency on chiaki here, so it can be reused by the command line tool and a future GUI.
#ifndef G29CORE_H
#define G29CORE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------- raw wheel state -------------------------------------------------

#define G29_VENDOR_ID 0x046d
#define G29_PID_PS3 0xc24f // PS3 mode: plain HID, what we want
#define G29_PID_PS4 0xc260 // PS4 mode: different report, not supported here

typedef struct
{
	bool connected;
	uint16_t product_id;
	uint64_t report_count;
	uint64_t last_report_us; // monotonic
	uint8_t raw[16];
	size_t raw_len;

	uint8_t hat;      // 0-7 clockwise from up, 8 = neutral
	uint32_t buttons; // bit n-1 = HID button n (1..25)
	uint16_t wheel;   // 0 (full left) .. 65535 (full right)
	uint8_t accel, brake, clutch; // 255 released .. 0 pressed (raw)
	uint8_t shifter_x, shifter_y, extra;
} G29Raw;

typedef struct G29Device G29Device;

G29Device *g29_open(void);                 // starts a reader thread, hot-plug aware
void g29_close(G29Device *dev);
void g29_read(G29Device *dev, G29Raw *out); // thread-safe snapshot
// Output (motor) commands. Returns false unless outputs were explicitly enabled.
void g29_enable_output(G29Device *dev, bool enable);
bool g29_send_command(G29Device *dev, const uint8_t cmd[7]);

// ---------- pad state (neutral, chiaki independent) ---------------------------

enum
{
	PAD_CROSS = 1 << 0, PAD_CIRCLE = 1 << 1, PAD_SQUARE = 1 << 2, PAD_TRIANGLE = 1 << 3,
	PAD_DPAD_LEFT = 1 << 4, PAD_DPAD_RIGHT = 1 << 5, PAD_DPAD_UP = 1 << 6, PAD_DPAD_DOWN = 1 << 7,
	PAD_L1 = 1 << 8, PAD_R1 = 1 << 9, PAD_L3 = 1 << 10, PAD_R3 = 1 << 11,
	PAD_OPTIONS = 1 << 12, PAD_SHARE = 1 << 13, PAD_TOUCHPAD = 1 << 14, PAD_PS = 1 << 15,
	PAD_L2 = 1 << 16, PAD_R2 = 1 << 17 // digital request for a full trigger press
};

typedef struct
{
	uint32_t buttons; // PAD_* without PAD_L2/PAD_R2 (those are folded into l2/r2)
	uint8_t l2, r2;
	int16_t left_x, left_y, right_x, right_y;
} PadState;

// ---------- configuration ----------------------------------------------------

#define G29_BUTTON_COUNT 25
#define G29_GEARS 8 // index 0 = neutral, 1..6 = gears, 7 = reverse

typedef struct
{
	double released_raw, pressed_raw; // calibration
	double deadzone;                  // 0..1 at the start of the travel
	double curve;                     // 1 = linear, >1 = softer start
	bool invert;
	char target[16];                  // "r2", "l2", or any button name (digital, see threshold)
	double threshold;                 // for digital targets
} PedalCfg;

typedef struct
{
	// steering
	double rotation_deg;       // total lock-to-lock used for full stick deflection
	double hardware_range_deg; // physical range of the wheel (900 for a G29 without driver)
	double center_raw;
	double steer_deadzone, steer_curve, steer_sensitivity, steer_smoothing_ms, steer_output_min;
	bool steer_invert;

	PedalCfg accel, brake, clutch;

	// buttons: name of each HID button number, and what it does
	char button_name[G29_BUTTON_COUNT][24];
	char button_action[G29_BUTTON_COUNT][16];
	bool dpad_enabled;

	// shifter
	char shifter_mode[16];          // "off" | "simulated"
	bool reverse_swaps_pedals;      // in R the accelerator pedal drives L2 (GTA reverse)
	bool neutral_cuts_throttle;
	double gear_throttle_cap[G29_GEARS];

	int polling_hz;

	// force feedback (all off by default)
	bool ffb_enabled;
	double ffb_autocenter;   // 0..1
	double ffb_rumble_gain;  // 0..1
	int ffb_range_deg;       // 0 = leave the wheel as it is

	// ps5
	char ps5_host[64];       // "auto" = discover on the LAN
} G29Config;

void g29_config_defaults(G29Config *cfg);
bool g29_config_load(G29Config *cfg, const char *path, char *err, size_t err_len); // missing keys keep defaults
bool g29_config_save(const G29Config *cfg, const char *path);

// ---------- mapping ----------------------------------------------------------

typedef struct
{
	double steer_filtered;
	bool steer_init;
	uint64_t last_us;
	bool walk;          // on foot: d-pad moves the left stick, wheel turns the camera
	bool walk_btn_held; // edge detection for the "walk_toggle" action
} G29MapState;

typedef struct
{
	double steer_deg;  // physical angle from centre, + = right
	double steer_out;  // -1..1 after dead zone / curve
	double accel, brake, clutch; // 0..1 after calibration
	bool walk;         // walk mode is on
	int gear;          // 0 N, 1..6, 7 R, -1 = shifter not used
} G29MapInfo;

uint32_t pad_action_from_name(const char *name); // 0 if unknown / "none"
void g29_map(const G29Config *cfg, G29MapState *st, const G29Raw *raw, PadState *out, G29MapInfo *info);
void pad_idle(PadState *p);
uint64_t g29_now_us(void);

// ---------- force feedback (classic Logitech protocol, see docs/FORCE-FEEDBACK.md) ---
void g29_ffb_set_range(G29Device *dev, int degrees);          // 40..900
void g29_ffb_set_autocenter(G29Device *dev, double strength); // 0..1, 0 = off
void g29_ffb_constant(G29Device *dev, double force);          // -1..1, 0 = stop
void g29_ffb_stop_all(G29Device *dev);

#ifdef __cplusplus
}
#endif
#endif
