// g29bridge: Logitech G29 -> PS5 Remote Play controller input, without video.
// Subcommands: status, monitor, calibrate, selftest, discover, pair, run, ffb-test
#include "g29core.h"

#include <chiaki/base64.h>
#include <chiaki/common.h>
#include <chiaki/discovery.h>
#include <chiaki/log.h>
#include <chiaki/regist.h>
#include <chiaki/session.h>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <json-c/json.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// ------------------------------------------------------------------ paths / log

static char g_home[512], g_config_path[600], g_secret_dir[600], g_secret_path[700], g_log_path[600], g_mapping_path[600];
static FILE *g_logf;
static volatile sig_atomic_t g_stop;
static bool g_tty;

static void on_signal(int s) { (void)s; g_stop = 1; }

static void init_paths(void)
{
	const char *h = getenv("G29_BRIDGE_HOME");
	if(h) snprintf(g_home, sizeof(g_home), "%s", h);
	else
	{
		// project folder = parent of the folder that holds this program (<project>/bin/g29bridge)
		char exe[1024], real[PATH_MAX];
		uint32_t n = sizeof(exe);
		char *s = NULL;
		if(_NSGetExecutablePath(exe, &n) == 0 && realpath(exe, real))
			for(int i = 0; i < 2 && (s = strrchr(real, '/')); i++) *s = 0;
		snprintf(g_home, sizeof(g_home), "%s", s ? real : ".");
	}
	snprintf(g_config_path, sizeof(g_config_path), "%s/config/config.json", g_home);
	snprintf(g_mapping_path, sizeof(g_mapping_path), "%s/config/hardware-mapping.json", g_home);
	snprintf(g_log_path, sizeof(g_log_path), "%s/logs/bridge.log", g_home);
	snprintf(g_secret_dir, sizeof(g_secret_dir), "%s/Library/Application Support/G29Bridge", getenv("HOME"));
	snprintf(g_secret_path, sizeof(g_secret_path), "%s/console.json", g_secret_dir);
	char p[600];
	snprintf(p, sizeof(p), "%s/config", g_home); mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/logs", g_home); mkdir(p, 0755);
}

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
	char buf[1024], ts[32];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	time_t t = time(NULL);
	strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", localtime(&t));
	if(!g_logf) g_logf = fopen(g_log_path, "a");
	if(g_logf) { fprintf(g_logf, "%s %s\n", ts, buf); fflush(g_logf); }
	printf("%s%s\n", g_tty ? "\r\033[K" : "", buf);
	fflush(stdout);
}

// chiaki log: errors and warnings to the log file only (never DEBUG/VERBOSE, those can contain key material)
static void chiaki_log_cb(ChiakiLogLevel level, const char *msg, void *user)
{
	(void)user;
	if(!g_logf) g_logf = fopen(g_log_path, "a");
	if(g_logf) { fprintf(g_logf, "[chiaki %c] %s\n", chiaki_log_level_char(level), msg); fflush(g_logf); }
}

static void load_config(G29Config *cfg)
{
	g29_config_defaults(cfg);
	char err[200];
	if(access(g_config_path, R_OK) != 0)
	{
		char preset[700]; // first run: start from the GTA 6 preset
		snprintf(preset, sizeof(preset), "%s/config/presets/gta6.json", g_home);
		if(access(preset, R_OK) == 0 && !g29_config_load(cfg, preset, err, sizeof(err))) g29_config_defaults(cfg);
		g29_config_save(cfg, g_config_path);
		printf("Created default configuration: %s\n", g_config_path);
	}
	else if(!g29_config_load(cfg, g_config_path, err, sizeof(err)))
	{
		fprintf(stderr, "Configuration error in %s: %s\nUsing defaults.\n", g_config_path, err);
		g29_config_defaults(cfg);
	}
}

// ------------------------------------------------------------------ pairing secrets (kept outside the project, mode 600)

typedef struct
{
	char host[64], nickname[64], account_id_b64[32];
	uint8_t regist_key[CHIAKI_SESSION_AUTH_SIZE], rp_key[0x10], account_id[CHIAKI_PSN_ACCOUNT_ID_SIZE], mac[6];
} Console;

