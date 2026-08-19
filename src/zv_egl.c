/* SDL-owned EGL/ANativeWindow facade for Unity's Android graphics calls. */
#define _GNU_SOURCE

#include <EGL/egl.h>
#include <SDL.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ab_port.h"
#include "zv_cursor.h"

typedef struct {
  uint32_t magic;
  int width;
  int height;
} ZvWindow;

typedef struct {
  uint32_t magic;
  int pbuffer;
  int width;
  int height;
} ZvSurface;

typedef struct {
  uint32_t magic;
  SDL_GLContext context;
} ZvContext;

#define ZV_WINDOW_MAGIC UINT32_C(0x5a56574e)
#define ZV_SURFACE_MAGIC UINT32_C(0x5a565346)
#define ZV_CONTEXT_MAGIC UINT32_C(0x5a564354)

static SDL_Window *g_window;
static SDL_GLContext g_gl;
static int g_width = 640;
static int g_height = 480;
static unsigned char g_display_token;
static unsigned char g_config_token;
static ZvWindow g_window_token;
static ZvSurface g_window_surface;
static ZvSurface g_pbuffer_surface;
static ZvContext g_context_token;
static _Thread_local ZvContext *g_current_context;
static _Thread_local ZvSurface *g_current_draw;
static _Thread_local ZvSurface *g_current_read;

static int egl_trace_enabled(void) { return ab_env_int("ZV_EGL_TRACE", 0); }

void zv_egl_set_window(SDL_Window *window, SDL_GLContext context, int width,
                       int height) {
  g_window = window;
  g_gl = context;
  g_width = width > 0 ? width : 640;
  g_height = height > 0 ? height : 480;
  g_window_token.magic = ZV_WINDOW_MAGIC;
  g_window_token.width = g_width;
  g_window_token.height = g_height;
  g_window_surface.magic = ZV_SURFACE_MAGIC;
  g_window_surface.pbuffer = 0;
  g_window_surface.width = g_width;
  g_window_surface.height = g_height;
  g_pbuffer_surface.magic = ZV_SURFACE_MAGIC;
  g_pbuffer_surface.pbuffer = 1;
  g_pbuffer_surface.width = 16;
  g_pbuffer_surface.height = 16;
  g_context_token.magic = ZV_CONTEXT_MAGIC;
  g_context_token.context = context;
}

static void *window_from_surface(void *env, void *surface) {
  (void)env;
  (void)surface;
  return &g_window_token;
}

static int window_acquire(void *window) {
  return window && ((ZvWindow *)window)->magic == ZV_WINDOW_MAGIC ? 0 : -1;
}

static int window_release(void *window) {
  (void)window;
  return 0;
}

static int window_width(void *window) {
  ZvWindow *value = window;
  return value && value->magic == ZV_WINDOW_MAGIC ? value->width : g_width;
}

static int window_height(void *window) {
  ZvWindow *value = window;
  return value && value->magic == ZV_WINDOW_MAGIC ? value->height : g_height;
}

static int window_format(void *window) {
  (void)window;
  return 1; /* WINDOW_FORMAT_RGBA_8888 */
}

static int window_geometry(void *window, int width, int height, int format) {
  ZvWindow *value = window;
  (void)format;
  if (!value || value->magic != ZV_WINDOW_MAGIC)
    return -1;
  if (width > 0)
    value->width = width;
  if (height > 0)
    value->height = height;
  return 0;
}

static int window_lock(void *window, void *buffer, void *dirty) {
  (void)window;
  (void)buffer;
  (void)dirty;
  return -1;
}

static int window_unlock_and_post(void *window) {
  (void)window;
  return 0;
}

static EGLDisplay egl_get_display(EGLNativeDisplayType native_display) {
  if (egl_trace_enabled())
    ab_log("[egl] getDisplay native=%p -> %p", native_display,
           &g_display_token);
  (void)native_display;
  return (EGLDisplay)&g_display_token;
}

static EGLint egl_get_error(void) { return EGL_SUCCESS; }

static EGLBoolean egl_initialize(EGLDisplay display, EGLint *major,
                                 EGLint *minor) {
  (void)display;
  if (major)
    *major = 1;
  if (minor)
    *minor = 4;
  if (egl_trace_enabled())
    ab_log("[egl] initialize display=%p", display);
  return EGL_TRUE;
}

