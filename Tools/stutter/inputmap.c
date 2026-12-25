/* inputmap: a frontend that sets the core's ports and controller options, and says what the core
 * asks it for. What the core maps is in the files it writes.
 *
 *    inputmap <core> <dol> <system dir> <save dir> <step>...
 *
 * The steps, in order:
 *
 *    <key>=<value>  an option, which the core is told of in the next frame
 *    port<n>=<id>   the device on a port, 1 to 8
 *    sensors=<n>    whether ports have an accelerometer (1) and a gyroscope (2)
 *    load, unload   the game, as often as wanted
 *    run            three frames, and then a line with the ports the core read
 *
 * There is a line for the devices the core offers on each port, too, and one for each port whose
 * sensors it lists.
 *
 * inputmap.sh runs it. The programs it loads are hwregs.c's, and most of the
 * frontend is exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on Windows. */
#include <stdarg.h>
#define main exidev_main
#include "exidev.c"
#undef main

#define MAX_SET_OPTIONS 32

static const char *set_options[MAX_SET_OPTIONS];
static int num_set_options;
static bool options_updated;
static unsigned sensors;
static unsigned ports_read;

static bool sensor_state_cb(unsigned port, enum retro_sensor_action action, unsigned rate)
{
   (void)port;
   (void)rate;
   if (action == RETRO_SENSOR_ACCELEROMETER_ENABLE)
      return (sensors & 1) != 0;
   if (action == RETRO_SENSOR_GYROSCOPE_ENABLE)
      return (sensors & 2) != 0;
   return true;
}

static float sensor_input_cb(unsigned port, unsigned id)
{
   (void)port;
   (void)id;
   return 0.0f;
}

static void log_cb(enum retro_log_level level, const char *format, ...)
{
   char line[1024];
   const char *sensor;
   va_list args;
   (void)level;
   va_start(args, format);
   vsnprintf(line, sizeof(line), format, args);
   va_end(args);
   fputs(line, stderr);
   sensor = strstr(line, "Added device: Libretro/");
   if (sensor && strstr(sensor, "/Sensor"))
      printf("sensors %c\n", sensor[23] + 1);
}

static bool map_env_cb(unsigned cmd, void *data)
{
   int i;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE:
         ((struct retro_sensor_interface *)data)->set_sensor_state = sensor_state_cb;
         ((struct retro_sensor_interface *)data)->get_sensor_input = sensor_input_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = options_updated;
         options_updated = false;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *const v = (struct retro_variable *)data;
         const size_t length = strlen(v->key);
         /* the last one set */
         for (i = num_set_options - 1; i >= 0; i--)
         {
            if (!strncmp(set_options[i], v->key, length) && set_options[i][length] == '=')
            {
               v->value = set_options[i] + length + 1;
               return true;
            }
         }
         break;
      }
      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      {
         const struct retro_controller_info *const info =
               (const struct retro_controller_info *)data;
         printf("offers");
         for (i = 0; info[i].types; i++)
            printf(" %u", info[i].num_types);
         printf("\n");
         return true;
      }
      default:
         break;
   }
   return env_cb(cmd, data);
}

static int16_t map_state_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)device;
   (void)index;
   (void)id;
   if (port < 8)
      ports_read |= 1u << port;
   return 0;
}

int main(int argc, char **argv)
{
   void *core;
   struct retro_game_info game;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_set_port)(unsigned, unsigned);
   void (*p_init)(void);
   void (*p_deinit)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   void (*p_unload_game)(void);
   int i, j;

   if (argc < 6 || !(core = lib_open(argv[1])))
   {
      fprintf(stderr, "usage: inputmap <core> <dol> <system dir> <save dir> <step>...\n");
      return 2;
   }
   SYM(p_set_environment, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video_refresh, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio_sample, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_audio_sample_batch, void (*)(retro_audio_sample_batch_t),
         "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_input_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_set_port, void (*)(unsigned, unsigned), "retro_set_controller_port_device");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(run, void (*)(void), "retro_run");

   system_dir        = argv[3];
   save_dir          = argv[4];
   cpu_thread_option = "disabled";
   setvbuf(stdout, NULL, _IONBF, 0);
   p_set_environment(map_env_cb);
   p_set_video_refresh(video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(map_state_cb);
   p_init();

   for (i = 5; i < argc; i++)
   {
      const char *const step = argv[i];
      if (!strcmp(step, "load"))
      {
         memset(&game, 0, sizeof(game));
         game.path = argv[2];
         if (!p_load_game(&game))
         {
            fprintf(stderr, "the core did not load %s\n", argv[2]);
            return 1;
         }
      }
      else if (!strcmp(step, "unload"))
         p_unload_game();
      else if (!strcmp(step, "run"))
      {
         ports_read = 0;
         for (j = 0; j < 3; j++)
            run();
         printf("read");
         for (j = 0; j < 8; j++)
         {
            if (ports_read >> j & 1)
               printf(" %d", j + 1);
         }
         printf("\n");
      }
      else if (!strncmp(step, "port", 4) && step[4] && step[5] == '=')
         p_set_port((unsigned)(step[4] - '1'), (unsigned)strtoul(step + 6, NULL, 0));
      else if (!strncmp(step, "sensors=", 8))
         sensors = (unsigned)strtoul(step + 8, NULL, 0);
      else if (strchr(step, '=') && num_set_options < MAX_SET_OPTIONS)
      {
         set_options[num_set_options++] = step;
         options_updated = true;
      }
      else
      {
         fprintf(stderr, "no such step: %s\n", step);
         return 2;
      }
   }
   p_deinit();
   printf("done\n");
   return 0;
}
