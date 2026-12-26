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

/* The netplay library: the frontend services netplay_frontend.c calls,
 * answered from what a frontend passes to netplay_session_join(), and
 * the session functions netplay_session.h declares. A build links this
 * file or netplay_retroarch.c, never both. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "netplay_private.h"
#include "netplay_session.h"

#ifndef NETPLAY_SESSION_VERSION
#define NETPLAY_SESSION_VERSION "0"
#endif

struct netplay_session
{
   netplay_t *netplay;
   struct netplay_runtime runtime;
   struct retro_system_info system;
   struct netplay_settings settings;
   uint32_t content_crc;
   char library_name[256];
   char library_version[256];
   char password[NETPLAY_PASS_LEN];
   char version[NETPLAY_HOST_STR_LEN];
};

/* The open session. Libretro callbacks carry no context. */
static struct netplay_session *netplay_session_active;

/* Frontend services */

void netplay_log(enum netplay_log_level level, const char *fmt, ...)
{
   char line[2048];
   size_t len;
   va_list args;
   struct netplay_session *session = netplay_session_active;

   va_start(args, fmt);
   vsnprintf(line, sizeof(line), fmt, args);
   va_end(args);

   len = strlen(line);
   while (len && line[len - 1] == '\n')
      line[--len] = '\0';

   if (session && session->runtime.log)
      session->runtime.log(session->runtime.userdata,
            (enum netplay_session_log_level)level, line);
   else
      fprintf(stderr, "%s\n", line);
}

const struct netplay_settings *netplay_settings(void)
{
   static const struct netplay_settings defaults;
   struct netplay_session *session = netplay_session_active;
   return session ? &session->settings : &defaults;
}

