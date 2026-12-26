/* RetroArch - GPLv3 or later. See COPYING. */

static struct netplay_standalone_host netplay_host;
static struct retro_system_info netplay_host_system;
static uint32_t netplay_host_content_crc;
static settings_t netplay_host_settings;

static void netplay_host_log(const char *fmt, ...)
{
   va_list args;
   va_start(args, fmt);
   vfprintf(stderr, fmt, args);
   va_end(args);
}

static void netplay_host_notice(const char *message, size_t length)
{
   fprintf(stderr, "[Netplay] %.*s\n", (int)length, message);
}

static const char *netplay_host_message(enum msg_hash_enums message)
{
   switch (message)
   {
#include "../../intl/msg_hash_us.h"
      default:
         return "";
   }
}

/* The engine's current settings and messages use RetroArch's types. Keep
 * their bindings private to this build until they have an engine-owned API. */
#define config_get_ptr() (&netplay_host_settings)
#define msg_hash_to_str netplay_host_message
#define runloop_msg_queue_push(msg, len, prio, frames, flush, title, icon, cat) \
   netplay_host_notice(msg, len)
#define RARCH_LOG netplay_host_log
#define RARCH_DBG netplay_host_log
#define RARCH_WARN netplay_host_log
#define RARCH_ERR netplay_host_log

static bool netplay_runtime_run(void)
{
   netplay_host.run(netplay_host.userdata);
   return true;
}

static size_t netplay_runtime_serialize_size(void)
{
   return netplay_host.serialize_size(netplay_host.userdata);
}

static bool netplay_runtime_serialize(void *data, size_t size)
{
   return netplay_host.serialize(netplay_host.userdata, data, size);
}

static bool netplay_runtime_unserialize(const void *data, size_t size)
{
   return netplay_host.unserialize(netplay_host.userdata, data, size);
}

static int16_t RETRO_CALLCONV netplay_runtime_input(unsigned port,
      unsigned device, unsigned index, unsigned id)
{
   return netplay_host.read_input(netplay_host.userdata, port, device,
         index, id);
}

static void netplay_runtime_reset(void)
{
   netplay_host.reset(netplay_host.userdata);
}

static void netplay_runtime_set_device(retro_ctx_controller_info_t *pad)
{
   netplay_host.set_device(netplay_host.userdata, pad->port, pad->device);
}

static bool netplay_runtime_memory(retro_ctx_memory_info_t *info)
{
   info->size = 0;
   info->data = netplay_host.get_memory
      ? netplay_host.get_memory(netplay_host.userdata, info->id, &info->size)
      : NULL;
   if (info->data)
      return true;
   info->size = 0;
   return false;
}

static const struct retro_memory_map *netplay_runtime_memory_map(void)
{
   return netplay_host.get_memory_map
      ? netplay_host.get_memory_map(netplay_host.userdata)
      : NULL;
}

static const struct retro_system_info *netplay_runtime_system(void)
{
   return &netplay_host_system;
}

static void netplay_runtime_set_catchup(bool enabled)
{
   if (netplay_host.set_catchup)
      netplay_host.set_catchup(netplay_host.userdata, enabled);
}

uint32_t netplay_content_crc(void)
{
   return netplay_host_content_crc;
}

static const struct netplay_core_callbacks netplay_standalone_core = {
   netplay_runtime_run,
   netplay_runtime_serialize_size,
   netplay_runtime_serialize,
   netplay_runtime_unserialize
};
