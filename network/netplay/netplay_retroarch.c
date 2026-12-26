/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2021 - Daniel De Matteis
 *  Copyright (C) 2016-2017 - Gregor Richards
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


/* RetroArch's side of netplay: the engine's frontend services and core
 * callbacks, LAN discovery, NAT traversal, the lobby and relay list,
 * hosting setup, chat input and display, the driver control interface and
 * the netplay widgets. The engine itself is in netplay_frontend.c. */

#if defined(_MSC_VER) && !defined(_XBOX)
#pragma comment(lib, "ws2_32")
#endif

#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>  /* uintptr_t, for the query generation token */
#include <stdarg.h>
#include <sys/types.h>
#include <file/archive_file.h>
#include <streams/interface_stream.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <retro_timers.h>
#include <retro_endianness.h>
#include <time.h>

#include <math/float_minmax.h>
#include <string/stdstring.h>
#include <net/net_socket.h>
#include <net/net_http.h>
#include <file/file_path.h>
#include <encodings/crc32.h>
#include <encodings/base64.h>
#include <features/features_cpu.h>
#include <lrc_hash.h>

#ifdef HAVE_IFINFO
#include <net/net_ifinfo.h>
#endif

#include "../../autosave.h"
#include "../../configuration.h"
#include "../../audio/audio_driver.h"
#include "../../command.h"
#include "../../content.h"
#include "../../core.h"
#include "../../driver.h"
#include "../../file_path_special.h"
#include "../../paths.h"
#include "../../retroarch.h"
#include "../../version.h"
#include "../../verbosity.h"

#include "../../tasks/tasks_internal.h"
#include "../../input/input_driver.h"
#ifdef HAVE_BSV_MOVIE
#include "../../input/bsv/bsvmovie.h"
#endif

#ifdef HAVE_CRYPTO
#include <crypto/crypto.h>
#include <crypto/kdf.h>
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_input.h"
#include "../../menu/menu_driver.h"
#endif

#ifdef HAVE_GFX_WIDGETS
#include "../../gfx/gfx_widgets.h"
#endif

#ifdef HAVE_PRESENCE
#include "../presence.h"
#endif

#ifdef HAVE_DISCORD
#include "../discord.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos.h"
#endif

#include "netplay.h"
#include "netplay_private.h"

const mitm_server_t netplay_mitm_server_list[NETPLAY_MITM_SERVERS] = {
   { "nyc",       MENU_ENUM_LABEL_VALUE_NETPLAY_MITM_SERVER_LOCATION_1 },
   { "madrid",    MENU_ENUM_LABEL_VALUE_NETPLAY_MITM_SERVER_LOCATION_2 },
   { "saopaulo",  MENU_ENUM_LABEL_VALUE_NETPLAY_MITM_SERVER_LOCATION_3 },
   { "singapore", MENU_ENUM_LABEL_VALUE_NETPLAY_MITM_SERVER_LOCATION_4 },
   { "custom",    MENU_ENUM_LABEL_VALUE_NETPLAY_MITM_SERVER_LOCATION_CUSTOM }
};

/* NOTE: zero-initialised, so both discovery sockets start out as fd 0
 * rather than as -1.  Every '>= 0' guard in this file therefore reads
 * as 'valid' before the first init, and deinit_netplay_discovery()
 * would close descriptor 0 - stdin.  Fixed up in
 * netplay_discovery_state_init() below, which runs before either
 * descriptor can be reached. */
net_driver_state_t networking_driver_st;

net_driver_state_t *networking_state_get_ptr(void)
{
   return &networking_driver_st;
}

static bool netplay_retroarch_run_frame(void);
static bool netplay_retroarch_serialize(void *data, size_t size);
static bool netplay_retroarch_unserialize(const void *data, size_t size);
static void netplay_retroarch_set_device(unsigned port, unsigned device);
static void *netplay_retroarch_get_memory(unsigned id, size_t *size);
static const struct retro_memory_descriptor *netplay_retroarch_memory_map(
      unsigned *count);
static void netplay_retroarch_lock_memory(bool locked);
static const struct retro_system_info *netplay_retroarch_system_info(void);
static const struct retro_netpacket_callback *netplay_retroarch_netpacket(void);

static const struct netplay_core_callbacks netplay_retroarch_core = {
   netplay_retroarch_run_frame,
   core_serialize_size_special,
   netplay_retroarch_serialize,
   netplay_retroarch_unserialize,
   core_reset,
   netplay_retroarch_set_device,
   netplay_retroarch_get_memory,
   netplay_retroarch_memory_map,
   netplay_retroarch_lock_memory,
   netplay_retroarch_system_info,
   core_info_current_supports_netplay,
   core_info_current_supports_savestate,
   netplay_retroarch_netpacket
};

static const struct retro_netpacket_callback *netplay_retroarch_netpacket(void)
{
   return networking_driver_st.core_netpacket_interface;
}

netplay_t *netplay_current(void)
{
   return networking_driver_st.data;
}

const char *netplay_frontend_version(void)
{
   return PACKAGE_VERSION;
}

static bool netplay_retroarch_run_frame(void)
{
   bool ran;
#ifdef HAVE_THREADS
   autosave_lock();
#endif
   ran = core_run();
#ifdef HAVE_THREADS
   autosave_unlock();
#endif
   return ran;
}

static bool netplay_retroarch_serialize(void *data, size_t size)
{
   retro_ctx_serialize_info_t info;
   info.data_const = NULL;
   info.data       = data;
   info.size       = size;
   return core_serialize_special(&info);
}

static bool netplay_retroarch_unserialize(const void *data, size_t size)
{
   retro_ctx_serialize_info_t info;
   info.data_const = data;
   info.data       = NULL;
   info.size       = size;
   return core_unserialize_special(&info);
}

static void netplay_retroarch_set_device(unsigned port, unsigned device)
{
   retro_ctx_controller_info_t pad;
   pad.port   = port;
   pad.device = device;
   core_set_controller_port_device(&pad);
}

static void *netplay_retroarch_get_memory(unsigned id, size_t *size)
{
   retro_ctx_memory_info_t info;
   info.id   = id;
   info.data = NULL;
   info.size = 0;
   core_get_memory(&info);
   *size     = info.size;
   return info.data;
}

static const struct retro_memory_descriptor *netplay_retroarch_memory_map(
      unsigned *count)
{
   const rarch_memory_map_t *mmaps = &runloop_state_get_ptr()->system.mmaps;
   *count = mmaps->num_descriptors;
   return mmaps->descriptors;
}

/* Autosave writes save RAM from its own thread */
static void netplay_retroarch_lock_memory(bool locked)
{
#ifdef HAVE_THREADS
   if (locked)
      autosave_lock();
   else
      autosave_unlock();
#else
   (void)locked;
#endif
}

static const struct retro_system_info *netplay_retroarch_system_info(void)
{
   return &runloop_state_get_ptr()->system.info;
}

void netplay_set_catchup(bool enabled)
{
   input_driver_set_nonblocking(enabled);
   driver_set_nonblock_state();
}

/* RetroArch's log functions take a format but no va_list on every
 * platform, so format the line here and keep their verbosity checks. */
void netplay_log(enum netplay_log_level level, const char *fmt, ...)
{
   char line[1024];
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);

   switch (level)
   {
      case NETPLAY_LOG_DEBUG:
         RARCH_DBG("%s", line);
         break;
      case NETPLAY_LOG_INFO:
         RARCH_LOG("%s", line);
         break;
      case NETPLAY_LOG_WARN:
         RARCH_WARN("%s", line);
         break;
      case NETPLAY_LOG_ERROR:
      default:
         RARCH_ERR("%s", line);
         break;
   }
}

const char *netplay_msg_str(enum netplay_msg msg)
{
   switch (msg)
   {
      case NETPLAY_MSG_CONTENT_CRC32S_DIFFER:
         return msg_hash_to_str(MSG_CONTENT_CRC32S_DIFFER);
      case NETPLAY_MSG_CONTENT_NETPACKET_CRC32S_DIFFER:
         return msg_hash_to_str(MSG_CONTENT_NETPACKET_CRC32S_DIFFER);
      case NETPLAY_MSG_DIFFERENT_CORE_VERSIONS:
         return msg_hash_to_str(MSG_NETPLAY_DIFFERENT_CORE_VERSIONS);
      case NETPLAY_MSG_CONNECTED_TO:
         return msg_hash_to_str(MSG_CONNECTED_TO);
      case NETPLAY_MSG_CONNECTION_SLOT:
         return msg_hash_to_str(MSG_CONNECTION_SLOT);
      case NETPLAY_MSG_FAILED_TO_CONNECT_TO_CLIENT:
         return msg_hash_to_str(MSG_FAILED_TO_CONNECT_TO_CLIENT);
      case NETPLAY_MSG_FAILED_TO_CONNECT_TO_HOST:
         return msg_hash_to_str(MSG_FAILED_TO_CONNECT_TO_HOST);
      case NETPLAY_MSG_FAILED_TO_GET_NICKNAME_FROM_CLIENT:
         return msg_hash_to_str(MSG_FAILED_TO_GET_NICKNAME_FROM_CLIENT);
      case NETPLAY_MSG_FAILED_TO_RECEIVE_HEADER_FROM_CLIENT:
         return msg_hash_to_str(MSG_FAILED_TO_RECEIVE_HEADER_FROM_CLIENT);
      case NETPLAY_MSG_FAILED_TO_RECEIVE_HEADER_FROM_HOST:
         return msg_hash_to_str(MSG_FAILED_TO_RECEIVE_HEADER_FROM_HOST);
      case NETPLAY_MSG_FAILED_TO_RECEIVE_NICKNAME_FROM_HOST:
         return msg_hash_to_str(MSG_FAILED_TO_RECEIVE_NICKNAME_FROM_HOST);
      case NETPLAY_MSG_FAILED_TO_RECEIVE_SRAM_DATA_FROM_HOST:
         return msg_hash_to_str(MSG_FAILED_TO_RECEIVE_SRAM_DATA_FROM_HOST);
      case NETPLAY_MSG_GOT_CONNECTION_FROM:
         return msg_hash_to_str(MSG_GOT_CONNECTION_FROM);
      case NETPLAY_MSG_BANNED:
         return msg_hash_to_str(MSG_NETPLAY_BANNED);
      case NETPLAY_MSG_CANNOT_PLAY:
         return msg_hash_to_str(MSG_NETPLAY_CANNOT_PLAY);
      case NETPLAY_MSG_CANNOT_PLAY_NOT_AVAILABLE:
         return msg_hash_to_str(MSG_NETPLAY_CANNOT_PLAY_NOT_AVAILABLE);
      case NETPLAY_MSG_CANNOT_PLAY_NO_SLOTS:
         return msg_hash_to_str(MSG_NETPLAY_CANNOT_PLAY_NO_SLOTS);
      case NETPLAY_MSG_CANNOT_PLAY_UNPRIVILEGED:
         return msg_hash_to_str(MSG_NETPLAY_CANNOT_PLAY_UNPRIVILEGED);
      case NETPLAY_MSG_CHANGED_NICK:
         return msg_hash_to_str(MSG_NETPLAY_CHANGED_NICK);
      case NETPLAY_MSG_CLIENT_HANGUP:
         return msg_hash_to_str(MSG_NETPLAY_CLIENT_HANGUP);
      case NETPLAY_MSG_DIFFERENT_CORES:
         return msg_hash_to_str(MSG_NETPLAY_DIFFERENT_CORES);
      case NETPLAY_MSG_DIFFERENT_VERSIONS:
         return msg_hash_to_str(MSG_NETPLAY_DIFFERENT_VERSIONS);
      case NETPLAY_MSG_ENDIAN_DEPENDENT:
         return msg_hash_to_str(MSG_NETPLAY_ENDIAN_DEPENDENT);
      case NETPLAY_MSG_HOST_FULL:
         return msg_hash_to_str(MSG_NETPLAY_HOST_FULL);
      case NETPLAY_MSG_INCORRECT_PASSWORD:
         return msg_hash_to_str(MSG_NETPLAY_INCORRECT_PASSWORD);
      case NETPLAY_MSG_NOT_RETROARCH:
         return msg_hash_to_str(MSG_NETPLAY_NOT_RETROARCH);
      case NETPLAY_MSG_OUT_OF_DATE:
         return msg_hash_to_str(MSG_NETPLAY_OUT_OF_DATE);
      case NETPLAY_MSG_PEER_PAUSED:
         return msg_hash_to_str(MSG_NETPLAY_PEER_PAUSED);
      case NETPLAY_MSG_PLATFORM_DEPENDENT:
         return msg_hash_to_str(MSG_NETPLAY_PLATFORM_DEPENDENT);
      case NETPLAY_MSG_PLAYER_S_LEFT:
         return msg_hash_to_str(MSG_NETPLAY_PLAYER_S_LEFT);
      case NETPLAY_MSG_SERVER_HANGUP:
         return msg_hash_to_str(MSG_NETPLAY_SERVER_HANGUP);
      case NETPLAY_MSG_SERVER_NAMED_HANGUP:
         return msg_hash_to_str(MSG_NETPLAY_SERVER_NAMED_HANGUP);
      case NETPLAY_MSG_S_HAS_JOINED_AS_PLAYER_N:
         return msg_hash_to_str(MSG_NETPLAY_S_HAS_JOINED_AS_PLAYER_N);
      case NETPLAY_MSG_S_HAS_JOINED_WITH_INPUT_DEVICES_S:
         return msg_hash_to_str(MSG_NETPLAY_S_HAS_JOINED_WITH_INPUT_DEVICES_S);
      case NETPLAY_MSG_YOU_HAVE_JOINED_AS_PLAYER_N:
         return msg_hash_to_str(MSG_NETPLAY_YOU_HAVE_JOINED_AS_PLAYER_N);
      case NETPLAY_MSG_YOU_HAVE_JOINED_WITH_INPUT_DEVICES_S:
         return msg_hash_to_str(MSG_NETPLAY_YOU_HAVE_JOINED_WITH_INPUT_DEVICES_S);
      case NETPLAY_MSG_YOU_HAVE_LEFT_THE_GAME:
         return msg_hash_to_str(MSG_NETPLAY_YOU_HAVE_LEFT_THE_GAME);
      case NETPLAY_MSG_PING_TOO_HIGH:
         return msg_hash_to_str(MSG_PING_TOO_HIGH);
      case NETPLAY_MSG_UNKNOWN_NETPLAY_COMMAND_RECEIVED:
         return msg_hash_to_str(MSG_UNKNOWN_NETPLAY_COMMAND_RECEIVED);
   }
   return "";
}

