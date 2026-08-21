/* Zombieville USA ARMv7 loader bring-up probe. */
#define _GNU_SOURCE

#include <stdint.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <pthread.h>
#include <setjmp.h>
#include <SDL.h>
#include <GLES2/gl2.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

#include "ab_port.h"
#include "nxloader_softfp.h"
#include "zv_input.h"
#include "zv_opensles.h"
#include "zv_sha1.h"
#include "zv_time.h"

nxloader_module *ab_guest;
static nxloader_module *g_main_module;
static nxloader_module *g_unity_module;
static nxloader_module *g_mono_module;
static nxloader_module *g_gpg_module;
static nxloader_registry *g_runtime_registry;
static char g_dlerror[128] = "";
static int g_gpg_stub_logged;

#define ZV_DLOPEN_GLES_HANDLE ((void *)(uintptr_t)1)
#define ZV_DLOPEN_EGL_HANDLE ((void *)(uintptr_t)2)
#define ZV_DLOPEN_OPENSLES_HANDLE ((void *)(uintptr_t)3)
#define ZV_DLOPEN_GPG_STUB_HANDLE ((void *)(uintptr_t)4)

static unsigned char g_gpg_stub_token;

static uintptr_t zv_gpg_stub_object(void) {
  return (uintptr_t)&g_gpg_stub_token;
}

static uintptr_t zv_gpg_stub_zero(void) { return 0; }

static void *zv_gpg_stub_symbol(const char *name) {
  if (!name)
    return NULL;
  if (strcmp(name, "GameServices_Builder_Construct") == 0 ||
      strcmp(name, "GameServices_Builder_Create") == 0 ||
      strcmp(name, "AndroidPlatformConfiguration_Construct") == 0)
    return (void *)zv_gpg_stub_object;
  return (void *)zv_gpg_stub_zero;
}

typedef void (*zv_mono_file_map_override_fn)(const void *, const void *,
                                             const void *, const void *,
                                             const void *, const void *)
    __attribute__((pcs("aapcs")));
typedef void *(*zv_mono_image_open_fn)(void *, uint32_t, int, int *, int,
                                       const char *)
    __attribute__((pcs("aapcs")));

static zv_mono_file_map_override_fn g_mono_file_map_override;
static zv_mono_image_open_fn g_mono_image_open;
static unsigned char *g_managed_override_data;
static size_t g_managed_override_size;
static int g_managed_override_checked;

typedef struct ZvMonoAssetFile ZvMonoAssetFile;
typedef struct ZvMonoAssetMap {
  ZvMonoAssetFile *file;
} ZvMonoAssetMap;

struct ZvMonoAssetFile {
  const unsigned char *data;
  size_t size;
  int owned;
  int token;
  unsigned int maps;
  int closed;
};

#define ZV_MONO_ASSET_FILE_LIMIT 128
static ZvMonoAssetFile *g_mono_asset_files[ZV_MONO_ASSET_FILE_LIMIT];
static pthread_mutex_t g_mono_asset_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *zv_mono_asset_path(const char *name) {
  const char *assets;
  if (!name)
    return NULL;
  while (name[0] == '.' && name[1] == '/')
    name += 2;
  if (strncmp(name, "assets/", 7) == 0)
    return name + 7;
  assets = strstr(name, "/assets/");
  return assets ? assets + 8 : name;
}

static const void *zv_managed_override(const char *asset_name,
                                       size_t *out_size) {
  char path[2048];
  struct stat st;
  unsigned char *data;
  size_t offset = 0;
  int fd;

  if (!asset_name ||
      strcmp(asset_name, "bin/Data/Managed/Assembly-UnityScript.dll") != 0)
    return NULL;
  if (g_managed_override_checked) {
    if (out_size)
      *out_size = g_managed_override_size;
    return g_managed_override_data;
  }
  g_managed_override_checked = 1;
  if (snprintf(path, sizeof(path), "%s/managed/Assembly-UnityScript.dll",
               ab_gamedir()) >= (int)sizeof(path))
    return NULL;
  fd = open(path, O_RDONLY);
  if (fd < 0) {
    if (errno != ENOENT)
      ab_log("[mono] managed compatibility assembly open failed: %s", path);
    return NULL;
  }
  if (fstat(fd, &st) != 0 || st.st_size <= 0 ||
      (uintmax_t)st.st_size > SIZE_MAX) {
    close(fd);
    ab_log("[mono] managed compatibility assembly stat failed: %s", path);
    return NULL;
  }
  data = malloc((size_t)st.st_size);
  if (!data) {
    close(fd);
    return NULL;
  }
  while (offset < (size_t)st.st_size) {
    ssize_t count = read(fd, data + offset, (size_t)st.st_size - offset);
    if (count <= 0) {
      free(data);
      close(fd);
      ab_log("[mono] managed compatibility assembly read failed: %s", path);
      return NULL;
    }
    offset += (size_t)count;
  }
  close(fd);
  g_managed_override_data = data;
  g_managed_override_size = (size_t)st.st_size;
  if (out_size)
    *out_size = g_managed_override_size;
  ab_log("[mono] managed compatibility assembly loaded: %zu bytes",
         g_managed_override_size);
  return g_managed_override_data;
}

static void zv_mono_asset_release(ZvMonoAssetFile *file) {
  if (!file)
    return;
  if (file->owned)
    free((void *)file->data);
  free(file);
}

static ZvMonoAssetFile *zv_mono_asset_from_token(int token) {
  if (token <= 0 || token >= ZV_MONO_ASSET_FILE_LIMIT)
    return NULL;
  return g_mono_asset_files[token];
}

static ZvMonoAssetFile * __attribute__((pcs("aapcs")))
zv_mono_asset_open(const char *name) {
  const char *asset_name = zv_mono_asset_path(name);
  ZvMonoAssetFile *file;
  size_t size = 0;
  int owned = 0;
  int token = 0;
  const void *data;

  if (!asset_name)
    return NULL;
  data = zv_managed_override(asset_name, &size);
  if (data) {
    owned = 0;
  } else {
    data = ab_apk_asset(asset_name, &size, &owned);
  }
  if (!data &&
      strcmp(asset_name, "bin/Data/Managed/mono/2.0/mscorlib.dll") == 0) {
    data = ab_apk_asset("bin/Data/Managed/mscorlib.dll", &size, &owned);
  }
  if (!data)
    return NULL;

  file = calloc(1, sizeof(*file));
  if (!file) {
    if (owned)
      free((void *)data);
    return NULL;
  }
  file->data = data;
  file->size = size;
  file->owned = owned;

  pthread_mutex_lock(&g_mono_asset_lock);
  for (token = 1; token < ZV_MONO_ASSET_FILE_LIMIT; token++) {
    if (!g_mono_asset_files[token]) {
      file->token = token;
      g_mono_asset_files[token] = file;
      break;
    }
  }
  pthread_mutex_unlock(&g_mono_asset_lock);
  if (!file->token) {
    zv_mono_asset_release(file);
    return NULL;
  }
  return file;
}

static uint64_t __attribute__((pcs("aapcs")))
zv_mono_asset_size(ZvMonoAssetFile *file) {
  return file ? (uint64_t)file->size : 0;
}

static int __attribute__((pcs("aapcs")))
zv_mono_asset_fd(ZvMonoAssetFile *file) {
  return file ? file->token : -1;
}

static int __attribute__((pcs("aapcs")))
zv_mono_asset_close(ZvMonoAssetFile *file) {
  int release = 0;
  if (!file)
    return -1;
  pthread_mutex_lock(&g_mono_asset_lock);
  file->closed = 1;
  if (file->maps == 0) {
    if (file->token > 0 && file->token < ZV_MONO_ASSET_FILE_LIMIT &&
        g_mono_asset_files[file->token] == file)
      g_mono_asset_files[file->token] = NULL;
    release = 1;
  }
  pthread_mutex_unlock(&g_mono_asset_lock);
  if (release)
    zv_mono_asset_release(file);
  return 0;
}