static EGLBoolean egl_terminate(EGLDisplay display) {
  (void)display;
  return EGL_TRUE;
}

static EGLBoolean egl_choose_config(EGLDisplay display,
                                    const EGLint *attributes,
                                    EGLConfig *configs, EGLint config_size,
                                    EGLint *num_config) {
  (void)display;
  (void)attributes;
  if (configs && config_size > 0)
    configs[0] = (EGLConfig)&g_config_token;
  if (num_config)
    *num_config = 1;
  if (egl_trace_enabled())
    ab_log("[egl] chooseConfig size=%d -> %d", config_size,
           num_config ? *num_config : -1);
  return EGL_TRUE;
}

static EGLBoolean egl_get_config_attrib(EGLDisplay display, EGLConfig config,
                                        EGLint attribute, EGLint *value) {
  (void)display;
  if (!config || config != (EGLConfig)&g_config_token || !value)
    return EGL_FALSE;
  switch (attribute) {
  case EGL_BUFFER_SIZE:
    *value = 32;
    break;
  case EGL_RED_SIZE:
  case EGL_GREEN_SIZE:
  case EGL_BLUE_SIZE:
  case EGL_ALPHA_SIZE:
    *value = 8;
    break;
  case EGL_DEPTH_SIZE:
    *value = 16;
    break;
  case EGL_STENCIL_SIZE:
    *value = 0;
    break;
  case EGL_CONFIG_ID:
    *value = 1;
    break;
  case EGL_SURFACE_TYPE:
    *value = EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
    break;
  case EGL_LEVEL:
  case EGL_MAX_PBUFFER_WIDTH:
  case EGL_MAX_PBUFFER_HEIGHT:
    *value = attribute == EGL_MAX_PBUFFER_WIDTH ||
                     attribute == EGL_MAX_PBUFFER_HEIGHT
                 ? 4096
                 : 0;
    break;
  case EGL_NATIVE_VISUAL_ID:
    *value = 1;
    break;
  case EGL_NATIVE_RENDERABLE:
    *value = EGL_TRUE;
    break;
  case EGL_MIN_SWAP_INTERVAL:
    *value = 0;
    break;
  case EGL_MAX_SWAP_INTERVAL:
    *value = 1;
    break;
  case EGL_SAMPLE_BUFFERS:
  case EGL_SAMPLES:
  case EGL_LUMINANCE_SIZE:
  case EGL_ALPHA_MASK_SIZE:
  case EGL_TRANSPARENT_RED_VALUE:
  case EGL_TRANSPARENT_GREEN_VALUE:
  case EGL_TRANSPARENT_BLUE_VALUE:
    *value = 0;
    break;
  case EGL_COLOR_BUFFER_TYPE:
    *value = EGL_RGB_BUFFER;
    break;
  case EGL_TRANSPARENT_TYPE:
    *value = EGL_NONE;
    break;
  case EGL_BIND_TO_TEXTURE_RGB:
  case EGL_BIND_TO_TEXTURE_RGBA:
    *value = EGL_FALSE;
    break;
  case EGL_RENDERABLE_TYPE:
  case EGL_CONFORMANT:
    *value = EGL_OPENGL_ES2_BIT;
    break;
  default:
    *value = 0;
    break;
  }
  if (egl_trace_enabled())
    ab_log("[egl] getConfigAttrib %#x -> %d", attribute, *value);
  return EGL_TRUE;
}

static EGLSurface egl_create_window_surface(EGLDisplay display, EGLConfig config,
                                            EGLNativeWindowType native_window,
                                            const EGLint *attributes) {
  (void)display;
  (void)config;
  (void)native_window;
  (void)attributes;
  if (egl_trace_enabled())
    ab_log("[egl] createWindowSurface -> %p", &g_window_surface);
  return (EGLSurface)&g_window_surface;
}

static EGLSurface egl_create_pbuffer_surface(EGLDisplay display,
                                             EGLConfig config,
                                             const EGLint *attributes) {
  (void)display;
  (void)config;
  if (attributes) {
    for (const EGLint *item = attributes; item[0] != EGL_NONE; item += 2) {
      if (item[0] == EGL_WIDTH && item[1] > 0)
        g_pbuffer_surface.width = item[1];
      if (item[0] == EGL_HEIGHT && item[1] > 0)
        g_pbuffer_surface.height = item[1];
    }
  }
  return (EGLSurface)&g_pbuffer_surface;
}