static void hex_enc(const uint8_t *in, size_t n, char *out) { for(size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", in[i]); }
static bool hex_dec(const char *in, uint8_t *out, size_t n)
{
	if(!in || strlen(in) != 2 * n) return false;
	for(size_t i = 0; i < n; i++) { unsigned v; if(sscanf(in + 2 * i, "%2x", &v) != 1) return false; out[i] = (uint8_t)v; }
	return true;
}

static bool console_save(const Console *c)
{
	mkdir(g_secret_dir, 0700);
	char a[40], b[40], m[16];
	hex_enc(c->regist_key, sizeof(c->regist_key), a);
	hex_enc(c->rp_key, sizeof(c->rp_key), b);
	hex_enc(c->mac, 6, m);
	json_object *o = json_object_new_object();
	json_object_object_add(o, "host", json_object_new_string(c->host));
	json_object_object_add(o, "nickname", json_object_new_string(c->nickname));
	json_object_object_add(o, "mac", json_object_new_string(m));
	json_object_object_add(o, "psn_account_id", json_object_new_string(c->account_id_b64));
	json_object_object_add(o, "rp_regist_key", json_object_new_string(a));
	json_object_object_add(o, "rp_key", json_object_new_string(b));
	int rc = json_object_to_file_ext(g_secret_path, o, JSON_C_TO_STRING_PRETTY);
	json_object_put(o);
	chmod(g_secret_path, 0600);
	return rc == 0;
}

static bool console_load(Console *c)
{
	memset(c, 0, sizeof(*c));
	json_object *o = json_object_from_file(g_secret_path), *x;
	if(!o) return false;
	bool ok = true;
	if(json_object_object_get_ex(o, "host", &x)) snprintf(c->host, sizeof(c->host), "%s", json_object_get_string(x));
	if(json_object_object_get_ex(o, "nickname", &x)) snprintf(c->nickname, sizeof(c->nickname), "%s", json_object_get_string(x));
	if(json_object_object_get_ex(o, "psn_account_id", &x)) snprintf(c->account_id_b64, sizeof(c->account_id_b64), "%s", json_object_get_string(x));
	ok &= json_object_object_get_ex(o, "rp_regist_key", &x) && hex_dec(json_object_get_string(x), c->regist_key, sizeof(c->regist_key));
	ok &= json_object_object_get_ex(o, "rp_key", &x) && hex_dec(json_object_get_string(x), c->rp_key, sizeof(c->rp_key));
	size_t n = sizeof(c->account_id);
	ok &= chiaki_base64_decode(c->account_id_b64, strlen(c->account_id_b64), c->account_id, &n) == CHIAKI_ERR_SUCCESS && n == 8;
	json_object_put(o);
	return ok;
}

// ------------------------------------------------------------------ discovery

typedef struct { char addr[64], name[64], state[16], app[96]; bool ps5; } Found;
static Found g_found[8];
static int g_found_n;
static pthread_mutex_t g_found_mutex = PTHREAD_MUTEX_INITIALIZER;

static void discovery_cb(ChiakiDiscoveryHost *h, void *user)
{
	(void)user;
	if(!h->host_addr) return;
	pthread_mutex_lock(&g_found_mutex);
	int i;
	for(i = 0; i < g_found_n; i++) if(!strcmp(g_found[i].addr, h->host_addr)) break;
	if(i == g_found_n && g_found_n < 8) g_found_n++;
	if(i < 8)
	{
		snprintf(g_found[i].addr, sizeof(g_found[i].addr), "%s", h->host_addr);
		snprintf(g_found[i].name, sizeof(g_found[i].name), "%s", h->host_name ? h->host_name : "?");
		snprintf(g_found[i].state, sizeof(g_found[i].state), "%s", chiaki_discovery_host_state_string(h->state));
		snprintf(g_found[i].app, sizeof(g_found[i].app), "%s", h->running_app_name ? h->running_app_name : "");
		g_found[i].ps5 = chiaki_discovery_host_is_ps5(h);
	}
	pthread_mutex_unlock(&g_found_mutex);
}

// Sends a search on every IPv4 broadcast address (or one given host) and waits. Returns hosts found.
static int discover(ChiakiLog *log, const char *only_host, int wait_ms)
{
	ChiakiDiscovery disc;
	ChiakiDiscoveryThread th;
	g_found_n = 0;
	if(chiaki_discovery_init(&disc, log, AF_INET) != CHIAKI_ERR_SUCCESS) return -1;
	if(chiaki_discovery_thread_start(&th, &disc, discovery_cb, NULL) != CHIAKI_ERR_SUCCESS) { chiaki_discovery_fini(&disc); return -1; }
	ChiakiDiscoveryPacket p = { .cmd = CHIAKI_DISCOVERY_CMD_SRCH, .protocol_version = CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5 };
	for(int round = 0; round < 3 && !g_stop; round++)
	{
		struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(CHIAKI_DISCOVERY_PORT_PS5) };
		sa.sin_len = sizeof(sa);
		if(only_host && strcmp(only_host, "auto"))
		{
			if(inet_pton(AF_INET, only_host, &sa.sin_addr) == 1)
				chiaki_discovery_send(&disc, &p, (struct sockaddr *)&sa, sizeof(sa));
		}
		else
		{
			struct ifaddrs *ifa, *it;
			if(getifaddrs(&ifa) == 0)
			{
				for(it = ifa; it; it = it->ifa_next)
				{
					if(!it->ifa_addr || it->ifa_addr->sa_family != AF_INET || !(it->ifa_flags & IFF_BROADCAST) || !(it->ifa_flags & IFF_UP) || !it->ifa_broadaddr)
						continue;
					sa.sin_addr = ((struct sockaddr_in *)it->ifa_broadaddr)->sin_addr;
					chiaki_discovery_send(&disc, &p, (struct sockaddr *)&sa, sizeof(sa));
				}
				freeifaddrs(ifa);
			}
		}
		usleep(wait_ms * 1000 / 3);
	}
	chiaki_discovery_thread_stop(&th);
	chiaki_discovery_fini(&disc);
	return g_found_n;
}

static int cmd_discover(ChiakiLog *log, const char *host)
{
	printf("Searching for PlayStation consoles on the local network...\n");
	int n = discover(log, host, 2400);
	if(n <= 0)
	{
		printf("No console answered. Check that the PS5 is on (or in rest mode with network features on),\n"
		       "that the Mac is on the same network, and that this program is allowed in\n"
		       "System Settings > Privacy & Security > Local Network.\n");
		return 1;
	}
	for(int i = 0; i < n; i++)
		printf("  %-15s  %-24s  %s  state=%s  %s\n", g_found[i].addr, g_found[i].name, g_found[i].ps5 ? "PS5" : "PS4", g_found[i].state, g_found[i].app);
	return 0;
}

// ------------------------------------------------------------------ pairing

static pthread_mutex_t g_regist_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_regist_cond = PTHREAD_COND_INITIALIZER;
static int g_regist_done; // 1 ok, 2 failed
static ChiakiRegisteredHost g_regist_host;

static void regist_cb(ChiakiRegistEvent *ev, void *user)
{
	(void)user;
	pthread_mutex_lock(&g_regist_mutex);
	if(ev->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && ev->registered_host) { g_regist_host = *ev->registered_host; g_regist_done = 1; }
	else g_regist_done = 2;
	pthread_cond_signal(&g_regist_cond);
	pthread_mutex_unlock(&g_regist_mutex);
}

static int cmd_pair(ChiakiLog *log, const char *host_arg, const char *account_b64, const char *pin)
{
	Console c;
	memset(&c, 0, sizeof(c));
	size_t n = sizeof(c.account_id);
	if(!account_b64 || chiaki_base64_decode(account_b64, strlen(account_b64), c.account_id, &n) != CHIAKI_ERR_SUCCESS || n != 8)
	{
		fprintf(stderr, "The PSN account ID must be the 12-character base64 value (8 bytes).\n");
		return 2;
	}
	if(!pin || strlen(pin) != 8 || strspn(pin, "0123456789") != 8)
	{
		fprintf(stderr, "The PIN is the 8-digit number shown by the PS5 (Settings > System > Remote Play > Link Device).\n");
		return 2;
	}
	snprintf(c.account_id_b64, sizeof(c.account_id_b64), "%s", account_b64);
	char host[64] = "";
	if(host_arg && strcmp(host_arg, "auto")) snprintf(host, sizeof(host), "%s", host_arg);
	else
	{
		discover(log, NULL, 2400);
		for(int i = 0; i < g_found_n; i++) if(g_found[i].ps5) { snprintf(host, sizeof(host), "%s", g_found[i].addr); break; }
		if(!host[0]) { fprintf(stderr, "No PS5 found on the network. Give its address with --host.\n"); return 1; }
		printf("Found PS5 at %s\n", host);
	}
	ChiakiRegistInfo info;
	memset(&info, 0, sizeof(info));
	info.target = CHIAKI_TARGET_PS5_1;
	info.host = host;
	info.broadcast = false;
	memcpy(info.psn_account_id, c.account_id, sizeof(info.psn_account_id));
	info.pin = (uint32_t)strtoul(pin, NULL, 10);
	ChiakiRegist regist;
	g_regist_done = 0;
	if(chiaki_regist_start(&regist, log, &info, regist_cb, NULL) != CHIAKI_ERR_SUCCESS) { fprintf(stderr, "Could not start pairing.\n"); return 1; }
	pthread_mutex_lock(&g_regist_mutex);
	while(!g_regist_done) pthread_cond_wait(&g_regist_cond, &g_regist_mutex);
	pthread_mutex_unlock(&g_regist_mutex);
	chiaki_regist_fini(&regist);
	if(g_regist_done != 1)
	{
		fprintf(stderr, "Pairing failed. The PIN expires after a few minutes and the account ID must be the one logged in on the PS5.\nDetails: %s\n", g_log_path);
		return 1;
	}
	snprintf(c.host, sizeof(c.host), "%s", host);
	snprintf(c.nickname, sizeof(c.nickname), "%s", g_regist_host.server_nickname);
	memcpy(c.regist_key, g_regist_host.rp_regist_key, sizeof(c.regist_key));
	memcpy(c.rp_key, g_regist_host.rp_key, sizeof(c.rp_key));
	memcpy(c.mac, g_regist_host.server_mac, 6);
	if(!console_save(&c)) { fprintf(stderr, "Paired, but could not write %s\n", g_secret_path); return 1; }
	printf("Paired with \"%s\" (%s). Keys saved in %s (readable by you only).\n", c.nickname, c.host, g_secret_path);
	return 0;
}

// ------------------------------------------------------------------ display helpers

static const char *gear_name(int g)
{
	static const char *n[] = { "N", "1", "2", "3", "4", "5", "6", "R" };
	return g < 0 ? "-" : g < 8 ? n[g] : "?";
}

static void bar(char *out, double v, int width) // v 0..1
{
	int n = (int)lround(v * width);
	for(int i = 0; i < width; i++) out[i] = i < n ? '#' : '.';
	out[width] = 0;
}

static void steer_bar(char *out, double v, int width) // v -1..1, width odd
{
	int mid = width / 2, pos = mid + (int)lround(v * mid);
	for(int i = 0; i < width; i++) out[i] = i == mid ? '|' : '.';
	if(pos < 0) pos = 0;
	if(pos >= width) pos = width - 1;
	out[pos] = 'O';
	out[width] = 0;
}

static void pad_buttons_str(const PadState *p, char *out, size_t n)
{
	static const char *names[16] = { "X", "O", "[]", "/\\", "Left", "Right", "Up", "Down", "L1", "R1", "L3", "R3", "Options", "Share", "Touch", "PS" };
	out[0] = 0;
	for(int i = 0; i < 16; i++)
		if(p->buttons & (1u << i)) { strlcat(out, names[i], n); strlcat(out, " ", n); }
}

static void raw_buttons_str(const G29Config *cfg, const G29Raw *r, char *out, size_t n)
{
	out[0] = 0;
	for(int i = 0; i < G29_BUTTON_COUNT; i++)
		if(r->buttons & (1u << i)) { char t[40]; snprintf(t, sizeof(t), "%s(#%d) ", cfg->button_name[i], i + 1); strlcat(out, t, n); }
}

static void draw(const G29Config *cfg, const G29Raw *raw, const PadState *pad, const G29MapInfo *info, const char *ps5_line, bool first)
{
	char sb[64], a[32], b[32], c[32], pb[160], rb[300];
	steer_bar(sb, info->steer_out, 41);
	bar(a, pad->r2 / 255.0, 20); bar(b, pad->l2 / 255.0, 20); bar(c, info->clutch, 20);
	pad_buttons_str(pad, pb, sizeof(pb));
	raw_buttons_str(cfg, raw, rb, sizeof(rb));
	if(!first) printf("\033[9A");
	printf("\033[KWheel   : %s\n", !raw->connected ? "NOT CONNECTED (outputs neutral)" : raw->product_id == G29_PID_PS3 ? "G29 connected (PS3 mode)" : "G29 in PS4 mode: move the switch on top of the wheel to PS3");
	printf("\033[KPS5     : %s\n", ps5_line);
	printf("\033[KSteering: [%s]  %+7.1f deg  stick %+6d  (raw %5u)\n", sb, info->steer_deg, pad->left_x, raw->wheel);
	printf("\033[KR2      : [%s] %3u   pedal accel %3.0f%% (raw %3u)\n", a, pad->r2, info->accel * 100, raw->accel);
	printf("\033[KL2      : [%s] %3u   pedal brake %3.0f%% (raw %3u)\n", b, pad->l2, info->brake * 100, raw->brake);
	printf("\033[KClutch  : [%s]       %3.0f%% (raw %3u)   Gear: %s   D-pad hat: %u   MODE: %s\n", c, info->clutch * 100, raw->clutch, gear_name(info->gear), raw->hat, info->walk ? "WALK" : "DRIVE");
	printf("\033[KWheel buttons : %s\n", rb);
	printf("\033[KPad output    : %s\n", pb);
	printf("\033[KReports: %llu   (Ctrl-C to quit)\n", (unsigned long long)raw->report_count);
	fflush(stdout);
}

// ------------------------------------------------------------------ monitor (no PS5)

static int cmd_monitor(double seconds)
{
	G29Config cfg;
	load_config(&cfg);
	G29Device *dev = g29_open();
	G29MapState st = { 0 };
	G29Raw raw, last;
	memset(&last, 0, sizeof(last));
	PadState pad;
	G29MapInfo info;
	uint64_t start = g29_now_us(), last_draw = 0;
	bool first = true;
	while(!g_stop && (seconds <= 0 || (g29_now_us() - start) < seconds * 1e6))
	{
		g29_read(dev, &raw);
		g29_map(&cfg, &st, &raw, &pad, &info);
		uint64_t now = g29_now_us();
		if(g_tty)
		{
			if(now - last_draw > 50000) { draw(&cfg, &raw, &pad, &info, "not used in monitor mode", first); first = false; last_draw = now; }
		}
		else if(memcmp(raw.raw, last.raw, sizeof(raw.raw)) || raw.connected != last.connected || first)
		{
			char pb[160], rb[300];
			pad_buttons_str(&pad, pb, sizeof(pb));
			raw_buttons_str(&cfg, &raw, rb, sizeof(rb));
			printf("conn=%d wheel=%5u (%+6.1f deg) -> LX=%+6d | accel=%3u -> R2=%3u | brake=%3u -> L2=%3u | clutch=%3u | hat=%u gear=%s | wheel:[%s] pad:[%s]\n",
			       raw.connected, raw.wheel, info.steer_deg, pad.left_x, raw.accel, pad.r2, raw.brake, pad.l2, raw.clutch, raw.hat, gear_name(info.gear), rb, pb);
			fflush(stdout);
			last = raw;
			first = false;
		}
		usleep(1000000 / cfg.polling_hz);
	}
	printf("\n");
	g29_close(dev);
	return 0;
}

// ------------------------------------------------------------------ selftest: mapping maths with synthetic input (no hardware)

static int g_fail;
#define CHECK(cond, ...) do { if(!(cond)) { g_fail++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while(0)

static int cmd_selftest(void)
{
	G29Config c;
	g29_config_defaults(&c);
	G29MapState st = { 0 };
	G29Raw r;
	PadState p;
	G29MapInfo info;
	memset(&r, 0, sizeof(r));
	r.connected = true; r.product_id = G29_PID_PS3; r.hat = 8; r.wheel = 32768; r.accel = r.brake = r.clutch = 255;

	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x == 0 && p.r2 == 0 && p.l2 == 0 && p.buttons == 0, "neutral input must give neutral pad (lx=%d r2=%u l2=%u b=%x)", p.left_x, p.r2, p.l2, p.buttons);

	// 300 deg rotation on a 900 deg wheel: +150 deg = raw centre + 65535/6
	r.wheel = (uint16_t)(32768 + 65535 / 6);
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x >= 32700, "150 deg right must be full right stick, got %d", p.left_x);
	r.wheel = (uint16_t)(32768 - 65535 / 6);
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x <= -32700, "150 deg left must be full left stick, got %d", p.left_x);
	r.wheel = (uint16_t)(32768 + 65535 / 12); // 75 deg = half
	g29_map(&c, &st, &r, &p, &info);
	CHECK(abs(p.left_x - 16049) < 400, "75 deg must be about half stick with 2%% dead zone, got %d", p.left_x);
	r.wheel = 32768 + 100; // 1.4 deg, inside the 2% dead zone (3 deg)
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x == 0, "inside dead zone must be 0, got %d", p.left_x);
	r.wheel = 65535;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x == 32767, "beyond the range must clamp, got %d", p.left_x);
	c.steer_invert = true;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x == -32767, "inversion, got %d", p.left_x);
	c.steer_invert = false;
	r.wheel = 32768;

	// pedals: proportional, independent
	r.accel = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.r2 == 255 && p.l2 == 0, "full accelerator -> R2 255 only (r2=%u l2=%u)", p.r2, p.l2);
	r.accel = 128;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.r2 > 115 && p.r2 < 135, "half accelerator -> about half R2, got %u", p.r2);
	r.accel = 250; // 2% travel, inside 3% dead zone
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.r2 == 0, "pedal dead zone, got %u", p.r2);
	r.accel = 255; r.brake = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.l2 == 255 && p.r2 == 0, "full brake -> L2 255 only (r2=%u l2=%u)", p.r2, p.l2);
	r.brake = 255; r.clutch = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.l2 == 0 && p.r2 == 0 && p.buttons == 0, "clutch has no action by default");
	snprintf(c.clutch.target, sizeof(c.clutch.target), "r1");
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.buttons == PAD_R1, "clutch mapped to r1, got %x", p.buttons);
	r.clutch = 255;

	// buttons and d-pad
	r.buttons = 1u << 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.buttons == PAD_CROSS, "HID button 1 -> cross, got %x", p.buttons);
	r.buttons = (1u << 4) | (1u << 5);
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.buttons == (PAD_R1 | PAD_L1), "paddles -> L1/R1, got %x", p.buttons);
	r.buttons = 1u << 24;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.buttons == PAD_PS, "HID button 25 -> PS, got %x", p.buttons);
	r.buttons = 1u << 6;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.r2 == 255 && p.buttons == 0, "wheel R2 button -> full R2");
	r.buttons = 0; r.hat = 1;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.buttons == (PAD_DPAD_UP | PAD_DPAD_RIGHT), "hat 1 -> up+right, got %x", p.buttons);
	r.hat = 8;

	// walk mode: toggled on press only, d-pad drives the left stick, wheel drives the camera
	snprintf(c.button_action[19], sizeof(c.button_action[19]), "walk_toggle");
	uint16_t wheel_before = r.wheel;
	r.wheel = 65535; r.hat = 0; r.buttons = 1u << 19;
	g29_map(&c, &st, &r, &p, &info);
	g29_map(&c, &st, &r, &p, &info); // still held: must not toggle back
	CHECK(info.walk && p.left_y == -32767 && p.left_x == 0 && p.right_x == 32767 && p.buttons == 0, "walk: up -> forward, wheel -> camera (ly=%d lx=%d rx=%d b=%x)", p.left_y, p.left_x, p.right_x, p.buttons);
	r.buttons = 0; r.hat = 5; r.wheel = 32768;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(info.walk && p.left_y == 23170 && p.left_x == -23170 && p.right_x == 0, "walk: down+left diagonal");
	r.hat = 8;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x == 0 && p.left_y == 0, "walk: released d-pad stops");
	r.buttons = 1u << 19; r.wheel = 65535; r.hat = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(!info.walk && p.left_x == 32767 && p.left_y == 0 && p.right_x == 0 && p.buttons == PAD_DPAD_UP, "second press returns to driving");
	r.buttons = 0; r.hat = 8;
	g29_map(&c, &st, &r, &p, &info);
	r.buttons = 1u << 19;
	g29_map(&c, &st, &r, &p, &info);
	r.buttons = 0; r.brake = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(info.walk, "the brake pedal does not leave walk mode");
	r.brake = 255; r.accel = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(!info.walk && p.left_x == 32767 && p.right_x == 0 && p.r2 == 255, "accelerator pedal returns to driving at once");
	r.accel = 255;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(!info.walk && p.left_x == 32767, "still driving after the pedal is released");
	r.wheel = wheel_before;

	// simulated shifter: reverse swaps pedals
	snprintf(c.shifter_mode, sizeof(c.shifter_mode), "simulated");
	r.buttons = 1u << 18; r.accel = 0;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(info.gear == 7 && p.l2 == 255 && p.r2 == 0, "in R the accelerator drives L2 (gear=%d l2=%u r2=%u)", info.gear, p.l2, p.r2);
	r.buttons = 1u << 12; c.gear_throttle_cap[1] = 0.5;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(info.gear == 1 && p.r2 > 120 && p.r2 < 135, "gear 1 with 50%% cap (gear=%d r2=%u)", info.gear, p.r2);
	r.buttons = 0; r.accel = 255;

	// disconnect: everything released even if the last report had inputs held
	r.accel = 0; r.wheel = 65535; r.buttons = 0x1ffffff; r.connected = false;
	g29_map(&c, &st, &r, &p, &info);
	CHECK(p.left_x == 0 && p.r2 == 0 && p.l2 == 0 && p.buttons == 0, "disconnected wheel must give a neutral pad");

	// config round trip
	char tmp[] = "/tmp/g29bridge-selftest-XXXXXX";
	int fd = mkstemp(tmp);
	if(fd >= 0) close(fd);
	G29Config c2;
	g29_config_defaults(&c);
	c.rotation_deg = 421; c.steer_deadzone = 0.07; snprintf(c.button_action[4], sizeof(c.button_action[4]), "square");
	g29_config_defaults(&c2);
	CHECK(g29_config_save(&c, tmp) && g29_config_load(&c2, tmp, NULL, 0), "config save/load");
	CHECK(c2.rotation_deg == 421 && fabs(c2.steer_deadzone - 0.07) < 1e-9 && !strcmp(c2.button_action[4], "square"), "config values survive a round trip");
	unlink(tmp);

	printf(g_fail ? "SELFTEST: %d check(s) FAILED\n" : "SELFTEST: all checks passed\n", g_fail);
	return g_fail ? 1 : 0;
}

