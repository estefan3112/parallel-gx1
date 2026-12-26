/* frontend: what a frontend may do around a game besides running it, and what the core's options
 * come to.
 *
 *    frontend <out.dol>
 *    frontend <core> <dol> <system dir> <save dir> <check>
 *    frontend <core> <dol> <system dir> <save dir> options <seed>
 *
 * The checks are the names in checks[]. With options, every option the core declares gets one of
 * its values by the seed, or none by seed 0, the game loads and runs, all of them change while it
 * does, and it is unloaded: the settings are then in the save directory's INI files, for
 * frontend.sh to compare with another core's, and what the frontend was told is printed.
 *
 * frontend.sh runs it. Most of the frontend is exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on Windows. */
#define main exidev_main
#include "exidev.c"
#undef main

#define GBPLAYER 0x101
#define MAX_OPTIONS 512

/* lis r3, 1; loop: addi r3, r3, 1; b loop */
static const u32 program[] = { 0x3c600001u, 0x38630001u, 0x4bfffffcu };

static struct
{
   const struct retro_core_option_v2_definition *definition;
   const char *value;
} options[MAX_OPTIONS];
static unsigned num_options;
static bool have_new_values;
static bool have_save_dir = true;
static bool is_loud;

static struct retro_disk_control_ext_callback disks;
static unsigned last_width, last_height;
static const char *scale = "1";

static bool (*p_load_game)(const struct retro_game_info *);
static bool (*p_load_game_special)(unsigned, const struct retro_game_info *, size_t);
static void (*p_unload_game)(void);
static void (*p_av_info)(struct retro_system_av_info *);
static size_t (*p_serialize_size)(void);
static bool (*p_serialize)(void *, size_t);
static bool (*p_unserialize)(const void *, size_t);

static const char *dol;

static int write_dol(const char *path)
{
   u32 i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 2;
   for (i = 0; i < 64; i++)
      put32(f, i == 0 ? 0x100 : i == 18 || i == 56 ? LOAD_ADDRESS : i == 36 ? 32 : 0);
   for (i = 0; i < 8; i++)
      put32(f, i < sizeof(program) / 4 ? program[i] : 0);
   return fclose(f) ? 2 : 0;
}

/* ---- The frontend */

static void take_options(const struct retro_core_options_v2 *all)
{
   const struct retro_core_option_v2_definition *d;
   num_options = 0;
   for (d = all->definitions; d->key && num_options < MAX_OPTIONS; d++)
      options[num_options++].definition = d;
}

static const char *option_value(const char *key)
{
   unsigned i;
   if (!strcmp(key, "dolphin_renderer"))
      return "Software";
   for (i = 0; is_loud && i < num_options; i++)
   {
      if (!strcmp(key, options[i].definition->key))
         return options[i].value;
   }
   if (!strcmp(key, "dolphin_efb_scale"))
      return scale;
   return NULL;
}

static bool frontend_env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         *(unsigned *)data = 2;
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
         take_options((const struct retro_core_options_v2 *)data);
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
         take_options(((const struct retro_core_options_v2_intl *)data)->us);
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *const v = (struct retro_variable *)data;
         v->value = option_value(v->key);
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data   = have_new_values;
         have_new_values = false;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         return have_save_dir && env_cb(cmd, data);
      case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
         disks = *(const struct retro_disk_control_ext_callback *)data;
         return true;
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      {
         const struct retro_system_av_info *const info = (const struct retro_system_av_info *)data;
         if (is_loud)
            printf("told %ux%u of %ux%u, %.4f\n", info->geometry.base_width,
                  info->geometry.base_height, info->geometry.max_width, info->geometry.max_height,
                  info->geometry.aspect_ratio);
         return true;
      }
      default:
         return env_cb(cmd, data);
   }
}

static void frontend_video_cb(const void *data, unsigned width, unsigned height, size_t pitch)
{
   (void)data; (void)pitch;
   if (is_loud && (width != last_width || height != last_height))
      printf("pictures of %ux%u\n", width, height);
   last_width  = width;
   last_height = height;
}

