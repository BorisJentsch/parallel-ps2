/* AVTRACE_NULL: 1 null then a picture, 2 nulls only, 3 one picture then nulls,
 * 4 a null between two pictures, 5 a picture from retro_load_game. */
#include <libretro.h>
#include <stdlib.h>
static retro_environment_t s_env;
static retro_video_refresh_t s_vid;
static int s_mode;
void retro_set_environment(retro_environment_t cb) { s_env = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { s_vid = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }
void retro_init(void) { const char* m = getenv("AVTRACE_NULL"); s_mode = m ? atoi(m) : 0; }
void retro_deinit(void) { }
void retro_unload_game(void) { }
bool retro_load_game(const struct retro_game_info* g) {
	static unsigned pix[4];
	(void)g;
	/* Not inside retro_run. The harness must reject the picture. */
	if (s_mode == 5 && s_vid) {
		pix[0] = 1;
		s_vid(pix, 4, 1, 16);
	}
	return true;
}
void retro_get_system_av_info(struct retro_system_av_info* a) {
	a->geometry.base_width = a->geometry.max_width = 4;
	a->geometry.base_height = a->geometry.max_height = 1;
	a->geometry.aspect_ratio = 1.0f;
	a->timing.fps = 60.0;
	a->timing.sample_rate = 48000.0;
}
void retro_run(void) {
	static int n;
	static unsigned pix[4];
	struct retro_system_av_info info;
	n++;
	if (n == 1) {
		retro_get_system_av_info(&info);
		s_env(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
	}
	if (s_mode == 2 || (s_mode == 1 && n == 1) || (s_mode == 3 && n > 1) || (s_mode == 4 && n == 2)) {
		s_vid(NULL, 0, 0, 0);
		return;
	}
	pix[0] = 1;
	s_vid(pix, 4, 1, 16);
}