const char *netplay_msg_str(enum netplay_msg msg)
{
   switch (msg)
   {
      case NETPLAY_MSG_BANNED:
         return "You are banned from this host.";
      case NETPLAY_MSG_CANNOT_PLAY:
         return "Cannot switch to play mode";
      case NETPLAY_MSG_CANNOT_PLAY_NOT_AVAILABLE:
         return "The input devices requested are not available";
      case NETPLAY_MSG_CANNOT_PLAY_NO_SLOTS:
         return "There are no free player slots";
      case NETPLAY_MSG_CANNOT_PLAY_UNPRIVILEGED:
         return "You do not have permission to play";
      case NETPLAY_MSG_CHANGED_NICK:
         return "Your nickname changed to \"%s\"";
      case NETPLAY_MSG_CLIENT_HANGUP:
         return "Netplay disconnected";
      case NETPLAY_MSG_CONNECTED_TO:
         return "Connected to";
      case NETPLAY_MSG_CONNECTION_SLOT:
         return "Connection slot";
      case NETPLAY_MSG_CONTENT_CRC32S_DIFFER:
         return "Content CRC32s differ. Cannot use different games.";
      case NETPLAY_MSG_CONTENT_NETPACKET_CRC32S_DIFFER:
         return "Host is running a different game.";
      case NETPLAY_MSG_DIFFERENT_CORES:
         return "A netplay peer is running a different core. Cannot connect.";
      case NETPLAY_MSG_DIFFERENT_CORE_VERSIONS:
         return "WARNING: A netplay peer is running a different version of the core. If problems occur, use the same version.";
      case NETPLAY_MSG_DIFFERENT_VERSIONS:
         return "WARNING: A netplay peer is running a different version of RetroArch. If problems occur, use the same version.";
      case NETPLAY_MSG_ENDIAN_DEPENDENT:
         return "This core does not support netplay between these platforms";
      case NETPLAY_MSG_FAILED_TO_CONNECT_TO_CLIENT:
         return "Failed to connect to client.";
      case NETPLAY_MSG_FAILED_TO_CONNECT_TO_HOST:
         return "Failed to connect to host.";
      case NETPLAY_MSG_FAILED_TO_GET_NICKNAME_FROM_CLIENT:
         return "Failed to get nickname from client.";
      case NETPLAY_MSG_FAILED_TO_RECEIVE_HEADER_FROM_CLIENT:
         return "Failed to receive header from client.";
      case NETPLAY_MSG_FAILED_TO_RECEIVE_HEADER_FROM_HOST:
         return "Failed to receive header from host.";
      case NETPLAY_MSG_FAILED_TO_RECEIVE_NICKNAME_FROM_HOST:
         return "Failed to receive nickname from host.";
      case NETPLAY_MSG_FAILED_TO_RECEIVE_SRAM_DATA_FROM_HOST:
         return "Failed to receive SRAM data from host.";
      case NETPLAY_MSG_GOT_CONNECTION_FROM:
         return "Got connection from: \"%s\"";
      case NETPLAY_MSG_HOST_FULL:
         return "Netplay host full.";
      case NETPLAY_MSG_INCORRECT_PASSWORD:
         return "Incorrect password";
      case NETPLAY_MSG_NOT_RETROARCH:
         return "A netplay connection attempt failed because the peer is not running RetroArch, or is running an old version of RetroArch.";
      case NETPLAY_MSG_OUT_OF_DATE:
         return "A netplay peer is running an old version of RetroArch. Cannot connect.";
      case NETPLAY_MSG_PEER_PAUSED:
         return "Netplay peer \"%s\" paused";
      case NETPLAY_MSG_PING_TOO_HIGH:
         return "Your ping is too high for this host.";
      case NETPLAY_MSG_PLATFORM_DEPENDENT:
         return "This core does not support netplay between different platforms";
      case NETPLAY_MSG_PLAYER_S_LEFT:
         return "Player %.*s has left the game";
      case NETPLAY_MSG_SERVER_HANGUP:
         return "A netplay client has disconnected";
      case NETPLAY_MSG_SERVER_NAMED_HANGUP:
         return "\"%s\" has disconnected";
      case NETPLAY_MSG_S_HAS_JOINED_AS_PLAYER_N:
         return "%.*s has joined as player %u";
      case NETPLAY_MSG_S_HAS_JOINED_WITH_INPUT_DEVICES_S:
         return "%.*s has joined with input devices %.*s";
      case NETPLAY_MSG_UNKNOWN_NETPLAY_COMMAND_RECEIVED:
         return "Unknown netplay command received";
      case NETPLAY_MSG_YOU_HAVE_JOINED_AS_PLAYER_N:
         return "You have joined as player %u";
      case NETPLAY_MSG_YOU_HAVE_JOINED_WITH_INPUT_DEVICES_S:
         return "You have joined with input devices %.*s";
      case NETPLAY_MSG_YOU_HAVE_LEFT_THE_GAME:
         return "You have left the game";
      default:
         break;
   }
   return "";
}

void netplay_notice(enum netplay_notice_kind kind, const char *text,
      size_t len)
{
   char line[1024];
   struct netplay_session *session = netplay_session_active;

   if (len >= sizeof(line))
      len = sizeof(line) - 1;
   memcpy(line, text, len);
   line[len] = '\0';

   if (session && session->runtime.notice)
      session->runtime.notice(session->runtime.userdata,
            (enum netplay_session_notice_kind)kind, line);
   else
      netplay_log(NETPLAY_LOG_INFO, "[Netplay] %s\n", line);
}

void netplay_show_chat(netplay_t *netplay, const char *nick,
      const char *msg)
{
   struct netplay_session *session = netplay_session_active;
   (void)netplay;
   if (session && session->runtime.chat)
      session->runtime.chat(session->runtime.userdata, nick, msg);
   else
      netplay_log(NETPLAY_LOG_INFO, "[Netplay] %s: %s\n", nick, msg);
}

void netplay_set_catchup(bool enabled)
{
   struct netplay_session *session = netplay_session_active;
   if (session && session->runtime.set_catchup)
      session->runtime.set_catchup(session->runtime.userdata, enabled);
}

bool netplay_request_password(netplay_t *netplay)
{
   struct netplay_session *session = netplay_session_active;
   netplay_send_password(netplay, session ? session->password : "");
   return true;
}