void netplay_notice(enum netplay_notice_kind kind, const char *text, size_t len)
{
   enum message_queue_category category = MESSAGE_QUEUE_CATEGORY_INFO;

   if (kind == NETPLAY_NOTICE_WARNING)
      category = MESSAGE_QUEUE_CATEGORY_WARNING;
   else if (kind == NETPLAY_NOTICE_ERROR)
      category = MESSAGE_QUEUE_CATEGORY_ERROR;

   runloop_msg_queue_push(text, len, 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, category);
}

const struct netplay_settings *netplay_settings(void)
{
   static struct netplay_settings current;
   const settings_t *settings = config_get_ptr();

   current.password                   = settings->paths.netplay_password;
   current.spectate_password          = settings->paths.netplay_spectate_password;
   current.max_connections            = settings->uints.netplay_max_connections;
   current.max_ping                   = settings->uints.netplay_max_ping;
   current.share_digital              = settings->uints.netplay_share_digital;
   current.share_analog               = settings->uints.netplay_share_analog;
   current.input_latency_frames_min   = settings->uints.netplay_input_latency_frames_min;
   current.input_latency_frames_range = settings->uints.netplay_input_latency_frames_range;
   current.run_ahead_frames           = settings->uints.run_ahead_frames;
   current.allow_pausing              = settings->bools.netplay_allow_pausing;
   current.allow_slaves               = settings->bools.netplay_allow_slaves;
   current.require_slaves             = settings->bools.netplay_require_slaves;
   current.analog_joypads             = settings->bools.netplay_analog_joypads;
   current.lockstep                   = settings->bools.netplay_lockstep;
   current.request_devices            = settings->bools.netplay_request_devices;
   current.start_as_spectator         = settings->bools.netplay_start_as_spectator;
   current.extra_notifications        = settings->bools.notification_show_netplay_extra;
   current.run_ahead_enabled          = settings->bools.run_ahead_enabled;
#ifdef HAVE_CHEEVOS
   current.cheevos_enable             = settings->bools.cheevos_enable;
#endif
   return &current;
}

#ifdef HAVE_NETWORKING
/* The content fingerprint netplay advertises, compares and searches by.
 *
 * Netplay is the only thing in the frontend that wants this, so it is
 * derived here and nowhere else.  A session that never hosts, joins or
 * answers a discovery query never computes it - which for a core
 * opening a multi-gigabyte disc image is the difference between
 * reading that image and not touching it.
 *
 * The content path is the whole input, and it has to be read the way
 * the scanner reads it, because the lobby searches the playlists the
 * scanner wrote: an "archive#entry" path is hashed by decompressing
 * the entry, and everything else by hashing the file.  Getting that
 * split wrong yields zero, which reads as "no CRC" and quietly
 * disables both the handshake check and the lookup.
 *
 * Soft-patched content is reported by the CRC of the ROM on disk, not
 * of the patched bytes.  That is the useful answer: patched bytes
 * match no playlist entry anywhere, so hashing them broke the lobby's
 * lookup for every patched user, and two peers running the same patch
 * agree on the unpatched file anyway.  What it gives up is the warning
 * when one peer has applied a patch and the other has not - a warning
 * that never blocked the session it warned about.
 *
 * Cached because the callers repeat: the LAN ad server answers every
 * discovery query. Keyed on the content path, so a different load
 * recomputes on its own without anything having to invalidate it.
 */
uint32_t netplay_content_crc(void)
{
   static char     cached_path[PATH_MAX_LENGTH] = {0};
   static uint32_t cached_crc                   = 0;
   const char     *path                         = path_get(RARCH_PATH_CONTENT);

   if (!path || !*path)
      return 0;

   if (!string_is_equal(cached_path, path))
   {
      uint32_t crc = 0;

      if (path_contains_compressed_file(path))
      {
         uint64_t size = 0;
         crc = file_archive_get_file_crc32_and_size(path, &size);
      }
      else
      {
         /* The whole content file, hashed once at session start:
          * FREQUENT_ACCESS so the VFS maps it where it can and the
          * CRC is folded from the mapping rather than read out. */
         intfstream_t *fd = intfstream_open_file(path,
               RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
         if (fd)
         {
            if (!intfstream_get_crc(fd, &crc))
               crc = 0;
            intfstream_close(fd);
            free(fd);
         }
      }

      cached_crc = crc;
      strlcpy(cached_path, path, sizeof(cached_path));
   }
   return cached_crc;
}
#endif


#ifdef HAVE_NETPLAYDISCOVERY
/* Give the discovery client descriptor its 'closed' value.
 *
 * net_driver_state_t is a zero-initialised static, so without this
 * lan_ad_client_fd starts at 0, which every '>= 0' test in this file
 * accepts as a live socket - and deinit_netplay_discovery() would
 * close descriptor 0.  (lan_ad_server_fd has always been set to -1 by
 * init_netplay(), which is the only thing that reaches it; it is left
 * alone here so that this - which runs on the task worker thread -
 * cannot race that, which runs on the main thread.) */
static void netplay_discovery_client_state_init(void)
{
   static bool inited;
   net_driver_state_t *net_st = &networking_driver_st;

   if (inited)
      return;
   inited                   = true;

   net_st->lan_ad_client_fd = -1;
}

/** Initialize Netplay discovery (client) */
bool init_netplay_discovery(void)
{
   struct addrinfo *addr      = NULL;
   net_driver_state_t *net_st = &networking_driver_st;
   int fd;
   bool ret;

   netplay_discovery_client_state_init();

   fd  = socket_init((void**)&addr, 0, NULL, SOCKET_TYPE_DATAGRAM, AF_INET);
   ret = fd >= 0 && addr;

   if (ret)
   {
#ifdef HAVE_IFINFO
      net_ifinfo_best("223.255.255.255",
         &((struct sockaddr_in*)addr->ai_addr)->sin_addr, false);
#endif

#ifdef SO_BROADCAST
      /* Make it broadcastable */
      {
         int broadcast = 1;

         if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST,
               (const char*)&broadcast, sizeof(broadcast)) < 0)
            RARCH_WARN("[Discovery] Failed to set netplay discovery port to broadcast.\n");
      }
#endif

      net_st->lan_ad_client_fd = fd;

      ret = socket_bind(fd, addr) && socket_nonblock(fd);
   }
   if (!ret)
   {
      if (fd >= 0)
         socket_close(fd);

      net_st->lan_ad_client_fd = -1;

      RARCH_ERR("[Discovery] Failed to initialize netplay advertisement client socket.\n");
   }

   if (addr)
      freeaddrinfo_retro(addr);

#ifdef HAVE_NETPLAYDISCOVERY_NSNET
   netplay_mdns_start_discovery();
   return true;
#else
   return ret;
#endif
}

/** Release the LAN discovery result list.
 *
 * Nothing else in the tree frees it: the list is grown from discovery
 * responses and only ever truncated (size = 0) between scans, so the
 * last allocation lives until the process exits.  Called once from
 * RARCH_CTL_MAIN_DEINIT, after the menu can no longer be reading it. */
void netplay_discovery_free_hosts(void)
{
   net_driver_state_t *net_st = &networking_driver_st;


   free(net_st->discovered_hosts.hosts);
   memset(&net_st->discovered_hosts, 0, sizeof(net_st->discovered_hosts));
}

/** Deinitialize Netplay discovery (client) */
void deinit_netplay_discovery(void)
{
   net_driver_state_t *net_st = &networking_driver_st;

   if (net_st->lan_ad_client_fd >= 0)
   {
      socket_close(net_st->lan_ad_client_fd);
      net_st->lan_ad_client_fd = -1;
   }

#ifdef HAVE_NETPLAYDISCOVERY_NSNET
   netplay_mdns_finish_discovery(net_st);
#endif
}

static bool netplay_lan_ad_client_query(void)
{
   char port[6];
   uint32_t header;
   struct addrinfo *addr      = NULL;
   struct addrinfo hints      = {0};
   net_driver_state_t *net_st = &networking_driver_st;
   bool ret                   = false;

   /* Get the broadcast address (IPv4 only for now) */
   snprintf(port, sizeof(port), "%hu", (unsigned short)RARCH_DISCOVERY_PORT);
   hints.ai_family   = AF_INET;
   hints.ai_socktype = SOCK_DGRAM;
   hints.ai_flags    = AI_NUMERICHOST | AI_NUMERICSERV;
   if (getaddrinfo_retro("255.255.255.255", port, &hints, &addr))
      return ret;
   if (!addr)
      return ret;

   /* Put together the request */
   header = htonl(DISCOVERY_QUERY_MAGIC);

   /* And send it off */
   if (sendto(net_st->lan_ad_client_fd, (char*)&header, sizeof(header), 0,
         addr->ai_addr, (socklen_t)addr->ai_addrlen) == sizeof(header))
      ret = true;
   else
      RARCH_ERR("[Discovery] Failed to send netplay discovery query.\n");

   freeaddrinfo_retro(addr);

   return ret;
}

/* Reserve room for one more entry in the discovered-host list.
 *
 * Growth used to be 1 then +4 forever, which is quadratic in the number
 * of hosts: reaching 4096 entries copies 1.4GB through realloc() where
 * doubling copies 2.9MB.  That only matters because the list length is
 * remote input (see NETPLAY_MAX_DISCOVERED_HOSTS), but it costs nothing
 * to make it geometric. */
static bool netplay_discovery_reserve_host(net_driver_state_t *net_st)
{
   size_t new_allocated;
   struct netplay_host *new_hosts;

   if (net_st->discovered_hosts.size < net_st->discovered_hosts.allocated)
      return true;
   if (net_st->discovered_hosts.size >= NETPLAY_MAX_DISCOVERED_HOSTS)
      return false;

   new_allocated = net_st->discovered_hosts.allocated
      ? net_st->discovered_hosts.allocated * 2 : 4;
   if (new_allocated > NETPLAY_MAX_DISCOVERED_HOSTS)
      new_allocated = NETPLAY_MAX_DISCOVERED_HOSTS;

   if (!(new_hosts = (struct netplay_host*)realloc(
         net_st->discovered_hosts.hosts,
         new_allocated * sizeof(*new_hosts))))
   {
      free(net_st->discovered_hosts.hosts);
      memset(&net_st->discovered_hosts, 0, sizeof(net_st->discovered_hosts));

      return false;
   }

   net_st->discovered_hosts.allocated = new_allocated;
   net_st->discovered_hosts.hosts     = new_hosts;

   return true;
}

/* Have we already listed this address/port pair?
 *
 * Responses are unsolicited datagrams; a peer that answers twice - or
 * keeps answering - would otherwise get one list entry per packet. */
static bool netplay_discovery_host_known(const net_driver_state_t *net_st,
      const char *address, int port)
{
   size_t i;

   for (i = 0; i < net_st->discovered_hosts.size; i++)
   {
      const struct netplay_host *host = &net_st->discovered_hosts.hosts[i];

      if (host->port == port && string_is_equal(host->address, address))
         return true;
   }

   return false;
}

