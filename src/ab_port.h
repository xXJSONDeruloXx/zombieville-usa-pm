/* ab_port.h — internal contract for the Zombieville USA Unity bridge.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef AB_PORT_H
#define AB_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "nxloader.h"

typedef struct SDL_Window SDL_Window;
typedef void *SDL_GLContext;

/* ---------- log persistente (O_SYNC na pasta do port) ---------- */
void ab_log_open(const char *gamedir);
void ab_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ab_log_close(void);
int ab_env_int(const char *name, int fallback);

/* ---------- caminhos ---------- */
const char *ab_gamedir(void);   /* pasta do executável */
const char *ab_filesdir(void);  /* "filesDir" do Android → saves/ */
const char *ab_cachedir(void);
const char *ab_apk_path(void);

/* ---------- APK / assets ---------- */
int ab_apk_open(const char *path);
void ab_apk_close(void);
/* Nome relativo a "assets/" dentro do APK. Devolve ponteiro estável e tamanho.
 * STORED = ponteiro direto pro mmap (zero cópia); DEFLATE = buffer inflado. */
const void *ab_apk_asset(const char *name, size_t *out_size, int *out_owned);
int ab_apk_has(const char *name);
int ab_apk_extract_assets(const char *root);
/* Entrada crua do zip pelo caminho completo; o chamador libera com free(). */
void *ab_apk_entry(const char *zip_path, size_t *out_size);

/* ---------- providers de símbolo (bionic) ---------- */
nxloader_result ab_add_bionic_provider(nxloader_registry *registry);
nxloader_result ab_add_pthread_provider(nxloader_registry *registry);
nxloader_result ab_add_stdio_provider(nxloader_registry *registry);
nxloader_result ab_add_gl_provider(nxloader_registry *registry);
int ab_gl_provider_exports(void *handle);
void zv_egl_set_window(SDL_Window *window, SDL_GLContext context, int width,
                       int height);
nxloader_result zv_egl_add_provider(nxloader_registry *registry);

/* ---------- fake JNI ---------- */
void *ab_jni_env(void);
void *ab_jni_vm(void);
void ab_jni_init(void);
void *ab_jni_native(const char *cls, const char *name);
void *ab_jni_new_object(const char *cls);
void *ab_jni_new_string(const char *utf);
void ab_jni_set_gamepad_available(int available);
void *ab_jni_key_event(int action, int keycode, int scancode);
void *ab_jni_touch_event(int action, float x, float y);
void *ab_jni_motion_event(float lx, float ly, float rx, float ry, float lt,
                          float rt, float hat_x, float hat_y);
/* callbacks que o falso-JNI precisa pedir ao main */
typedef struct ab_jni_hooks {
  int (*display_width)(void);
  int (*display_height)(void);
  int (*ppi)(void);
  void (*audio_create)(int64_t mixer, int rate, int channels, int bits, int bufbytes);
  int (*audio_start)(void);
  void (*audio_stop)(void);
  void (*quit_requested)(void);
  /* EGLWrapper: no APK ele é Java, então o contexto é NOSSO */
  int (*egl_current_context)(void);
  int (*egl_create_shared)(int handle);
  void (*egl_destroy_shared)(int handle);
  int (*egl_register_thread)(int handle);
  void (*egl_unregister_thread)(void);
} ab_jni_hooks;
void ab_jni_set_hooks(const ab_jni_hooks *hooks);

/* ---------- módulo do jogo ---------- */
extern nxloader_module *ab_guest;
uintptr_t ab_sym(const char *name);
void *ab_guest_dlopen(const char *name, int flags);
void *ab_guest_dlsym(void *handle, const char *name);
int ab_guest_dlclose(void *handle);
const char *ab_guest_dlerror(void);

#endif /* AB_PORT_H */