/* Only a host reads its ports' devices */
unsigned netplay_input_device(unsigned port)
{
   (void)port;
   return RETRO_DEVICE_JOYPAD;
}

bool netplay_input_blocked(void)
{
   return false;
}

void netplay_ended(void)
{
   struct netplay_session *session = netplay_session_active;
   if (session && session->netplay)
   {
      netplay_free(session->netplay);
      session->netplay = NULL;
   }
}

uint32_t netplay_content_crc(void)
{
   struct netplay_session *session = netplay_session_active;
   return session ? session->content_crc : 0;
}

const char *netplay_frontend_version(void)
{
   struct netplay_session *session = netplay_session_active;
   return session ? session->version : NETPLAY_SESSION_VERSION;
}

netplay_t *netplay_current(void)
{
   struct netplay_session *session = netplay_session_active;
   return session ? session->netplay : NULL;
}

/* The core, through the frontend's runtime */

static bool netplay_session_run_frame(void)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   rt->run_frame(rt->userdata);
   return true;
}

static size_t netplay_session_serialize_size(void)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   return rt->serialize_size(rt->userdata);
}

static bool netplay_session_serialize(void *data, size_t size)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   return rt->serialize(rt->userdata, data, size);
}

static bool netplay_session_unserialize(const void *data, size_t size)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   return rt->unserialize(rt->userdata, data, size);
}

static void netplay_session_reset(void)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   rt->reset(rt->userdata);
}

static void netplay_session_set_device(unsigned port, unsigned device)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   rt->set_device(rt->userdata, port, device);
}

static void *netplay_session_get_memory(unsigned id, size_t *size)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   void *data                 = NULL;

   *size = 0;
   if (rt->get_memory)
      data = rt->get_memory(rt->userdata, id, size);
   if (!data)
      *size = 0;
   return data;
}

static const struct retro_memory_descriptor *netplay_session_memory_map(
      unsigned *count)
{
   struct netplay_runtime *rt       = &netplay_session_active->runtime;
   const struct retro_memory_map *map =
      rt->memory_map ? rt->memory_map(rt->userdata) : NULL;

   *count = map ? map->num_descriptors : 0;
   return map ? map->descriptors : NULL;
}

static void netplay_session_lock_memory(bool locked)
{
   (void)locked;
}

static const struct retro_system_info *netplay_session_system_info(void)
{
   return &netplay_session_active->system;
}

/* A frontend that joins has a core that can */
static bool netplay_session_supported(void)
{
   return true;
}

static const struct netplay_core_callbacks netplay_session_core = {
   netplay_session_run_frame,
   netplay_session_serialize_size,
   netplay_session_serialize,
   netplay_session_unserialize,
   netplay_session_reset,
   netplay_session_set_device,
   netplay_session_get_memory,
   netplay_session_memory_map,
   netplay_session_lock_memory,
   netplay_session_system_info,
   netplay_session_supported,
   netplay_session_supported,
   NULL
};

static int16_t RETRO_CALLCONV netplay_session_local_input(unsigned port,
      unsigned device, unsigned index, unsigned id)
{
   struct netplay_runtime *rt = &netplay_session_active->runtime;
   return rt->read_input(rt->userdata, port, device, index, id);
}

/* The session API */