static void * __attribute__((pcs("aapcs"))) zv_mono_asset_map(
    size_t length, int flags, int token, uint64_t offset, void **ret_handle) {
  ZvMonoAssetFile *file;
  ZvMonoAssetMap *map;
  (void)flags;
  if (ret_handle)
    *ret_handle = NULL;
  pthread_mutex_lock(&g_mono_asset_lock);
  file = zv_mono_asset_from_token(token);
  if (!file || file->closed || offset > file->size ||
      length > file->size - (size_t)offset) {
    pthread_mutex_unlock(&g_mono_asset_lock);
    return NULL;
  }
  map = calloc(1, sizeof(*map));
  if (map)
    file->maps++;
  pthread_mutex_unlock(&g_mono_asset_lock);
  if (!map)
    return NULL;
  map->file = file;
  if (ret_handle)
    *ret_handle = map;
  return (void *)(file->data + (size_t)offset);
}

static int __attribute__((pcs("aapcs")))
zv_mono_asset_unmap(void *address, void *handle) {
  ZvMonoAssetMap *map = handle;
  ZvMonoAssetFile *file;
  int release = 0;
  (void)address;
  if (!map)
    return 0;
  file = map->file;
  pthread_mutex_lock(&g_mono_asset_lock);
  if (file->maps > 0)
    file->maps--;
  if (file->closed && file->maps == 0) {
    if (file->token > 0 && file->token < ZV_MONO_ASSET_FILE_LIMIT &&
        g_mono_asset_files[file->token] == file)
      g_mono_asset_files[file->token] = NULL;
    release = 1;
  }
  pthread_mutex_unlock(&g_mono_asset_lock);
  free(map);
  if (release)
    zv_mono_asset_release(file);
  return 0;
}

static void __attribute__((pcs("aapcs"))) zv_mono_file_map_override_bridge(
    const void *arg0, const void *arg1, const void *arg2, const void *arg3,
    const void *arg4, const void *arg5) {
  (void)arg0;
  (void)arg1;
  (void)arg2;
  (void)arg3;
  (void)arg4;
  (void)arg5;
  if (g_mono_file_map_override)
    g_mono_file_map_override(
        (const void *)zv_mono_asset_open, (const void *)zv_mono_asset_size,
        (const void *)zv_mono_asset_fd, (const void *)zv_mono_asset_close,
        (const void *)zv_mono_asset_map, (const void *)zv_mono_asset_unmap);
}

static void * __attribute__((pcs("aapcs"))) zv_mono_image_open_compat(
    void *data, uint32_t length, int need_copy, int *status, int refonly,
    const char *name) {
  size_t override_size = 0;
  const void *override = NULL;
  if (name && strstr(name, "/Assembly-UnityScript.dll")) {
    override = zv_managed_override("bin/Data/Managed/Assembly-UnityScript.dll",
                                   &override_size);
    if (override && override_size <= UINT32_MAX) {
      data = (void *)override;
      length = (uint32_t)override_size;
      need_copy = 1;
    }
  }
  return g_mono_image_open
             ? g_mono_image_open(data, length, need_copy, status, refonly, name)
             : NULL;
}

static void zv_crash_handler(int signal_number, siginfo_t *info, void *context) {
#if defined(__arm__)
  ucontext_t *machine = (ucontext_t *)context;
  Dl_info pc_info;
  Dl_info lr_info;
  void *pc = (void *)(uintptr_t)machine->uc_mcontext.arm_pc;
  void *lr = (void *)(uintptr_t)machine->uc_mcontext.arm_lr;
  memset(&pc_info, 0, sizeof(pc_info));
  memset(&lr_info, 0, sizeof(lr_info));
  dladdr(pc, &pc_info);
  dladdr(lr, &lr_info);
  dprintf(STDERR_FILENO,
          "[zv-crash] signal=%d address=%p pc=%p(%s:%p) lr=%p(%s:%p) sp=%p r0=%p r1=%p r2=%p r3=%p\n",
          signal_number, info ? info->si_addr : NULL,
          pc, pc_info.dli_sname ? pc_info.dli_sname : "?",
          pc_info.dli_saddr,
          lr, lr_info.dli_sname ? lr_info.dli_sname : "?",
          lr_info.dli_saddr,
          (void *)(uintptr_t)machine->uc_mcontext.arm_sp,
          (void *)(uintptr_t)machine->uc_mcontext.arm_r0,
          (void *)(uintptr_t)machine->uc_mcontext.arm_r1,
          (void *)(uintptr_t)machine->uc_mcontext.arm_r2,
          (void *)(uintptr_t)machine->uc_mcontext.arm_r3);
  {
    const uint32_t *stack = (const uint32_t *)(uintptr_t)machine->uc_mcontext.arm_sp;
    for (int index = 0; index < 12; index++)
      dprintf(STDERR_FILENO, "[zv-crash] stack[%d]=%p\n", index,
              (void *)(uintptr_t)stack[index]);
    for (int index = 0; index < 8; index++)
      dprintf(STDERR_FILENO, "[zv-crash] object[%d]=%08x\n", index,
              ((const uint32_t *)(uintptr_t)stack[1])[index]);
    for (int index = 0; index < 8; index++)
      dprintf(STDERR_FILENO, "[zv-crash] argument[%d]=%08x\n", index,
              ((const uint32_t *)(uintptr_t)stack[11])[index]);
    for (int index = 0; index < 12; index++)
      dprintf(STDERR_FILENO, "[zv-crash] start_arg[%d]=%08x\n", index,
              ((const uint32_t *)(uintptr_t)stack[3])[index]);
  }
#else
  (void)info;
  (void)context;
#endif
  _exit(128 + signal_number);
}

static void zv_install_crash_handler(void) {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_sigaction = zv_crash_handler;
  action.sa_flags = SA_SIGINFO | SA_RESETHAND;
  sigemptyset(&action.sa_mask);
  sigaction(SIGSEGV, &action, NULL);
  sigaction(SIGBUS, &action, NULL);
  sigaction(SIGILL, &action, NULL);
  sigaction(SIGFPE, &action, NULL);
  sigaction(SIGABRT, &action, NULL);
}

static int g_page_size = 4096;
static int g_data_start;
static int g_android_token;
static unsigned char zv_st_nothrow;

static int zv_input_event_zero(const void *event) {
  (void)event;
  return 0;
}

static void *zv_android_token(void) { return &g_android_token; }
static void *zv_window_from_surface(void *env, void *surface) {
  (void)env;
  (void)surface;
  return &g_android_token;
}
static int zv_window_size(void *window) {
  (void)window;
  return 640;
}
static int zv_window_zero(void *window) {
  (void)window;
  return 0;
}
static int zv_window_lock(void *window, void *buffer, void *dirty) {
  (void)window;
  (void)buffer;
  (void)dirty;
  return -1;
}
static int zv_sensor_zero(void *sensor, ...) {
  (void)sensor;
  return 0;
}
static const char *zv_sensor_string(void *sensor) {
  (void)sensor;
  return "";
}
static float __attribute__((pcs("aapcs"))) zv_sensor_float(void *sensor) {
  (void)sensor;
  return 0.0f;
}

static int __attribute__((pcs("aapcs"))) zv_isfinitef(float value) {
  return isfinite(value) ? 1 : 0;
}

static int __attribute__((pcs("aapcs"))) zv_fpclassifyf(float value) {
  return fpclassify(value);
}

static void __attribute__((pcs("aapcs"), noreturn)) zv_assert2(
    const char *file, int line, const char *function, const char *expression) {
  ab_log("[assert] %s:%d %s: %s", file ? file : "?", line,
         function ? function : "?", expression ? expression : "?");
  _exit(134);
}

static void __attribute__((pcs("aapcs"), noreturn)) zv_cxa_pure_virtual(void) {
  ab_log("[cxx] __cxa_pure_virtual called");
  _exit(134);
}

static int zv_tkill(int tid, int signal_number) {
  return (int)syscall(SYS_tkill, tid, signal_number);
}

static int zv_alooper_poll_all(int timeout, int *out_fd, int *out_events,
                               void **out_data) {
  (void)timeout;
  if (out_fd)
    *out_fd = -1;
  if (out_events)
    *out_events = 0;
  if (out_data)
    *out_data = NULL;
  return -1;
}

