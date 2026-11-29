/* avtrace <core> <scratch> <bios> <frames> [key=value;...]
 * The number is the picture being acquired. A null frame is a missed
 * vsync: try again, at most 8 calls, then fail. Only nulls: end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <libretro.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define AV_HANDLE HMODULE
#define av_dlopen(p) LoadLibraryA(p)
#define av_mkdir(p) _mkdir(p)
#else
#include <dlfcn.h>
#include <sys/stat.h>
#define AV_HANDLE void*
#define av_dlopen(p) dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define av_mkdir(p) mkdir((p), 0755)
#endif
typedef void (*av_fn_t)(void);
typedef void av_set_environment_t(retro_environment_t);
typedef void av_set_video_t(retro_video_refresh_t);
typedef void av_set_audio_t(retro_audio_sample_t);
typedef void av_set_audio_batch_t(retro_audio_sample_batch_t);
typedef void av_set_input_poll_t(retro_input_poll_t);
typedef void av_set_input_state_t(retro_input_state_t);
typedef void av_simple_t(void);
typedef bool av_load_game_t(const struct retro_game_info*);
typedef void av_get_av_info_t(struct retro_system_av_info*);
static char s_system_dir[1024], s_optbuf[1024];
static const char *s_bios_name, *s_keys[16], *s_vals[16];
static int s_nopts, s_got_frame, s_got_geom, s_got_av, s_nearly, s_av0_done;
static unsigned s_run, s_shown, s_nulls;
static unsigned long s_hash;
static char s_last_frame[128], s_last_geom[128], s_last_av[128];
static char s_early[8][160];
/* 0 none, 1 bars, 2 weave. The previous picture, packed, for the weave. */
static int s_check, s_check_fail, s_have_prev, s_weave_parity;
/* Second load in this process: the emulated rate must be announced again.
 * After a reset, that announce is the emulated rate, not the boot rate. */