netplay_session_t *netplay_session_join(
      const struct netplay_session_config *config,
      const struct netplay_runtime *runtime)
{
   static const bool no_requested_devices[MAX_INPUT_DEVICES];
   struct netplay_callbacks cbs;
   struct netplay_session *session;
   uint32_t quirks = 0;

   if (netplay_session_active)
   {
      netplay_log(NETPLAY_LOG_ERROR, "[Netplay] A session is already open.\n");
      return NULL;
   }
   if (     !config || !config->address || !*config->address
         || !config->core || !config->core->library_name
         || !config->core->library_version
         || !runtime || !runtime->run_frame || !runtime->reset
         || !runtime->serialize_size || !runtime->serialize
         || !runtime->unserialize || !runtime->set_device
         || !runtime->read_input)
   {
      netplay_log(NETPLAY_LOG_ERROR,
            "[Netplay] The session config or runtime is incomplete.\n");
      return NULL;
   }
   if (config->serialization_quirks & (RETRO_SERIALIZATION_QUIRK_INCOMPLETE
                                     | RETRO_SERIALIZATION_QUIRK_SINGLE_SESSION))
   {
      netplay_log(NETPLAY_LOG_ERROR,
            "[Netplay] The core's states cannot be used for netplay.\n");
      return NULL;
   }

   if (config->serialization_quirks & RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE)
      quirks |= NETPLAY_QUIRK_INITIALIZATION;
   if (config->serialization_quirks & RETRO_SERIALIZATION_QUIRK_ENDIAN_DEPENDENT)
      quirks |= NETPLAY_QUIRK_ENDIAN_DEPENDENT;
   if (config->serialization_quirks & RETRO_SERIALIZATION_QUIRK_PLATFORM_DEPENDENT)
      quirks |= NETPLAY_QUIRK_PLATFORM_DEPENDENT;

   if (!(session = (struct netplay_session*)calloc(1, sizeof(*session))))
      return NULL;

   session->runtime     = *runtime;
   session->content_crc = config->content_crc;
   strlcpy(session->library_name, config->core->library_name,
         sizeof(session->library_name));
   strlcpy(session->library_version, config->core->library_version,
         sizeof(session->library_version));
   session->system                 = *config->core;
   session->system.library_name    = session->library_name;
   session->system.library_version = session->library_version;
   if (config->password)
      strlcpy(session->password, config->password,
            sizeof(session->password));
   strlcpy(session->version, config->frontend_version
         ? config->frontend_version : NETPLAY_SESSION_VERSION,
         sizeof(session->version));

   /* RetroArch's defaults; a client reads few of them */
   session->settings.password        = session->password;
   session->settings.request_devices = no_requested_devices;
   session->settings.max_connections = 3;
   session->settings.allow_slaves    = true;
   session->settings.analog_joypads  = true;

   memset(&cbs, 0, sizeof(cbs));
   cbs.state_cb           = netplay_session_local_input;
   netplay_session_active = session;

   session->netplay = netplay_new(config->address, NULL,
         config->port ? config->port : RARCH_DEFAULT_PORT, NULL,
         600, &cbs, &netplay_session_core, false, config->nickname,
         quirks, NETPLAY_MODUS_INPUT_FRAME_SYNC);
   if (!session->netplay || !netplay_start_client(session->netplay))
   {
      netplay_session_close(session);
      return NULL;
   }
   return session;
}

bool netplay_session_step(netplay_session_t *session)
{
   netplay_t *netplay;

   if (!session || session != netplay_session_active || !session->netplay)
      return false;

   netplay = session->netplay;
   if (netplay_pre_frame(netplay) && session->netplay == netplay)
   {
      session->runtime.run_frame(session->runtime.userdata);
      if (session->netplay == netplay)
         netplay_post_frame(netplay);
   }
   return session->netplay != NULL;
}

bool netplay_session_is_playing(netplay_session_t *session)
{
   netplay_t *netplay = session ? session->netplay : NULL;
   return netplay
      && (   netplay->self_mode == NETPLAY_CONNECTION_PLAYING
          || netplay->self_mode == NETPLAY_CONNECTION_SLAVE);
}

bool netplay_session_is_replaying(netplay_session_t *session)
{
   return session && netplay_should_skip(session->netplay);
}

int16_t netplay_session_input(netplay_session_t *session, unsigned port,
      unsigned device, unsigned index, unsigned id)
{
   if (!session || session != netplay_session_active || !session->netplay)
      return 0;
   return input_state_net(port, device, index, id);
}

void netplay_session_close(netplay_session_t *session)
{
   if (!session)
      return;
   if (session == netplay_session_active)
   {
      if (session->netplay)
         netplay_disconnect(session->netplay);
      netplay_session_active = NULL;
   }
   free(session);
}