static bool netplay_lan_ad_client_response(void)
{
   size_t count;
   ssize_t ret;
   int port;
   char address[16];
   struct ad_packet ad_packet_buffer;
   struct netplay_host *host;
   uint32_t has_password;
   struct sockaddr_storage their_addr;
   net_driver_state_t *net_st = &networking_driver_st;

   /* Check for any ad queries */
   for (count = 0;;)
   {
      /* recvfrom() fills in as much of this as the address needs and
       * reports how much that was, so only the length has to be reset
       * per datagram - zeroing all 128 bytes every time round the loop
       * was pure overhead. */
      socklen_t addr_size = sizeof(their_addr);

      ret = recvfrom(net_st->lan_ad_client_fd,
         (char*)&ad_packet_buffer, sizeof(ad_packet_buffer), 0,
         (struct sockaddr*)&their_addr, &addr_size);
      if (ret < 0)
         return isagain((int)ret) && count > 0;

      /* Somebody queried, so check that it's valid */
      if (ret != sizeof(ad_packet_buffer))
         continue;

      /* Make sure it's a valid response */
      if (ntohl(ad_packet_buffer.header) != DISCOVERY_RESPONSE_MAGIC)
         continue;

      /* And that we know how to handle it */
      if (addr_size > (socklen_t)sizeof(their_addr))
         continue;

      if (!addr_6to4(&their_addr))
         continue;

      if (!ipv4_is_lan_address((struct sockaddr_in*)&their_addr))
         continue;

      if (getnameinfo_retro((struct sockaddr*)&their_addr,
            sizeof(struct sockaddr_in),
            address, sizeof(address), NULL, 0, NI_NUMERICHOST))
         continue;

      /* The advertised port is entirely under the responder's control;
       * it ends up in a struct netplay_room and is later connected to,
       * so reject anything that is not a usable TCP port rather than
       * carrying a negative or out-of-range value forward. */
      port = (int)ntohl(ad_packet_buffer.port);
      if (port <= 0 || port > 65535)
         continue;

      if (netplay_discovery_host_known(net_st, address, port))
         continue;

      /* Allocate space for it */
      if (!netplay_discovery_reserve_host(net_st))
         return count > 0;

      /* Get our host structure */
      host = &net_st->discovered_hosts.hosts[net_st->discovered_hosts.size++];

      STRING_SAFE(ad_packet_buffer.nick, sizeof(ad_packet_buffer.nick));
      STRING_SAFE(ad_packet_buffer.frontend,
         sizeof(ad_packet_buffer.frontend));
      STRING_SAFE(ad_packet_buffer.core, sizeof(ad_packet_buffer.core));
      STRING_SAFE(ad_packet_buffer.core_version,
         sizeof(ad_packet_buffer.core_version));
      STRING_SAFE(ad_packet_buffer.retroarch_version,
         sizeof(ad_packet_buffer.retroarch_version));
      STRING_SAFE(ad_packet_buffer.content, sizeof(ad_packet_buffer.content));
      STRING_SAFE(ad_packet_buffer.subsystem_name,
         sizeof(ad_packet_buffer.subsystem_name));

      /* Copy in the response */
      host->content_crc = (int)ntohl(ad_packet_buffer.content_crc);
      host->port        = port;

      strlcpy(host->address, address, sizeof(host->address));
      strlcpy(host->nick, ad_packet_buffer.nick, sizeof(host->nick));
      strlcpy(host->frontend, ad_packet_buffer.frontend,
         sizeof(host->frontend));
      strlcpy(host->core, ad_packet_buffer.core, sizeof(host->core));
      strlcpy(host->core_version, ad_packet_buffer.core_version,
         sizeof(host->core_version));
      strlcpy(host->retroarch_version, ad_packet_buffer.retroarch_version,
         sizeof(host->retroarch_version));
      strlcpy(host->content, ad_packet_buffer.content, sizeof(host->content));
      strlcpy(host->subsystem_name, ad_packet_buffer.subsystem_name,
         sizeof(host->subsystem_name));

      has_password                = ntohl(ad_packet_buffer.has_password);
      host->has_password          = (has_password & 1) ? true : false;
      host->has_spectate_password = (has_password & 2) ? true : false;

      count++;
   }
}

/** Discovery control */
bool netplay_discovery_driver_ctl(
   enum rarch_netplay_discovery_ctl_state state, void *data)
{
   net_driver_state_t *net_st = &networking_driver_st;

   netplay_discovery_client_state_init();

   switch (state)
   {
      case RARCH_NETPLAY_DISCOVERY_CTL_LAN_SEND_QUERY:
         {
            bool rv = false;
            if (net_st->lan_ad_client_fd >= 0)
               rv = netplay_lan_ad_client_query();
#ifdef HAVE_NETPLAYDISCOVERY_NSNET
            rv = true;
#endif
            return rv;
         }

      case RARCH_NETPLAY_DISCOVERY_CTL_LAN_GET_RESPONSES:
         return net_st->lan_ad_client_fd >= 0 &&
            netplay_lan_ad_client_response();

      case RARCH_NETPLAY_DISCOVERY_CTL_LAN_CLEAR_RESPONSES:
         net_st->discovered_hosts.size = 0;
         break;

      default:
         return false;
   }

   return true;
}

#ifndef VITA
/** Initialize Netplay discovery */
static bool init_lan_ad_server_socket(void)
{
   struct addrinfo *addr      = NULL;
   net_driver_state_t *net_st = &networking_driver_st;
   int fd                     = socket_init((void**)&addr, RARCH_DISCOVERY_PORT,
      NULL, SOCKET_TYPE_DATAGRAM, AF_INET);
   bool ret                   = fd >= 0 && addr &&
      socket_bind(fd, addr) && socket_nonblock(fd);

   if (ret)
      net_st->lan_ad_server_fd = fd;
   else
   {
      if (fd >= 0)
         socket_close(fd);

      net_st->lan_ad_server_fd = -1;

      RARCH_ERR("[Discovery] Failed to initialize netplay advertisement socket.\n");
   }

   if (addr)
      freeaddrinfo_retro(addr);

   return ret;
}
#endif

/** Deinitialize Netplay discovery */
static void deinit_lan_ad_server_socket(void)
{
   net_driver_state_t *net_st = &networking_driver_st;

   if (net_st->lan_ad_server_fd >= 0)
   {
      socket_close(net_st->lan_ad_server_fd);
      net_st->lan_ad_server_fd = -1;
   }
}

#ifndef VITA
/**
 * netplay_lan_ad_server
 *
 * Respond to any LAN ad queries that the netplay server has received.
 */

static bool netplay_lan_ad_server(netplay_t *netplay)
{
   uint32_t header;
   struct sockaddr_storage their_addr = {0};
   socklen_t addr_size                = sizeof(their_addr);
   net_driver_state_t *net_st         = &networking_driver_st;
   /* Check for any ad queries */
   ssize_t ret                        = recvfrom(net_st->lan_ad_server_fd,
      (char*)&header, sizeof(header), 0,
      (struct sockaddr*)&their_addr, &addr_size);

   if (ret < 0)
   {
      if (isagain((int)ret))
         return true;

      deinit_lan_ad_server_socket();

      return false;
   }

   /* Somebody queried, so check that it's valid */
   if (ret == sizeof(header))
   {
      char frontend_architecture_tmp[24];
      const frontend_ctx_driver_t *frontend_drv;
      uint32_t has_password              = 0;
      struct ad_packet ad_packet_buffer  = {0};
      struct retro_system_info *sysinfo  =
         &runloop_state_get_ptr()->system.info;
      const struct subsystem_paths *subsystem      = path_get_subsystem_list();
      settings_t *settings               = config_get_ptr();

      /* Make sure it's a valid query */
      if (ntohl(header) != DISCOVERY_QUERY_MAGIC)
      {
         RARCH_WARN("[Discovery] Invalid query.\n");
         return true;
      }

      if (!addr_6to4(&their_addr))
         return true;

      if (!ipv4_is_lan_address((struct sockaddr_in*)&their_addr))
         return true;

      RARCH_LOG("[Discovery] Query received on LAN interface.\n");

      /* Now build our response */
      ad_packet_buffer.header = htonl(DISCOVERY_RESPONSE_MAGIC);
      ad_packet_buffer.port   = (int32_t)htonl(netplay->tcp_port);

      strlcpy(ad_packet_buffer.nick, netplay->nick,
         sizeof(ad_packet_buffer.nick));

      frontend_drv = (const frontend_ctx_driver_t*)
         frontend_driver_get_cpu_architecture_str(frontend_architecture_tmp,
            sizeof(frontend_architecture_tmp));
      if (frontend_drv)
      {
         /* strlcpy() returns the length of the *source*, not the number
          * of bytes written, so its result is only usable as a cursor
          * once it has been clamped: an ident longer than the field
          * would otherwise leave _len past the end of frontend[] and
          * make 'sizeof(frontend) - _len' underflow to a huge size_t,
          * with the following copies landing in the sibling members.
          * Every ident in the driver table is short enough today that
          * this cannot happen, which is exactly why it should not be
          * left resting on that. */
         size_t _len = strlcpy(ad_packet_buffer.frontend, frontend_drv->ident,
               sizeof(ad_packet_buffer.frontend));

         if (_len > sizeof(ad_packet_buffer.frontend) - 1)
            _len = sizeof(ad_packet_buffer.frontend) - 1;

         if (_len < sizeof(ad_packet_buffer.frontend) - 1)
         {
            ad_packet_buffer.frontend[_len++] = ' ';
            strlcpy(ad_packet_buffer.frontend + _len,
                  frontend_architecture_tmp,
                  sizeof(ad_packet_buffer.frontend) - _len);
         }
      }
      else
         strlcpy_lit(ad_packet_buffer.frontend, "N/A",
            sizeof(ad_packet_buffer.frontend));

      strlcpy(ad_packet_buffer.core, sysinfo->library_name,
         sizeof(ad_packet_buffer.core));
      strlcpy(ad_packet_buffer.core_version, sysinfo->library_version,
         sizeof(ad_packet_buffer.core_version));

      strlcpy(ad_packet_buffer.retroarch_version, PACKAGE_VERSION,
         sizeof(ad_packet_buffer.retroarch_version));

      if (subsystem && subsystem->size > 0)
      {
         /* Build "name1|name2|name3" via offset tracking; the prior
          * strlcat-in-loop form re-scanned the buffer from the start
          * on every append, giving O(subsystems^2) total cost. */
         unsigned i;
         size_t   buf_len = 0;
         size_t   avail   = sizeof(ad_packet_buffer.content);

         ad_packet_buffer.content[0] = '\0';

         for (i = 0; i < subsystem->size && buf_len + 1 < avail; i++)
         {
            const char *base = path_basename(subsystem_path_at(subsystem, i));
            size_t      blen = strlen(base);

            if (i > 0)
               ad_packet_buffer.content[buf_len++] = '|';
            if (blen >= avail - buf_len)
               blen = avail - buf_len - 1;
            memcpy(ad_packet_buffer.content + buf_len, base, blen);
            buf_len += blen;
         }
         ad_packet_buffer.content[buf_len] = '\0';

         strlcpy(ad_packet_buffer.subsystem_name,
            path_get(RARCH_PATH_SUBSYSTEM),
            sizeof(ad_packet_buffer.subsystem_name));

         ad_packet_buffer.content_crc = 0;
      }
      else
      {
         const char *basename = path_basename(path_get(RARCH_PATH_BASENAME));

         strlcpy(ad_packet_buffer.content,
            (basename && *basename) ? basename : "N/A",
            sizeof(ad_packet_buffer.content));
         strlcpy_lit(ad_packet_buffer.subsystem_name, "N/A",
            sizeof(ad_packet_buffer.subsystem_name));

         ad_packet_buffer.content_crc = (int32_t)htonl(netplay_content_crc());
      }

      if (*settings->paths.netplay_password)
         has_password |= 1;
      if (*settings->paths.netplay_spectate_password)
         has_password |= 2;
      ad_packet_buffer.has_password = htonl(has_password);

      /* Send our response.
       *
       * Not addr_size: that still holds whatever recvfrom() reported
       * for the address as it arrived, but addr_6to4() may since have
       * rewritten a v4-mapped v6 source into a shorter AF_INET one in
       * place.  Linux tolerates the mismatch; Winsock is stricter about
       * namelen, and ipv4_is_lan_address() above has already
       * established the family. */
      sendto(net_st->lan_ad_server_fd,
         (char*)&ad_packet_buffer, sizeof(ad_packet_buffer), 0,
         (struct sockaddr*)&their_addr, sizeof(struct sockaddr_in));
   }

   return true;
}
#endif

#endif