// ------------------------------------------------------------------ calibrate (guided, auto-detecting)

static void wait_enter(const char *msg)
{
	printf("%s\n   -> press Enter when ready ", msg);
	fflush(stdout);
	int ch;
	while((ch = getchar()) != '\n' && ch != EOF) {}
}

static int cmd_calibrate(void)
{
	G29Config cfg;
	load_config(&cfg);
	G29Device *dev = g29_open();
	G29Raw r;
	g29_read(dev, &r);
	if(!r.connected || r.product_id != G29_PID_PS3)
	{
		printf("The wheel is not connected in PS3 mode. Plug it in (switch on PS3) and start again.\n");
		g29_close(dev);
		return 1;
	}
	json_object *rec = json_object_new_object();
	printf("\nG29 calibration. Nothing is sent to the wheel or to the PS5. About 3 minutes.\n\n");

	wait_enter("1/6  Let go of everything: wheel straight, feet off the pedals, shifter in neutral.");
	double sum = 0; int n = 0; int rel[3] = { 0, 0, 0 };
	for(int i = 0; i < 100; i++) { g29_read(dev, &r); sum += r.wheel; rel[0] += r.accel; rel[1] += r.brake; rel[2] += r.clutch; n++; usleep(10000); }
	cfg.center_raw = round(sum / n);
	printf("     centre = %.0f   pedals at rest: accel %d, brake %d, clutch %d   shifter x/y: %u/%u\n\n", cfg.center_raw, rel[0] / n, rel[1] / n, rel[2] / n, r.shifter_x, r.shifter_y);
	json_object_object_add(rec, "wheel_center_raw", json_object_new_int((int)cfg.center_raw));

	wait_enter("2/6  After Enter you have 10 seconds: turn the wheel fully LEFT until it stops, then fully RIGHT until it stops, then back to centre.");
	int mn = 65535, mx = 0; int first_dir = 0;
	uint64_t t0 = g29_now_us();
	while(g29_now_us() - t0 < 10000000 && !g_stop)
	{
		g29_read(dev, &r);
		if(r.wheel < mn) mn = r.wheel;
		if(r.wheel > mx) mx = r.wheel;
		if(!first_dir && fabs(r.wheel - cfg.center_raw) > 6000) first_dir = r.wheel < cfg.center_raw ? -1 : 1;
		printf("\r     wheel raw %5u   min %5d   max %5d   ", r.wheel, mn, mx); fflush(stdout);
		usleep(10000);
	}
	printf("\n     %s\n\n", first_dir == -1 ? "Left gives the lower values (normal)." : first_dir == 1 ? "LEFT GIVES HIGHER VALUES: steering inversion switched on." : "No movement seen.");
	if(first_dir == 1) cfg.steer_invert = true;
	json_object_object_add(rec, "wheel_min_raw", json_object_new_int(mn));
	json_object_object_add(rec, "wheel_max_raw", json_object_new_int(mx));
	json_object_object_add(rec, "wheel_left_is_low", json_object_new_boolean(first_dir != 1));

	const char *pn[3] = { "ACCELERATOR (right pedal)", "BRAKE (middle pedal)", "CLUTCH (left pedal)" };
	PedalCfg *pc[3] = { &cfg.accel, &cfg.brake, &cfg.clutch };
	const char *pk[3] = { "accelerator", "brake", "clutch" };
	for(int k = 0; k < 3 && !g_stop; k++)
	{
		char msg[200];
		snprintf(msg, sizeof(msg), "3/6  After Enter you have 5 seconds: press the %s all the way down, then release it.", pn[k]);
		wait_enter(msg);
		int lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
		t0 = g29_now_us();
		while(g29_now_us() - t0 < 5000000 && !g_stop)
		{
			g29_read(dev, &r);
			int v[3] = { r.accel, r.brake, r.clutch };
			for(int j = 0; j < 3; j++) { if(v[j] < lo[j]) lo[j] = v[j]; if(v[j] > hi[j]) hi[j] = v[j]; }
			printf("\r     accel %3u  brake %3u  clutch %3u   ", r.accel, r.brake, r.clutch); fflush(stdout);
			usleep(10000);
		}
		int best = 0;
		for(int j = 1; j < 3; j++) if(hi[j] - lo[j] > hi[best] - lo[best]) best = j;
		printf("\n     moved: %s axis, from %d (released) to %d (pressed)%s\n\n", pk[best], hi[best], lo[best],
		       best == k ? "  OK" : "  ** NOT the expected axis: did you press another pedal? Run the calibration again **");
		json_object *po = json_object_new_object();
		json_object_object_add(po, "axis_that_moved", json_object_new_string(pk[best]));
		json_object_object_add(po, "released_raw", json_object_new_int(hi[best]));
		json_object_object_add(po, "pressed_raw", json_object_new_int(lo[best]));
		json_object_object_add(rec, pk[k], po);
		if(best == k && hi[best] - lo[best] > 60)
		{
			pc[k]->released_raw = hi[best] - 2; // 2 counts of margin on each side
			pc[k]->pressed_raw = lo[best] + 2;
		}
	}

	printf("4/6  Buttons. Press each one when asked (hold it half a second). 12 seconds each; no press = skipped.\n");
	static const char *ask[] = {
		"cross", "square", "circle", "triangle", "right_paddle", "left_paddle", "r2", "l2", "share", "options", "r3", "l3",
		"plus", "minus", "dial_right", "dial_left", "enter", "ps",
		"gear_1", "gear_2", "gear_3", "gear_4", "gear_5", "gear_6", "gear_reverse" };
	static const char *label[] = {
		"CROSS (X)", "SQUARE", "CIRCLE", "TRIANGLE", "RIGHT paddle behind the wheel", "LEFT paddle behind the wheel", "R2 button on the wheel", "L2 button on the wheel",
		"SHARE", "OPTIONS", "R3", "L3", "PLUS (+)", "MINUS (-)", "red dial: one click to the RIGHT", "red dial: one click to the LEFT", "ENTER (centre of the dial)", "PS button",
		"shifter: 1st gear (then back to neutral)", "shifter: 2nd gear", "shifter: 3rd gear", "shifter: 4th gear", "shifter: 5th gear", "shifter: 6th gear",
		"shifter: REVERSE (push the lever down, then 6th position)" };
	json_object *jb = json_object_new_object();
	for(size_t k = 0; k < sizeof(ask) / sizeof(ask[0]) && !g_stop; k++)
	{
		if(k == 18) printf("\n5/6  Shifter. Start in neutral.\n");
		// wait for all released
		t0 = g29_now_us();
		do { g29_read(dev, &r); usleep(10000); } while(r.buttons && g29_now_us() - t0 < 5000000);
		printf("     %-52s ", label[k]); fflush(stdout);
		int found = 0;
		t0 = g29_now_us();
		while(g29_now_us() - t0 < 12000000 && !g_stop)
		{
			g29_read(dev, &r);
			if(r.buttons)
			{
				for(int i = 0; i < G29_BUTTON_COUNT; i++) if(r.buttons & (1u << i)) { found = i + 1; break; }
				break;
			}
			usleep(5000);
		}
		if(found)
		{
			const char *expected = cfg.button_name[found - 1];
			printf("HID button %2d  %s\a\n", found, !strcmp(expected, ask[k]) ? "OK" : "** different from the standard G29 table: pressed late, or another button? (settings not changed) **");
			json_object_object_add(jb, ask[k], json_object_new_int(found));
		}
		else
			printf("skipped\n");
	}
	// Recorded for information only. Button numbers are fixed on a G29, and one late press here would shift every
	// following answer by one, so this check never rewrites the button table.
	json_object_object_add(rec, "buttons_hid_number", jb);

	printf("\n6/6  D-pad: press UP, RIGHT, DOWN, LEFT in that order (8 seconds each).\n");
	static const char *dn[4] = { "UP", "RIGHT", "DOWN", "LEFT" };
	json_object *jh = json_object_new_object();
	for(int k = 0; k < 4 && !g_stop; k++)
	{
		t0 = g29_now_us();
		do { g29_read(dev, &r); usleep(10000); } while(r.hat != 8 && g29_now_us() - t0 < 5000000);
		printf("     %-6s ", dn[k]); fflush(stdout);
		int hv = -1;
		t0 = g29_now_us();
		while(g29_now_us() - t0 < 8000000 && !g_stop) { g29_read(dev, &r); if(r.hat != 8) { hv = r.hat; break; } usleep(5000); }
		if(hv >= 0) printf("hat value %d  %s\a\n", hv, hv == k * 2 ? "OK" : "** unexpected: pressed late, or another direction? **"); else printf("skipped\n");
		json_object_object_add(jh, dn[k], json_object_new_int(hv));
	}
	json_object_object_add(rec, "dpad_hat", jh);
	time_t t = time(NULL);
	char ts[40];
	strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S%z", localtime(&t));
	json_object_object_add(rec, "recorded_at", json_object_new_string(ts));
	json_object_object_add(rec, "device", json_object_new_string("Logitech G29 046d:c24f (PS3 mode), 12-byte HID input report"));
	json_object_to_file_ext(g_mapping_path, rec, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_SPACED);
	json_object_put(rec);
	g29_config_save(&cfg, g_config_path);
	printf("\nDone. Saved:\n  %s  (what was measured)\n  %s  (settings in use)\n", g_mapping_path, g_config_path);
	g29_close(dev);
	return 0;
}