static int zv_alooper_wake(void *looper) {
  (void)looper;
  return 0;
}

static void zv_input_queue_attach(void *queue, void *looper, int ident,
                                  void *callback, void *data) {
  (void)queue;
  (void)looper;
  (void)ident;
  (void)callback;
  (void)data;
}

static void zv_input_queue_detach(void *queue) { (void)queue; }

static int zv_input_queue_get_event(void *queue, void **event) {
  (void)queue;
  if (event)
    *event = NULL;
  return -1;
}

static int zv_input_queue_pre_dispatch(void *queue, void *event) {
  (void)queue;
  (void)event;
  return 0;
}

static void zv_input_queue_finish(void *queue, void *event, int handled) {
  (void)queue;
  (void)event;
  (void)handled;
}

static void *zv_configuration_new(void) { return &g_android_token; }
static void zv_configuration_delete(void *configuration) {
  (void)configuration;
}
static void zv_configuration_from_assets(void *configuration, void *assets) {
  (void)configuration;
  (void)assets;
}

static int zv_motion_zero_int(const void *event, ...) {
  (void)event;
  return 0;
}

static int64_t zv_motion_zero_time(const void *event, ...) {
  (void)event;
  return 0;
}

static float zv_motion_zero_float(const void *event, ...) {
  (void)event;
  return 0.0f;
}

static int *zv_get_h_errno(void) { return &h_errno; }

static void *(*g_host_memcpy)(void *, const void *, size_t);
static unsigned int g_memcpy_trace_count;

static void *__attribute__((pcs("aapcs"))) zv_memcpy(void *destination,
                                                       const void *source,
                                                       size_t size) {
  void *result = g_host_memcpy(destination, source, size);
  if (ab_env_int("ZV_MEM_TRACE", 0) && g_memcpy_trace_count++ < 160 &&
      size >= 32) {
    const uint32_t *src = source;
    const uint32_t *dst = destination;
    ab_log("[memcpy] dst=%p src=%p size=%zu src_words=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x dst_words=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x",
           destination, source, size, src[0], src[1], src[2], src[3],
           src[4], src[5], src[6], src[7], dst[0], dst[1], dst[2], dst[3],
           dst[4], dst[5], dst[6], dst[7]);
  }
  return result;
}

static size_t zv_strlcpy(char *destination, const char *source, size_t size) {
  size_t length = source ? strlen(source) : 0;
  if (destination && size) {
    size_t copy = length < size - 1 ? length : size - 1;
    if (source && copy)
      memcpy(destination, source, copy);
    destination[copy] = 0;
  }
  return length;
}

/* The Android symbols are the out-of-line form of the cleanup macros.  Their
 * buffer is the bionic three-pointer layout.  The host glibc buffer has an
 * extra cancellation-type word, so forwarding this to glibc would overwrite
 * the guest stack locals immediately following the buffer. */
typedef struct ZvCleanupBuffer ZvCleanupBuffer;
struct ZvCleanupBuffer {
  void (*routine)(void *);
  void *argument;
  ZvCleanupBuffer *previous;
};

static __thread ZvCleanupBuffer *g_cleanup_top;

static void __attribute__((pcs("aapcs"))) zv_cleanup_push(
    void *buffer, void (*routine)(void *), void *argument) {
  ZvCleanupBuffer *entry = buffer;
  if (!entry)
    return;
  entry->routine = routine;
  entry->argument = argument;
  entry->previous = g_cleanup_top;
  g_cleanup_top = entry;
}

static void __attribute__((pcs("aapcs"))) zv_cleanup_pop(void *buffer,
                                                           int execute) {
  ZvCleanupBuffer *entry = buffer;
  if (!entry)
    return;
  if (g_cleanup_top == entry) {
    g_cleanup_top = entry->previous;
  } else {
    ZvCleanupBuffer **cursor = &g_cleanup_top;
    while (*cursor && *cursor != entry)
      cursor = &(*cursor)->previous;
    if (*cursor == entry)
      *cursor = entry->previous;
  }
  if (execute && entry->routine)
    entry->routine(entry->argument);
}

static void zv_cxa_begin_cleanup(void) {}
static void zv_cxa_call_unexpected(void) {}
static int zv_cxa_type_match(void) { return 0; }

static char g_repeated_unity_line[1024];
static unsigned g_repeated_unity_count;
static uint32_t g_last_unity_line_ticks;

static void zv_android_log_line(const char *tag, const char *line) {
  const int repeated_collider_warning =
      tag && strcmp(tag, "Unity") == 0 && line &&
      strstr(line, "This collider has some illegal parameters.") != NULL;
  if (!repeated_collider_warning) {
    ab_log("[%s] %s", tag ? tag : "android", line ? line : "");
    return;
  }

  /* The old Unity scene emits this warning once per render. Keep the first
   * warning and a five-second count without turning the port log into a
   * synchronous per-frame storage workload. */
  {
    uint32_t now = SDL_GetTicks();
    if (g_repeated_unity_line[0] &&
        strcmp(g_repeated_unity_line, line) == 0) {
      g_repeated_unity_count++;
      if (now - g_last_unity_line_ticks < 5000u)
        return;
      ab_log("[Unity] %s (repeated=%u)", line, g_repeated_unity_count);
      g_repeated_unity_count = 0;
      g_last_unity_line_ticks = now;
      return;
    }
    snprintf(g_repeated_unity_line, sizeof(g_repeated_unity_line), "%s", line);
    g_repeated_unity_count = 0;
    g_last_unity_line_ticks = now;
    ab_log("[Unity] %s", line);
  }
}

static int zv_android_log_vprint(int priority, const char *tag,
                                 const char *format, va_list arguments) {
  char line[1024];
  (void)priority;
  vsnprintf(line, sizeof(line), format ? format : "", arguments);
  zv_android_log_line(tag, line);
  return 0;
}

static int start_module(nxloader_module *module, const char *name) {
  nxloader_result result;
  const int32_t accepted[] = {0x00010006, 0x00010004, 0x00010002};
  nxloader_jni_onload_options onload;
  int32_t version = 0;

  ab_log("[loader] starting %s: finalize", name);
  result = nxloader_module_finalize(module);
  if (result != NXLOADER_OK) {
    ab_log("[loader] finalize %s: %s", name, nxloader_result_string(result));
    return 0;
  }
  ab_log("[loader] starting %s: initializers", name);
  result = nxloader_module_call_initializers(module);
  if (result != NXLOADER_OK) {
    ab_log("[loader] init %s: %s", name, nxloader_result_string(result));
    return 0;
  }
  memset(&onload, 0, sizeof(onload));
  onload.struct_size = sizeof(onload);
  onload.java_vm = ab_jni_vm();
  onload.accepted_versions = accepted;
  onload.accepted_version_count = sizeof(accepted) / sizeof(accepted[0]);
  onload.flags = NXLOADER_JNI_ONLOAD_OPTIONAL;
  ab_log("[loader] starting %s: JNI_OnLoad", name);
  result = nxloader_module_call_jni_onload(module, &onload, &version);
  ab_log("[loader] JNI_OnLoad %s: %s version=0x%x", name,
         nxloader_result_string(result), (unsigned)version);
  return result == NXLOADER_OK;
}