static bool load(void)
{
   struct retro_game_info game;
   memset(&game, 0, sizeof(game));
   game.path = dol;
   return p_load_game(&game);
}

static void run_frames(int count)
{
   while (count--)
      run();
}

/* ---- The checks: each 0 when it holds */

static int fail(const char *what)
{
   printf("FAIL %s\n", what);
   return 1;
}

/* No content, and content without a path */
static int check_no_content(void)
{
   struct retro_game_info game;
   memset(&game, 0, sizeof(game));
   if (p_load_game(NULL) || p_load_game(&game))
      return fail("nothing was loaded");
   if (!load())
      return fail("the game after it did not load");
   run_frames(3);
   p_unload_game();
   return 0;
}

/* The Game Boy Player's content with its second part missing */
static int check_short_subsystem(void)
{
   struct retro_game_info info[2];
   memset(info, 0, sizeof(info));
   info[1].path = dol; /* past the end of what is given */
   if (p_load_game_special(GBPLAYER, info, 1))
      return fail("what is past the end was loaded");
   if (p_load_game_special(GBPLAYER, NULL, 2) || p_load_game_special(GBPLAYER + 1, info, 2))
      return fail("nothing was loaded");
   return 0;
}

/* The Game Boy Player where the frontend has no save directory */
static int check_no_save_directory(void)
{
   struct retro_game_info info[2];
   memset(info, 0, sizeof(info));
   info[1].path  = dol;
   have_save_dir = false;
   if (!p_load_game_special(GBPLAYER, info, 2))
      return fail("the disc did not load");
   run_frames(3);
   p_unload_game();
   return 0;
}

static int check_disks(void)
{
   struct retro_game_info info;
   char path[4096];
   memset(&info, 0, sizeof(info));
   if (!disks.set_eject_state)
      return fail("there is no disk control");
   disks.set_initial_image(3, "no such disc");
   if (!load())
      return fail("the game did not load");
   run_frames(3);
   if (disks.get_num_images() != 1 || disks.get_image_index() != 0)
      return fail("one disc, the first");
   if (disks.set_image_index(0))
      return fail("the disc changed with the drive closed");
   disks.add_image_index();
   disks.add_image_index();
   info.path = dol;
   if (disks.get_num_images() != 3 || disks.get_image_path(1, path, sizeof(path))
         || !disks.replace_image_index(1, &info) || !disks.get_image_path(1, path, sizeof(path))
         || strcmp(path, dol) || !disks.get_image_label(1, path, sizeof(path)))
      return fail("discs added");
   if (!disks.set_eject_state(true) || disks.set_eject_state(true) || !disks.get_eject_state()
         || !disks.set_image_index(2))
      return fail("the drive opened");
   run_frames(3);
   /* no info takes a disc off the list, as info without a path does */
   if (!disks.replace_image_index(1, NULL) || disks.get_num_images() != 2
         || disks.get_image_index() != 1)
      return fail("a disc taken off");
   info.path = NULL;
   if (!disks.replace_image_index(0, &info) || disks.get_num_images() != 1
         || disks.get_image_index() != 0 || disks.replace_image_index(1, NULL))
      return fail("another taken off");
   /* the one left has no path yet */
   if (!disks.set_eject_state(false))
      return fail("the drive closed");
   run_frames(3);
   disks.set_eject_state(true);
   disks.replace_image_index(0, NULL);
   if (disks.get_num_images() || disks.get_image_index() < disks.get_num_images())
      return fail("no disc left");
   disks.set_eject_state(false);
   run_frames(3);
   p_unload_game();
   disks.set_initial_image(0, dol);
   return 0;
}

/* The game before was shown at twice the size */
static int check_second_game(void)
{
   struct retro_system_av_info info;
   int round;
   for (round = 0; round < 2; round++)
   {
      scale = round ? "1" : "2";
      if (!load())
         return fail("the game did not load");
      p_av_info(&info);
      run();
      if (last_width != info.geometry.base_width || last_height != info.geometry.base_height)
      {
         printf("%ux%u, not %ux%u: ", last_width, last_height, info.geometry.base_width,
               info.geometry.base_height);
         return fail("the first picture's size");
      }
      run_frames(3);
      p_unload_game();
   }
   return 0;
}

