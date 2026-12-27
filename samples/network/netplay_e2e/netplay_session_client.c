/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* A headless frontend that joins a RetroArch host through the netplay
 * library, with the e2e test core linked in. It plays 800 frames as
 * player two, moving the left stick and pressing B, then exits 0 if
 * it played them all, replayed at least one after a rollback, and its
 * notices came in the words it gave for two messages.
 *
 *   netplay_session_client ADDRESS PORT */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "netplay_session.h"

static netplay_session_t *session;
static unsigned live_frames;
static unsigned replayed_frames;
/* Notices in the frontend's own words: one plain, one filled in */
static bool worded_connected;
static bool worded_joined;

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
   return netplay_session_input(session, port, device, index, id);
}

/* The local player: the session moves it to whichever port it gets */
static int16_t read_input(void *userdata, unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   (void)userdata;
   if (port != 0)
      return 0;
   if (     device == RETRO_DEVICE_ANALOG
         && index  == RETRO_DEVICE_INDEX_ANALOG_LEFT
         && id     == RETRO_DEVICE_ID_ANALOG_X)
      return (int16_t)(2000 + (live_frames % 64) * 200);
   if (device == RETRO_DEVICE_JOYPAD && id == RETRO_DEVICE_ID_JOYPAD_B)
      return (live_frames & 8) != 0;
   return 0;
}

static void run_frame(void *userdata)
{
   (void)userdata;
   if (netplay_session_is_replaying(session))
      replayed_frames++;
   else
      live_frames++;
   retro_run();
}

static void reset(void *userdata)
{
   (void)userdata;
   retro_reset();
}

static size_t serialize_size(void *userdata)
{
   (void)userdata;
   return retro_serialize_size();
}

static bool serialize(void *userdata, void *data, size_t size)
{
   (void)userdata;
   return retro_serialize(data, size);
}

static bool unserialize(void *userdata, const void *data, size_t size)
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

static void log_line(void *userdata, enum netplay_session_log_level level,
      const char *line)
{
   (void)userdata;
   if (level >= NETPLAY_SESSION_LOG_INFO)
      fprintf(stderr, "%s\n", line);
}

/* Word two messages as a translating frontend would; English for the
 * rest */
static const char *message(void *userdata,
      enum netplay_session_message message)
{
   (void)userdata;
   switch (message)
   {
      case NETPLAY_SESSION_MSG_CONNECTED_TO:
         return "Worded: connected to";
      case NETPLAY_SESSION_MSG_YOU_HAVE_JOINED_AS_PLAYER_N:
         return "Worded: playing as %u";
      default:
         break;
   }
   return NULL;
}

static void notice(void *userdata, enum netplay_session_notice_kind kind,
      const char *text)
{
   (void)userdata;
   (void)kind;
   fprintf(stderr, "Notice: %s\n", text);
   if (!strncmp(text, "Worded: connected to", 20))
      worded_connected = true;
   /* The session may add the ping after it */
   if (!strncmp(text, "Worded: playing as 2", 20))
      worded_joined = true;
}

int main(int argc, char **argv)
{
   struct retro_system_info info;
   struct netplay_runtime runtime;
   struct netplay_session_config config;
   struct timespec wait = {0, 1000000};
   unsigned long port;
   char *end;
   int result = 1;

   if (argc != 3)
   {
      fprintf(stderr, "Usage: %s ADDRESS PORT\n", argv[0]);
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

   memset(&runtime, 0, sizeof(runtime));
   runtime.run_frame      = run_frame;
   runtime.reset          = reset;
   runtime.serialize_size = serialize_size;
   runtime.serialize      = serialize;
   runtime.unserialize    = unserialize;
   runtime.set_device     = set_device;
   runtime.read_input     = read_input;
   runtime.get_memory     = get_memory;
   runtime.log            = log_line;
   runtime.message        = message;
   runtime.notice         = notice;

   memset(&config, 0, sizeof(config));
   config.address  = argv[1];
   config.port     = (uint16_t)port;
   config.nickname = "library";
   config.core     = &info;

   if (retro_load_game(NULL))
   {
      if ((session = netplay_session_join(&config, &runtime)))
      {
         unsigned frames_played = 0;
         bool played            = false;

         while (frames_played < 800)
         {
            unsigned before = live_frames;
            if (!netplay_session_step(session))
               break;
            if (netplay_session_is_playing(session))
            {
               played         = true;
               frames_played += live_frames - before;
            }
            if (live_frames == before)
               nanosleep(&wait, NULL);
         }
         fprintf(stderr, "Played %u frames, replayed %u\n",
               frames_played, replayed_frames);
         if (!worded_connected || !worded_joined)
            fprintf(stderr, "Missing a notice in the frontend's words\n");
         else if (played && frames_played == 800 && replayed_frames)
            result = 0;
         netplay_session_close(session);
         session = NULL;
      }
      retro_unload_game();
   }
   retro_deinit();
   return result;
}