static int s_reload, s_do_reset, s_saw_emulated, s_saw_boot;
/* Armed for one run: a picture while retro_run is not the caller. */
static int s_inside, s_in_run;
/* One lent buffer. An announce takes it back before the frame is forwarded. */
static int s_lend, s_lend_live, s_announced;
static unsigned s_lent_frames;
static unsigned char s_lend_buf[640 * 512 * 4];
static unsigned s_prev_w, s_prev_h;
static unsigned char s_prev[640 * 512 * 4];
/* POSIX dlsym returns an object pointer; copy it as tests/swdraw/main.c does. */
static av_fn_t av_sym(AV_HANDLE h, const char* name) {
#ifdef _WIN32
	return (av_fn_t)GetProcAddress(h, name);
#else
	void* obj = dlsym(h, name);
	av_fn_t fn = 0;
	memcpy(&fn, &obj, sizeof(fn));
	return fn;
#endif
}
static const char* av_base(const char* path) {
	const char* s = path;
	const char* p;
	for (p = path; *p; p++)
		if (*p == '/' || *p == '\\')
			s = p + 1;
	return s;
}
static int av_copy(const char* src, const char* dst) {
	FILE* in = fopen(src, "rb");
	FILE* out;
	char buf[4096];
	size_t n;
	int bad = 0;
	if (!in) return 0;
	out = fopen(dst, "wb");
	if (!out) {
		fclose(in);
		return 0;
	}
	while (!bad && (n = fread(buf, 1, sizeof(buf), in)) > 0)
		bad = fwrite(buf, 1, n, out) != n;
	bad = bad || ferror(in) || fclose(out) != 0;
	fclose(in);
	return !bad;
}
static int av_join(char* dst, size_t cap, const char* a, const char* b) {
	size_t na = strlen(a), nb = strlen(b);
	if (na + 1 + nb + 1 > cap) return 0;
	memcpy(dst, a, na);
	dst[na] = '/';
	memcpy(dst + na + 1, b, nb + 1);
	return 1;
}
static int av_mkdirs(char* bios_path, size_t bios_path_cap) {
	char dir[1100], biosdir[1100];
	if (!av_join(dir, sizeof(dir), s_system_dir, "pcsx2")) return 0;
	av_mkdir(dir);
	if (!av_join(biosdir, sizeof(biosdir), dir, "bios")) return 0;
	av_mkdir(biosdir);
	return av_join(bios_path, bios_path_cap, biosdir, s_bios_name);
}
static int av_frames_arg(const char* s, unsigned* out) {
	unsigned n = 0;
	if (!*s) return 0;
	while (*s) {
		if (*s < '0' || *s > '9' || n > 100000u) return 0;
		n = n * 10u + (unsigned)(*s - '0');
		s++;
	}
	if (!n) return 0;
	*out = n;
	return 1;
}
static int av_parse_opts(const char* s) {
	char* p;
	if (strlen(s) >= sizeof(s_optbuf)) return 0;
	strcpy(s_optbuf, s);
	p = s_optbuf;
	while (*p) {
		char* semi = strchr(p, ';');
		char* eq;
		if (s_nopts >= 16) return 0;
		if (semi)
			*semi = 0;
		eq = strchr(p, '=');
		if (!eq || eq == p || !eq[1]) return 0;
		*eq = 0;
		s_keys[s_nopts] = p;
		s_vals[s_nopts] = eq + 1;
		s_nopts++;
		if (!semi) break;
		p = semi + 1;
	}
	return 1;
}
static const char* av_opt(const char* key) {
	int i;
	for (i = 0; i < s_nopts; i++)
		if (!strcmp(s_keys[i], key)) return s_vals[i];
	if (!strcmp(key, "pcsx2_bios")) return s_bios_name;
	if (!strcmp(key, "pcsx2_renderer")) return "Software (SW)";
	if (!strcmp(key, "pcsx2_fastboot")) return "disabled";
	/* swdraw's callback: no extra raster threads, native scale. */
	if (!strcmp(key, "pcsx2_sw_renderer_threads")) return "0";
	if (!strcmp(key, "pcsx2_upscale_multiplier")) return "1";
	if (!strcmp(key, "pcsx2_deinterlace_mode")) return "Automatic";
	return NULL;
}
static void av_log(enum retro_log_level level, const char* fmt, ...) {
	va_list ap;
	if (level < RETRO_LOG_ERROR) return;
	va_start(ap, fmt);
	fprintf(stderr, "avtrace: core: ");
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}
static void av_rate(char* dst, double rate) {
	if (rate >= 0.0 && rate < 4294967295.0 && rate == (double)(unsigned long)rate)
		sprintf(dst, "%lu", (unsigned long)rate);
	else
		sprintf(dst, "%.4f", rate);
}
/* The first report is kept even when it repeats av0: the frontend was told again. */
static void av_emit(char* last, int* got, const char* payload) {
	char line[160];
	if (*got && !strcmp(last, payload)) return;
	if (strlen(payload) >= sizeof(s_last_frame)) return;
	*got = 1;
	strcpy(last, payload);
	sprintf(line, "pic %u %s", s_run, payload);
	if (!s_av0_done && s_nearly < 8)
		strcpy(s_early[s_nearly++], line);
	else if (s_av0_done) {
		printf("%s\n", line);
		fflush(stdout);
	}
}
static int av_row_solid(const unsigned char* row, unsigned n, unsigned* colour)
{
	unsigned i, c, p;
	if (!n)
		return 0;
	c = (unsigned)row[0] | ((unsigned)row[1] << 8) |
		((unsigned)row[2] << 16) | ((unsigned)row[3] << 24);
	for (i = 1; i < n; i++) {
		const unsigned char* px = row + i * 4u;
		p = (unsigned)px[0] | ((unsigned)px[1] << 8) |
			((unsigned)px[2] << 16) | ((unsigned)px[3] << 24);
		if (p != c)
			return 0;
	}
	*colour = c;
	return 1;
}
static int av_keep(const unsigned char* d, unsigned w, unsigned h, size_t pitch)
{
	unsigned y;
	if (w > 640u || h > 512u || pitch < (size_t)w * 4u)
		return 0;
	for (y = 0; y < h; y++)
		memcpy(s_prev + (size_t)y * w * 4u, d + (size_t)y * pitch, (size_t)w * 4u);
	s_prev_w = w;
	s_prev_h = h;
	s_have_prev = 1;
	return 1;
}
/* crt_letterbox: a 384-line window, 64 lines down the 448-line frame.
 * DY is 114; an unshifted NTSC window uses 50. */
