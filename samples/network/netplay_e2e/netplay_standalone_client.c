/* RetroArch - GPLv3 or later. See COPYING. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "netplay_standalone.h"

static unsigned live_frames;
static unsigned replayed_frames;

static bool RETRO_CALLCONV environment(unsigned command, void *data)
{
   (void)data;
   return command == RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME;
}

static void RETRO_CALLCONV video(const void *pixels, unsigned width,
      unsigned height, size_t pitch)
{
   (void)pixels;
   (void)width;
   (void)height;
   (void)pitch;
}

static void RETRO_CALLCONV poll_input(void)
{
}

static int16_t RETRO_CALLCONV core_input(unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   return netplay_standalone_input(port, device, index, id);
}

static int16_t local_input(void *userdata, unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   (void)userdata;
   if (port != 0)
      return 0;
   if (device == RETRO_DEVICE_ANALOG &&
         index == RETRO_DEVICE_INDEX_ANALOG_LEFT &&
         id == RETRO_DEVICE_ID_ANALOG_X)
      return (int16_t)(2000 + (live_frames % 64) * 200);
   if (device == RETRO_DEVICE_JOYPAD && id == RETRO_DEVICE_ID_JOYPAD_B)
      return (live_frames & 8) != 0;
   return 0;
}

static void run_core(void *userdata)
{
   (void)userdata;
   if (netplay_standalone_replaying())
      replayed_frames++;
   else
      live_frames++;
   retro_run();
}

static void reset_core(void *userdata)
{
   (void)userdata;
   retro_reset();
}

static size_t state_size(void *userdata)
{
   (void)userdata;
   return retro_serialize_size();
}

static bool save_state(void *userdata, void *data, size_t size)
{
   (void)userdata;
   return retro_serialize(data, size);
}

static bool load_state(void *userdata, const void *data, size_t size)
{
   (void)userdata;
   return retro_unserialize(data, size);
}

static void set_device(void *userdata, unsigned port, unsigned device)
{
   (void)userdata;
   retro_set_controller_port_device(port, device);
}

static void *get_memory(void *userdata, unsigned id, size_t *size)
{
   (void)userdata;
   *size = retro_get_memory_size(id);
   return retro_get_memory_data(id);
}

int main(int argc, char **argv)
{
   struct retro_system_info info;
   struct timespec wait = {0, 1000000};
   struct netplay_standalone_host host = {
      NULL, run_core, reset_core, state_size, save_state, load_state,
      local_input, set_device, get_memory, NULL, NULL
   };
   unsigned long port;
   char *end;
   bool played = false;
   int result  = 1;

   if (argc != 3)
   {
      fprintf(stderr, "Usage: %s address port\n", argv[0]);
      return 2;
   }
   port = strtoul(argv[2], &end, 10);
   if (!port || port > UINT16_MAX || *end)
      return 2;

   retro_set_environment(environment);
   retro_set_video_refresh(video);
   retro_set_input_poll(poll_input);
   retro_set_input_state(core_input);
   retro_init();
   retro_get_system_info(&info);

   if (retro_load_game(NULL))
   {
      if (netplay_standalone_connect(argv[1], (uint16_t)port,
               "standalone", &info, 0, 0, &host))
      {
         unsigned frames_played = 0;
         while (frames_played < 800)
         {
            unsigned before = live_frames;
            if (!netplay_standalone_step())
               break;
            if (netplay_standalone_playing())
            {
               played = true;
               frames_played += live_frames - before;
            }
            if (live_frames == before)
               nanosleep(&wait, NULL);
         }
         fprintf(stderr, "Played %u frames, replayed %u\n",
               frames_played, replayed_frames);
         if (played && frames_played == 800 && replayed_frames)
            result = 0;
      }
      netplay_standalone_disconnect();
      retro_unload_game();
   }
   retro_deinit();
   return result;
}