static EGLBoolean egl_destroy_surface(EGLDisplay display, EGLSurface surface) {
  (void)display;
  (void)surface;
  return EGL_TRUE;
}

static EGLContext egl_create_context(EGLDisplay display, EGLConfig config,
                                     EGLContext share,
                                     const EGLint *attributes) {
  (void)display;
  (void)config;
  (void)share;
  (void)attributes;
  if (egl_trace_enabled())
    ab_log("[egl] createContext -> %p", &g_context_token);
  return (EGLContext)&g_context_token;
}

static EGLBoolean egl_destroy_context(EGLDisplay display, EGLContext context) {
  (void)display;
  if (g_current_context == (ZvContext *)context) {
    g_current_context = NULL;
    g_current_draw = NULL;
    g_current_read = NULL;
  }
  return EGL_TRUE;
}

static EGLBoolean egl_make_current(EGLDisplay display, EGLSurface draw,
                                   EGLSurface read, EGLContext context) {
  ZvSurface *draw_surface = (ZvSurface *)draw;
  ZvContext *value = (ZvContext *)context;
  (void)display;
  if (context == EGL_NO_CONTEXT || draw == EGL_NO_SURFACE) {
    if (g_window)
      SDL_GL_MakeCurrent(g_window, NULL);
    g_current_context = NULL;
    g_current_draw = NULL;
    g_current_read = NULL;
    if (egl_trace_enabled())
      ab_log("[egl] makeCurrent clear");
    return EGL_TRUE;
  }
  if (!value || value->magic != ZV_CONTEXT_MAGIC ||
      !draw_surface || draw_surface->magic != ZV_SURFACE_MAGIC)
    return EGL_FALSE;
  if (g_window && g_gl && SDL_GL_MakeCurrent(g_window, g_gl) != 0) {
    if (egl_trace_enabled())
      ab_log("[egl] makeCurrent SDL failure: %s", SDL_GetError());
    return EGL_FALSE;
  }
  g_current_context = value;
  g_current_draw = draw_surface;
  g_current_read = (ZvSurface *)read;
  if (egl_trace_enabled())
    ab_log("[egl] makeCurrent draw=%p context=%p", draw, context);
  return EGL_TRUE;
}

static EGLBoolean egl_query_surface(EGLDisplay display, EGLSurface surface,
                                    EGLint attribute, EGLint *value) {
  ZvSurface *item = (ZvSurface *)surface;
  (void)display;
  if (!item || item->magic != ZV_SURFACE_MAGIC || !value)
    return EGL_FALSE;
  switch (attribute) {
  case EGL_WIDTH:
    *value = item->width;
    break;
  case EGL_HEIGHT:
    *value = item->height;
    break;
  case EGL_CONFIG_ID:
    *value = 1;
    break;
  case EGL_RENDER_BUFFER:
    *value = EGL_BACK_BUFFER;
    break;
  default:
    *value = 0;
    break;
  }
  return EGL_TRUE;
}

static EGLBoolean egl_query_context(EGLDisplay display, EGLContext context,
                                    EGLint attribute, EGLint *value) {
  (void)display;
  (void)context;
  if (!value)
    return EGL_FALSE;
  *value = attribute == EGL_CONTEXT_CLIENT_VERSION ? 2 : 1;
  return EGL_TRUE;
}

static EGLContext egl_get_current_context(void) {
  return (EGLContext)g_current_context;
}

static EGLSurface egl_get_current_surface(EGLint which) {
  return (EGLSurface)(which == EGL_READ ? g_current_read : g_current_draw);
}

static EGLDisplay egl_get_current_display(void) {
  return g_current_context ? (EGLDisplay)&g_display_token : EGL_NO_DISPLAY;
}

static EGLBoolean egl_swap_buffers(EGLDisplay display, EGLSurface surface) {
  int framebuffer_width = g_width;
  int framebuffer_height = g_height;
  (void)display;
  if (g_window && g_current_draw == (ZvSurface *)surface &&
      !g_current_draw->pbuffer) {
    SDL_GL_GetDrawableSize(g_window, &framebuffer_width, &framebuffer_height);
    zv_cursor_draw(framebuffer_width, framebuffer_height);
    SDL_GL_SwapWindow(g_window);
  }
  return EGL_TRUE;
}