static void av_bars(const unsigned char* d, unsigned w, unsigned h, size_t pitch)
{
	unsigned colour, rowc, y, window;
	const unsigned char* row;
	if (s_check_fail)
		return;
	if (w != 640u || h != 448u || pitch < (size_t)w * 4u) {
		fprintf(stderr, "avtrace: bars: frame is %ux%u, expected 640x448\n", w, h);
		s_check_fail = 1;
		return;
	}
	if (!av_row_solid(d, w, &colour)) {
		fprintf(stderr, "avtrace: bars: row 0 outside the window is not one colour\n");
		s_check_fail = 1;
		return;
	}
	for (y = 1; y < 64u; y++) {
		row = d + (size_t)y * pitch;
		if (!av_row_solid(row, w, &rowc) || rowc != colour) {
			fprintf(stderr, "avtrace: bars: row %u outside the window is not one colour\n", y);
			s_check_fail = 1;
			return;
		}
	}
	window = 0;
	for (y = 64u; y < h; y++) {
		row = d + (size_t)y * pitch;
		if (!av_row_solid(row, w, &rowc) || rowc != colour)
			window = 1;
	}
	if (!window) {
		fprintf(stderr, "avtrace: bars: the window is the bar colour\n");
		s_check_fail = 1;
	}
}
/* From the third picture: differing rows share one parity, and it alternates. */
static void av_weave(const unsigned char* d, unsigned w, unsigned h, size_t pitch)
{
	unsigned y;
	int even, odd, parity;
	if (s_check_fail)
		return;
	if (w == 0 || h == 0 || w > 640u || h > 512u || pitch < (size_t)w * 4u) {
		fprintf(stderr, "avtrace: weave: frame is %ux%u\n", w, h);
		s_check_fail = 1;
		return;
	}
	if (!s_have_prev || s_prev_w != w || s_prev_h != h || s_shown < 3u) {
		if (!av_keep(d, w, h, pitch)) {
			fprintf(stderr, "avtrace: weave: frame is %ux%u\n", w, h);
			s_check_fail = 1;
		}
		return;
	}
	even = 0;
	odd = 0;
	for (y = 0; y < h; y++) {
		if (memcmp(s_prev + (size_t)y * w * 4u, d + (size_t)y * pitch, (size_t)w * 4u) != 0) {
			if (y & 1u)
				odd = 1;
			else
				even = 1;
		}
	}
	if (even && odd) {
		fprintf(stderr, "avtrace: weave: rows of both parities changed on picture %u\n", s_shown);
		s_check_fail = 1;
	} else if (!even && !odd) {
		fprintf(stderr, "avtrace: weave: no row changed on picture %u\n", s_shown);
		s_check_fail = 1;
	} else {
		parity = odd ? 1 : 0;
		if (s_weave_parity >= 0 && parity == s_weave_parity) {
			fprintf(stderr, "avtrace: weave: parity %d repeated on picture %u\n", parity, s_shown);
			s_check_fail = 1;
		}
		s_weave_parity = parity;
	}
	if (!av_keep(d, w, h, pitch)) {
		fprintf(stderr, "avtrace: weave: frame is %ux%u\n", w, h);
		s_check_fail = 1;
	}
}
/* FNV-1a of the last non-null frame, the mix tests/swdraw/main.c uses. */
static void av_video(const void* d, unsigned w, unsigned h, size_t p) {
	char payload[128];
	const unsigned char* row;
	unsigned y, x;
	if (!d) {
		s_nulls++;
		return;
	}
	if (s_inside && !s_in_run) {
		fprintf(stderr, "avtrace: frame outside retro_run\n");
		s_check_fail = 1;
	}
	if (s_lend) {
		if (d == (const void*)s_lend_buf && !s_lend_live) {
			fprintf(stderr, "avtrace: lend: picture %u arrived in a taken-back buffer\n", s_run);
			s_check_fail = 1;
		} else if (d == (const void*)s_lend_buf) {
			s_lent_frames++;
			s_lend_live = 0;
		} else if (!s_announced) {
			fprintf(stderr, "avtrace: lend: picture %u had no announce and arrived in the core's own buffer\n", s_run);
			s_check_fail = 1;
		}
	}
	s_shown++;
	row = (const unsigned char*)d;
	s_hash = 2166136261UL;
	for (y = 0; y < h; y++, row += p)
		for (x = 0; x < w * 4u; x++)
			s_hash = ((s_hash ^ row[x]) * 16777619UL) & 0xffffffffUL;
	sprintf(payload, "frame %ux%u pitch %lu", w, h, (unsigned long)p);
	av_emit(s_last_frame, &s_got_frame, payload);
	if (s_check == 1)
		av_bars((const unsigned char*)d, w, h, p);
	else if (s_check == 2)
		av_weave((const unsigned char*)d, w, h, p);
}
static void av_audio(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t av_audio_batch(const int16_t* d, size_t f) { (void)d; return f; }
static void av_poll(void) { }
static int16_t av_input(unsigned p, unsigned d, unsigned i, unsigned id) {
	(void)p; (void)d; (void)i; (void)id;
	return 0;
}
static bool av_environment(unsigned cmd, void* data) {
	struct retro_variable* var;
	switch (cmd) {
		case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
			((struct retro_log_callback*)data)->log = av_log;
			return true;
		case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
			*(const char**)data = s_system_dir;
			return true;
		case RETRO_ENVIRONMENT_GET_LANGUAGE:
			*(unsigned*)data = RETRO_LANGUAGE_ENGLISH; return true;
		case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
			*(unsigned*)data = 2; return true;
		case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
		case RETRO_ENVIRONMENT_SET_HW_RENDER:
			return true;
		case RETRO_ENVIRONMENT_SET_GEOMETRY:
			{
				const struct retro_game_geometry* g = (const struct retro_game_geometry*)data;
				char payload[128];
				if (!g) return false;
				sprintf(payload, "geometry %ux%u aspect %.4f",
					g->base_width, g->base_height, (double)g->aspect_ratio);
				av_emit(s_last_geom, &s_got_geom, payload);
				return true;
			}
		case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
			{
				const struct retro_system_av_info* info = (const struct retro_system_av_info*)data;
				char payload[128], rate[32];
				if (!info) return false;
				av_rate(rate, info->timing.sample_rate);
				sprintf(payload, "avinfo base %ux%u max %ux%u fps %.4f rate %s",
					info->geometry.base_width, info->geometry.base_height,
					info->geometry.max_width, info->geometry.max_height,
					info->timing.fps, rate);
				if (strstr(payload, "fps 59.8300"))
					s_saw_emulated = 1;
				if (strstr(payload, "fps 59.9400"))
					s_saw_boot = 1;
				s_announced = 1;
				if (s_lend)
					s_lend_live = 0;
				av_emit(s_last_av, &s_got_av, payload);
				return true;
			}
		case RETRO_ENVIRONMENT_GET_VARIABLE:
			var = (struct retro_variable*)data;
			var->value = av_opt(var->key);
			return var->value != NULL;
		case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
			*(bool*)data = false; return true;
		case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
			{
				struct retro_framebuffer* fb;
				if (!s_lend)
					return false;
				fb = (struct retro_framebuffer*)data;
				if (!fb || fb->width == 0 || fb->height == 0 || fb->width > 640u || fb->height > 512u)
					return false;
				fb->data = s_lend_buf;
				fb->pitch = (size_t)fb->width * 4u;
				fb->format = RETRO_PIXEL_FORMAT_XRGB8888;
				s_lend_live = 1;
				return true;
			}
		default: return false;
	}
}
static struct retro_core_options_v2* s_crt_opts;
static void av_crt_fail(const char* actual) {
	fprintf(stderr, "avtrace: crt_native: expected values disabled, enabled and default disabled\n");
	fprintf(stderr, "avtrace: crt_native: actual: %s\n", actual);
}
static bool av_crt_env(unsigned cmd, void* data) {
	struct retro_core_options_v2_intl* intl;
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback*)data)->log = av_log;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char**)data = "/tmp";
		return true;
	case RETRO_ENVIRONMENT_GET_LANGUAGE:
		*(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
		return true;
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned*)data = 2;
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		s_crt_opts = (struct retro_core_options_v2*)data;
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
		intl = (struct retro_core_options_v2_intl*)data;
		if (intl)
			s_crt_opts = intl->us;
		return true;
	case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
		return true;
	default:
		return false;
	}
}
static int av_crt_native(const char* core) {
	AV_HANDLE h;
	av_set_environment_t* set_environment;
	av_simple_t *init_fn, *deinit_fn;
	const struct retro_core_option_v2_definition* d;
	const char *a, *b, *def;
	char actual[128];
	h = av_dlopen(core);
	if (!h) {
		av_crt_fail("cannot load the core");
		return 2;
	}
	set_environment = (av_set_environment_t*)av_sym(h, "retro_set_environment");
	init_fn = (av_simple_t*)av_sym(h, "retro_init");
	deinit_fn = (av_simple_t*)av_sym(h, "retro_deinit");
	if (!set_environment || !init_fn || !deinit_fn) {
		av_crt_fail("the core is missing a libretro export");
		return 2;
	}
	set_environment(av_crt_env);
	init_fn();
	d = 0;
	if (s_crt_opts && s_crt_opts->definitions) {
		for (d = s_crt_opts->definitions; d->key; d++)
			if (!strcmp(d->key, "pcsx2_crt_native"))
				break;
		if (!d->key)
			d = 0;
	}
	if (!d) {
		av_crt_fail("pcsx2_crt_native is not advertised");
		deinit_fn();
		return 1;
	}
	a = d->values[0].value;
	b = d->values[1].value;
	def = d->default_value;
	if (a && b && !d->values[2].value && !strcmp(a, "disabled") && !strcmp(b, "enabled")
		&& def && !strcmp(def, "disabled")) {
		printf("avtrace: crt_native ok\n");
		deinit_fn();
		return 0;
	}
	sprintf(actual, "values %s, %s and default %s",
		a ? a : "(null)", b ? b : "(null)", def ? def : "(null)");
	av_crt_fail(actual);
	deinit_fn();
	return 1;
}
int main(int argc, char** argv) {
	char bios_path[1100];
	AV_HANDLE h;
	av_set_environment_t* set_environment;
	av_set_video_t* set_video;
	av_set_audio_t* set_audio;
	av_set_audio_batch_t* set_audio_batch;
	av_set_input_poll_t* set_poll;
	av_set_input_state_t* set_input;
	av_simple_t *init_fn, *deinit_fn, *unload_game, *run, *reset_fn;
	av_load_game_t* load_game;
	av_get_av_info_t* get_av;
	struct retro_system_av_info info;
	char rate[32];
	unsigned frames, i;
	int failed;
	if (argc == 3 && !strcmp(argv[1], "--crt-native"))
		return av_crt_native(argv[2]);
	if (argc < 5 || argc > 6) {
		fprintf(stderr, "usage: avtrace <core> <scratch> <bios> <frames> [key=value;...]\n");
		return 1;
	}
	if (!av_frames_arg(argv[4], &frames) || (argc == 6 && !av_parse_opts(argv[5])) ||
		strlen(argv[2]) >= sizeof(s_system_dir)) {
		fprintf(stderr, "avtrace: bad frames, options or scratch path\n");
		return 1;
	}
	s_weave_parity = -1;
	if (av_opt("avtrace_reload"))
		s_reload = 1;
	if (av_opt("avtrace_reset"))
		s_do_reset = 1;
	if (av_opt("avtrace_lend"))
		s_lend = 1;
	if (av_opt("avtrace_inside"))
		s_inside = 1;
	if (av_opt("avtrace_check")) {
		const char* chk = av_opt("avtrace_check");
		if (!strcmp(chk, "bars"))
			s_check = 1;
		else if (!strcmp(chk, "weave"))
			s_check = 2;
		else {
			fprintf(stderr, "avtrace: check is %s, expected bars or weave\n", chk);
			return 1;
		}
	}
	strcpy(s_system_dir, argv[2]);
	s_bios_name = av_base(argv[3]);
	if (!s_bios_name[0] || !av_mkdirs(bios_path, sizeof(bios_path)) || !av_copy(argv[3], bios_path)) {
		fprintf(stderr, "avtrace: cannot install bios %s\n", argv[3]);
		return 1;
	}
	h = av_dlopen(argv[1]);
	if (!h) {
		fprintf(stderr, "avtrace: cannot load %s\n", argv[1]);
		return 2;
	}
	set_environment = (av_set_environment_t*)av_sym(h, "retro_set_environment");
	set_video = (av_set_video_t*)av_sym(h, "retro_set_video_refresh");
	set_audio = (av_set_audio_t*)av_sym(h, "retro_set_audio_sample");
	set_audio_batch = (av_set_audio_batch_t*)av_sym(h, "retro_set_audio_sample_batch");
	set_poll = (av_set_input_poll_t*)av_sym(h, "retro_set_input_poll");
	set_input = (av_set_input_state_t*)av_sym(h, "retro_set_input_state");
	init_fn = (av_simple_t*)av_sym(h, "retro_init"); deinit_fn = (av_simple_t*)av_sym(h, "retro_deinit");
	unload_game = (av_simple_t*)av_sym(h, "retro_unload_game"); run = (av_simple_t*)av_sym(h, "retro_run");
	reset_fn = (av_simple_t*)av_sym(h, "retro_reset");
	load_game = (av_load_game_t*)av_sym(h, "retro_load_game");
	get_av = (av_get_av_info_t*)av_sym(h, "retro_get_system_av_info");
	if (!set_environment || !set_video || !set_audio || !set_audio_batch || !set_poll ||
		!set_input || !init_fn || !deinit_fn || !unload_game || !run || !load_game || !get_av ||
		(s_do_reset && !reset_fn)) {
		fprintf(stderr, "avtrace: core is missing a libretro export\n");
		return 2;
	}
	set_environment(av_environment); set_video(av_video); set_audio(av_audio);
	set_audio_batch(av_audio_batch); set_poll(av_poll); set_input(av_input);
	init_fn();
	if (!load_game(NULL)) {
		fprintf(stderr, "avtrace: retro_load_game failed\n");
		deinit_fn();
		return 3;
	}
	get_av(&info);
	av_rate(rate, info.timing.sample_rate);
	printf("av0 base %ux%u max %ux%u aspect %.4f fps %.4f rate %s\n",
		info.geometry.base_width, info.geometry.base_height,
		info.geometry.max_width, info.geometry.max_height,
		(double)info.geometry.aspect_ratio, info.timing.fps, rate);
	s_av0_done = 1;
	for (i = 0; i < (unsigned)s_nearly; i++)
		printf("%s\n", s_early[i]);
	fflush(stdout);
	failed = 0;
	while (s_shown < frames) {
		unsigned before, tries;
		before = s_shown;
		s_run = before + 1;
		for (tries = 0; tries < 8 && s_shown == before; tries++) {
			s_announced = 0;
			s_in_run = 1;
			run();
			s_in_run = 0;
		}
		if (s_shown != before)
			continue;
		if (before == 0)
			break;
		fprintf(stderr, "avtrace: picture %u did not arrive\n", s_run);
		failed = 1;
		break;
	}
	printf("end pics %u null %u last %08lx\n", s_shown, s_nulls, s_hash);
	fflush(stdout);
	if (s_do_reset) {
		unsigned target;
		if (!s_saw_emulated) {
			fprintf(stderr, "avtrace: reset: first load did not announce fps 59.8300\n");
			failed = 1;
		}
		s_saw_emulated = 0;
		s_saw_boot = 0;
		reset_fn();
		target = s_shown + 4;
		while (s_shown < target && !s_saw_emulated) {
			unsigned before, tries;
			before = s_shown;
			s_run = before + 1;
			for (tries = 0; tries < 8 && s_shown == before; tries++) {
				s_announced = 0;
				s_in_run = 1;
				run();
				s_in_run = 0;
			}
			if (s_shown != before)
				continue;
			fprintf(stderr, "avtrace: reset: picture %u did not arrive\n", s_run);
			break;
		}
		if (s_saw_boot) {
			fprintf(stderr, "avtrace: reset: announced fps 59.9400\n");
			failed = 1;
		}
		if (!s_saw_emulated) {
			fprintf(stderr, "avtrace: reset: did not announce fps 59.8300\n");
			failed = 1;
		}
	}
	if (s_reload) {
		if (!s_saw_emulated) {
			fprintf(stderr, "avtrace: reload: first load did not announce fps 59.8300\n");
			unload_game();
			deinit_fn();
			return 1;
		}
		unload_game();
		s_got_frame = 0;
		s_got_geom = 0;
		s_got_av = 0;
		s_nearly = 0;
		s_av0_done = 0;
		s_shown = 0;
		s_nulls = 0;
		s_saw_emulated = 0;
		s_last_frame[0] = 0;
		s_last_geom[0] = 0;
		s_last_av[0] = 0;
		if (!load_game(NULL)) {
			fprintf(stderr, "avtrace: reload: retro_load_game failed\n");
			deinit_fn();
			return 1;
		}
		get_av(&info);
		s_av0_done = 1;
		while (s_shown < frames && !s_saw_emulated) {
			unsigned before, tries;
			before = s_shown;
			s_run = before + 1;
			for (tries = 0; tries < 8 && s_shown == before; tries++) {
				s_announced = 0;
				s_in_run = 1;
				run();
				s_in_run = 0;
			}
			if (s_shown != before)
				continue;
			if (before == 0)
				break;
			fprintf(stderr, "avtrace: reload: picture %u did not arrive\n", s_run);
			break;
		}
		if (!s_saw_emulated) {
			fprintf(stderr, "avtrace: reload: second load did not announce fps 59.8300\n");
			failed = 1;
		}
	}
	unload_game();
	deinit_fn();
	if (s_lend) {
		const char* native;
		native = av_opt("pcsx2_crt_native");
		if (native && !strcmp(native, "enabled") && s_lent_frames == 0) {
			fprintf(stderr, "avtrace: lend: no frame arrived in a lent buffer\n");
			failed = 1;
		}
	}
	if (s_check_fail)
		failed = 1;
	return failed;
}