static int check_states(void)
{
   void *state;
   size_t size;
   if (p_serialize_size() || p_serialize(&size, 1) || p_unserialize(&size, 1))
      return fail("a state without a game");
   if (!load())
      return fail("the game did not load");
   run_frames(3);
   size  = p_serialize_size();
   state = calloc(1, size + 16);
   if (!size || !state || !p_serialize(state, size))
      return fail("a state");
   if (p_serialize_size() != size)
      return fail("its size");
   if (p_serialize(state, size - 1))
      return fail("a state in too little room was good");
   if (!p_serialize(state, size))
      return fail("another state");
   run_frames(3);
   if (!p_unserialize(state, size) || p_unserialize(state, size / 2)
         || !p_unserialize(state, size))
      return fail("loading it");
   run_frames(3);
   free(state);
   p_unload_game();
   return 0;
}

/* ---- The options */

static void choose_values(unsigned long *seed)
{
   unsigned i, n;
   if (!*seed)
      return;
   for (i = 0; i < num_options; i++)
   {
      const struct retro_core_option_v2_definition *const d = options[i].definition;
      for (n = 0; n < RETRO_NUM_CORE_OPTION_VALUES_MAX && d->values[n].value; n++)
         ;
      *seed            = (*seed * 1103515245ul + 12345ul) & 0x7ffffffful;
      options[i].value = n ? d->values[(*seed >> 8) % n].value : NULL;
   }
}

static int run_options(unsigned long seed)
{
   struct retro_system_av_info info;
   int i;
   if (num_options < 50)
      return fail("the core has no options");
   is_loud = true;
   choose_values(&seed);
   if (!load())
      return fail("the game did not load");
   p_av_info(&info);
   printf("%ux%u of %ux%u, %.4f, %.3f Hz, %.1f\n", info.geometry.base_width,
         info.geometry.base_height, info.geometry.max_width, info.geometry.max_height,
         info.geometry.aspect_ratio, info.timing.fps, info.timing.sample_rate);
   run_frames(3);
   for (i = 0; i < 4; i++)
   {
      choose_values(&seed);
      have_new_values = true;
      run_frames(3);
   }
   p_unload_game();
   return 0;
}

static const struct
{
   const char *name;
   int (*run)(void);
} checks[] = {
   { "no-content", check_no_content },
   { "short-subsystem", check_short_subsystem },
   { "no-save-directory", check_no_save_directory },
   { "disks", check_disks },
   { "second-game", check_second_game },
   { "states", check_states }
};

int main(int argc, char **argv)
{
   void *core;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_init)(void);
   void (*p_deinit)(void);
   int status = 2;
   unsigned i;

   if (argc == 2)
      return write_dol(argv[1]);
   if (argc < 6 || !(core = lib_open(argv[1])))
   {
      fprintf(stderr, "usage: frontend <out.dol>\n"
            "       frontend <core> <dol> <system dir> <save dir> <check>|options [<seed>]\n");
      return 2;
   }
   SYM(p_set_environment, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video_refresh, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio_sample, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_audio_sample_batch, void (*)(retro_audio_sample_batch_t),
         "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_input_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_load_game_special, bool (*)(unsigned, const struct retro_game_info *, size_t),
         "retro_load_game_special");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_av_info, void (*)(struct retro_system_av_info *), "retro_get_system_av_info");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(run, void (*)(void), "retro_run");

   dol        = argv[2];
   system_dir = argv[3];
   save_dir   = argv[4];
   setvbuf(stdout, NULL, _IONBF, 0);
   p_set_environment(frontend_env_cb);
   p_set_video_refresh(frontend_video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();

   if (!strcmp(argv[5], "options") && argc == 7)
      status = run_options(strtoul(argv[6], NULL, 10));
   for (i = 0; i < sizeof(checks) / sizeof(checks[0]); i++)
   {
      if (!strcmp(argv[5], checks[i].name))
         status = checks[i].run();
   }
   p_deinit();
   return status;
}