void netplay_show_chat(netplay_t *netplay, const char *nick, const char *msg)
{
   char formatted_chat[NETPLAY_CHAT_MAX_SIZE];

   /* Truncate the message if necessary.
      Truncation here is intentional. */
#ifdef GEKKO
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif
   size_t _len = snprintf(formatted_chat, sizeof(formatted_chat), "%s: %s", nick, msg);
#ifdef GEKKO
#pragma GCC diagnostic pop
#endif

   netplay_log(NETPLAY_LOG_INFO, "[Netplay] %s\n", formatted_chat);

#ifdef HAVE_GFX_WIDGETS
   if (gfx_widgets_ready())
   {
      int i;
      struct netplay_chat *chat = &netplay->chat;

      /* Get rid of the oldest message, while moving the rest up. */
      for (i = ARRAY_SIZE(chat->messages) - 2; i >= 0; i--)
         memcpy(&chat->messages[i+1], &chat->messages[i],
            sizeof(*chat->messages));

      chat->messages[0].frames = NETPLAY_CHAT_FRAME_TIME;
      strlcpy(chat->messages[0].nick, nick, sizeof(chat->messages[0].nick));
      strlcpy(chat->messages[0].msg, msg, sizeof(chat->messages[0].msg));
   }
   else
#endif
      runloop_msg_queue_push(formatted_chat, _len, 1, NETPLAY_CHAT_FRAME_TIME, false,
         NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

#ifdef HAVE_MENU
static bool netplay_chat_check(netplay_t *netplay)
{
   /* Do nothing if we don't have a nickname. */
   if (!netplay || !*netplay->nick)
      return false;

   /* Do nothing if we are not playing. */
   if (   netplay->self_mode != NETPLAY_CONNECTION_PLAYING
       && netplay->self_mode != NETPLAY_CONNECTION_SLAVE)
      return false;

   /* If we are the server,
      check if someone is able to read us. */
   if ((netplay->flags & NETPLAY_FLAG_IS_SERVER))
   {
      size_t i;

      for (i = 0; i < netplay->connections_size; i++)
      {
         struct netplay_connection *connection = &netplay->connections[i];

         if (!(connection->flags & NETPLAY_CONN_FLAG_ACTIVE))
            continue;

         if (     (connection->mode == NETPLAY_CONNECTION_PLAYING)
               || (connection->mode == NETPLAY_CONNECTION_SLAVE))
         {
            REQUIRE_PROTOCOL_VERSION(connection, 6)
               return true;
         }
      }
   }
   /* Otherwise, just check whether our connection is active
      and the server is running protocol 6+. */
   else
   {
      if (netplay->connections[0].flags & NETPLAY_CONN_FLAG_ACTIVE)
      {
         REQUIRE_PROTOCOL_VERSION(&netplay->connections[0], 6)
            return true;
      }
   }

   return false;
}

static void netplay_send_chat(void *userdata, const char *line)
{
   char msg[NETPLAY_CHAT_MAX_SIZE];
   net_driver_state_t *net_st  = &networking_driver_st;
   netplay_t          *netplay = net_st->data;

   /* We perform the same checks,
      just in case something has changed. */
   if (    (line && *line)
         && netplay_chat_check(netplay))
   {
      /* Truncate line to NETPLAY_CHAT_MAX_SIZE. */
      strlcpy(msg, line, sizeof(msg));

      /* For servers, we need to relay it ourselves. */
      if ((netplay->flags & NETPLAY_FLAG_IS_SERVER))
      {
         netplay_relay_chat(netplay, netplay->nick, msg);
         netplay_show_chat(netplay, netplay->nick, msg);
      }
      /* For clients, we just send it to the server. */
      else
         netplay_send_raw_cmd(netplay, &netplay->connections[0],
            NETPLAY_CMD_PLAYER_CHAT, msg, strlen(msg));
         /* We don't flush. Chat is not time essential. */
   }

   menu_input_dialog_end();
   retroarch_menu_running_finished(false);
}
#endif

/**
 * netplay_input_chat
 *
 * Opens an input menu for sending netplay chat
 */
static void netplay_input_chat(netplay_t *netplay)
{
#ifdef HAVE_MENU
   if (netplay_chat_check(netplay))
   {
      menu_input_ctx_line_t chat_input = {0};

      retroarch_menu_running();

      chat_input.label         = msg_hash_to_str(MSG_NETPLAY_ENTER_CHAT);
      chat_input.label_setting = "no_setting";
      chat_input.cb            = netplay_send_chat;

      menu_input_dialog_start(&chat_input);
   }
#endif
}

/**
 * netplay_announce_nat_traversal
 *
 * Announce successful NAT traversal.
 */
static void netplay_announce_nat_traversal(netplay_t *netplay,
      uint16_t ext_port)
{
   net_driver_state_t *net_st = &networking_driver_st;

   /* Start announcing immediately. */
   netplay->next_announce = cpu_features_get_time_usec();

   if (net_st->nat_traversal_request.status == NAT_TRAVERSAL_STATUS_OPENED)
   {
      struct sockaddr_in *addr = &net_st->nat_traversal_request.request.addr;

      netplay->ext_tcp_port = ext_port;

      if (!ipv4_is_cgnat_address(addr) && !ipv4_is_lan_address(addr))
      {
         char msg[512];
         char host[256], port[6];
         size_t _len = strlcpy(msg, msg_hash_to_str(MSG_PUBLIC_ADDRESS), sizeof(msg));

         if (!getnameinfo_retro((struct sockaddr*)addr, sizeof(*addr),
               host, sizeof(host), port, sizeof(port),
               NI_NUMERICHOST | NI_NUMERICSERV))
            _len += snprintf(msg + _len, sizeof(msg) - _len, ": %s:%s", host, port);

         RARCH_LOG("[Netplay] %s\n", msg);
         runloop_msg_queue_push(msg, _len, 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
      else
      {
         const char *msg = msg_hash_to_str(MSG_PRIVATE_OR_SHARED_ADDRESS);
         RARCH_WARN("[Netplay] %s\n", msg);
         runloop_msg_queue_push(msg, strlen(msg), 1, 600, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
   }
   else
   {
      const char *msg = msg_hash_to_str(MSG_UPNP_FAILED);
      RARCH_ERR("[Netplay] %s\n", msg);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

/**
 * netplay_init_nat_traversal
 *
 * Initialize the NAT traversal library and try to open a port
 */
static void netplay_init_nat_traversal(netplay_t *netplay)
{
   net_driver_state_t *net_st = &networking_driver_st;

   task_push_netplay_nat_traversal(&net_st->nat_traversal_request,
      netplay->tcp_port);
}

static void netplay_deinit_nat_traversal(void)
{
   net_driver_state_t *net_st = &networking_driver_st;
   task_push_netplay_nat_close(&net_st->nat_traversal_request);
}

static size_t retrieve_client_count(netplay_t *netplay,
      unsigned *players, unsigned *spectators)
{
   size_t i, r = 0;

   for (i = 0; i < netplay->connections_size; i++)
   {
      struct netplay_connection *connection = &netplay->connections[i];

      /* We only want info from already connected clients. */
      if (     (connection->flags & NETPLAY_CONN_FLAG_ACTIVE)
            && (connection->mode >= NETPLAY_CONNECTION_CONNECTED))
      {
         r++;
         if (connection->mode == NETPLAY_CONNECTION_SPECTATING)
            (*spectators)++;
         else if (connection->mode == NETPLAY_CONNECTION_PLAYING
               || connection->mode == NETPLAY_CONNECTION_SLAVE)
            (*players)++;
      }
   }

   return r;
}

bool init_netplay_deferred(const char *server, unsigned port, const char *mitm_session)
{
   net_driver_state_t *net_st = &networking_driver_st;

   if ((!server || !*server) || !port)
   {
      net_st->flags &= ~NET_DRIVER_ST_FLAG_NETPLAY_CLIENT_DEFERRED;
      return false;
   }

   strlcpy(net_st->server_address_deferred, server,
      sizeof(net_st->server_address_deferred));
   net_st->server_port_deferred    = port;
   strlcpy(net_st->server_session_deferred, mitm_session,
      sizeof(net_st->server_session_deferred));
   net_st->flags |= NET_DRIVER_ST_FLAG_NETPLAY_CLIENT_DEFERRED;

   return true;
}

bool netplay_input_blocked(void)
{
   return input_driver_libretro_input_blocked();
}

void netplay_ended(void)
{
   deinit_netplay();
}

/* Netplay polling callbacks */

static void netplay_announce_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   char *buf, *buf_data;
   size_t remaining;
   http_transfer_data_t *data     = (http_transfer_data_t*)task_data;
   net_driver_state_t  *net_st    = &networking_driver_st;
   struct netplay_room *host_room = &net_st->host_room;
   bool first                     = !host_room->id;

   /* Abort if netplay is not initialized. */
   if (!net_st->data)
      return;

   net_st->data->next_announce =
      cpu_features_get_time_usec() + NETPLAY_ANNOUNCE_TIME;

   if (err || !data || !data->data || !data->len || data->status != 200)
   {
      RARCH_ERR("[Netplay] Failed to announce session to the lobby server.");
      return;
   }

   buf = (char*)malloc(data->len);
   if (!buf)
      return;
   memcpy(buf, data->data, data->len);

   buf_data  = buf;
   remaining = data->len;
   do
   {
      char *delim;
      char *key, *value;
      char *lnbreak = (char*)memchr(buf_data, '\n', remaining);
      if (!lnbreak)
         break;
      *lnbreak++ = '\0';

      delim   = (char*)strchr(buf_data, '=');
      if (delim)
      {
         *delim = '\0';
         key    = buf_data;
         value  = delim + 1;

         if ((key && *key) && (value && *value))
         {
            if (string_is_equal(key, "id"))
               host_room->id = (int)strtol(value, NULL, 10);
            else if (string_is_equal(key, "username"))
               strlcpy(host_room->nickname, value,
                  sizeof(host_room->nickname));
            else if (string_is_equal(key, "core_name"))
               strlcpy(host_room->corename, value,
                  sizeof(host_room->corename));
            else if (string_is_equal(key, "game_name"))
               strlcpy(host_room->gamename, value,
                  sizeof(host_room->gamename));
            else if (string_is_equal(key, "game_crc"))
               host_room->gamecrc = (int)strtoul(value, NULL, 16);
            else if (string_is_equal(key, "core_version"))
               strlcpy(host_room->coreversion, value,
                  sizeof(host_room->coreversion));
            else if (string_is_equal(key, "ip"))
               strlcpy(host_room->address, value, sizeof(host_room->address));
            else if (string_is_equal(key, "port"))
               host_room->port = (int)strtol(value, NULL, 10);
            else if (string_is_equal(key, "host_method"))
               host_room->host_method = (int)strtol(value, NULL, 10);
            else if (string_is_equal(key, "has_password"))
               host_room->has_password =
                     string_is_equal_case_insensitive(value, "true")
                  || string_is_equal(value, "1");
            else if (string_is_equal(key, "has_spectate_password"))
               host_room->has_spectate_password =
                     string_is_equal_case_insensitive(value, "true")
                  || string_is_equal(value, "1");
            else if (string_is_equal(key, "retroarch_version"))
               strlcpy(host_room->retroarch_version, value,
                  sizeof(host_room->retroarch_version));
            else if (string_is_equal(key, "frontend"))
               strlcpy(host_room->frontend, value,
                  sizeof(host_room->frontend));
            else if (string_is_equal(key, "subsystem_name"))
               strlcpy(host_room->subsystem_name, value,
                  sizeof(host_room->subsystem_name));
            else if (string_is_equal(key, "country"))
               strlcpy(host_room->country, value, sizeof(host_room->country));
            else if (string_is_equal(key, "connectable"))
               host_room->connectable =
                     string_is_equal_case_insensitive(value, "true")
                  || string_is_equal(value, "1");
         }
      }

      remaining -= (size_t)lnbreak - (size_t)buf_data;
      buf_data   = lnbreak;
   } while (remaining);

   free(buf);

   /* Warn only on the first announce. */
   if (!host_room->connectable && first)
   {
      const char *_msg = msg_hash_to_str(MSG_ROOM_NOT_CONNECTABLE);
      RARCH_WARN("[Netplay] %s\n", msg_hash_to_str(MSG_ROOM_NOT_CONNECTABLE));
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

#ifdef HAVE_PRESENCE
   {
      presence_userdata_t userdata;

      userdata.status = PRESENCE_NETPLAY_HOSTING;
      command_event(CMD_EVENT_PRESENCE_UPDATE, &userdata);
   }
#endif
}

static void netplay_announce(netplay_t *netplay)
{
   char buf[3584]; /* the request, estimated below */
   char frontend_architecture_tmp[24];
   const frontend_ctx_driver_t *frontend_drv;
   char *username                   = NULL;
   char *corename                   = NULL;
   char *coreversion                = NULL;
   char *gamename                   = NULL;
   char *subsystemname              = NULL;
   char *frontend_ident             = NULL;
   char *mitm_session               = NULL;
   char *mitm_custom_addr           = NULL;
   int mitm_custom_port             = 0;
   int is_mitm                      = 0;
   uint32_t content_crc             = 0;
   unsigned players                 = 0;
   unsigned spectators              = 0;
   net_driver_state_t *net_st       = &networking_driver_st;
   struct netplay_room *host_room   = &net_st->host_room;
   struct retro_system_info *system = &runloop_state_get_ptr()->system.info;
   const struct subsystem_paths *subsystem    = path_get_subsystem_list();
   settings_t *settings             = config_get_ptr();

   net_http_urlencode(&username, netplay->nick);

   strlcpy(buf, system->library_name, sizeof(host_room->corename));
   net_http_urlencode(&corename, buf);
   strlcpy(buf, system->library_version, sizeof(host_room->coreversion));
   net_http_urlencode(&coreversion, buf);

   if (subsystem && subsystem->size > 0)
   {
      /* Build "name1|name2|name3" via offset tracking; the prior
       * strlcat-in-loop form re-scanned the buffer from the start
       * on every append, giving O(subsystems^2) total cost. */
      unsigned i;
      size_t   buf_len = 0;
      size_t   avail   = sizeof(host_room->gamename);

      buf[0] = '\0';

      for (i = 0; i < subsystem->size && buf_len + 1 < avail; i++)
      {
         const char *base = path_basename(subsystem_path_at(subsystem, i));
         size_t      blen = strlen(base);

         if (i > 0)
            buf[buf_len++] = '|';
         if (blen >= avail - buf_len)
            blen = avail - buf_len - 1;
         memcpy(buf + buf_len, base, blen);
         buf_len += blen;
      }
      buf[buf_len] = '\0';

      net_http_urlencode(&gamename, buf);
      strlcpy(buf, path_get(RARCH_PATH_SUBSYSTEM),
         sizeof(host_room->subsystem_name));
      net_http_urlencode(&subsystemname, buf);
   }
   else
   {
      const char *basename = path_basename(path_get(RARCH_PATH_BASENAME));

      if (basename && *basename)
      {
         strlcpy(buf, basename, sizeof(host_room->gamename));
         net_http_urlencode(&gamename, buf);
      }
      else
         net_http_urlencode(&gamename, "N/A");

      net_http_urlencode(&subsystemname, "N/A");

      content_crc = netplay_content_crc();
   }

   frontend_drv =
      (const frontend_ctx_driver_t*)frontend_driver_get_cpu_architecture_str(
         frontend_architecture_tmp, sizeof(frontend_architecture_tmp));
   if (frontend_drv)
   {
      snprintf(buf, sizeof(host_room->frontend), "%s %s",
         frontend_drv->ident, frontend_architecture_tmp);
      net_http_urlencode(&frontend_ident, buf);
   }
   else
      net_http_urlencode(&frontend_ident, "N/A");

   if (*host_room->mitm_session)
   {
      is_mitm = 1;
      net_http_urlencode(&mitm_session, host_room->mitm_session);
   }
   else
      net_http_urlencode(&mitm_session, "");

   if (is_mitm && string_is_equal(host_room->mitm_handle, "custom"))
   {
      net_http_urlencode(&mitm_custom_addr, host_room->mitm_address);
      mitm_custom_port = host_room->mitm_port;
   }
   else
      net_http_urlencode(&mitm_custom_addr, "");

   /* Purely informational, should not be used to guess if a host is full. */
   retrieve_client_count(netplay, &players, &spectators);

   if (netplay->self_mode == NETPLAY_CONNECTION_SPECTATING)
      spectators++;
   if (netplay->self_mode == NETPLAY_CONNECTION_PLAYING
         || netplay->self_mode == NETPLAY_CONNECTION_SLAVE)
      players++;

   /* Estimated to a maximum of 3062 bytes. */
   snprintf(buf, sizeof(buf),
      "username=%s&"
      "core_name=%s&"
      "core_version=%s&"
      "game_name=%s&"
      "game_crc=%08lX&"
      "port=%d&"
      "mitm_server=%s&"
      "has_password=%d&"
      "has_spectate_password=%d&"
      "force_mitm=%d&"
      "retroarch_version=%s&"
      "frontend=%s&"
      "subsystem_name=%s&"
      "mitm_session=%s&"
      "mitm_custom_addr=%s&"
      "mitm_custom_port=%d&"
      "player_count=%d&"
      "spectator_count=%d",
      username,
      corename,
      coreversion,
      gamename,
      (unsigned long)content_crc,
      (int)netplay->ext_tcp_port,
      host_room->mitm_handle,
      (*settings->paths.netplay_password) ? 1 : 0,
      (*settings->paths.netplay_spectate_password) ? 1 : 0,
      is_mitm,
      PACKAGE_VERSION,
      frontend_ident,
      subsystemname,
      mitm_session,
      mitm_custom_addr,
      mitm_custom_port,
      players,
      spectators);

   if (task_push_http_post_transfer(FILE_PATH_LOBBY_LIBRETRO_URL "add", buf,
         true, NULL, netplay_announce_cb, NULL))
      /* Let the callback set the time for the next announce. */
      netplay->next_announce = -1;
   else
      netplay->next_announce =
         cpu_features_get_time_usec() + NETPLAY_ANNOUNCE_TIME;

   free(username);
   free(corename);
   free(coreversion);
   free(gamename);
   free(subsystemname);
   free(frontend_ident);
   free(mitm_session);
   free(mitm_custom_addr);
}

/* Cleared by netplay_mitm_query_cb on every path it can take, so
 * deferred host setup proceeds as soon as THIS query is answered.  The task
 * queue runs the callback of every task it retires, successful or
 * not, so there is no completion that leaves this set. */
static bool netplay_mitm_query_pending = false;

/* Incremented for every query issued, and again when one is
 * abandoned.  The callback carries the value it was issued with and
 * does nothing if it no longer matches.
 *
 * Without this a timed-out query is still in flight, and its
 * callback - which writes host_room->mitm_address and mitm_port
 * unconditionally - would land after the caller had already fallen
 * back to direct mode, publishing a tunnel address for a session
 * that is not tunnelled.  Giving up on a query without this guard
 * would trade a delay for silent corruption. */
static unsigned netplay_mitm_query_generation = 0;

/* The handle the outstanding query was issued for.
 *
 * A query can now be started before host setup runs, so by the time
 * netplay_mitm_query() is reached the answer may already be in hand
 * or on its way.  This is what lets it tell "already asked for this"
 * from "asked for something else", so a user who changes the relay
 * setting between the two points still gets the server they picked. */
static char netplay_mitm_query_handle[NAME_MAX_LENGTH] = {0};

static void netplay_mitm_query_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   char *buf, *buf_data;
   size_t remaining;
   http_transfer_data_t *data     = (http_transfer_data_t*)task_data;
   net_driver_state_t  *net_st    = &networking_driver_st;
   struct netplay_room *host_room = &net_st->host_room;

   if ((unsigned)(uintptr_t)user_data != netplay_mitm_query_generation)
      return;   /* superseded or abandoned; not ours to answer */

   netplay_mitm_query_pending     = false;

   if (err || !data || !data->data || !data->len || data->status != 200)
   {
      RARCH_ERR("[Netplay] Failed to query the lobby server for tunnel information.");
      return;
   }

   buf = (char*)malloc(data->len);
   if (!buf)
      return;
   memcpy(buf, data->data, data->len);

   buf_data  = buf;
   remaining = data->len;
   do
   {
      char *delim;
      char *key, *value;
      char *lnbreak = (char*)memchr(buf_data, '\n', remaining);
      if (!lnbreak)
         break;
      *lnbreak++ = '\0';

      delim   = (char*)strchr(buf_data, '=');
      if (delim)
      {
         *delim = '\0';
         key    = buf_data;
         value  = delim + 1;

         if ((key && *key) && (value && *value))
         {
            if (string_is_equal(key, "tunnel_addr"))
               strlcpy(host_room->mitm_address, value,
                  sizeof(host_room->mitm_address));
            else if (string_is_equal(key, "tunnel_port"))
               host_room->mitm_port = (int)strtol(value, NULL, 10);
         }
      }

      remaining -= (size_t)lnbreak - (size_t)buf_data;
      buf_data   = lnbreak;
   } while (remaining);

   free(buf);
}

/* Upper bound on the wait for tunnel information from the lobby
 * server, in microseconds.  Generous on purpose: timing out a query
 * that would have succeeded costs the user their hosted session,
 * while waiting a few seconds longer costs only patience. */
#define NETPLAY_MITM_QUERY_TIMEOUT (10 * 1000 * 1000)

/* The tunnel query, split into begin / is_ready / result.
 *
 * Split rather than moved: netplay_mitm_query() below still calls all
 * three back to back, so behaviour is exactly what it was.  The point
 * is that "ask" and "wait for the answer" are no longer welded
 * together, which is what a later change needs in order to start the
 * query when the user opens the host UI and have the answer waiting
 * by the time host setup runs.
 *
 * Returns false if the query could not be issued at all.  A custom
 * relay needs no query, so it fills the address in directly and
 * reports ready immediately. */
static bool netplay_mitm_query_begin(const char *handle)
{
   net_driver_state_t  *net_st    = &networking_driver_st;
   struct netplay_room *host_room = &net_st->host_room;

   if (!handle || !*handle)
      return false;

   strlcpy(netplay_mitm_query_handle, handle,
         sizeof(netplay_mitm_query_handle));

   /* We don't need to query,
      if we are using a custom relay server. */
   if (string_is_equal(handle, "custom"))
   {
      char addr[256];
      unsigned port             = 0;
      settings_t *settings      = config_get_ptr();
      const char *custom_server = settings->paths.netplay_custom_mitm_server;

      addr[0] = '\0';
      if (!netplay_decode_hostname(custom_server, addr, &port, NULL,
            sizeof(addr)))
         return false;
      if (!port)
         port = RARCH_DEFAULT_PORT;

      strlcpy(host_room->mitm_address, addr, sizeof(host_room->mitm_address));
      host_room->mitm_port = (int)port;

      /* Supersede anything still in flight.  A custom relay answers
       * synchronously, and the old code returned here without ever
       * consulting the pending flag - so an earlier query left
       * outstanding must not make this one wait, and its callback
       * must not later overwrite the address just set. */
      ++netplay_mitm_query_generation;
      netplay_mitm_query_pending = false;

      return true;
   }

   {
      char query[256];
      size_t _len = strlcpy(query, FILE_PATH_LOBBY_LIBRETRO_URL "tunnel?name=",
            sizeof(query));
      strlcpy(query + _len, handle, sizeof(query) - _len);
      netplay_mitm_query_pending = true;
      ++netplay_mitm_query_generation;

      if (!task_push_http_transfer(query, true, NULL,
            netplay_mitm_query_cb,
            (void*)(uintptr_t)netplay_mitm_query_generation))
      {
         netplay_mitm_query_pending = false;
         return false;
      }
   }

   return true;
}

/* Whether the answer has arrived.  A custom relay was answered
 * synchronously in begin(), so this is true straight away there. */
static bool netplay_mitm_query_ready(void)
{
   return !netplay_mitm_query_pending;
}

/* A failed or expired deferred query resumes hosting directly once. */
static bool netplay_mitm_query_gave_up = false;

/* What the query produced: an address and port, or nothing. */
static bool netplay_mitm_query_result(void)
{
   net_driver_state_t  *net_st    = &networking_driver_st;
   struct netplay_room *host_room = &net_st->host_room;

   return *host_room->mitm_address && host_room->mitm_port;
}

/* Whether an answer for @handle is already in hand or on its way,
 * so asking again would be a second round trip for the same thing.
 *
 * A prefetched query that came back EMPTY is deliberately not
 * reused: a transient lobby failure at prefetch time would otherwise
 * doom a hosted session that asking again would have got, which is a
 * worse trade than one extra request. */
static bool netplay_mitm_query_have(const char *handle)
{
   if (!handle || !*handle)
      return false;
   if (!string_is_equal(handle, netplay_mitm_query_handle))
      return false;

   return !netplay_mitm_query_ready() || netplay_mitm_query_result();
}

/* The tunnel address for host setup.  Never waits: host setup is
 * deferred until the query is answered (netplay_host_setup_defer), so
 * an answer that is not in hand here means the deferral gave up, or a
 * caller did not defer - both go direct. */
static bool netplay_mitm_query(const char *handle)
{
   if (netplay_mitm_query_gave_up)
   {
      netplay_mitm_query_gave_up = false;
      return false;
   }
   if (!netplay_mitm_query_have(handle))
      if (!netplay_mitm_query_begin(handle))
         return false;
   if (!netplay_mitm_query_ready())
   {
      RARCH_WARN("[Netplay] Tunnel information not in yet;"
            " hosting in direct mode.\n");
      ++netplay_mitm_query_generation;
      netplay_mitm_query_pending = false;
      return false;
   }
   return netplay_mitm_query_result();
}

/* ---- host setup deferred until the tunnel query is answered ----
 *
 * Hosting through a relay needs the relay's address, which the lobby
 * server hands out.  The query is started when the user commits to
 * hosting; if it is still out when host setup is reached, host setup
 * is put off to a main-thread task that checks each frame and runs it
 * - CMD_EVENT_NETPLAY_INIT again - once the answer is in, or goes
 * direct once NETPLAY_MITM_QUERY_TIMEOUT has passed.  The frame loop
 * keeps running meanwhile. */

typedef struct
{
   retro_time_t deadline;
} netplay_host_setup_t;

static void netplay_host_setup_handler(retro_task_t *task)
{
   netplay_host_setup_t *hs   = (netplay_host_setup_t*)task->state;
   net_driver_state_t *net_st = &networking_driver_st;

   /* Hosting was called off meanwhile: nothing to set up. */
   if (   !(net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_ENABLED)
       ||  (net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT)
       ||  (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   if (!netplay_mitm_query_ready())
   {
      if (cpu_features_get_time_usec() < hs->deadline)
         return;
      RARCH_WARN("[Netplay] Timed out waiting for tunnel information"
            " from the lobby server.\n");
      /* Bump the generation so the in-flight callback, which may
       * still arrive, does not write an address for a session that
       * has already fallen back to direct mode. */
      ++netplay_mitm_query_generation;
      netplay_mitm_query_pending = false;
      netplay_mitm_query_gave_up = true;
   }

   if (!netplay_mitm_query_result())
      netplay_mitm_query_gave_up = true;

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   command_event(CMD_EVENT_NETPLAY_INIT, NULL);
}

static void netplay_host_setup_cleanup(retro_task_t *task)
{
   free(task->state);
   task->state = NULL;
}

static bool netplay_host_setup_finder(retro_task_t *task, void *user_data)
{
   (void)user_data;
   return     task
          &&  task->handler == netplay_host_setup_handler
          && !(task_get_flags(task) & RETRO_TASK_FLG_FINISHED);
}

bool netplay_host_setup_pending(void)
{
   task_finder_data_t find;
   find.func     = netplay_host_setup_finder;
   find.userdata = NULL;
   return task_queue_find(&find);
}

bool netplay_host_setup_defer(void)
{
   settings_t *settings       = config_get_ptr();
   net_driver_state_t *net_st = &networking_driver_st;
   task_finder_data_t find;
   retro_task_t *task;
   netplay_host_setup_t *hs;
   const char *handle;

   if (   !(net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_ENABLED)
       ||  (net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT)
       ||  net_st->data
       ||  netplay_mitm_query_gave_up
       || !settings->bools.netplay_use_mitm_server)
      return false;

   handle = settings->arrays.netplay_mitm_server;
   if (!handle || !*handle)
      return false;
   if (!netplay_mitm_query_have(handle))
      if (!netplay_mitm_query_begin(handle))
         return false;
   if (netplay_mitm_query_ready())
      return false;           /* in hand: set up now */

   /* One deferral at a time; a second request joins the first. */
   find.func     = netplay_host_setup_finder;
   find.userdata = NULL;
   if (task_queue_find(&find))
      return true;

   if (!(task = task_init()))
      return false;
   if (!(hs = (netplay_host_setup_t*)calloc(1, sizeof(*hs))))
   {
      free(task);
      return false;
   }
   hs->deadline    = cpu_features_get_time_usec() + NETPLAY_MITM_QUERY_TIMEOUT;
   task->handler   = netplay_host_setup_handler;
   task->cleanup   = netplay_host_setup_cleanup;
   task->state     = hs;
   task->flags    |= RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE;
   if (!task_queue_push(task))
   {
      free(hs);
      free(task);
      return false;
   }
   RARCH_LOG("[Netplay] Waiting for tunnel information before hosting.\n");
   return true;
}

/* Start the tunnel query early.
 *
 * Called when the user commits to hosting, which is well before host
 * setup needs the address - and on the content-reload path, before
 * the content has even loaded.  The query runs during that time, so
 * by the time netplay_mitm_query() is reached the answer is usually
 * already there and its wait costs nothing.
 *
 * Best effort in the strictest sense: it changes nothing except when
 * the round trip happens.  If it fails, is skipped, or the user
 * changes relay servers afterwards, host setup issues the query
 * exactly as it did before. */
void netplay_mitm_query_prefetch(void)
{
   settings_t *settings = config_get_ptr();
   const char *handle;

   if (!settings || !settings->bools.netplay_use_mitm_server)
      return;

   handle = settings->arrays.netplay_mitm_server;

   if (!handle || !*handle)
      return;

   /* Already asked, and the answer is here or coming. */
   if (netplay_mitm_query_have(handle))
      return;

   netplay_mitm_query_begin(handle);
}

void deinit_netplay(void)
{
   net_driver_state_t *net_st  = &networking_driver_st;
   netplay_t          *netplay = net_st->data;

   if (netplay)
   {
#ifdef HAVE_BSV_MOVIE
      netplay_bsv_stop(netplay, "netplay disconnected");
#endif
      if ((netplay->flags & NETPLAY_FLAG_NAT_TRAVERSAL))
         netplay_deinit_nat_traversal();

      netplay_free(netplay);

#ifdef HAVE_NETPLAYDISCOVERY
      deinit_lan_ad_server_socket();
#ifdef HAVE_NETPLAYDISCOVERY_NSNET
      netplay_mdns_unpublish();
#endif
#endif

      net_st->data              = NULL;
      net_st->flags            &= ~(NET_DRIVER_ST_FLAG_NETPLAY_ENABLED
                                |   NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT);

#ifdef HAVE_MENU
      /* The runloop holds the core behind the menu again from the next
       * iteration; end its audio as the menu's open would have. */
      if (     (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
            && config_get_ptr()->bools.menu_pause_libretro)
         audio_driver_pause_fade(true);
#endif

#if HAVE_RUNAHEAD
      /* Reinitialize preemptive frames if we're disabling
       * netplay mid-session. Skip if the core isn't running:
       * deinit_netplay is also called from the full shutdown
       * chain (RARCH_CTL_MAIN_DEINIT at retroarch.c:8511) and
       * from the retroarch_main_init error: label, where the
       * subsequent CMD_EVENT_CORE_DEINIT will tear down
       * preempt frames anyway via preempt_deinit. Allocating
       * a fresh preempt frame buffer just to free it seconds
       * later is wasted work, and the synchronous retro_run
       * path inside preempt_init at runahead.c:1501 is a
       * surprising side effect to fire from within a deinit
       * chain. RUNLOOP_FLAG_CORE_RUNNING is cleared at the
       * top of CMD_EVENT_UNLOAD_CORE (retroarch.c:3749),
       * making it the right discriminator. */
      if (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING)
         preempt_init(runloop_state_get_ptr());
#endif

      if (net_st->core_netpacket_interface
            && net_st->core_netpacket_interface->stop)
         net_st->core_netpacket_interface->stop();
   }

   free(net_st->client_info);
   net_st->client_info       = NULL;
   net_st->client_info_count = 0;

   core_unset_netplay_callbacks();
}

bool init_netplay(const char *server, unsigned port, const char *mitm_session)
{
   netplay_t *netplay;
   struct retro_callbacks cbs     = {0};
   struct netplay_callbacks netplay_cbs;
   uint64_t serialization_quirks  = 0;
   uint32_t quirks                = 0;
   settings_t *settings           = config_get_ptr();
   net_driver_state_t *net_st     = &networking_driver_st;
   struct netplay_room *host_room = &net_st->host_room;
   const char *mitm               = NULL;
   enum netplay_modus modus       = NETPLAY_MODUS_INPUT_FRAME_SYNC;

   if (!(net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_ENABLED))
      return false;

#ifdef HAVE_NETPLAYDISCOVERY
   net_st->lan_ad_server_fd       = -1;
#endif

   serialization_quirks = core_serialization_quirks();

   if (net_st->core_netpacket_interface)
      modus = NETPLAY_MODUS_CORE_PACKET_INTERFACE;

   /* Rollback rewinds on savestates, so they must be deterministic;
    * lockstep loads one only to join or resync */
   if ((!(netplay_wants_lockstep(netplay_settings(), &netplay_retroarch_core)
            ? core_info_current_supports_savestate()
            : core_info_current_supports_netplay())
         || serialization_quirks & (RETRO_SERIALIZATION_QUIRK_INCOMPLETE
                                 | RETRO_SERIALIZATION_QUIRK_SINGLE_SESSION))
         && modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
   {
      const char *_msg = msg_hash_to_str(MSG_NETPLAY_UNSUPPORTED);
      RARCH_ERR("[Netplay] %s\n", msg_hash_to_str(MSG_NETPLAY_UNSUPPORTED));
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      goto failure;
   }

#ifdef HAVE_BSV_MOVIE
   if (modus == NETPLAY_MODUS_INPUT_FRAME_SYNC
         && input_driver_bsv_stop_recording())
      RARCH_WARN("[Replay] Stopped local recording before netplay synchronization.\n");
#endif
   core_set_default_callbacks(&cbs);
   if (!core_set_netplay_callbacks())
      goto failure;
   netplay_cbs.frame_cb        = cbs.frame_cb;
   netplay_cbs.sample_cb       = cbs.sample_cb;
   netplay_cbs.sample_batch_cb = cbs.sample_batch_cb;
   netplay_cbs.state_cb        = cbs.state_cb;
   netplay_cbs.poll_cb         = cbs.poll_cb;

   /* Map the core's quirks to our quirks. A core that sends packets of its
    * own is never asked for a state, so there is none to wait for: waiting
    * would leave the socket buffers without room for one packet. */
   if (     (serialization_quirks & RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE)
         && modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
      quirks |= NETPLAY_QUIRK_INITIALIZATION;
   if (serialization_quirks & RETRO_SERIALIZATION_QUIRK_ENDIAN_DEPENDENT)
      quirks |= NETPLAY_QUIRK_ENDIAN_DEPENDENT;
   if (serialization_quirks & RETRO_SERIALIZATION_QUIRK_PLATFORM_DEPENDENT)
      quirks |= NETPLAY_QUIRK_PLATFORM_DEPENDENT;

   if (!(net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT))
   {
      /* A tunnel address already answered for this relay lives in the
       * room, which is reset here: carry it across, or the query would
       * be asked again - and waited for - with the answer in hand. */
      char mitm_address[sizeof(host_room->mitm_address)];
      int  mitm_port = 0;
      mitm_address[0] = '\0';
      if (   netplay_mitm_query_ready()
          && settings->bools.netplay_use_mitm_server
          && string_is_equal(settings->arrays.netplay_mitm_server,
                netplay_mitm_query_handle))
      {
         strlcpy(mitm_address, host_room->mitm_address, sizeof(mitm_address));
         mitm_port = host_room->mitm_port;
      }

      memset(host_room, 0, sizeof(*host_room));
      host_room->connectable = true;
      strlcpy(host_room->mitm_address, mitm_address,
            sizeof(host_room->mitm_address));
      host_room->mitm_port = mitm_port;

      server = NULL;

      if (settings->bools.netplay_use_mitm_server)
      {
         const char *mitm_handle = settings->arrays.netplay_mitm_server;

         if (netplay_mitm_query(mitm_handle))
         {
            /* We want to cache the MITM server handle in order to
               prevent sending the wrong one to the lobby server if
               we change its config mid-session. */
            strlcpy(host_room->mitm_handle, mitm_handle,
               sizeof(host_room->mitm_handle));

            mitm = host_room->mitm_address;
            port = host_room->mitm_port;
         }
         else
            RARCH_WARN("[Netplay] Failed to get tunnel information. Switching to direct mode.\n");
      }

      if (!port)
         port = RARCH_DEFAULT_PORT;
   }
   else
   {
      if (net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_CLIENT_DEFERRED)
      {
         server       = net_st->server_address_deferred;
         port         = net_st->server_port_deferred;
         mitm_session = net_st->server_session_deferred;
      }
   }

   net_st->flags &= ~NET_DRIVER_ST_FLAG_NETPLAY_CLIENT_DEFERRED;
   netplay        = netplay_new(
      server, mitm, port, mitm_session,
      settings->ints.netplay_check_frames,
      &netplay_cbs,
      &netplay_retroarch_core,
      settings->bools.netplay_nat_traversal,
#ifdef HAVE_DISCORD
      !string_is_empty(discord_get_own_username()) ? discord_get_own_username()
      :
#endif
      settings->paths.username,
      quirks, modus);
   if (!netplay)
      goto failure;

   net_st->data = netplay;

   if ((netplay->flags & NETPLAY_FLAG_IS_SERVER))
   {
      const char *_msg;
      if (mitm)
      {
         int  flen = 0;
         char *buf = base64(netplay->mitm_session_id.unique,
            sizeof(netplay->mitm_session_id.unique), &flen);

         if (!buf)
            goto failure;
         strlcpy(host_room->mitm_session, buf,
            sizeof(host_room->mitm_session));
         free(buf);
      }

      if ((netplay->flags & NETPLAY_FLAG_NAT_TRAVERSAL))
         /* If performing NAT traversal,
            start announcing after it's done. */
         netplay_init_nat_traversal(netplay);
      else
         /* Start announcing after NETPLAY_ANNOUNCE_AFTER. */
         netplay->next_announce =
            cpu_features_get_time_usec() + NETPLAY_ANNOUNCE_AFTER;

      _msg = msg_hash_to_str(MSG_WAITING_FOR_CLIENT);
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

      netplay->self_mode = NETPLAY_CONNECTION_SPECTATING;
      if (!settings->bools.netplay_start_as_spectator)
         netplay_toggle_play_spectate(netplay);
   }
   else
   {
      /* Start our handshake */
      if (!netplay_handshake_init_send(netplay, &netplay->connections[0],
            LOW_NETPLAY_PROTOCOL_VERSION))
         goto failure;

      netplay->connections[0].mode = NETPLAY_CONNECTION_INIT;
      netplay->self_mode           = NETPLAY_CONNECTION_INIT;
   }

   /* Tell a core that uses the netpacket interface that the host is ready */
   if ((netplay->flags & NETPLAY_FLAG_IS_SERVER) && net_st->core_netpacket_interface &&
         net_st->core_netpacket_interface->start)
      net_st->core_netpacket_interface->start(0,
            netplay_netpacket_send_cb, netplay_netpacket_poll_receive_cb);

#ifdef HAVE_MENU
   /* The core runs behind the menu while netplay forbids pausing; bring
    * its audio back as the menu's close would. */
   if (     (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         && settings->bools.menu_pause_libretro
         && !netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL))
      audio_driver_pause_fade(false);
#endif

   return true;

failure:
   net_st->flags &= ~(NET_DRIVER_ST_FLAG_NETPLAY_ENABLED
                    | NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT
                    | NET_DRIVER_ST_FLAG_NETPLAY_CLIENT_DEFERRED);
   deinit_netplay();

   {
      const char *_msg = msg_hash_to_str(MSG_NETPLAY_FAILED);
      RARCH_ERR("[Netplay] %s\n", _msg);
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   return false;
}

bool netplay_is_spectating(void)
{
   /* helper function to check the spectating flag without being blocked by the netplay_driver_ctl guard */
   net_driver_state_t* net_st = &networking_driver_st;
   netplay_t* netplay = net_st->data;
   return (netplay && (netplay->self_mode == NETPLAY_CONNECTION_SPECTATING));
}

void netplay_force_send_savestate(void)
{
   net_driver_state_t* net_st = &networking_driver_st;
   netplay_t* netplay = net_st->data;

   /* Don't sync state when the core packet interface is active where clients
      run fully independent without the full state being synchronized. */
   if (netplay && (netplay->flags & NETPLAY_FLAG_IS_SERVER)
         && netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
      netplay->flags |= NETPLAY_FLAG_FORCE_SEND_SAVESTATE;
}

bool netplay_reinit_serialization(void)
{
   net_driver_state_t* net_st = &networking_driver_st;
   netplay_t* netplay = net_st->data;

   if (!netplay)
      return true;

   netplay->state_size = 0;

   /* netplay_init_serialization rebuilds the delta states and zbuffer, but
    * nothing else, so we have to free them directly */
   netplay_free_states(netplay);

   if (netplay->zbuffer)
   {
      free(netplay->zbuffer);
      netplay->zbuffer = NULL;
   }

   return netplay_init_serialization(netplay);
}

/* A host answers LAN discovery and keeps its lobby entry current. The
 * engine's pre-frame step did this before it moved here. */
static void netplay_retroarch_host_services(netplay_t *netplay)
{
   settings_t *settings = config_get_ptr();

/* Vita can't bind to our discovery port;
   do not try to answer discovery queries there. */
#if defined(HAVE_NETPLAYDISCOVERY) && !defined(VITA)
   if (!netplay->mitm_handler)
   {
      net_driver_state_t *net_st = &networking_driver_st;

      /* Advertise our server */
      if (net_st->lan_ad_server_fd >= 0 || init_lan_ad_server_socket())
         netplay_lan_ad_server(netplay);
   }
#endif

   if (settings->bools.netplay_public_announce &&
         netplay->next_announce != -1)
   {
      if (cpu_features_get_time_usec() >= netplay->next_announce)
         netplay_announce(netplay);
   }
}

#ifdef HAVE_MENU
static void netplay_retroarch_password_entered(void *userdata,
      const char *line)
{
   netplay_t *netplay = networking_driver_st.data;

   if (!netplay)
      return;

   netplay_send_password(netplay, line);

   menu_input_dialog_end();
   retroarch_menu_running_finished(false);
}
#endif

unsigned netplay_input_device(unsigned port)
{
   return input_config_get_device(port);
}

/* The server wants a password: ask for it in the menu.  Without a menu
 * the handshake goes on without one. */
bool netplay_request_password(netplay_t *netplay)
{
#ifdef HAVE_MENU
   menu_input_ctx_line_t line = {0};
   (void)netplay;
   retroarch_menu_running();
   line.label         = msg_hash_to_str(MSG_NETPLAY_ENTER_PASSWORD);
   line.label_setting = "no_setting";
   line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_PASSWORD;
   line.cb            = netplay_retroarch_password_entered;
   if (!menu_input_dialog_start(&line))
      return false;
#else
   (void)netplay;
#endif
   return true;
}

/**
 * netplay_driver_ctl
 *
 * Frontend access to Netplay functionality
 */
bool netplay_driver_ctl(enum rarch_netplay_ctl_state state, void *data)
{
   static bool guard          = false;
   net_driver_state_t *net_st = &networking_driver_st;
   netplay_t *netplay         = net_st->data;
   bool ret                   = true;

   if (guard)
      return true;

   guard                      = true;

   switch (state)
   {
      case RARCH_NETPLAY_CTL_ENABLE_SERVER:
         if (netplay)
         {
            ret = false;
            break;
         }
         net_st->flags       |=  NET_DRIVER_ST_FLAG_NETPLAY_ENABLED;
         net_st->flags       &= ~NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT;
         break;

      case RARCH_NETPLAY_CTL_ENABLE_CLIENT:
         if (netplay)
         {
            ret               = false;
            break;
         }
         net_st->flags       |= NET_DRIVER_ST_FLAG_NETPLAY_ENABLED
                              | NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT;
         break;

      case RARCH_NETPLAY_CTL_DISABLE:
         if (netplay)
         {
            ret               = false;
            break;
         }
         net_st->flags       &= ~NET_DRIVER_ST_FLAG_NETPLAY_ENABLED;
#ifdef HAVE_PRESENCE
         {
            presence_userdata_t userdata;
            userdata.status   = PRESENCE_NETPLAY_NETPLAY_STOPPED;
            command_event(CMD_EVENT_PRESENCE_UPDATE, &userdata);
         }
#endif
         break;

#ifndef HAVE_DYNAMIC
      case RARCH_NETPLAY_CTL_ADD_FORK_ARG:
         if (data && net_st->fork_args.size < sizeof(net_st->fork_args.args))
         {
            size_t new_size   = strlcpy(
               net_st->fork_args.args + net_st->fork_args.size,
               (const char*)data,
               sizeof(net_st->fork_args.args) - net_st->fork_args.size);
            new_size         += 1; /* NULL terminator */
            new_size         += net_st->fork_args.size;
            if (new_size > sizeof(net_st->fork_args.args))
            {
               ret            = false;
               break;
            }
            net_st->fork_args.size = new_size;
         }
         else
            ret               = false;
         break;

      case RARCH_NETPLAY_CTL_GET_FORK_ARGS:
         if (data && net_st->fork_args.size)
         {
            size_t offset     = 0;
            char  *args       = net_st->fork_args.args;
            size_t args_sz    = net_st->fork_args.size;
            char **args_cur   = (char**)data;
            char **args_end   = &args_cur[NETPLAY_FORK_MAX_ARGS - 1];
            for (; offset < args_sz && args_cur != args_end; args_cur++)
            {
               *args_cur      = args + offset;
               offset        += strlen(*args_cur) + 1;
            }
            /* Ensure that the final entry is NULL. */
            *args_cur         = NULL;
         }
         else
            ret               = false;
         break;

      case RARCH_NETPLAY_CTL_CLEAR_FORK_ARGS:
         net_st->fork_args.size  = 0;
         *net_st->fork_args.args = '\0';
         break;
#endif

      case RARCH_NETPLAY_CTL_REFRESH_CLIENT_INFO:
         if (!netplay || !(netplay->flags & NETPLAY_FLAG_IS_SERVER))
         {
            ret = false;
            break;
         }
         if (!net_st->client_info)
         {
            net_st->client_info = (netplay_client_info_t*)calloc(
               MAX_CLIENTS - 1, sizeof(*net_st->client_info));
            if (!net_st->client_info)
            {
               ret = false;
               break;
            }
         }
         net_st->client_info_count = retrieve_client_info(netplay,
            net_st->client_info);
         break;

      case RARCH_NETPLAY_CTL_IS_ENABLED:
         ret = ((net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_ENABLED) > 0);
         break;

      case RARCH_NETPLAY_CTL_GET_SELF_CLIENT_NUM:
         if (data && netplay)
         {
            *(uint32_t*)data = netplay->self_client_num;
            ret = true;
         }
         else
            ret = false;
         break;

      case RARCH_NETPLAY_CTL_IS_DATA_INITED:
         ret = (netplay != NULL);
         break;

      case RARCH_NETPLAY_CTL_IS_REPLAYING:
         ret = (netplay && (netplay->flags & NETPLAY_FLAG_IS_REPLAY));
         break;

      case RARCH_NETPLAY_CTL_IS_SERVER:
         ret =   (net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_ENABLED)
            && (!(net_st->flags & NET_DRIVER_ST_FLAG_NETPLAY_IS_CLIENT));
         break;

      case RARCH_NETPLAY_CTL_IS_CONNECTED:
         ret = (     netplay
               && (!(netplay->flags & NETPLAY_FLAG_IS_SERVER))
               &&   (netplay->self_mode >= NETPLAY_CONNECTION_CONNECTED));
         break;

      case RARCH_NETPLAY_CTL_IS_SPECTATING:
         ret = (   netplay
               && (netplay->self_mode == NETPLAY_CONNECTION_SPECTATING));
         break;

      case RARCH_NETPLAY_CTL_IS_PLAYING:
         ret = (   netplay
               && (netplay->self_mode == NETPLAY_CONNECTION_PLAYING
               ||  netplay->self_mode == NETPLAY_CONNECTION_SLAVE));
         break;

      case RARCH_NETPLAY_CTL_POST_FRAME:
         if (netplay)
            netplay_post_frame(netplay);
         break;

      case RARCH_NETPLAY_CTL_PRE_FRAME:
         if (netplay)
         {
            ret = netplay_pre_frame(netplay);
            /* The session may have ended */
            if (     net_st->data == netplay
                  && (netplay->flags & NETPLAY_FLAG_IS_SERVER))
               netplay_retroarch_host_services(netplay);
         }
         break;

      case RARCH_NETPLAY_CTL_GAME_WATCH:
         if (netplay && netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
            netplay_toggle_play_spectate(netplay);
         else
            ret = false;
         break;

      case RARCH_NETPLAY_CTL_PLAYER_CHAT:
         if (netplay)
            netplay_input_chat(netplay);
         else
            ret = false;
         break;

      case RARCH_NETPLAY_CTL_ALLOW_PAUSE:
         ret = (!netplay || ((netplay->flags & NETPLAY_FLAG_ALLOW_PAUSING) &&
                  (netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE ||
                     !netplay_have_any_active_connection(netplay))));
         break;

      case RARCH_NETPLAY_CTL_PAUSE:
         if (netplay && !(netplay->flags & NETPLAY_FLAG_LOCAL_PAUSED))
            netplay_frontend_paused(netplay, true);

         if (netplay && netplay->modus == NETPLAY_MODUS_CORE_PACKET_INTERFACE)
         {
            /* handle new connections while paused, unpause on connect */
            if (!netplay_sync_pre_frame(netplay))
               netplay_disconnect(netplay);
            else if (netplay_have_any_active_connection(netplay))
               command_event(CMD_EVENT_UNPAUSE, NULL);
         }
         break;

      case RARCH_NETPLAY_CTL_UNPAUSE:
         if (netplay && (netplay->flags & NETPLAY_FLAG_LOCAL_PAUSED))
            netplay_frontend_paused(netplay, false);
         break;

      case RARCH_NETPLAY_CTL_LOAD_SAVESTATE:
         if (netplay && netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
         {
            const retro_ctx_serialize_info_t *info =
               (const retro_ctx_serialize_info_t*)data;
            netplay_serial_info_t state;

            if (info)
            {
               state.data_const = info->data_const;
               state.data       = info->data;
               state.size       = info->size;
            }
            netplay_load_savestate(netplay, info ? &state : NULL, true);
         }
         break;

      case RARCH_NETPLAY_CTL_RESET:
         if (netplay && netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
            netplay_core_reset(netplay);
         break;

      case RARCH_NETPLAY_CTL_DISCONNECT:
         if (netplay)
            netplay_disconnect(netplay);
         else
            ret = false;
         break;

      case RARCH_NETPLAY_CTL_FINISHED_NAT_TRAVERSAL:
         if (netplay)
            netplay_announce_nat_traversal(netplay, (uintptr_t)data);
         break;

      case RARCH_NETPLAY_CTL_DESYNC_PUSH:
         if (netplay)
         {
            if (netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE)
               netplay->desync++;
            else if (netplay_have_any_active_connection(netplay))
               ret = false;
         }
         break;

      case RARCH_NETPLAY_CTL_DESYNC_POP:
         if (netplay && netplay->desync)
         {
            if (!(--netplay->desync))
               netplay_load_savestate(netplay, NULL, true);
         }
         break;

      case RARCH_NETPLAY_CTL_KICK_CLIENT:
         /* Only the server should be able to kick others. */
         if (netplay && (netplay->flags & NETPLAY_FLAG_IS_SERVER))
         {
            netplay_client_info_t *client = (netplay_client_info_t*)data;
            if (!client)
            {
               ret = false;
               break;
            }
            if (client->id >= 0 && *client->name)
               ret = kick_client_by_id_and_name(netplay,
                  client->id, client->name, false);
            else if (client->id >= 0)
               ret = kick_client_by_id(netplay, client->id, false);
            else if (*client->name)
               ret = kick_client_by_name(netplay, client->name, false);
            else
               ret = false;
         }
         else
            ret = false;
         break;

      case RARCH_NETPLAY_CTL_BAN_CLIENT:
         /* Only the server should be able to ban others. */
         if (netplay && (netplay->flags & NETPLAY_FLAG_IS_SERVER))
         {
            netplay_client_info_t *client = (netplay_client_info_t*)data;
            if (!client)
            {
               ret = false;
               break;
            }
            if (client->id >= 0 && *client->name)
               ret = kick_client_by_id_and_name(netplay,
                  client->id, client->name, true);
            else if (client->id >= 0)
               ret = kick_client_by_id(netplay, client->id, true);
            else if (*client->name)
               ret = kick_client_by_name(netplay, client->name, true);
            else
               ret = false;
         }
         else
            ret = false;
         break;

      case RARCH_NETPLAY_CTL_SET_CORE_PACKET_INTERFACE:
         if (!net_st->core_netpacket_interface && data && netplay)
         {
            /* it's too late to enable the interface */
            ret = false;
            break;
         }

         if (net_st->core_netpacket_interface)
         {
            if (data && !memcmp(net_st->core_netpacket_interface,
                  data, sizeof(*net_st->core_netpacket_interface)))
               break; /* interface is not modified */

            free(net_st->core_netpacket_interface);
            net_st->core_netpacket_interface = NULL;
         }

         if (data)
         {
            /* copy passed interface to local state */
            net_st->core_netpacket_interface = (struct retro_netpacket_callback*)
               malloc(sizeof(*net_st->core_netpacket_interface));
            /* NULL-check: the struct-assign on the next line
             * NULL-derefs on OOM.  On failure skip the copy and
             * the path-redirect; USE_CORE_PACKET_INTERFACE
             * (line ~9782) correctly reports 'not available'
             * when the pointer is NULL. */
            if (!net_st->core_netpacket_interface)
               break;
            *net_st->core_netpacket_interface = *(struct retro_netpacket_callback*)data;
            /* reset savefile dir as core_netpacket_interface affects it */
            runloop_path_set_redirect(config_get_ptr(),
               dir_get_ptr(RARCH_DIR_SAVEFILE),
               dir_get_ptr(RARCH_DIR_SAVESTATE));
         }
         break;

      case RARCH_NETPLAY_CTL_USE_CORE_PACKET_INTERFACE:
         ret = (net_st->core_netpacket_interface != NULL);
         break;

      case RARCH_NETPLAY_CTL_USE_LOCKSTEP:
         ret =     !net_st->core_netpacket_interface
               &&  (content_get_flags() & CONTENT_ST_FLAG_IS_INITED)
               &&  netplay_wants_lockstep(netplay_settings(), &netplay_retroarch_core);
         break;

      case RARCH_NETPLAY_CTL_ALLOW_TIMESKIP:
         ret = (!netplay
                  || netplay->modus != NETPLAY_MODUS_CORE_PACKET_INTERFACE
                  || !netplay_have_any_active_connection(netplay));
         break;

      case RARCH_NETPLAY_CTL_NONE:
      default:
         ret = false;
         break;
   }
   guard = false;

   return ret;
}

/* Netplay Utils */

bool netplay_compatible_version(const char *version)
{
   static const uint64_t min_version = 0x0001000900010000ULL; /* 1.9.1 */
   size_t   version_parts            = 0;
   uint64_t version_value            = 0;
   char     *version_end             = NULL;
   bool     loop                     = true;

   /* Convert the version string to an integer first. */
   do
   {
      uint16_t version_part = (uint16_t)strtoul(version, &version_end, 10);

      if (version_end == version) /* Nothing to convert */
         return false;

      switch (*version_end)
      {
         case '\0': /* End of version string */
            loop = false;
            break;
         case '.':
            version = (const char*)version_end + 1;
            break;
         default: /* Invalid version string */
            return false;
      }

      /* We only want enough bits as to fit into version_value. */
      if (version_parts++ < (sizeof(version_value) / sizeof(version_part)))
         version_value |= (uint64_t)version_part <<
            ((sizeof(version_value) << 3) -
               ((sizeof(version_part) << 3) * version_parts));
   } while (loop);

   return version_value >= min_version;
}

bool netplay_decode_hostname(const char *hostname,
      char *address, unsigned *port, char *session, size_t len)
{
   unsigned field;
   const char *cursor = hostname;
   if (!cursor || !*cursor)
      return false;

   /* Empty fields are skipped, and fields after the session are ignored. */
   for (field = 0; field < 3; field++)
   {
      const char *start;
      size_t size;
      while (*cursor == '|')
         cursor++;
      if (!*cursor)
         break;
      start = cursor;
      while (*cursor && *cursor != '|')
         cursor++;
      size = cursor - start;
      if (*cursor)
         cursor++;

      if (field == 1)
      {
         if (port)
         {
            unsigned long value = strtoul(start, NULL, 10);
            if (value && value <= 65535)
               *port = (unsigned)value;
         }
      }
      else
      {
         char *out = field ? session : address;
         if (out && len)
         {
            if (size >= len)
               size = len - 1;
            memmove(out, start, size);
            out[size] = '\0';
         }
      }
   }
   return true;
}

/* Netplay Widgets */

#ifdef HAVE_GFX_WIDGETS
static void gfx_widget_netplay_chat_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path, bool is_threaded)
{
   size_t i;
   net_driver_state_t         *net_st      = &networking_driver_st;
   netplay_t                  *netplay     = net_st->data;
   struct netplay_chat_buffer *chat_buffer = &net_st->chat_buffer;

   if (netplay)
   {
      struct netplay_chat *chat     = &netplay->chat;
      settings_t          *settings = config_get_ptr();
#ifdef HAVE_MENU
      bool menu_open                = menu_state_get_ptr()->flags &
         MENU_ST_FLAG_ALIVE;
#endif
      bool fade_chat                = settings->bools.netplay_fade_chat;

      /* Move the messages to a thread-safe buffer
         before drawing them. */
      chat_buffer->color_name       =
         (uint32_t)settings->uints.netplay_chat_color_name << 8;
      chat_buffer->color_msg        =
         (uint32_t)settings->uints.netplay_chat_color_msg << 8;

      for (i = 0; i < ARRAY_SIZE(chat->messages); i++)
      {
         uint32_t *frames = &chat->messages[i].frames;
         uint8_t  *alpha  = &chat_buffer->messages[i].alpha;

#ifdef HAVE_MENU
         /* Don't show chat while in the menu. */
         if (menu_open)
         {
            *alpha = 0;
            continue;
         }
#endif

         /* If we are not fading, set alpha to max. */
         if (!fade_chat)
            *alpha = 0xFF;
         else if (*frames)
         {
            float alpha_percent = (float)*frames /
               (float)NETPLAY_CHAT_FRAME_TIME;

            *alpha = (uint8_t)float_max(alpha_percent * 255.0f, 1.0f);
            (*frames)--;
         }
         else
         {
            *alpha = 0;
            continue;
         }

         memcpy(chat_buffer->messages[i].nick, chat->messages[i].nick,
            sizeof(chat_buffer->messages[i].nick));
         memcpy(chat_buffer->messages[i].msg, chat->messages[i].msg,
            sizeof(chat_buffer->messages[i].msg));
      }
   }
   /* If we are not in netplay, do nothing. */
   else
   {
      for (i = 0; i < ARRAY_SIZE(chat_buffer->messages); i++)
         chat_buffer->messages[i].alpha = 0;
   }
}

static void gfx_widget_netplay_chat_frame(void *data, void *userdata)
{
   size_t i;
   char formatted_nick[NETPLAY_CHAT_MAX_SIZE];
   char formatted_msg[NETPLAY_CHAT_MAX_SIZE];
   int  formatted_nick_width;
   video_frame_info_t         *video_info   = (video_frame_info_t*)data;
   dispgfx_widget_t           *p_dispwidget = (dispgfx_widget_t*)userdata;
   net_driver_state_t         *net_st       = &networking_driver_st;
   struct netplay_chat_buffer *chat_buffer  = &net_st->chat_buffer;
   gfx_widget_font_data_t     *font         =
      &p_dispwidget->gfx_widget_fonts.regular;
   int line_height                          =
      font->line_height + p_dispwidget->simple_widget_padding / 3.0f;
   unsigned video_width                     = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height                    = VIDEO_SCALE_H(video_info->dims);
   int height                               = video_height - line_height;
   uint32_t color_name                      = chat_buffer->color_name;
   uint32_t color_msg                       = chat_buffer->color_msg;

   for (i = 0; i < ARRAY_SIZE(chat_buffer->messages); i++)
   {
      size_t formatted_nick_len;
      uint8_t    alpha = chat_buffer->messages[i].alpha;
      const char *nick = chat_buffer->messages[i].nick;
      const char *msg  = chat_buffer->messages[i].msg;

      if (!alpha || (!nick || !*nick) || (!msg || !*msg))
         continue;

      /* Truncate the message, if necessary. */
      formatted_nick_len = (size_t)snprintf(
            formatted_nick, sizeof(formatted_nick),
            "%s: ", nick);
      strlcpy(formatted_msg, msg, sizeof(formatted_msg)
            - formatted_nick_len);
      formatted_nick_width = font_driver_get_message_width(
         font->font, formatted_nick, formatted_nick_len, 1.0f);

      /* Draw the nickname first. */
      gfx_widgets_draw_text(
         font,
         formatted_nick,
         p_dispwidget->simple_widget_padding,
         height,
         VIDEO_SCALE_PACK(video_width, video_height),
         color_name | (uint32_t)alpha,
         TEXT_ALIGN_LEFT,
         true);
      /* Now draw the message. */
      gfx_widgets_draw_text(
         font,
         formatted_msg,
         p_dispwidget->simple_widget_padding + formatted_nick_width,
         height,
         VIDEO_SCALE_PACK(video_width, video_height),
         color_msg | (uint32_t)alpha,
         TEXT_ALIGN_LEFT,
         true);

      /* Move up */
      height -= line_height;
   }
}

static void gfx_widget_netplay_ping_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path, bool is_threaded)
{
   net_driver_state_t *net_st   = &networking_driver_st;
   netplay_t          *netplay  = net_st->data;
   settings_t         *settings = config_get_ptr();
#ifdef HAVE_MENU
   /* What the frame this iterate belongs to was built with: the menu's
    * own flags are a read-modify-write on the main thread, and this
    * runs on the thread that draws. */
   bool menu_open               = dispwidget_get_ptr()->frame_menu_st_flags &
      MENU_ST_FLAG_ALIVE;
#endif
   bool show_ping               = settings->bools.netplay_ping_show;

   if (!netplay || !show_ping)
   {
      net_st->latest_ping       = -1;
      return;
   }

   /* Don't show the ping counter while in the menu. */
#ifdef HAVE_MENU
   if (menu_open)
   {
      net_st->latest_ping       = -1;
      return;
   }
#endif

   if (!(netplay->flags & NETPLAY_FLAG_IS_SERVER) &&
         netplay->self_mode >= NETPLAY_CONNECTION_CONNECTED)
      net_st->latest_ping       = netplay->connections[0].ping;
   else
      net_st->latest_ping       = -1;
}

static void gfx_widget_netplay_ping_frame(void *data, void *userdata)
{
   net_driver_state_t *net_st = &networking_driver_st;
   int ping                   = net_st->latest_ping;

   if (ping >= 0)
   {
      char ping_str[16];
      size_t ping_len;
      int ping_width, total_width;
      video_frame_info_t     *video_info   = (video_frame_info_t*)data;
      dispgfx_widget_t       *p_dispwidget = (dispgfx_widget_t*)userdata;
      gfx_display_t          *p_disp       =
         (gfx_display_t*)video_info->disp_userdata;
      gfx_widget_font_data_t *font         =
         &p_dispwidget->gfx_widget_fonts.regular;
      unsigned video_width                 = VIDEO_SCALE_W(video_info->dims);
      unsigned video_height                = VIDEO_SCALE_H(video_info->dims);

      /* Limit the ping counter to 999. */
      if (ping > 999)
         ping     = 999;

      ping_len    = (size_t)snprintf(ping_str,
            sizeof(ping_str), "PING: %d", ping);

      ping_width  = font_driver_get_message_width(
         font->font, ping_str, ping_len, 1.0f);
      total_width = ping_width + p_dispwidget->simple_widget_padding * 2;

      gfx_display_set_alpha(p_dispwidget->backdrop_orig, DEFAULT_BACKDROP);
      gfx_display_draw_quad(
         p_disp,
         video_info->userdata,
         VIDEO_SCALE_PACK(video_width, video_height),
         video_width - total_width,
         video_height - p_dispwidget->simple_widget_height,
         VIDEO_SCALE_PACK(total_width, p_dispwidget->simple_widget_height),
         VIDEO_SCALE_PACK(video_width, video_height),
         p_dispwidget->backdrop_orig,
	     NULL);
      gfx_widgets_draw_text(
         font,
         ping_str,
         video_width - ping_width - p_dispwidget->simple_widget_padding,
         video_height - font->line_centre_offset,
         VIDEO_SCALE_PACK(video_width, video_height),
         0xFFFFFFFF,
         TEXT_ALIGN_LEFT,
         true);
   }
}

static bool gfx_widget_netplay_chat_visible(void)
{
   size_t i;
   net_driver_state_t         *net_st      = &networking_driver_st;
   struct netplay_chat_buffer *chat_buffer = &net_st->chat_buffer;
   for (i = 0; i < ARRAY_SIZE(chat_buffer->messages); i++)
   {
      if (      chat_buffer->messages[i].alpha
            && *chat_buffer->messages[i].nick
            && *chat_buffer->messages[i].msg)
         return true;
   }
   return false;
}

static bool gfx_widget_netplay_ping_visible(void)
{
   net_driver_state_t *net_st = &networking_driver_st;
   return net_st->latest_ping >= 0;
}

const gfx_widget_t gfx_widget_netplay_chat = {
   NULL,
   NULL,
   NULL,
   NULL,
   NULL,
   &gfx_widget_netplay_chat_iterate,
   &gfx_widget_netplay_chat_frame,
   &gfx_widget_netplay_chat_visible
};

const gfx_widget_t gfx_widget_netplay_ping = {
   NULL,
   NULL,
   NULL,
   NULL,
   NULL,
   &gfx_widget_netplay_ping_iterate,
   &gfx_widget_netplay_ping_frame,
   &gfx_widget_netplay_ping_visible
};
#endif