// ------------------------------------------------------------------ run: the bridge

typedef struct
{
	volatile int state; // 0 idle, 1 connecting, 2 connected, 3 quit
	char quit_reason[160];
	volatile uint8_t rumble_left, rumble_right;
	volatile bool rumble_new;
} SessionCtx;

static void event_cb(ChiakiEvent *ev, void *user)
{
	SessionCtx *ctx = user;
	switch(ev->type)
	{
		case CHIAKI_EVENT_CONNECTED:
			ctx->state = 2;
			break;
		case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
			snprintf(ctx->quit_reason, sizeof(ctx->quit_reason), "the PS5 asks for the user's login passcode; remove the passcode or log in on the console first");
			ctx->state = 3;
			break;
		case CHIAKI_EVENT_RUMBLE:
			ctx->rumble_left = ev->rumble.left;
			ctx->rumble_right = ev->rumble.right;
			ctx->rumble_new = true;
			break;
		case CHIAKI_EVENT_QUIT:
			snprintf(ctx->quit_reason, sizeof(ctx->quit_reason), "%s%s%s", chiaki_quit_reason_string(ev->quit.reason), ev->quit.reason_str ? ": " : "", ev->quit.reason_str ? ev->quit.reason_str : "");
			ctx->state = 3;
			break;
		default:
			break;
	}
}

