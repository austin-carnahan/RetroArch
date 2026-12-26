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

/* RetroArch's netplay for other libretro frontends.
 *
 * Join a RetroArch netplay host by address and play with its rollback
 * netplay. The frontend keeps its core, its frame pacing, video, audio
 * and saves; the session decides when frames run and replays them
 * after a rollback.
 *
 * One session at a time per process, driven from the thread that runs
 * the core. Libretro's callbacks carry no context, so the core's input
 * callback reaches the session through netplay_session_input(). */

#ifndef __NETPLAY_SESSION_H
#define __NETPLAY_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct netplay_session netplay_session_t;

enum netplay_session_log_level
{
   NETPLAY_SESSION_LOG_DEBUG = 0,
   NETPLAY_SESSION_LOG_INFO,
   NETPLAY_SESSION_LOG_WARN,
   NETPLAY_SESSION_LOG_ERROR
};

enum netplay_session_notice_kind
{
   NETPLAY_SESSION_NOTICE_INFO = 0,
   NETPLAY_SESSION_NOTICE_WARNING,
   NETPLAY_SESSION_NOTICE_ERROR
};

/* What the session needs from the frontend. Every callback gets
 * userdata as its first argument. Called on the core's thread. */
struct netplay_runtime
{
   void *userdata;

   /* The loaded core. All required. run_frame runs one frame, as
    * retro_run() would; serialize and unserialize use the core's
    * rollback state, as RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT's
    * RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY describes. */
   void (*run_frame)(void *userdata);
   void (*reset)(void *userdata);
   size_t (*serialize_size)(void *userdata);
   bool (*serialize)(void *userdata, void *data, size_t size);
   bool (*unserialize)(void *userdata, const void *data, size_t size);
   void (*set_device)(void *userdata, unsigned port, unsigned device);

   /* The local player's input, as retro_input_state_t would read it.
    * Required. The session sends it to the host and decides which port
    * it plays on. */
   int16_t (*read_input)(void *userdata, unsigned port, unsigned device,
         unsigned index, unsigned id);

   /* Optional. The core's memory regions and map, for cores whose save
    * RAM is synchronized outside their states; NULL when absent. */
   void *(*get_memory)(void *userdata, unsigned id, size_t *size);
   const struct retro_memory_map *(*memory_map)(void *userdata);

   /* Optional. Run frames as fast as possible while enabled, so the
    * session can catch up with the host. A session that ends or is
    * closed while catching up doesn't call this with false: restore
    * normal pacing yourself then. */
   void (*set_catchup)(void *userdata, bool enabled);

   /* Optional. Log lines, notices for the player, and chat. Text is
    * English and only valid during the call. Without log, lines go
    * to stderr. */
   void (*log)(void *userdata, enum netplay_session_log_level level,
         const char *line);
   void (*notice)(void *userdata, enum netplay_session_notice_kind kind,
         const char *text);
   void (*chat)(void *userdata, const char *nick, const char *message);
};

/* Who to join and what is running. The strings are copied. */
struct netplay_session_config
{
   /* The host's address and TCP port; port 0 is RetroArch's default */
   const char *address;
   uint16_t port;

   /* The player's name; NULL or empty is "Anonymous" */
   const char *nickname;

   /* The host's password, or NULL */
   const char *password;

   /* The core's library_name and library_version, which the host
    * compares with its own */
   const struct retro_system_info *core;

   /* RetroArch's fingerprint of the content: the CRC32 of the whole
    * file, or of the file inside a ZIP archive. The host warns when
    * its own differs. */
   uint32_t content_crc;

   /* The core's RETRO_SERIALIZATION_QUIRK_* flags. A core with
    * INCOMPLETE or SINGLE_SESSION states cannot join. */
   uint64_t serialization_quirks;

   /* The version reported in the handshake; NULL is the RetroArch
    * version this library was built from. The host warns when it
    * differs from its own. */
   const char *frontend_version;
};

/* Connect to the host and start the handshake; the host's state
 * arrives during the steps that follow. NULL if a session is already
 * open, the config or runtime is incomplete, or the connection fails;
 * the reason is logged. */
netplay_session_t *netplay_session_join(
      const struct netplay_session_config *config,
      const struct netplay_runtime *runtime);

/* Once per frame: exchange input with the host and run the core when
 * it may advance, replaying frames after a rollback. As in RetroArch,
 * the core runs from the first step, before the host's state arrives;
 * its output until then is not the shared game. Pacing between calls
 * is the frontend's. False once the session has ended; close it then. */
bool netplay_session_step(netplay_session_t *session);

/* Whether the player controls a port, rather than spectating or still
 * connecting */
bool netplay_session_is_playing(netplay_session_t *session);

/* Whether the frame now running replays one already shown. Skip its
 * video and audio. */
bool netplay_session_is_replaying(netplay_session_t *session);

/* The input the core should see. Set the core's input callback to a
 * function that returns this. */
int16_t netplay_session_input(netplay_session_t *session, unsigned port,
      unsigned device, unsigned index, unsigned id);

/* Hang up if still connected, and free the session. Pacing that
 * set_catchup changed is left as it is. */
void netplay_session_close(netplay_session_t *session);

#ifdef __cplusplus
}
#endif

#endif
