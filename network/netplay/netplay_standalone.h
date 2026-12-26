/* RetroArch - GPLv3 or later. See COPYING. */
#ifndef NETPLAY_STANDALONE_H
#define NETPLAY_STANDALONE_H

#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A loaded core owned by the caller. The caller supplies local input
 * through read_input and uses netplay_standalone_input for core queries. */
struct netplay_standalone_host
{
   void *userdata;
   void (*run)(void *userdata);
   void (*reset)(void *userdata);
   size_t (*serialize_size)(void *userdata);
   bool (*serialize)(void *userdata, void *data, size_t size);
   bool (*unserialize)(void *userdata, const void *data, size_t size);
   int16_t (*read_input)(void *userdata, unsigned port, unsigned device,
         unsigned index, unsigned id);
   void (*set_device)(void *userdata, unsigned port, unsigned device);
   void *(*get_memory)(void *userdata, unsigned id, size_t *size);
   const struct retro_memory_map *(*get_memory_map)(void *userdata);
   void (*set_catchup)(void *userdata, bool enabled);
};

/* One direct classic client per process. Call on the emulation thread.
 * The core's identity strings and host userdata must outlive the session.
 * Host callbacks must not reenter the session lifecycle functions.
 * Core serialization callbacks operate in the rollback savestate context.
 * get_memory, get_memory_map and set_catchup are optional. */
bool netplay_standalone_connect(const char *address, uint16_t port,
      const char *nickname, const struct retro_system_info *core,
      uint32_t content_crc, uint64_t serialization_quirks,
      const struct netplay_standalone_host *host);

/* Poll and advance a session, running a frame only when it can advance.
 * False means the session ended. Pacing between steps belongs to the host. */
bool netplay_standalone_step(void);
bool netplay_standalone_playing(void);
bool netplay_standalone_replaying(void);
int16_t netplay_standalone_input(unsigned port, unsigned device,
      unsigned index, unsigned id);
void netplay_standalone_disconnect(void);

#ifdef __cplusplus
}
#endif

#endif