static EGLBoolean egl_swap_interval(EGLDisplay display, EGLint interval) {
  int requested = getenv("ZV_SWAP_INTERVAL") ? ab_env_int("ZV_SWAP_INTERVAL", interval)
                                               : interval;
  (void)display;
  return !g_window || SDL_GL_SetSwapInterval(requested) == 0 ? EGL_TRUE
                                                              : EGL_FALSE;
}

static EGLBoolean egl_bind_api(EGLenum api) {
  return api == EGL_OPENGL_ES_API ? EGL_TRUE : EGL_FALSE;
}

static const char *egl_query_string(EGLDisplay display, EGLint name) {
  (void)display;
  switch (name) {
  case EGL_VENDOR:
    return "SDL EGL";
  case EGL_VERSION:
    return "1.4";
  case EGL_CLIENT_APIS:
    return "OpenGL_ES";
  case EGL_EXTENSIONS:
  default:
    return "";
  }
}

static void *egl_get_proc_address(const char *name) {
  void *address = name ? SDL_GL_GetProcAddress(name) : NULL;
  return address ? address : (name ? dlsym(RTLD_DEFAULT, name) : NULL);
}

nxloader_result zv_egl_add_provider(nxloader_registry *registry) {
  static nxloader_symbol symbols[] = {
      {"ANativeWindow_fromSurface", (uintptr_t)window_from_surface, 0},
      {"ANativeWindow_acquire", (uintptr_t)window_acquire, 0},
      {"ANativeWindow_release", (uintptr_t)window_release, 0},
      {"ANativeWindow_getWidth", (uintptr_t)window_width, 0},
      {"ANativeWindow_getHeight", (uintptr_t)window_height, 0},
      {"ANativeWindow_getFormat", (uintptr_t)window_format, 0},
      {"ANativeWindow_setBuffersGeometry", (uintptr_t)window_geometry, 0},
      {"ANativeWindow_lock", (uintptr_t)window_lock, 0},
      {"ANativeWindow_unlockAndPost", (uintptr_t)window_unlock_and_post, 0},
      {"eglGetDisplay", (uintptr_t)egl_get_display, 0},
      {"eglInitialize", (uintptr_t)egl_initialize, 0},
      {"eglTerminate", (uintptr_t)egl_terminate, 0},
      {"eglChooseConfig", (uintptr_t)egl_choose_config, 0},
      {"eglGetConfigAttrib", (uintptr_t)egl_get_config_attrib, 0},
      {"eglCreateWindowSurface", (uintptr_t)egl_create_window_surface, 0},
      {"eglCreatePbufferSurface", (uintptr_t)egl_create_pbuffer_surface, 0},
      {"eglDestroySurface", (uintptr_t)egl_destroy_surface, 0},
      {"eglCreateContext", (uintptr_t)egl_create_context, 0},
      {"eglDestroyContext", (uintptr_t)egl_destroy_context, 0},
      {"eglMakeCurrent", (uintptr_t)egl_make_current, 0},
      {"eglQuerySurface", (uintptr_t)egl_query_surface, 0},
      {"eglQueryContext", (uintptr_t)egl_query_context, 0},
      {"eglGetCurrentContext", (uintptr_t)egl_get_current_context, 0},
      {"eglGetCurrentSurface", (uintptr_t)egl_get_current_surface, 0},
      {"eglGetCurrentDisplay", (uintptr_t)egl_get_current_display, 0},
      {"eglSwapBuffers", (uintptr_t)egl_swap_buffers, 0},
      {"eglSwapInterval", (uintptr_t)egl_swap_interval, 0},
      {"eglGetError", (uintptr_t)egl_get_error, 0},
      {"eglGetProcAddress", (uintptr_t)egl_get_proc_address, 0},
      {"eglBindAPI", (uintptr_t)egl_bind_api, 0},
      {"eglQueryString", (uintptr_t)egl_query_string, 0},
  };
  nxloader_provider provider;
  memset(&provider, 0, sizeof(provider));
  provider.struct_size = sizeof(provider);
  provider.name = "zombieville-sdl-egl";
  provider.symbols = symbols;
  provider.symbol_count = sizeof(symbols) / sizeof(symbols[0]);
  provider.priority = 60;
  return nxloader_registry_add_provider(registry, &provider, NULL);
}