static void to_chiaki(const PadState *p, ChiakiControllerState *s)
{
	chiaki_controller_state_set_idle(s);
	s->buttons = p->buttons; // same bit layout as ChiakiControllerButton
	s->l2_state = p->l2;
	s->r2_state = p->r2;
	s->left_x = p->left_x; s->left_y = p->left_y; s->right_x = p->right_x; s->right_y = p->right_y;
}

static int cmd_run(ChiakiLog *log, bool once)
{
	G29Config cfg;
	load_config(&cfg);
	Console con;
	if(!console_load(&con))
	{
		fprintf(stderr, "This Mac is not paired with the PS5 yet. Run the pairing step first (see README).\n");
		return 2;
	}
	if(strcmp(cfg.ps5_host, "auto")) snprintf(con.host, sizeof(con.host), "%s", cfg.ps5_host);

	G29Device *dev = g29_open();
	if(cfg.ffb_enabled)
	{
		g29_enable_output(dev, true);
		if(cfg.ffb_range_deg > 0) g29_ffb_set_range(dev, cfg.ffb_range_deg);
		g29_ffb_set_autocenter(dev, cfg.ffb_autocenter);
	}
	G29MapState st = { 0 };
	int attempt = 0, rc = 0;
	uint64_t period = 1000000 / (uint64_t)cfg.polling_hz;
	logmsg("G29 Bridge started (polling %d Hz, rotation %.0f deg, console %s \"%s\")", cfg.polling_hz, cfg.rotation_deg, con.host, con.nickname);

	while(!g_stop)
	{
		// find the console: it may have a new address or be asleep
		char host[64];
		snprintf(host, sizeof(host), "%s", con.host);
		int n = discover(log, NULL, 1500);
		bool standby = false, seen = false;
		for(int i = 0; i < n; i++)
		{
			if(!g_found[i].ps5) continue;
			if(!strcmp(g_found[i].addr, con.host) || !seen)
			{
				if(!strcmp(cfg.ps5_host, "auto")) snprintf(host, sizeof(host), "%s", g_found[i].addr);
				standby = !strcmp(g_found[i].state, "standby");
				seen = true;
				if(!strcmp(g_found[i].addr, con.host)) break;
			}
		}
		if(!seen) logmsg("PS5 not seen on the network, trying %s anyway", host);
		if(standby)
		{
			char hex[20];
			memcpy(hex, con.regist_key, 16); hex[16] = 0;
			logmsg("PS5 is in rest mode, waking it up...");
			chiaki_discovery_wakeup(log, NULL, host, strtoull(hex, NULL, 16), true);
			for(int i = 0; i < 25 && !g_stop; i++) sleep(1);
		}

		ChiakiConnectInfo ci;
		memset(&ci, 0, sizeof(ci));
		ci.ps5 = true;
		ci.host = host;
		memcpy(ci.regist_key, con.regist_key, sizeof(ci.regist_key));
		memcpy(ci.morning, con.rp_key, sizeof(ci.morning));
		memcpy(ci.psn_account_id, con.account_id, sizeof(ci.psn_account_id));
		chiaki_connect_video_profile_preset(&ci.video_profile, CHIAKI_VIDEO_RESOLUTION_PRESET_360p, CHIAKI_VIDEO_FPS_PRESET_30);
		ci.video_profile_auto_downgrade = true;
		ci.enable_keyboard = false;
		ci.enable_dualsense = false; // plain rumble events instead of a haptics audio stream
		ci.audio_video_disabled = CHIAKI_AUDIO_VIDEO_DISABLED; // input only: stream packets are dropped on arrival
		ci.packet_loss_max = 0.05;

		static ChiakiSession session; // large struct
		SessionCtx ctx;
		memset(&ctx, 0, sizeof(ctx));
		ctx.state = 1;
		ChiakiErrorCode err = chiaki_session_init(&session, &ci, log);
		if(err != CHIAKI_ERR_SUCCESS)
		{
			logmsg("Session init failed: %s", chiaki_error_string(err));
			rc = 1;
			if(once) break;
			sleep(3);
			continue;
		}
		chiaki_session_set_event_cb(&session, event_cb, &ctx);
		chiaki_session_start(&session);
		logmsg("Connecting to PS5 at %s...", host);

		ChiakiControllerState cs, last_cs;
		chiaki_controller_state_set_idle(&last_cs);
		G29Raw raw;
		PadState pad;
		G29MapInfo info;
		uint64_t last_draw = 0, connected_at = 0, sends = 0, last_rumble_us = 0;
		bool first_draw = true, was_connected = false, wheel_was = true;
		while(!g_stop && ctx.state != 3)
		{
			g29_read(dev, &raw);
			g29_map(&cfg, &st, &raw, &pad, &info);
			if(raw.connected != wheel_was)
			{
				logmsg(raw.connected ? "Wheel connected again." : "Wheel disconnected: all inputs released.");
				wheel_was = raw.connected;
				first_draw = true;
				if(raw.connected && cfg.ffb_enabled) g29_ffb_set_autocenter(dev, cfg.ffb_autocenter);
			}
			to_chiaki(&pad, &cs);
			if(!chiaki_controller_state_equals(&cs, &last_cs))
			{
				chiaki_session_set_controller_state(&session, &cs);
				last_cs = cs;
				sends++;
			}
			uint64_t now = g29_now_us();
			if(ctx.state == 2 && !was_connected)
			{
				was_connected = true;
				connected_at = now;
				attempt = 0;
				logmsg("Connected to PS5. Network round trip measured at start: %.1f ms. Input only, no video or audio decoded.", session.rtt_us / 1000.0);
				chiaki_session_set_controller_state(&session, &cs);
				first_draw = true;
			}
			if(cfg.ffb_enabled && cfg.ffb_rumble_gain > 0)
			{
				// controller rumble -> short alternating push on the wheel (a buzz, not road feel)
				if(ctx.rumble_new || (ctx.rumble_left | ctx.rumble_right))
				{
					ctx.rumble_new = false;
					double amp = fmax(ctx.rumble_left, ctx.rumble_right) / 255.0 * cfg.ffb_rumble_gain * 0.5;
					if(amp > 0.01 && now - last_rumble_us > 20000)
					{
						static int flip;
						g29_ffb_constant(dev, (flip ^= 1) ? amp : -amp);
						last_rumble_us = now;
					}
					else if(amp <= 0.01)
						g29_ffb_constant(dev, 0);
				}
			}
			if(g_tty && now - last_draw > 66000)
			{
				char line[200];
				if(ctx.state == 2) snprintf(line, sizeof(line), "CONNECTED to %s (%s)  up %llus  rtt %.1f ms  updates sent %llu", con.nickname, host, (unsigned long long)((now - connected_at) / 1000000), session.rtt_us / 1000.0, (unsigned long long)sends);
				else snprintf(line, sizeof(line), "connecting to %s...", host);
				draw(&cfg, &raw, &pad, &info, line, first_draw);
				first_draw = false;
				last_draw = now;
			}
			usleep((useconds_t)period);
		}
		// always leave the console with a neutral controller
		chiaki_controller_state_set_idle(&cs);
		chiaki_session_set_controller_state(&session, &cs);
		usleep(60000);
		chiaki_session_stop(&session);
		chiaki_session_join(&session);
		chiaki_session_fini(&session);
		if(g_stop) break;
		logmsg("Session ended: %s", ctx.quit_reason[0] ? ctx.quit_reason : "unknown");
		if(!was_connected) rc = 1;
		if(once) break;
		attempt++;
		int wait = attempt < 5 ? 3 : 10;
		logmsg("Reconnecting in %d s (attempt %d). Ctrl-C to stop.", wait, attempt);
		for(int i = 0; i < wait && !g_stop; i++) sleep(1);
	}
	if(cfg.ffb_enabled) g29_ffb_constant(dev, 0);
	g29_close(dev);
	logmsg("G29 Bridge stopped.");
	return rc;
}