void *ab_guest_dlopen(const char *name, int flags) {
  const char *base = name ? strrchr(name, '/') : NULL;
  (void)flags;
  base = base ? base + 1 : name;
  if (base && (strcmp(base, "libGLESv2.so") == 0 ||
               strcmp(base, "libGLESv2.so.2") == 0)) {
    ab_log("[loader] dlopen request for %s -> GLES provider", base);
    return ZV_DLOPEN_GLES_HANDLE;
  }
  if (base && (strcmp(base, "libEGL.so") == 0 ||
               strcmp(base, "libEGL.so.1") == 0)) {
    ab_log("[loader] dlopen request for %s -> EGL provider", base);
    return ZV_DLOPEN_EGL_HANDLE;
  }
  if (base && (strcmp(base, "libOpenSLES.so") == 0 ||
               strcmp(base, "libOpenSLES.so.1") == 0)) {
    if (ab_env_int("ZV_NO_OPENSL", 0)) {
      ab_log("[loader] dlopen request for %s -> disabled", base);
      return NULL;
    }
    ab_log("[loader] dlopen request for %s -> OpenSL provider", base);
    return ZV_DLOPEN_OPENSLES_HANDLE;
  }
  if (base && (strcmp(base, "libunity.so") == 0 ||
               strcmp(base, "libunity.so.0") == 0)) {
    ab_log("[loader] dlopen request for %s", base);
    if (nxloader_module_get_state(g_unity_module) != NXLOADER_STATE_READY &&
        !start_module(g_unity_module, "libunity.so"))
      return NULL;
    return g_unity_module;
  }
  if (base && strcmp(base, "libmono.so") == 0) {
    ab_log("[loader] dlopen request for %s", base);
    if (nxloader_module_get_state(g_mono_module) != NXLOADER_STATE_READY &&
        !start_module(g_mono_module, "libmono.so"))
      return NULL;
    return g_mono_module;
  }
  if (base && (strcmp(base, "libgpg.so") == 0 ||
               strcmp(base, "libgpg.so.0") == 0 ||
               strcmp(base, "gpg") == 0)) {
    if (ab_env_int("ZV_GPG_STUB", 1)) {
      if (!g_gpg_stub_logged) {
        ab_log("[loader] Google Play Games native API -> offline stub");
        g_gpg_stub_logged = 1;
      }
      return ZV_DLOPEN_GPG_STUB_HANDLE;
    }
    ab_log("[loader] dlopen request for %s", base);
    if (!g_gpg_module ||
        (nxloader_module_get_state(g_gpg_module) != NXLOADER_STATE_READY &&
         !start_module(g_gpg_module, "libgpg.so")))
      return NULL;
    return g_gpg_module;
  }
  snprintf(g_dlerror, sizeof(g_dlerror), "module unavailable: %s",
           name ? name : "(null)");
  return NULL;
}

void *ab_guest_dlsym(void *handle, const char *name) {
  uintptr_t address = 0;
  nxloader_module *module = handle;
  nxloader_registry_match match;
  if (handle == ZV_DLOPEN_OPENSLES_HANDLE) {
    void *address = zv_opensles_symbol(name);
    if (address) {
      ab_log("[loader] dlsym(OpenSLES, %s) -> %p", name, address);
      return address;
    }
    snprintf(g_dlerror, sizeof(g_dlerror), "OpenSL symbol unavailable: %s",
             name ? name : "(null)");
    ab_log("[loader] dlsym(OpenSLES, %s) -> missing", name ? name : "(null)");
    return NULL;
  }
  if (handle == ZV_DLOPEN_GPG_STUB_HANDLE)
    return zv_gpg_stub_symbol(name);
  if ((handle == ZV_DLOPEN_GLES_HANDLE || handle == ZV_DLOPEN_EGL_HANDLE) &&
      name && g_runtime_registry) {
    memset(&match, 0, sizeof(match));
    match.struct_size = sizeof(match);
    if (nxloader_registry_lookup(g_runtime_registry, name, &match) ==
        NXLOADER_OK) {
      ab_log("[loader] dlsym(%s, %s) -> %p", handle == ZV_DLOPEN_GLES_HANDLE
                                                  ? "GLES"
                                                  : "EGL",
             name, (void *)match.address);
      return (void *)match.address;
    }
    snprintf(g_dlerror, sizeof(g_dlerror), "provider symbol unavailable: %s",
             name);
    ab_log("[loader] dlsym(%s, %s) -> missing", handle == ZV_DLOPEN_GLES_HANDLE
                                                  ? "GLES"
                                                  : "EGL",
           name);
    if (handle == ZV_DLOPEN_GLES_HANDLE) {
      void *address = SDL_GL_GetProcAddress(name);
      if (address) {
        ab_log("[loader] dlsym(GLES, %s) -> SDL %p", name, address);
        return address;
      }
    }
    return NULL;
  }
  if (handle == ZV_DLOPEN_GLES_HANDLE || handle == ZV_DLOPEN_EGL_HANDLE ||
      handle == ZV_DLOPEN_OPENSLES_HANDLE) {
    snprintf(g_dlerror, sizeof(g_dlerror), "provider unavailable");
    return NULL;
  }
  if (!module || !name ||
      nxloader_module_find_export(module, name, &address) != NXLOADER_OK) {
    snprintf(g_dlerror, sizeof(g_dlerror), "symbol unavailable: %s",
             name ? name : "(null)");
    return NULL;
  }
  return (void *)address;
}

int ab_guest_dlclose(void *handle) {
  (void)handle;
  return 0;
}

const char *ab_guest_dlerror(void) { return g_dlerror; }