// ------------------------------------------------------------------ force feedback test (only with explicit consent)

static int cmd_ffb_test(int argc, char **argv)
{
	bool yes = false;
	double strength = 0.15;
	for(int i = 0; i < argc; i++)
	{
		if(!strcmp(argv[i], "--i-am-holding-the-wheel")) yes = true;
		if(!strcmp(argv[i], "--strength") && i + 1 < argc) strength = atof(argv[i + 1]);
	}
	if(!yes)
	{
		printf("This sends motor commands to the wheel (centring spring at low strength, then off, then back).\n"
		       "Keep both hands on the wheel and nothing in its way, then run:\n  g29bridge ffb-test --i-am-holding-the-wheel [--strength 0.15]\n");
		return 2;
	}
	if(strength > 0.5) strength = 0.5;
	G29Device *dev = g29_open();
	G29Raw r;
	g29_read(dev, &r);
	if(!r.connected) { printf("Wheel not connected.\n"); g29_close(dev); return 1; }
	g29_enable_output(dev, true);
	printf("1) centring spring OFF for 4 s: the wheel should turn freely.\n");
	g29_ffb_set_autocenter(dev, 0);
	sleep(4);
	printf("2) centring spring at %.0f%% for 6 s: turn the wheel a little, it should pull back gently.\n", strength * 100);
	g29_ffb_set_autocenter(dev, strength);
	sleep(6);
	printf("3) very light push to the right (8%%) for 1 s, then to the left, then stop.\n");
	g29_ffb_constant(dev, 0.08); sleep(1);
	g29_ffb_constant(dev, -0.08); sleep(1);
	g29_ffb_constant(dev, 0);
	printf("Done. Spring left at %.0f%%.\n", strength * 100);
	g29_close(dev);
	return 0;
}

// ------------------------------------------------------------------ status / main

static int cmd_status(void)
{
	G29Config cfg;
	load_config(&cfg);
	G29Device *dev = g29_open();
	G29Raw r;
	g29_read(dev, &r);
	Console con;
	bool paired = console_load(&con);
	printf("Wheel        : %s\n", !r.connected ? "not connected" : r.product_id == G29_PID_PS3 ? "G29 connected, PS3 mode (correct)" : "G29 connected in PS4 mode (switch it to PS3)");
	if(r.connected) printf("Wheel state  : steering raw %u, accel %u, brake %u, clutch %u, buttons 0x%x, hat %u\n", r.wheel, r.accel, r.brake, r.clutch, r.buttons, r.hat);
	printf("PS5 pairing  : %s\n", paired ? "done" : "not done yet");
	if(paired) printf("Console      : \"%s\" at %s\n", con.nickname, con.host);
	printf("Configuration: %s\n", g_config_path);
	printf("Steering     : %.0f deg rotation, dead zone %.0f%%, curve %.2f, sensitivity %.2f\n", cfg.rotation_deg, cfg.steer_deadzone * 100, cfg.steer_curve, cfg.steer_sensitivity);
	printf("Force feedback commands: %s\n", cfg.ffb_enabled ? "enabled" : "disabled (nothing is ever sent to the wheel)");
	g29_close(dev);
	return 0;
}