static nxloader_result add_system_provider(nxloader_registry *registry) {
  static const char *const names[] = {
      "accept", "access", "acos", "acosf", "asin", "asinf", "atan",
      "atan2", "atan2f", "atanf", "atoi", "atol", "bind", "bsearch",
      "btowc", "calloc", "ceil", "ceilf", "chdir", "clearerr", "clock",
      "clock_getres", "clock_gettime", "close", "closedir", "connect",
      "cos", "cosf", "cosh", "crc32", "deflate", "deflateEnd", "deflateInit2_", "deflateReset",
      "div", "dup2", "execl", "execv", "execve",
      "exit", "exp", "exp2f", "expf", "fabsf", "fclose", "fcntl", "fdopen",
      "ferror", "fflush", "floor", "floorf", "fmod", "fmodf", "fopen",
      "fork", "fprintf", "fputc", "fputs", "fputwc", "fread", "free",
      "freeaddrinfo",
      "frexp", "fscanf", "fseek", "fstat", "ftell", "fwrite", "gai_strerror",
      "getaddrinfo", "getcwd", "getdtablesize", "getenv", "geteuid",
      "getgrgid", "getgrnam", "gethostbyaddr", "gethostbyname", "gethostname", "getnameinfo",
      "getpeername", "getpid", "getpriority", "getpwnam", "getpwuid",
      "getresuid", "getrusage", "getsockname", "getsockopt", "gettid",
      "getuid", "gmtime", "inet_addr", "inet_aton", "inet_ntoa", "inet_ntop",
      "inet_pton", "ioctl", "isalnum", "isalpha", "isatty", "isnan",
      "isspace", "isblank", "iswctype", "isxdigit", "kill", "ldexp", "listen", "localtime",
      "inflate", "inflateEnd", "inflateInit2_", "inflateInit_", "inflateReset",
      "log", "log10", "log10f", "logf", "longjmp", "lrand48", "lseek",
      "malloc", "memalign", "memchr", "memcmp", "memcpy", "memmem", "memmove",
      "memset", "mkdir", "madvise", "mmap", "mprotect", "mremap", "munmap",
      "nanosleep", "open", "opendir", "perror", "pipe", "poll", "popen",
      "pclose", "printf", "prctl", "putc", "putchar", "puts", "putwc", "qsort",
      "raise", "read", "readdir", "readlink", "realloc", "recv", "recvfrom",
      "recvmsg", "rename", "rint", "rmdir", "round", "roundf",
      "sched_get_priority_max", "sched_get_priority_min", "sched_yield", "select",
      "sem_destroy", "sem_getvalue", "sem_init", "sem_post", "sem_timedwait",
      "sem_trywait", "sem_wait", "send", "sendfile", "sendmsg", "sendto",
      "setenv", "setitimer", "setlocale", "setsockopt", "shutdown", "sigaction",
      "siglongjmp", "sigprocmask", "sigsuspend", "sin", "sinf",
      "sinh", "sleep", "snprintf", "socket", "sprintf", "sqrt", "sqrtf",
      "sscanf", "stat", "strcasecmp", "strcat", "strchr", "strcmp", "strcpy",
      "strdup", "strerror", "strftime", "strlen", "strncasecmp",
      "strncmp", "strncpy", "strpbrk", "strrchr", "strstr", "strtod", "strtok",
      "strtok_r", "strtol", "strtoll", "strtoul", "strtoull", "syscall",
      "system", "tan", "tanh",
      "time", "tolower", "toupper", "trunc", "uname", "unlink", "unsetenv",
      "usleep", "utime", "vasprintf", "vfprintf", "vprintf", "vsnprintf",
      "vsprintf", "vsscanf", "waitpid", "wcscmp", "write", "ptrace", "_exit",
      "__aeabi_atexit",
      "truncate", "flock", "strsep", "strcasestr", "pthread_exit",
      "__aeabi_memcpy",
      "pthread_kill", "pthread_getattr_np", "pthread_attr_getstack",
      "pthread_attr_init", "pthread_attr_setstacksize",
      "pthread_attr_setdetachstate", "pthread_attr_setschedpolicy",
      "pthread_attr_setschedparam", "pthread_attr_destroy",
      "pthread_attr_getdetachstate", "epoll_wait", "epoll_ctl", "epoll_create",
      "setpriority", "setresuid", "bsd_signal",
      "pthread_cond_broadcast", "pthread_cond_destroy", "pthread_cond_signal",
      "pthread_cond_timedwait", "pthread_cond_wait", "pthread_create",
      "pthread_detach", "pthread_equal", "pthread_getspecific", "pthread_join",
      "pthread_key_create", "pthread_key_delete", "pthread_mutex_destroy",
      "pthread_mutex_init", "pthread_mutex_lock", "pthread_mutex_trylock",
      "pthread_mutex_unlock", "pthread_mutexattr_destroy",
      "pthread_mutexattr_init", "pthread_mutexattr_settype", "pthread_once",
      "pthread_self", "pthread_setname_np", "pthread_setspecific",
      "eglChooseConfig", "eglCreateContext", "eglCreateWindowSurface",
      "eglDestroyContext", "eglDestroySurface", "eglGetConfigAttrib",
      "eglGetCurrentContext", "eglGetCurrentSurface", "eglGetDisplay",
      "eglGetError", "eglGetProcAddress", "eglInitialize", "eglMakeCurrent",
      "eglQuerySurface", "eglSwapBuffers", "eglSwapInterval", "eglTerminate",
      "__gnu_unwind_frame", "__aeabi_unwind_cpp_pr0", "__aeabi_unwind_cpp_pr1",
      "_Unwind_Backtrace", "_Unwind_Complete", "_Unwind_DeleteException",
      "_Unwind_GetDataRelBase", "_Unwind_GetLanguageSpecificData",
      "_Unwind_GetRegionStart", "_Unwind_GetTextRelBase", "_Unwind_RaiseException",
      "_Unwind_Resume", "_Unwind_Resume_or_Rethrow", "_Unwind_VRS_Get",
      "_Unwind_VRS_Set", NULL};
  static void *handles[8];
  static nxloader_symbol symbols[512];
  static int initialized;
  nxloader_provider provider;
  size_t count = 0;

  if (!initialized) {
    const char *const libraries[] = {"libc.so.6", "libm.so.6",
                                     "libpthread.so.0", "libgcc_s.so.1",
                                     "libz.so.1", "libEGL.so.1",
                                     "libGLESv2.so.2", NULL};
    for (size_t i = 0; libraries[i] && i < 8; i++)
      handles[i] = dlopen(libraries[i], RTLD_LAZY | RTLD_GLOBAL);
    initialized = 1;
  }
  for (size_t i = 0; names[i] &&
                      count < sizeof(symbols) / sizeof(symbols[0]); i++) {
    void *address = dlsym(RTLD_DEFAULT, names[i]);
    if (!address)
      for (size_t h = 0; h < 8 && !address; h++)
        if (handles[h])
          address = dlsym(handles[h], names[i]);
    if (address) {
      if (strcmp(names[i], "memcpy") == 0 ||
          strcmp(names[i], "__aeabi_memcpy") == 0) {
        g_host_memcpy = address;
        address = (void *)zv_memcpy;
      }
      symbols[count].name = names[i];
      symbols[count].address = (uintptr_t)address;
      symbols[count].flags = 0;
      count++;
    }
  }
  symbols[count++] = (nxloader_symbol){"__page_size", (uintptr_t)&g_page_size, 0};
  symbols[count++] = (nxloader_symbol){"__data_start", (uintptr_t)&g_data_start, 0};
  symbols[count++] = (nxloader_symbol){"data_start", (uintptr_t)&g_data_start, 0};
  symbols[count++] = (nxloader_symbol){"__get_h_errno", (uintptr_t)zv_get_h_errno, 0};
  symbols[count++] =
      (nxloader_symbol){"strlcpy", (uintptr_t)zv_strlcpy, 0};
  symbols[count++] =
      (nxloader_symbol){"__isfinitef", (uintptr_t)zv_isfinitef, 0};
  symbols[count++] =
      (nxloader_symbol){"__fpclassifyf", (uintptr_t)zv_fpclassifyf, 0};
  symbols[count++] =
      (nxloader_symbol){"_ZSt7nothrow", (uintptr_t)&zv_st_nothrow, 0};
  symbols[count++] =
      (nxloader_symbol){"__assert2", (uintptr_t)zv_assert2, 0};
  symbols[count++] =
      (nxloader_symbol){"__pthread_cleanup_push", (uintptr_t)zv_cleanup_push, 0};
  symbols[count++] =
      (nxloader_symbol){"__pthread_cleanup_pop", (uintptr_t)zv_cleanup_pop, 0};
  symbols[count++] = (nxloader_symbol){"__cxa_begin_cleanup",
                                       (uintptr_t)zv_cxa_begin_cleanup, 0};
  symbols[count++] = (nxloader_symbol){"__cxa_call_unexpected",
                                       (uintptr_t)zv_cxa_call_unexpected, 0};
  symbols[count++] =
      (nxloader_symbol){"__cxa_type_match", (uintptr_t)zv_cxa_type_match, 0};
  symbols[count++] =
      (nxloader_symbol){"__cxa_pure_virtual", (uintptr_t)zv_cxa_pure_virtual, 0};
  symbols[count++] =
      (nxloader_symbol){"__android_log_vprint", (uintptr_t)zv_android_log_vprint, 0};
  symbols[count++] = (nxloader_symbol){"environ", (uintptr_t)&environ, 0};
  symbols[count++] = (nxloader_symbol){"tkill", (uintptr_t)zv_tkill, 0};
  {
    void *sigsetjmp_address = dlsym(RTLD_DEFAULT, "__sigsetjmp");
    if (sigsetjmp_address)
      symbols[count++] =
          (nxloader_symbol){"sigsetjmp", (uintptr_t)sigsetjmp_address, 0};
  }
  symbols[count++] = (nxloader_symbol){"AInputEvent_getDeviceId",
                                       (uintptr_t)zv_input_event_zero, 0};
  symbols[count++] = (nxloader_symbol){"AInputEvent_getType",
                                       (uintptr_t)zv_input_event_zero, 0};
  symbols[count++] = (nxloader_symbol){"AKeyEvent_getAction",
                                       (uintptr_t)zv_input_event_zero, 0};
  symbols[count++] = (nxloader_symbol){"AKeyEvent_getKeyCode",
                                       (uintptr_t)zv_input_event_zero, 0};
  symbols[count++] = (nxloader_symbol){"AKeyEvent_getMetaState",
                                       (uintptr_t)zv_input_event_zero, 0};
  symbols[count++] =
      (nxloader_symbol){"ALooper_forThread", (uintptr_t)zv_android_token, 0};
  symbols[count++] =
      (nxloader_symbol){"ALooper_prepare", (uintptr_t)zv_android_token, 0};
  symbols[count++] =
      (nxloader_symbol){"ALooper_pollAll", (uintptr_t)zv_alooper_poll_all, 0};
  symbols[count++] =
      (nxloader_symbol){"ALooper_wake", (uintptr_t)zv_alooper_wake, 0};
  symbols[count++] = (nxloader_symbol){"AInputQueue_attachLooper",
                                       (uintptr_t)zv_input_queue_attach, 0};
  symbols[count++] = (nxloader_symbol){"AInputQueue_detachLooper",
                                       (uintptr_t)zv_input_queue_detach, 0};
  symbols[count++] = (nxloader_symbol){"AInputQueue_getEvent",
                                       (uintptr_t)zv_input_queue_get_event, 0};
  symbols[count++] = (nxloader_symbol){"AInputQueue_preDispatchEvent",
                                       (uintptr_t)zv_input_queue_pre_dispatch, 0};
  symbols[count++] = (nxloader_symbol){"AInputQueue_finishEvent",
                                       (uintptr_t)zv_input_queue_finish, 0};
  symbols[count++] =
      (nxloader_symbol){"AConfiguration_new", (uintptr_t)zv_configuration_new, 0};
  symbols[count++] = (nxloader_symbol){"AConfiguration_delete",
                                       (uintptr_t)zv_configuration_delete, 0};
  symbols[count++] = (nxloader_symbol){"AConfiguration_fromAssetManager",
                                       (uintptr_t)zv_configuration_from_assets, 0};
  symbols[count++] = (nxloader_symbol){"AInputEvent_getSource",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getAction",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getDownTime",
                                       (uintptr_t)zv_motion_zero_time, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getEdgeFlags",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getEventTime",
                                       (uintptr_t)zv_motion_zero_time, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getFlags",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getHistoricalEventTime",
                                       (uintptr_t)zv_motion_zero_time, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getHistoricalPressure",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getHistoricalSize",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getHistoricalX",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getHistoricalY",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getHistorySize",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getMetaState",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getOrientation",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getPointerCount",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getPointerId",
                                       (uintptr_t)zv_motion_zero_int, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getPressure",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getSize",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getToolMajor",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getToolMinor",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getTouchMajor",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getTouchMinor",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getX",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getXPrecision",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getY",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"AMotionEvent_getYPrecision",
                                       (uintptr_t)zv_motion_zero_float, 0};
  symbols[count++] = (nxloader_symbol){"ANativeWindow_fromSurface",
                                       (uintptr_t)zv_window_from_surface, 0};
  symbols[count++] =
      (nxloader_symbol){"ANativeWindow_getWidth", (uintptr_t)zv_window_size, 0};
  symbols[count++] = (nxloader_symbol){"ANativeWindow_getHeight",
                                       (uintptr_t)zv_window_size, 0};
  symbols[count++] = (nxloader_symbol){"ANativeWindow_setBuffersGeometry",
                                       (uintptr_t)zv_window_zero, 0};
  symbols[count++] =
      (nxloader_symbol){"ANativeWindow_lock", (uintptr_t)zv_window_lock, 0};
  symbols[count++] = (nxloader_symbol){"ANativeWindow_unlockAndPost",
                                       (uintptr_t)zv_window_zero, 0};
  symbols[count++] = (nxloader_symbol){"ANativeWindow_release",
                                       (uintptr_t)zv_window_zero, 0};
  symbols[count++] = (nxloader_symbol){"ANativeWindow_acquire",
                                       (uintptr_t)zv_window_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorManager_getInstance",
                                       (uintptr_t)zv_android_token, 0};
  symbols[count++] = (nxloader_symbol){"ASensorManager_getDefaultSensor",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorManager_getSensorList",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorManager_createEventQueue",
                                       (uintptr_t)zv_android_token, 0};
  symbols[count++] = (nxloader_symbol){"ASensorManager_destroyEventQueue",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorEventQueue_disableSensor",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorEventQueue_enableSensor",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorEventQueue_setEventRate",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorEventQueue_hasEvents",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensorEventQueue_getEvents",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] =
      (nxloader_symbol){"ASensor_getType", (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] = (nxloader_symbol){"ASensor_getResolution",
                                       (uintptr_t)zv_sensor_float, 0};
  symbols[count++] = (nxloader_symbol){"ASensor_getMinDelay",
                                       (uintptr_t)zv_sensor_zero, 0};
  symbols[count++] =
      (nxloader_symbol){"ASensor_getName", (uintptr_t)zv_sensor_string, 0};
  symbols[count++] = (nxloader_symbol){"ASensor_getVendor",
                                       (uintptr_t)zv_sensor_string, 0};
  {
    const char *const guest_names[] = {"SHA1Init", "SHA1Update", "SHA1Final"};
    const uintptr_t implementations[] = {
        (uintptr_t)zv_sha1_init, (uintptr_t)zv_sha1_update,
        (uintptr_t)zv_sha1_final};
    for (size_t i = 0; i < 3; i++) {
      symbols[count++] =
          (nxloader_symbol){guest_names[i], implementations[i], 0};
    }
  }
  memset(&provider, 0, sizeof(provider));
  provider.struct_size = sizeof(provider);
  provider.name = "zombieville-host-libc";
  provider.symbols = symbols;
  provider.symbol_count = count;
  provider.priority = 1;
  {
    nxloader_result result =
        nxloader_registry_add_provider(registry, &provider, NULL);
    ab_log("[probe] host provider: %s symbols=%zu ptrace=%p",
           nxloader_result_string(result), count,
           dlsym(RTLD_DEFAULT, "ptrace"));
    ab_log("[probe] host aliases: strlcpy=%p __sigsetjmp=%p",
           dlsym(RTLD_DEFAULT, "strlcpy"),
           dlsym(RTLD_DEFAULT, "__sigsetjmp"));
    return result;
  }
}

static nxloader_result add_mono_compat_provider(nxloader_registry *registry) {
  static nxloader_symbol symbols[2];
  static int initialized;
  static nxloader_provider provider;
  size_t count = 0;
  uintptr_t address = 0;

  if (!registry || !g_mono_module)
    return NXLOADER_EINVAL;
  if (!initialized) {
    memset(&provider, 0, sizeof(provider));
    provider.struct_size = sizeof(provider);
    provider.name = "zombieville-mono-compat";
    provider.priority = 85;
    initialized = 1;
  }

  if (nxloader_module_find_export(g_mono_module, "mono_file_map_override",
                                  &address) == NXLOADER_OK) {
    g_mono_file_map_override = (zv_mono_file_map_override_fn)address;
    symbols[count++] = (nxloader_symbol){
        "mono_file_map_override", (uintptr_t)zv_mono_file_map_override_bridge,
        0};
  }
  if (nxloader_module_find_export(
          g_mono_module, "mono_image_open_from_data_with_name", &address) ==
      NXLOADER_OK) {
    g_mono_image_open = (zv_mono_image_open_fn)address;
    symbols[count++] = (nxloader_symbol){
        "mono_image_open_from_data_with_name",
        (uintptr_t)zv_mono_image_open_compat,
        0};
  }
  if (!count)
    return NXLOADER_EUNSUPPORTED;
  provider.symbols = symbols;
  provider.symbol_count = count;
  return nxloader_registry_add_provider(registry, &provider, NULL);
}

uintptr_t ab_sym(const char *name) {
  uintptr_t address = 0;
  if (!ab_guest || !name)
    return 0;
  if (nxloader_module_find_export(ab_guest, name, &address) != NXLOADER_OK)
    return 0;
  return address;
}

static void loader_log(void *userdata, nxloader_log_level level,
                       const char *message) {
  (void)userdata;
  if (level <= NXLOADER_LOG_INFO || ab_env_int("ZV_LOADER_LOG", 0))
    ab_log("[nxloader] %s", message ? message : "-");
}

static nxloader_module *load_raw(const char *name) {
  nxloader_config config;
  nxloader_module *module = NULL;
  size_t image_size = 0;
  void *image;
  nxloader_result result;

  nxloader_config_init(&config);
  config.expected_arch = NXLOADER_ARCH_ARMV7;
  config.log = loader_log;
  config.trampoline_pool_size = 64 * 1024;
  result = nxloader_module_create(&config, &module);
  if (result != NXLOADER_OK)
    return NULL;
  image = ab_apk_entry(name, &image_size);
  if (!image) {
    ab_log("[probe] APK entry missing: %s", name);
    nxloader_module_destroy(module);
    return NULL;
  }
  result = nxloader_module_load_memory(module, image, image_size, name);
  free(image);
  if (result != NXLOADER_OK) {
    ab_log("[probe] load %s: %s", name, nxloader_result_string(result));
    nxloader_module_destroy(module);
    return NULL;
  }
  result = nxloader_module_relocate(module);
  if (result != NXLOADER_OK) {
    ab_log("[probe] relocate %s: %s", name, nxloader_result_string(result));
    nxloader_module_destroy(module);
    return NULL;
  }
  return module;
}

static void log_module_layout(const char *name, nxloader_module *module) {
  nxloader_module_info info;
  memset(&info, 0, sizeof(info));
  info.struct_size = sizeof(info);
  if (nxloader_module_get_info(module, &info) == NXLOADER_OK)
    ab_log("[probe] %s base=%p size=%zu image=%zu vma=%#llx-%#llx", name,
           info.mapping_base, info.mapping_size, info.image_size,
           (unsigned long long)info.minimum_vma,
           (unsigned long long)info.maximum_vma);
}

static int load_guest(const char *name, nxloader_module **out) {
  nxloader_config config;
  nxloader_registry *registry = NULL;
  nxloader_resolution_report report;
  nxloader_jni_onload_options onload;
  const int32_t accepted[] = {0x00010006, 0x00010004, 0x00010002};
  int32_t version = 0;
  size_t image_size = 0;
  void *image;
  nxloader_result result;

  nxloader_config_init(&config);
  config.expected_arch = NXLOADER_ARCH_ARMV7;
  config.log = loader_log;
  config.trampoline_pool_size = 64 * 1024;
  result = nxloader_module_create(&config, out);
  if (result != NXLOADER_OK) {
    ab_log("[probe] create %s: %s", name, nxloader_result_string(result));
    return 0;
  }

  image = ab_apk_entry(name, &image_size);
  if (!image) {
    ab_log("[probe] APK entry missing: %s", name);
    return 0;
  }
  result = nxloader_module_load_memory(*out, image, image_size, name);
  free(image);
  if (result != NXLOADER_OK) {
    ab_log("[probe] load %s: %s", name, nxloader_result_string(result));
    return 0;
  }
  result = nxloader_module_relocate(*out);
  if (result != NXLOADER_OK) {
    ab_log("[probe] relocate %s: %s", name, nxloader_result_string(result));
    return 0;
  }

  if (nxloader_registry_create(&registry) != NXLOADER_OK)
    return 0;
  nxloader_softfp_add_libm(registry, "zombieville-softfp-libm", 5, NULL);
  add_system_provider(registry);
  ab_add_bionic_provider(registry);
  ab_add_pthread_provider(registry);
  ab_add_stdio_provider(registry);

  memset(&report, 0, sizeof(report));
  report.struct_size = sizeof(report);
  result = nxloader_module_resolve(*out, registry, 0, &report);
  ab_log("[probe] resolve %s: %s imports=%zu missing=%zu first=%s", name,
         nxloader_result_string(result), report.imports_resolved,
         report.unresolved_strong,
         report.first_unresolved ? report.first_unresolved : "-");
  nxloader_registry_destroy(registry);
  if (result != NXLOADER_OK)
    return 0;

  result = nxloader_module_finalize(*out);
  if (result != NXLOADER_OK) {
    ab_log("[probe] finalize %s: %s", name, nxloader_result_string(result));
    return 0;
  }
  result = nxloader_module_call_initializers(*out);
  if (result != NXLOADER_OK) {
    ab_log("[probe] init %s: %s", name, nxloader_result_string(result));
    return 0;
  }
  memset(&onload, 0, sizeof(onload));
  onload.struct_size = sizeof(onload);
  onload.java_vm = ab_jni_vm();
  onload.accepted_versions = accepted;
  onload.accepted_version_count = sizeof(accepted) / sizeof(accepted[0]);
  onload.flags = NXLOADER_JNI_ONLOAD_OPTIONAL;
  result = nxloader_module_call_jni_onload(*out, &onload, &version);
  ab_log("[probe] JNI_OnLoad %s: %s version=0x%x", name,
         nxloader_result_string(result), (unsigned)version);
  return result == NXLOADER_OK;
}

int main(int argc, char **argv) {
  const char *game_dir = argc > 1 ? argv[1] : ".";
  SDL_Window *window = NULL;
  SDL_GLContext context = NULL;
  int width = ab_env_int("ZV_WIDTH", 640);
  int height = ab_env_int("ZV_HEIGHT", 480);
  nxloader_module *main_module;
  nxloader_module *unity_module;
  nxloader_module *mono_module;
  nxloader_module *gpg_module;
  nxloader_registry *registry = NULL;
  nxloader_resolution_report report;
  nxloader_result result;

  if (!getenv("ZV_DISABLE_CRASH_HANDLER"))
    zv_install_crash_handler();
  ab_log_open(game_dir);
  ab_jni_init();
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER |
              SDL_INIT_JOYSTICK) != 0) {
    ab_log("[video] SDL_Init falhou: %s", SDL_GetError());
    return 2;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  window = SDL_CreateWindow("Zombieville USA", SDL_WINDOWPOS_UNDEFINED,
                            SDL_WINDOWPOS_UNDEFINED, width, height,
                            SDL_WINDOW_OPENGL);
  if (!window) {
    ab_log("[video] SDL_CreateWindow falhou: %s", SDL_GetError());
    return 2;
  }
  context = SDL_GL_CreateContext(window);
  if (!context) {
    ab_log("[video] SDL_GL_CreateContext falhou: %s", SDL_GetError());
    return 2;
  }
  ab_log("[video] GL vendor=%s renderer=%s version=%s extensions=%s",
         glGetString(GL_VENDOR), glGetString(GL_RENDERER),
         glGetString(GL_VERSION), glGetString(GL_EXTENSIONS));
  SDL_GL_SetSwapInterval(ab_env_int("ZV_SWAP_INTERVAL", 1));
  SDL_ShowCursor(SDL_DISABLE);
  zv_egl_set_window(window, context, width, height);
  ab_log("[video] SDL GLES window pronta: %dx%d", width, height);
  if (ab_apk_open(ab_apk_path()) != 0)
    return 3;
  if (ab_apk_extract_assets(game_dir) != 0)
    return 3;
  main_module = load_raw("lib/armeabi-v7a/libmain.so");
  unity_module = load_raw("lib/armeabi-v7a/libunity.so");
  mono_module = load_raw("lib/armeabi-v7a/libmono.so");
  gpg_module = load_raw("lib/armeabi-v7a/libgpg.so");
  if (!main_module || !unity_module || !mono_module)
    return 4;
  if (!gpg_module)
    ab_log("[probe] optional libgpg.so unavailable; Google Play bridge disabled");
  log_module_layout("libmain.so", main_module);
  log_module_layout("libunity.so", unity_module);
  log_module_layout("libmono.so", mono_module);
  g_main_module = main_module;
  g_unity_module = unity_module;
  g_mono_module = mono_module;
  g_gpg_module = gpg_module;
  ab_guest = unity_module;

  if (nxloader_registry_create(&registry) != NXLOADER_OK)
    return 5;
  g_runtime_registry = registry;
  nxloader_softfp_add_libm(registry, "zombieville-softfp-libm", 5, NULL);
  result = add_system_provider(registry);
  ab_log("[probe] add host provider: %s", nxloader_result_string(result));
  result = zv_egl_add_provider(registry);
  ab_log("[probe] add SDL EGL provider: %s", nxloader_result_string(result));
  result = ab_add_bionic_provider(registry);
  ab_log("[probe] add bionic provider: %s", nxloader_result_string(result));
  result = ab_add_pthread_provider(registry);
  ab_log("[probe] add pthread provider: %s", nxloader_result_string(result));
  result = ab_add_stdio_provider(registry);
  ab_log("[probe] add stdio provider: %s", nxloader_result_string(result));
  result = ab_add_gl_provider(registry);
  ab_log("[probe] add GLES provider: %s", nxloader_result_string(result));
  result = add_mono_compat_provider(registry);
  ab_log("[probe] add Mono compatibility provider: %s",
         nxloader_result_string(result));
  result = nxloader_registry_add_module(registry, main_module, "libmain.so",
                                        100, NULL);
  ab_log("[probe] register libmain: %s", nxloader_result_string(result));
  result = nxloader_registry_add_module(registry, unity_module, "libunity.so",
                                        90, NULL);
  ab_log("[probe] register libunity: %s", nxloader_result_string(result));
  result = nxloader_registry_add_module(registry, mono_module, "libmono.so",
                                        80, NULL);
  ab_log("[probe] register libmono: %s", nxloader_result_string(result));
  if (gpg_module) {
    result = nxloader_registry_add_module(registry, gpg_module, "libgpg.so",
                                          70, NULL);
    ab_log("[probe] register libgpg: %s", nxloader_result_string(result));
  }

  {
    nxloader_module *modules[] = {main_module, unity_module, mono_module,
                                  gpg_module};
    const char *names[] = {"libmain.so", "libunity.so", "libmono.so",
                           "libgpg.so"};
    const size_t module_count = sizeof(modules) / sizeof(modules[0]);
    for (size_t index = 0; index < module_count; index++) {
      nxloader_module *module = modules[index];
      if (!module)
        continue;
    memset(&report, 0, sizeof(report));
    report.struct_size = sizeof(report);
    result = nxloader_module_resolve(module, registry,
                                      NXLOADER_RESOLVE_ALLOW_UNRESOLVED,
                                      &report);
      ab_log("[probe] stack resolve %s: %s imports=%zu missing=%zu first=%s",
             names[index],
           nxloader_result_string(result), report.imports_resolved,
           report.unresolved_strong,
           report.first_unresolved ? report.first_unresolved : "-");
    }
  }
  ab_log("[probe] module relocation/resolve completed");

  result = nxloader_module_finalize(main_module);
  if (result != NXLOADER_OK)
    ab_log("[probe] finalize libmain: %s", nxloader_result_string(result));
  result = nxloader_module_call_initializers(main_module);
  if (result != NXLOADER_OK)
    ab_log("[probe] init libmain: %s", nxloader_result_string(result));
  {
    nxloader_jni_onload_options onload;
    const int32_t accepted[] = {0x00010006, 0x00010004, 0x00010002};
    int32_t version = 0;
    memset(&onload, 0, sizeof(onload));
    onload.struct_size = sizeof(onload);
    onload.java_vm = ab_jni_vm();
    onload.accepted_versions = accepted;
    onload.accepted_version_count = sizeof(accepted) / sizeof(accepted[0]);
    onload.flags = NXLOADER_JNI_ONLOAD_OPTIONAL;
    result = nxloader_module_call_jni_onload(main_module, &onload, &version);
    ab_log("[probe] JNI_OnLoad libmain: %s version=0x%x",
           nxloader_result_string(result), (unsigned)version);
  }
  {
    void *load = ab_jni_native("com/unity3d/player/NativeLoader", "load");
    void *klass = ab_jni_new_object("com/unity3d/player/NativeLoader");
    void *path = ab_jni_new_string(game_dir);
    if (!load) {
      ab_log("[probe] NativeLoader.load was not registered");
    } else {
      int loaded = ((int (*)(void *, void *, void *))load)(
          ab_jni_env(), klass, path);
      ab_log("[probe] NativeLoader.load -> %d unity_state=%s", loaded,
             nxloader_state_string(nxloader_module_get_state(unity_module)));
    }
  }
  ab_log("[probe] libmain bring-up completed");

  {
    void *unity_object = ab_jni_new_object("com/unity3d/player/UnityPlayer");
    void *activity = ab_jni_new_object("android/app/Activity");
    void *surface = ab_jni_new_object("android/view/Surface");
    const char *native_file_path = ab_apk_path();
    void *apk_path_string = ab_jni_new_string(native_file_path);
    typedef void (*InitJniFn)(void *, void *, void *);
    typedef void (*StringFn)(void *, void *, void *);
    typedef void (*IntFn)(void *, void *, int32_t);
    typedef void (*RecreateFn)(void *, void *, void *);
    typedef void (*ResizeFn)(void *, void *, int32_t, int32_t, int32_t, int32_t);
    typedef void (*FocusFn)(void *, void *, uint8_t);
    typedef void (*VoidFn)(void *, void *);
    typedef uint8_t (*BoolFn)(void *, void *);
    zv_input_inject_fn inject = (zv_input_inject_fn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeInjectEvent");
    StringFn native_file = (StringFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeFile");
    InitJniFn init_jni = (InitJniFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "initJni");
    IntFn set_default_display = (IntFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeSetDefaultDisplay");
    RecreateFn recreate = (RecreateFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeRecreateGfxState");
    ResizeFn resize = (ResizeFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeResize");
    FocusFn focus = (FocusFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeFocusChanged");
    VoidFn resume = (VoidFn)ab_jni_native("com/unity3d/player/UnityPlayer",
                                          "nativeResume");
    BoolFn render = (BoolFn)ab_jni_native("com/unity3d/player/UnityPlayer",
                                          "nativeRender");
    VoidFn pause = (VoidFn)ab_jni_native("com/unity3d/player/UnityPlayer",
                                         "nativePause");
    int max_seconds = ab_env_int("ZV_MAX_SECONDS", 0);
    int perf_trace = ab_env_int("ZV_PERF_TRACE", 0) != 0;
    Uint32 started = SDL_GetTicks();

    if (!init_jni || !recreate || !focus || !resume || !render) {
      ab_log("[unity] nativo obrigatorio ausente");
      return 6;
    }
    if (native_file) {
      ab_log("[unity] nativeFile %s", native_file_path);
      native_file(ab_jni_env(), unity_object, apk_path_string);
    }
    ab_log("[unity] initJni");
    init_jni(ab_jni_env(), unity_object, activity);
    if (set_default_display) {
      ab_log("[unity] nativeSetDefaultDisplay 0");
      set_default_display(ab_jni_env(), unity_object, 0);
    }
    ab_log("[unity] nativeRecreateGfxState");
    recreate(ab_jni_env(), unity_object, surface);
    if (resize) {
      ab_log("[unity] nativeResize 0,0 %dx%d", width, height);
      resize(ab_jni_env(), unity_object, 0, 0, width, height);
    }
    focus(ab_jni_env(), unity_object, 1);
    resume(ab_jni_env(), unity_object);
    zv_input_set_display_size(width, height);
    zv_input_set_touch_rotation(ab_env_int("ZV_TOUCH_ROTATION", 0));
    zv_input_init();
    ab_log("[unity] render loop iniciado");
    unsigned frame = 0;
    Uint32 previous_frame_start = 0;
    for (;;) {
      Uint32 frame_start = SDL_GetTicks();
      Uint32 input_start = frame_start;
      if (zv_input_pump(ab_jni_env(), unity_object, inject))
        max_seconds = 1;
      if (perf_trace && SDL_GetTicks() - input_start >= 25u)
        ab_log("[perf] input frame=%u duration_ms=%u", frame,
               SDL_GetTicks() - input_start);
      if (perf_trace && previous_frame_start != 0 &&
          frame_start - previous_frame_start >= 25u)
        ab_log("[perf] frame=%u interval_ms=%u", frame,
               frame_start - previous_frame_start);
      if (frame < 4 || (frame % 120u) == 0)
        ab_log("[unity] nativeRender frame=%u begin", frame);
      if (!render(ab_jni_env(), unity_object)) {
        ab_log("[unity] nativeRender pediu encerramento");
        break;
      }
      if (perf_trace && SDL_GetTicks() - frame_start >= 25u)
        ab_log("[perf] render frame=%u duration_ms=%u", frame,
               SDL_GetTicks() - frame_start);
      if (frame < 4 || (frame % 120u) == 0)
        ab_log("[unity] nativeRender frame=%u return", frame);
      frame++;
      previous_frame_start = frame_start;
      if (max_seconds > 0 &&
          SDL_GetTicks() - started >= (Uint32)max_seconds * 1000u)
        break;
      SDL_Delay(1);
    }
    zv_input_shutdown();
    zv_opensles_shutdown();
    if (pause)
      pause(ab_jni_env(), unity_object);
  }
  ab_log("[probe] libmain bring-up completed");
  /* Unity and Mono own live global state after NativeLoader.load.  The
   * bring-up process exits directly instead of unmapping those modules. */
  return 0;
}