static int cmd_use_preset(const char *name)
{
	if(!name || strchr(name, '/')) { fprintf(stderr, "Usage: g29bridge use-preset NAME   (a file in config/presets, without .json)\n"); return 2; }
	char path[700], err[200];
	snprintf(path, sizeof(path), "%s/config/presets/%s.json", g_home, name);
	G29Config cfg;
	load_config(&cfg); // keeps the calibration and everything the preset does not mention
	if(!g29_config_load(&cfg, path, err, sizeof(err))) { fprintf(stderr, "Cannot read %s: %s\n", path, err); return 1; }
	if(!g29_config_save(&cfg, g_config_path)) { fprintf(stderr, "Cannot write %s\n", g_config_path); return 1; }
	printf("Preset \"%s\" applied to %s\n", name, g_config_path);
	return 0;
}

static const char *arg_value(int argc, char **argv, const char *name)
{
	for(int i = 0; i + 1 < argc; i++) if(!strcmp(argv[i], name)) return argv[i + 1];
	return NULL;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	g_tty = isatty(STDOUT_FILENO);
	init_paths();
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	const char *cmd = argc > 1 ? argv[1] : "help";
	ChiakiLog log;
	chiaki_log_init(&log, CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO, chiaki_log_cb, NULL);

	if(!strcmp(cmd, "status")) return cmd_status();
	if(!strcmp(cmd, "monitor")) { const char *s = arg_value(argc, argv, "--seconds"); return cmd_monitor(s ? atof(s) : 0); }
	if(!strcmp(cmd, "selftest")) return cmd_selftest();
	if(!strcmp(cmd, "use-preset")) return cmd_use_preset(argc > 2 ? argv[2] : NULL);
	if(!strcmp(cmd, "calibrate")) return cmd_calibrate();
	if(!strcmp(cmd, "ffb-test")) return cmd_ffb_test(argc - 2, argv + 2);
	if(!strcmp(cmd, "discover") || !strcmp(cmd, "pair") || !strcmp(cmd, "run"))
	{
		if(chiaki_lib_init() != CHIAKI_ERR_SUCCESS) { fprintf(stderr, "chiaki library init failed\n"); return 1; }
		if(!strcmp(cmd, "discover")) return cmd_discover(&log, arg_value(argc, argv, "--host"));
		if(!strcmp(cmd, "pair")) return cmd_pair(&log, arg_value(argc, argv, "--host"), arg_value(argc, argv, "--account-id"), arg_value(argc, argv, "--pin"));
		bool once = false;
		for(int i = 2; i < argc; i++) if(!strcmp(argv[i], "--once")) once = true;
		return cmd_run(&log, once);
	}
	printf("g29bridge - Logitech G29 to PS5 Remote Play input bridge\n\n"
	       "  g29bridge status                 wheel, pairing and settings summary\n"
	       "  g29bridge monitor [--seconds N]  live view of the wheel and of the pad values it produces (no PS5)\n"
	       "  g29bridge calibrate              guided calibration, writes config/config.json\n"
	       "  g29bridge use-preset NAME        apply config/presets/NAME.json (calibration is kept)\n"
	       "  g29bridge selftest               checks the mapping maths (no hardware needed)\n"
	       "  g29bridge discover [--host IP]   look for the PS5 on the network\n"
	       "  g29bridge pair --account-id ID --pin 12345678 [--host IP]\n"
	       "  g29bridge run [--once]           connect to the PS5 and drive\n"
	       "  g29bridge ffb-test               motor test, asks for confirmation\n");
	return strcmp(cmd, "help") ? 2 : 0;
}
