/* ab_jni.c — JNIEnv/JavaVM falsos para o Unity Android do Zombieville USA.
 *
 * A ponte deste jogo preserva as chamadas Android que o Unity Mono do APK
 * faz. O restante do SDK é neutralizado para que o fluxo offline continue.
 *
 * Modelo: `jclass` e `jmethodID` são strings internadas; o despacho é por
 * "Classe::metodo". O que não tem handler é LOGADO uma vez (com a assinatura)
 * e devolve um valor neutro do tipo certo — é assim que o volume de stubs de
 * SDK (ads, billing, social, Firebase, HockeyApp) some sem travar o fluxo.
 *
 * Regras duras já pagas em outros ports e mantidas aqui:
 *   - retorno de OBJETO nunca é NULL (string vazia / objeto genérico);
 *   - a LARGURA do retorno tem que bater com a assinatura;
 *   - todo handler usa pcs("aapcs") porque o convidado é softfp.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ab_port.h"
#include "ab_locale.h"

#define SF __attribute__((pcs("aapcs")))

typedef int32_t jint;
typedef int64_t jlong;
typedef uint8_t jboolean;
typedef int8_t jbyte;
typedef uint16_t jchar;
typedef int16_t jshort;
typedef float jfloat;
typedef double jdouble;

typedef union ZvJValue {
  void *l;
  jint i;
  jlong j;
  jdouble d;
} ZvJValue;

#define JNI_VTABLE_SLOTS 240
#define VM_VTABLE_SLOTS 16

static uintptr_t g_env_vtable[JNI_VTABLE_SLOTS];
static uintptr_t g_vm_vtable[VM_VTABLE_SLOTS];
static const void *g_env = g_env_vtable;
static const void *g_vm = g_vm_vtable;
static ab_jni_hooks g_hooks;

/* ==================== objetos falsos ==================== */

#define TAG_CLASS 0x43u
#define TAG_OBJ 0x4Fu
#define TAG_STR 0x53u
#define TAG_ARR 0x41u

typedef struct AbObj {
  uint32_t tag;
  const char *cls;
  void *input_data;
} AbObj;

typedef struct AbStr {
  AbObj base;
  char *utf;
  jchar *utf16;
} AbStr;

typedef struct AbArr {
  AbObj base;
  int length;
  int elem_size;
  void *data;
} AbArr;

/* Android's nativeInjectEvent path reads an input object after the injection
 * call returns. Keep an independent snapshot per event so a later SDL event
 * cannot overwrite the fields Unity is still consuming. */
#define AB_INPUT_AXIS_COUNT 48
#define AB_INPUT_EVENT_RING 512

enum {
  AB_INPUT_KEY = 1,
  AB_INPUT_MOTION = 2,
};

typedef struct AbInputPayload {
  int kind;
  int action;
  int keycode;
  int source;
  int device_id;
  int meta_state;
  int repeat;
  int scancode;
  int flags;
  int unicode;
  int button_state;
  int64_t event_time;
  int64_t down_time;
  float axis[AB_INPUT_AXIS_COUNT];
} AbInputPayload;

typedef struct AbInputEvent {
  AbObj object;
  AbInputPayload payload;
} AbInputEvent;

static AbInputEvent g_input_events[AB_INPUT_EVENT_RING];
static unsigned g_input_event_next;
static int64_t g_key_down_time[256];
static int64_t g_touch_down_time;
static void *g_touch_device;
static void *g_gamepad_device;
static int g_gamepad_available;

/* The fake JNI is shared by Unity's render thread and its Choreographer
 * callback thread. Keep its small object/metadata tables coherent while
 * retaining the real callback thread that Unity expects. */
static pthread_mutex_t g_jni_lock;
static pthread_once_t g_jni_lock_once = PTHREAD_ONCE_INIT;

static void jni_lock_init(void) {
  pthread_mutexattr_t attributes;
  pthread_mutexattr_init(&attributes);
  pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&g_jni_lock, &attributes);
  pthread_mutexattr_destroy(&attributes);
}

static void jni_lock(void) {
  pthread_once(&g_jni_lock_once, jni_lock_init);
  pthread_mutex_lock(&g_jni_lock);
}

static void jni_unlock(void) { pthread_mutex_unlock(&g_jni_lock); }

/* ---- nomes internados (classes e membros) ---- */
#define INTERN_MAX 1024
static char g_intern[INTERN_MAX][160];
static int g_intern_count;

static const char *intern(const char *text) {
  const char *result;
  int i;
  if (!text)
    text = "?";
  jni_lock();
  for (i = 0; i < g_intern_count; i++)
    if (strcmp(g_intern[i], text) == 0)
      goto found;
  if (g_intern_count >= INTERN_MAX) {
    result = g_intern[0];
    jni_unlock();
    return result;
  }
  snprintf(g_intern[g_intern_count], sizeof(g_intern[0]), "%s", text);
  result = g_intern[g_intern_count++];
  jni_unlock();
  return result;

found:
  result = g_intern[i];
  jni_unlock();
  return result;
}

#define CLASS_MAX 256
static AbObj g_classes[CLASS_MAX];
static int g_class_count;

static AbObj *class_ref(const char *name) {
  const char *interned = intern(name);
  AbObj *result;
  int i;
  jni_lock();
  for (i = 0; i < g_class_count; i++)
    if (g_classes[i].cls == interned)
      goto found;
  if (g_class_count >= CLASS_MAX) {
    result = &g_classes[0];
    jni_unlock();
    return result;
  }
  g_classes[g_class_count].tag = TAG_CLASS;
  g_classes[g_class_count].cls = interned;
  result = &g_classes[g_class_count++];
  jni_unlock();
  return result;

found:
  result = &g_classes[i];
  jni_unlock();
  return result;
}

/* Um membro guarda "Classe::nome" (chave de despacho) e a assinatura. */
typedef struct AbMember {
  const char *key; /* "com/rovio/fusion/Globals::getActivity" */
  const char *sig;
  const char *name;
} AbMember;

#define MEMBER_MAX 1024
static AbMember g_members[MEMBER_MAX];
static int g_member_count;

typedef struct {
  const char *cls;
  const char *name;
  const char *sig;
  void *fn;
} AbNative;

#define NATIVE_MAX 512
static AbNative g_natives[NATIVE_MAX];
static int g_native_count;

#define SCHED_META_MAX 256
typedef struct {
  void *object;
  void *native_handle;
  unsigned proxy_flags;
  jlong long_value;
  void *method_member;
  const char *label;
} SchedMeta;
static SchedMeta g_sched_meta[SCHED_META_MAX];
static int g_sched_meta_count;

static SchedMeta *sched_meta(void *object, int create) {
  SchedMeta *result;
  int index;
  if (!object)
    return NULL;
  jni_lock();
  for (index = 0; index < g_sched_meta_count; index++)
    if (g_sched_meta[index].object == object)
      goto found;
  if (!create || g_sched_meta_count >= SCHED_META_MAX) {
    jni_unlock();
    return NULL;
  }
  result = &g_sched_meta[g_sched_meta_count++];
  memset(result, 0, sizeof(*result));
  result->object = object;
  jni_unlock();
  return result;

found:
  result = &g_sched_meta[index];
  jni_unlock();
  return result;
}

/* Objetos Android que precisam manter identidade entre upcalls. */
static void *g_activity;
static void *g_intent;
static void *g_intent_extras;
static void *g_location_manager;
static void *g_audio_manager;
static void *g_display_manager;
static void *g_display;
static void *g_package_manager;
static void *g_application_info;
static void *g_application_metadata;
static void *g_shared_preferences;
static void *g_preferences_editor;
static void *g_preferences_map;
static void *g_preferences_set;
static void *g_preferences_iterator;

enum {
  ZV_PROXY_HANDLER_CALLBACK = 1u << 0,
  ZV_PROXY_FRAME_CALLBACK = 1u << 1,
  ZV_PROXY_RUNNABLE = 1u << 2,
};

static void *g_choreo_proxy;
static void *g_choreo_looper;
static void *g_choreo_object;
static void *g_choreo_message;
static void *g_choreo_frame_method;
static void *g_choreo_handle_method;
static void *g_choreo_run_method;
static void *g_choreo_frame_args;
static void *g_choreo_handle_args;
static void *g_choreo_empty_args;
static void *g_choreo_frame_time;
static volatile int g_choreo_message_pending;
static volatile int g_choreo_thread_started;
static int g_choreo_enabled;
static __thread void *g_dispatch_target;

static int64_t choreo_monotonic_nanos(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

static AbMember *member_ref(const char *cls, const char *name,
                            const char *sig) {
  char key[160];
  const char *interned_key;
  AbMember *result;
  int i;
  snprintf(key, sizeof(key), "%s::%s", cls ? cls : "?", name ? name : "?");
  jni_lock();
  interned_key = intern(key);
  for (i = 0; i < g_member_count; i++)
    if (g_members[i].key == interned_key)
      goto found;
  if (g_member_count >= MEMBER_MAX) {
    result = &g_members[0];
    jni_unlock();
    return result;
  }
  g_members[g_member_count].key = interned_key;
  g_members[g_member_count].sig = intern(sig ? sig : "()V");
  g_members[g_member_count].name = intern(name ? name : "?");
  result = &g_members[g_member_count++];
  jni_unlock();
  return result;

found:
  result = &g_members[i];
  jni_unlock();
  return result;
}

static int member_id_valid(const void *method_id) {
  uintptr_t address = (uintptr_t)method_id;
  uintptr_t start = (uintptr_t)&g_members[0];
  int valid;
  jni_lock();
  uintptr_t end = start + (uintptr_t)g_member_count * sizeof(g_members[0]);
  valid = method_id && g_member_count > 0 && address >= start && address < end &&
          ((address - start) % sizeof(g_members[0])) == 0;
  jni_unlock();
  return valid;
}

static const char *obj_class(const void *object) {
  const AbObj *o = object;
  if (!o)
    return "";
  if (o->tag == TAG_CLASS || o->tag == TAG_OBJ || o->tag == TAG_STR ||
      o->tag == TAG_ARR)
    return o->cls ? o->cls : "";
  return "";
}

static AbObj *new_object(const char *cls) {
  AbObj *o = calloc(1, sizeof(AbObj));
  o->tag = TAG_OBJ;
  o->cls = intern(cls ? cls : "java/lang/Object");
  return o;
}

static int64_t input_monotonic_millis(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000LL + now.tv_nsec / 1000000LL;
}

static AbInputEvent *input_event_new(const char *cls, int kind) {
  AbInputEvent *event = &g_input_events[g_input_event_next++ %
                                         AB_INPUT_EVENT_RING];
  memset(event, 0, sizeof(*event));
  event->object.tag = TAG_OBJ;
  event->object.cls = intern(cls);
  event->object.input_data = &event->payload;
  event->payload.kind = kind;
  return event;
}

static AbInputPayload *input_payload(const void *object) {
  const AbObj *obj = object;
  if (!obj || obj->tag != TAG_OBJ || !obj->input_data)
    return NULL;
  {
    AbInputPayload *payload = obj->input_data;
    return payload->kind == AB_INPUT_KEY || payload->kind == AB_INPUT_MOTION
               ? payload
               : NULL;
  }
}

static void *input_device_for_id(int device_id) {
  if (device_id == 0)
    return g_touch_device;
  if (device_id == 1)
    return g_gamepad_device;
  return NULL;
}

static void *input_motion_clone(const void *source) {
  const AbInputPayload *payload = input_payload(source);
  AbInputEvent *clone;
  if (!payload || payload->kind != AB_INPUT_MOTION)
    return new_object("android/view/MotionEvent");
  clone = input_event_new("android/view/MotionEvent", AB_INPUT_MOTION);
  clone->payload = *payload;
  clone->object.input_data = &clone->payload;
  return &clone->object;
}

static void *persistent_object(const char *cls, void **slot) {
  if (!*slot)
    *slot = new_object(cls);
  return *slot;
}

static AbStr *new_string(const char *utf) {
  AbStr *s = calloc(1, sizeof(AbStr));
  s->base.tag = TAG_STR;
  s->base.cls = intern("java/lang/String");
  s->utf = strdup(utf ? utf : "");
  return s;
}

static const char *string_utf(const void *object) {
  const AbStr *s = object;
  if (s && s->base.tag == TAG_STR)
    return s->utf ? s->utf : "";
  return "";
}

static AbArr *new_array(const char *cls, int length, int elem_size) {
  AbArr *a = calloc(1, sizeof(AbArr));
  a->base.tag = TAG_ARR;
  a->base.cls = intern(cls);
  a->length = length < 0 ? 0 : length;
  a->elem_size = elem_size;
  a->data = calloc((size_t)(a->length ? a->length : 1), (size_t)elem_size);
  return a;
}

/* ==================== valor de retorno neutro ==================== */

/* Devolve o tipo de retorno da assinatura JNI (o caractere depois do ')'). */
static const char *return_type(const char *sig) {
  const char *close = sig ? strchr(sig, ')') : NULL;
  return close ? close + 1 : "V";
}

static void *neutral_object(const char *sig) {
  const char *ret = return_type(sig);
  if (ret[0] == '[') {
    if (ret[1] == 'B')
      return new_array("[B", 0, 1);
    if (ret[1] == 'I')
      return new_array("[I", 0, 4);
    if (ret[1] == 'F')
      return new_array("[F", 0, 4);
    return new_array(ret, 0, 4);
  }
  if (strncmp(ret, "Ljava/lang/String;", 18) == 0)
    return new_string("");
  if (ret[0] == 'L') {
    char cls[128];
    size_t len = strcspn(ret + 1, ";");
    if (len >= sizeof(cls))
      len = sizeof(cls) - 1;
    memcpy(cls, ret + 1, len);
    cls[len] = 0;
    return new_object(cls);
  }
  return new_object("java/lang/Object");
}

/* ==================== log de upcall não tratado ==================== */

#define UNHANDLED_MAX 512
static const char *g_unhandled[UNHANDLED_MAX];
static int g_unhandled_count;

static void log_unhandled(const AbMember *member) {
  if (!member_id_valid(member)) {
    ab_log("[jni] SEM HANDLER invalid method=%p", (const void *)member);
    return;
  }
  jni_lock();
  for (int i = 0; i < g_unhandled_count; i++)
    if (g_unhandled[i] == member->key)
      goto out;
  if (g_unhandled_count < UNHANDLED_MAX)
    g_unhandled[g_unhandled_count++] = member->key;
  ab_log("[jni] SEM HANDLER %s %s", member->key, member->sig);

out:
  jni_unlock();
}

/* ==================== despacho ==================== */

typedef struct {
  jlong j;      /* inteiros e booleanos */
  jdouble d;    /* float/double */
  void *object; /* referências */
  int handled;
  int null_object;
} AbResult;

static int is(const AbMember *m, const char *key) {
  return strcmp(m->key, key) == 0;
}

/* Contexto que o main publica (display, áudio, EGL). */
static int display_width(void) {
  return g_hooks.display_width ? g_hooks.display_width() : 640;
}
static int display_height(void) {
  return g_hooks.display_height ? g_hooks.display_height() : 480;
}

static unsigned proxy_interface_flags(void *interfaces) {
  AbArr *array = interfaces;
  unsigned flags = 0;
  if (array && array->base.tag == TAG_ARR && array->length >= 0 &&
      array->length <= 64 && array->data) {
    void **items = array->data;
    for (int i = 0; i < array->length; i++) {
      const char *name = obj_class(items[i]);
      if (strcmp(name, "android/os/Handler$Callback") == 0)
        flags |= ZV_PROXY_HANDLER_CALLBACK;
      else if (strcmp(name, "android/view/Choreographer$FrameCallback") == 0)
        flags |= ZV_PROXY_FRAME_CALLBACK;
      else if (strcmp(name, "java/lang/Runnable") == 0)
        flags |= ZV_PROXY_RUNNABLE;
    }
    return flags;
  }
  {
    const char *name = obj_class(interfaces);
    if (strcmp(name, "android/os/Handler$Callback") == 0)
      flags |= ZV_PROXY_HANDLER_CALLBACK;
    else if (strcmp(name, "android/view/Choreographer$FrameCallback") == 0)
      flags |= ZV_PROXY_FRAME_CALLBACK;
    else if (strcmp(name, "java/lang/Runnable") == 0)
      flags |= ZV_PROXY_RUNNABLE;
  }
  return flags;
}

static void *new_reflected_member(const char *reflection_class,
                                  void *target_class, const char *name,
                                  const char *signature) {
  AbObj *reflected = new_object(reflection_class);
  SchedMeta *meta = sched_meta(reflected, 1);
  if (meta)
    meta->method_member = member_ref(obj_class(target_class), name, signature);
  return reflected;
}

static void *choreo_invoke_proxy(void *proxy, const char *interface_name,
                                 void *method, void *args) {
  typedef void *(*InvokeFn)(void *, void *, jlong, void *, void *, void *)
      __attribute__((pcs("aapcs")));
  AbObj *object = proxy;
  SchedMeta *meta;
  void *invoke;
  void *interface_class;
  void *result = NULL;

  jni_lock();
  meta = sched_meta(proxy, 0);
  if (!object || object->tag != TAG_OBJ || !meta || !method || !args)
    goto out;
  invoke = ab_jni_native("bitter/jnibridge/JNIBridge", "invoke");
  if (!invoke || !meta->native_handle)
    goto out;
  interface_class = class_ref(interface_name);
  result = ((InvokeFn)invoke)(ab_jni_env(), interface_class,
                              (jlong)(uintptr_t)meta->native_handle,
                              interface_class, method, args);

out:
  jni_unlock();
  return result;
}

static int choreo_deliver_message(void) {
  void *proxy = __atomic_load_n(&g_choreo_proxy, __ATOMIC_ACQUIRE);
  if (!proxy)
    return 0;
  (void)choreo_invoke_proxy(proxy, "android/os/Handler$Callback",
                            g_choreo_handle_method, g_choreo_handle_args);
  return 1;
}

static int choreo_deliver_frame(int64_t timestamp) {
  AbObj *frame_time = g_choreo_frame_time;
  SchedMeta *meta;
  void *proxy = __atomic_load_n(&g_choreo_proxy, __ATOMIC_ACQUIRE);
  int result = 0;
  jni_lock();
  meta = sched_meta(frame_time, 0);
  if (!proxy || !frame_time || !meta)
    goto out;
  meta->long_value = timestamp;
  (void)choreo_invoke_proxy(proxy,
                            "android/view/Choreographer$FrameCallback",
                            g_choreo_frame_method, g_choreo_frame_args);
  result = 1;

out:
  jni_unlock();
  return result;
}

static void *choreo_thread_main(void *unused) {
  const int64_t period = 16666667LL;
  int64_t next;
  (void)unused;
  while (!__atomic_exchange_n(&g_choreo_message_pending, 0,
                              __ATOMIC_ACQ_REL))
    usleep(1000);
  if (!choreo_deliver_message())
    return NULL;
  next = choreo_monotonic_nanos() + period;
  for (;;) {
    while (__atomic_exchange_n(&g_choreo_message_pending, 0,
                               __ATOMIC_ACQ_REL))
      (void)choreo_deliver_message();
    {
      struct timespec until = {
          .tv_sec = next / 1000000000LL,
          .tv_nsec = next % 1000000000LL,
      };
      while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) ==
             EINTR)
        ;
    }
    (void)choreo_deliver_frame(next);
    next += period;
    {
      int64_t now = choreo_monotonic_nanos();
      if (next < now)
        next = now + period;
    }
  }
}

static void choreo_start_thread(void) {
  pthread_t thread;
  int expected = 0;
  int result;
  if (!__atomic_compare_exchange_n(&g_choreo_thread_started, &expected, 1, 0,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    return;
  result = pthread_create(&thread, NULL, choreo_thread_main, NULL);
  if (result != 0) {
    __atomic_store_n(&g_choreo_thread_started, 0, __ATOMIC_RELEASE);
    ab_log("[jni] HandlerThread start failed: %s", strerror(result));
    return;
  }
  pthread_detach(thread);
  ab_log("[jni] HandlerThread UnityChoreographer started");
}

static AbResult dispatch(const AbMember *member, va_list ap) {
  AbResult r;
  memset(&r, 0, sizeof(r));
  r.handled = 1;

  /* UnityPlayer.triggerResizeCall is a Java helper, not a no-op: the exact
   * APK invokes nativeResize(width, height, width, height) here after its
   * first splash frame.  Reproduce that bridge so the next render sees the
   * initialized framebuffer dimensions. */
  if (is(member, "com/unity3d/player/UnityPlayer::triggerResizeCall")) {
    typedef void (*ResizeFn)(void *, void *, int32_t, int32_t, int32_t, int32_t);
    ResizeFn resize = (ResizeFn)ab_jni_native(
        "com/unity3d/player/UnityPlayer", "nativeResize");
    if (resize) {
      int width = display_width();
      int height = display_height();
      ab_log("[jni] triggerResizeCall -> nativeResize %dx%d", width, height);
      resize(ab_jni_env(), g_dispatch_target, width, height, width, height);
    }
    return r;
  }

  /* ---------- Unity's asynchronous Android scheduler ---------- */
  if (g_choreo_enabled && is(member, "android/os/HandlerThread::<init>")) {
    AbObj *self = g_dispatch_target;
    SchedMeta *meta = sched_meta(self, 1);
    if (self && self->tag == TAG_OBJ && meta) {
      if (strstr(member->sig, "Ljava/lang/String;"))
        meta->label = string_utf(va_arg(ap, void *));
      self->cls = intern("android/os/HandlerThread");
    }
    return r;
  }
  if (g_choreo_enabled && is(member, "android/os/Handler::<init>")) {
    if (strstr(member->sig, "Landroid/os/Looper;"))
      (void)va_arg(ap, void *);
    if (strstr(member->sig, "Landroid/os/Handler$Callback;"))
      (void)va_arg(ap, void *);
    return r;
  }
  if (g_choreo_enabled && (is(member, "java/lang/Thread::start") ||
      is(member, "android/os/HandlerThread::start"))) {
    choreo_start_thread();
    return r;
  }
  if (g_choreo_enabled && (is(member, "android/os/HandlerThread::getLooper") ||
      is(member, "android/os/Looper::getMainLooper") ||
      is(member, "android/os/Looper::myLooper"))) {
    r.object = g_choreo_looper;
    return r;
  }
  if (g_choreo_enabled && is(member, "android/os/Handler::obtainMessage")) {
    if (strstr(member->sig, "(I)"))
      (void)va_arg(ap, jint);
    r.object = g_choreo_message;
    return r;
  }
  if (g_choreo_enabled && is(member, "android/os/Message::sendToTarget")) {
    __atomic_store_n(&g_choreo_message_pending, 1, __ATOMIC_RELEASE);
    return r;
  }
  if (g_choreo_enabled && is(member, "java/lang/System::nanoTime")) {
    r.j = choreo_monotonic_nanos();
    return r;
  }
  if (g_choreo_enabled && is(member, "android/view/Choreographer::getInstance")) {
    r.object = g_choreo_object;
    return r;
  }
  if (g_choreo_enabled &&
      is(member, "android/view/Choreographer::postFrameCallback")) {
    void *callback = va_arg(ap, void *);
    SchedMeta *meta = sched_meta(callback, 0);
    if (meta && (meta->proxy_flags & ZV_PROXY_FRAME_CALLBACK))
      __atomic_store_n(&g_choreo_proxy, callback, __ATOMIC_RELEASE);
    return r;
  }
  if (g_choreo_enabled && is(member, "java/lang/reflect/Method::getName")) {
    AbObj *self = g_dispatch_target;
    SchedMeta *meta = sched_meta(self, 0);
    AbMember *reflected = meta ? meta->method_member : NULL;
    r.object = new_string(reflected ? reflected->name : "");
    return r;
  }
  if (g_choreo_enabled && (is(member, "java/lang/Long::longValue") ||
      is(member, "java/lang/Number::longValue"))) {
    AbObj *self = g_dispatch_target;
    SchedMeta *meta = sched_meta(self, 0);
    r.j = meta ? meta->long_value : 0;
    return r;
  }
  if (g_choreo_enabled && is(member, "java/lang/Long::<init>")) {
    AbObj *self = g_dispatch_target;
    SchedMeta *meta = sched_meta(self, 1);
    if (meta)
      meta->long_value = va_arg(ap, jlong);
    return r;
  }

  /* JNI NewObject allocates the instance before invoking its constructor;
   * constructors without port-specific state are still successful no-ops. */
  if (strcmp(member->name, "<init>") == 0)
    return r;

  /* ---------- com/rovio/fusion/Globals ---------- */
  if (is(member, "com/rovio/fusion/Globals::getActivity")) {
    r.object = new_object("com/rovio/fusion/App");
    return r;
  }
  if (is(member, "com/rovio/fusion/Globals::getAPILevel")) {
    r.j = 26;
    return r;
  }
  if (is(member, "com/rovio/fusion/Globals::getPathToFileCacheDirectory")) {
    char path[1200];
    snprintf(path, sizeof(path), "%s/", ab_cachedir());
    r.object = new_string(path);
    return r;
  }
  if (is(member, "com/rovio/fusion/Globals::getConnectivityManager")) {
    r.object = new_object("android/net/ConnectivityManager");
    return r;
  }
  if (is(member, "com/rovio/fusion/Globals::isResumed") ||
      is(member, "com/rovio/fusion/Globals::isStarted")) {
    r.j = 1;
    return r;
  }
  if (is(member, "com/rovio/fusion/Globals::isPaused") ||
      is(member, "com/rovio/fusion/Globals::isStopped")) {
    r.j = 0;
    return r;
  }

  /* ---------- com/rovio/fusion/DeviceInfoWrapper ---------- */
  if (is(member, "com/rovio/fusion/DeviceInfoWrapper::getDisplayWidth")) {
    r.j = display_width();
    return r;
  }
  if (is(member, "com/rovio/fusion/DeviceInfoWrapper::getDisplayHeight")) {
    r.j = display_height();
    return r;
  }
  if (is(member, "com/rovio/fusion/DeviceInfoWrapper::getPPI")) {
    r.j = g_hooks.ppi ? g_hooks.ppi() : 160;
    return r;
  }
  if (is(member,
         "com/rovio/fusion/DeviceInfoWrapper::getDisplayDensityGroup")) {
    r.j = 160; /* mdpi: o bucket de imagem é escolhido pelo jogo, não por nós */
    return r;
  }
  if (is(member,
         "com/rovio/fusion/DeviceInfoWrapper::getDisplayConfigurationGroup")) {
    r.j = 3; /* SCREENLAYOUT_SIZE_LARGE */
    return r;
  }
  if (is(member, "com/rovio/fusion/DeviceInfoWrapper::hasSystemFeature")) {
    r.j = 0;
    return r;
  }

  /* ---------- versão / identidade ---------- */
  if (is(member,
         "com/rovio/fusion/ApplicationVersion::getApplicationVersionString")) {
    r.object = new_string("8.0.3");
    return r;
  }
  if (is(member, "com/rovio/fusion/DeviceIDCreator::getUniqueId")) {
    r.object = new_string("nextos-zombievilleusa-0001");
    return r;
  }

  /* ---------- localização: NXPORT_LANGUAGE do launcher (auto = LANG do
   * sistema, fallback en; japonês nunca por padrão) ---------- */
  if (is(member, "com/rovio/rcs/Localization::deviceLocale")) {
    r.object = new_string(ab_locale_tag());      /* pt-BR */
    return r;
  }
  if (is(member, "com/rovio/rcs/Localization::systemLocale") ||
      is(member, "java/util/Locale::getLanguage")) {
    r.object = new_string(ab_locale_language()); /* pt */
    return r;
  }
  if (is(member, "java/util/Locale::getDefault")) {
    r.object = new_object("java/util/Locale");
    return r;
  }
  if (is(member, "java/util/Locale::toString")) {
    r.object = new_string(ab_locale_underscore()); /* pt_BR */
    return r;
  }
  if (is(member, "java/util/Locale::toLanguageTag")) {
    r.object = new_string(ab_locale_tag());
    return r;
  }
  if (is(member, "java/util/Locale::getISO3Language")) {
    r.object = new_string(ab_locale_iso3_language());
    return r;
  }
  if (is(member, "java/util/Locale::getCountry")) {
    r.object = new_string(ab_locale_country());
    return r;
  }
  if (is(member, "java/util/Locale::getISO3Country")) {
    r.object = new_string(ab_locale_iso3_country());
    return r;
  }

  /* ---------- acelerômetro: o device não tem, e o jogo não precisa ------- */
  if (strncmp(member->key, "com/rovio/fusion/AccelerometerWrapper::", 39) ==
      0) {
    r.d = 0.0;
    r.j = 0;
    return r;
  }

  /* ---------- áudio ---------- */
  if (is(member, "com/rovio/fusion/AudioOutput::<init>")) {
    jlong mixer = va_arg(ap, jlong);
    jint rate = va_arg(ap, jint);
    jint channels = va_arg(ap, jint);
    jint bits = va_arg(ap, jint);
    jint bufbytes = va_arg(ap, jint);
    ab_log("[audio] AudioOutput(mixer=%p, %d Hz, %d ch, %d bits, %d B)",
           (void *)(uintptr_t)mixer, rate, channels, bits, bufbytes);
    if (g_hooks.audio_create)
      g_hooks.audio_create(mixer, rate, channels, bits, bufbytes);
    r.object = new_object("com/rovio/fusion/AudioOutput");
    return r;
  }
  if (is(member, "com/rovio/fusion/AudioOutput::startOutput")) {
    r.j = g_hooks.audio_start ? g_hooks.audio_start() : 0;
    ab_log("[audio] startOutput -> %d", (int)r.j);
    return r;
  }
  if (is(member, "com/rovio/fusion/AudioOutput::stopOutput")) {
    if (g_hooks.audio_stop)
      g_hooks.audio_stop();
    return r;
  }
  if (is(member, "com/rovio/fusion/AudioOutput::requestExclusiveAudio")) {
    return r;
  }

  /* ---------- saída ---------- */
  if (is(member, "com/rovio/fusion/App::quitRequested") ||
      is(member, "android/app/Activity::finish")) {
    ab_log("[jni] jogo pediu para sair (%s)", member->key);
    if (g_hooks.quit_requested)
      g_hooks.quit_requested();
    return r;
  }
  if (is(member, "com/rovio/fusion/App::isSilentProfile")) {
    r.j = 0;
    return r;
  }
  if (is(member, "com/rovio/fusion/App::allowSleep")) {
    return r;
  }

  /* ---------- carregamento das bibliotecas nativas ----------
   * ClassLoader.findLibrary returns the soname that Android would pass to
   * System.load. The port loader accepts the basename and starts the
   * already-registered APK module, so no host filesystem path is fabricated.
   */
  if (is(member, "java/lang/ClassLoader::findLibrary")) {
    void *name_object = va_arg(ap, void *);
    const char *name = string_utf(name_object);
    ab_log("[jni] ClassLoader.findLibrary(%s)", name);
    if (strcmp(name, "gpg") == 0 || strcmp(name, "libgpg.so") == 0)
      r.object = new_string("libgpg.so");
    else
      r.object = new_string("");
    return r;
  }
  if (is(member, "java/lang/System::load") ||
      is(member, "java/lang/System::loadLibrary")) {
    void *name_object = va_arg(ap, void *);
    const char *name = string_utf(name_object);
    ab_log("[jni] System native load(%s)", name);
    if (!ab_guest_dlopen(name, 0))
      ab_log("[jni] System native load failed(%s)", name);
    return r;
  }
  /* ---------- Android input devices and event snapshots ---------- */
  if (is(member, "android/view/InputDevice::getDeviceIds")) {
    int32_t *ids;
    const int count = g_gamepad_available ? 2 : 1;
    r.object = new_array("[I", count, sizeof(*ids));
    ids = ((AbArr *)r.object)->data;
    ids[0] = 0; /* built-in touchscreen */
    if (count > 1)
      ids[1] = 1; /* SDL gamepad */
    return r;
  }
  if (is(member, "android/view/InputDevice::getDevice")) {
    int device_id = va_arg(ap, jint);
    r.object = g_gamepad_available || device_id == 0
                   ? input_device_for_id(device_id)
                   : NULL;
    return r;
  }
  if (is(member, "android/view/InputDevice::getName") ||
      is(member, "android/view/InputDevice::getDescriptor")) {
    AbObj *self = g_dispatch_target;
    const int touch = self == g_touch_device;
    r.object = new_string(is(member, "android/view/InputDevice::getName")
                               ? (touch ? "Zombieville Touchscreen"
                                        : "Zombieville Gamepad")
                               : (touch ? "zombieville:touch:0"
                                        : "zombieville:gamepad:1"));
    return r;
  }
  if (is(member, "android/view/InputDevice::getSources") ||
      is(member, "android/view/InputDevice::getId") ||
      is(member, "android/view/InputDevice::getVendorId") ||
      is(member, "android/view/InputDevice::getProductId") ||
      is(member, "android/view/InputDevice::getControllerNumber") ||
      is(member, "android/view/InputDevice::getKeyboardType")) {
    AbObj *self = g_dispatch_target;
    if (is(member, "android/view/InputDevice::getSources"))
      r.j = self == g_touch_device ? 0x00001002 : 0x01000611;
    else if (is(member, "android/view/InputDevice::getId"))
      r.j = self == g_touch_device ? 0 : 1;
    else if (is(member, "android/view/InputDevice::getControllerNumber"))
      r.j = self == g_touch_device ? 0 : 1;
    else
      r.j = 0;
    return r;
  }
  if (is(member, "android/view/InputDevice::supportsSource")) {
    int source = va_arg(ap, jint);
    AbObj *self = g_dispatch_target;
    int available = self == g_touch_device ? 0x00001002 : 0x01000611;
    r.j = (available & source) == source;
    return r;
  }
  if (is(member, "android/view/MotionEvent::obtain") &&
      strstr(member->sig, "(Landroid/view/MotionEvent;)")) {
    /* Unity clones the Android event before queueing it. Copy the complete
     * payload so a later input event cannot change the queued event. */
    r.object = input_motion_clone(va_arg(ap, void *));
    return r;
  }

  {
    AbInputPayload *event = input_payload(g_dispatch_target);
    if (event) {
      const char *name = member->name;
      if (event->kind == AB_INPUT_KEY &&
          (strcmp(name, "getAction") == 0 ||
           strcmp(name, "getKeyCode") == 0 ||
           strcmp(name, "getSource") == 0 ||
           strcmp(name, "getDeviceId") == 0 ||
           strcmp(name, "getMetaState") == 0 ||
           strcmp(name, "getRepeatCount") == 0 ||
           strcmp(name, "getScanCode") == 0 ||
           strcmp(name, "getFlags") == 0 ||
           strcmp(name, "getUnicodeChar") == 0)) {
        if (strcmp(name, "getAction") == 0)
          r.j = event->action;
        else if (strcmp(name, "getKeyCode") == 0)
          r.j = event->keycode;
        else if (strcmp(name, "getSource") == 0)
          r.j = event->source;
        else if (strcmp(name, "getDeviceId") == 0)
          r.j = event->device_id;
        else if (strcmp(name, "getMetaState") == 0)
          r.j = event->meta_state;
        else if (strcmp(name, "getRepeatCount") == 0)
          r.j = event->repeat;
        else if (strcmp(name, "getScanCode") == 0)
          r.j = event->scancode;
        else if (strcmp(name, "getFlags") == 0)
          r.j = event->flags;
        else
          r.j = event->unicode;
        return r;
      }
      if ((event->kind == AB_INPUT_KEY || event->kind == AB_INPUT_MOTION) &&
          (strcmp(name, "getDownTime") == 0 ||
           strcmp(name, "getEventTime") == 0)) {
        r.j = strcmp(name, "getDownTime") == 0 ? event->down_time
                                               : event->event_time;
        return r;
      }
      if ((strcmp(name, "getSource") == 0 ||
           strcmp(name, "getDeviceId") == 0) &&
          event->kind == AB_INPUT_MOTION) {
        r.j = strcmp(name, "getSource") == 0 ? event->source
                                             : event->device_id;
        return r;
      }
      if (event->kind == AB_INPUT_MOTION) {
        int axis = -1;
        int motion_handled = 0;
        if (strcmp(name, "getAction") == 0) {
          r.j = event->action;
          motion_handled = 1;
        } else if (strcmp(name, "getActionMasked") == 0) {
          r.j = event->action & 0xff;
          motion_handled = 1;
        } else if (strcmp(name, "getActionIndex") == 0 ||
                 strcmp(name, "getHistorySize") == 0 ||
                 strcmp(name, "getEdgeFlags") == 0 ||
                 strcmp(name, "getActionButton") == 0 ||
                 strcmp(name, "getDisplayId") == 0 ||
                 strcmp(name, "getClassification") == 0) {
          r.j = 0;
          motion_handled = 1;
        } else if (strcmp(name, "getMetaState") == 0) {
          r.j = event->meta_state;
          motion_handled = 1;
        } else if (strcmp(name, "getButtonState") == 0) {
          r.j = event->button_state;
          motion_handled = 1;
        } else if (strcmp(name, "getFlags") == 0) {
          r.j = event->flags;
          motion_handled = 1;
        } else if (strcmp(name, "getPointerCount") == 0) {
          r.j = 1;
          motion_handled = 1;
        } else if (strcmp(name, "getPointerId") == 0 ||
                 strcmp(name, "findPointerIndex") == 0 ||
                 strcmp(name, "getToolType") == 0) {
          (void)va_arg(ap, jint);
          r.j = strcmp(name, "getToolType") == 0 &&
                       event->source == 0x00001002
                   ? 1
                   : 0;
          motion_handled = 1;
        } else if (strcmp(name, "isFromSource") == 0) {
          int source = va_arg(ap, jint);
          r.j = (event->source & source) == source;
          motion_handled = 1;
        } else if (strcmp(name, "getAxisValue") == 0 ||
                   strcmp(name, "getHistoricalAxisValue") == 0) {
          axis = va_arg(ap, jint);
          if (strstr(member->sig, "(II)"))
            (void)va_arg(ap, jint);
          r.d = axis >= 0 && axis < AB_INPUT_AXIS_COUNT
                    ? event->axis[axis]
                    : 0.0;
          return r;
        } else if (strcmp(name, "getX") == 0 ||
                   strcmp(name, "getY") == 0 ||
                   strcmp(name, "getRawX") == 0 ||
                   strcmp(name, "getRawY") == 0 ||
                   strcmp(name, "getPressure") == 0 ||
                   strcmp(name, "getSize") == 0 ||
                   strcmp(name, "getTouchMajor") == 0 ||
                   strcmp(name, "getTouchMinor") == 0 ||
                   strcmp(name, "getToolMajor") == 0 ||
                   strcmp(name, "getToolMinor") == 0 ||
                   strcmp(name, "getOrientation") == 0) {
          if (strstr(member->sig, "(I)"))
            (void)va_arg(ap, jint);
          if (strcmp(name, "getX") == 0 || strcmp(name, "getRawX") == 0)
            axis = 0;
          else if (strcmp(name, "getY") == 0 ||
                   strcmp(name, "getRawY") == 0)
            axis = 1;
          if (strcmp(name, "getPressure") == 0 ||
              strcmp(name, "getSize") == 0)
            r.d = event->source == 0x00001002 ? 1.0 : 0.0;
          else if (strcmp(name, "getTouchMajor") == 0 ||
                   strcmp(name, "getTouchMinor") == 0 ||
                   strcmp(name, "getToolMajor") == 0 ||
                   strcmp(name, "getToolMinor") == 0)
            r.d = event->source == 0x00001002 ? 8.0 : 0.0;
          else
            r.d = axis >= 0 ? event->axis[axis] : 0.0;
          return r;
        }
        if (motion_handled)
          return r;
      }
      if (strcmp(name, "getDevice") == 0) {
        r.object = input_device_for_id(event->device_id);
        return r;
      }
    }
  }

  /* ---------- Activity / Context ---------- */
  if (is(member, "android/app/Activity::getIntent")) {
    r.object = persistent_object("android/content/Intent", &g_intent);
    return r;
  }
  if (is(member, "android/content/Intent::getExtras")) {
    r.object = persistent_object("android/os/Bundle", &g_intent_extras);
    return r;
  }
  if (is(member, "android/os/Bundle::containsKey")) {
    r.j = 0;
    return r;
  }
  if (is(member, "android/app/Activity::runOnUiThread")) {
    return r;
  }
  if (is(member,
         "android/app/ApplicationErrorReport::getErrorReportReceiver")) {
    /* Unity asks this before showing its fallback crash dialog.  There is no
     * Android receiver in a PortMaster process, so preserve the real null. */
    r.null_object = 1;
    return r;
  }
  if (is(member, "android/app/Activity::getFilesDir") ||
      is(member, "android/content/Context::getFilesDir")) {
    r.object = new_object("java/io/File");
    return r;
  }
  if (is(member, "android/app/Activity::getRequestedOrientation")) {
    r.j = 6; /* manifest: SENSOR_LANDSCAPE */
    return r;
  }
  if (is(member, "android/app/Activity::setRequestedOrientation")) {
    (void)va_arg(ap, jint);
    return r;
  }
  if (is(member, "android/app/Activity::getPreferences")) {
    (void)va_arg(ap, jint);
    r.object = persistent_object("android/content/SharedPreferences",
                                 &g_shared_preferences);
    return r;
  }
  if (is(member, "java/io/File::getAbsolutePath") ||
      is(member, "java/io/File::getPath")) {
    r.object = new_string(ab_filesdir());
    return r;
  }
  if (is(member, "android/app/Activity::getPackageName") ||
      is(member, "com/rovio/fusion/App::getPackageName") ||
      is(member, "android/content/Context::getPackageName")) {
    r.object = new_string("com.MikaMobile.ZombievilleUSA");
    return r;
  }
  if (is(member, "android/content/Context::getSystemService")) {
    void *service = va_arg(ap, void *);
    const char *name = string_utf(service);
    ab_log("[jni] getSystemService arg=%p class=%s name=%s", service,
           obj_class(service), name);
    if (strcmp(name, "location") == 0)
      r.object = persistent_object("android/location/LocationManager",
                                   &g_location_manager);
    else if (strcmp(name, "audio") == 0)
      r.object = persistent_object("android/media/AudioManager",
                                   &g_audio_manager);
    else if (strcmp(name, "display") == 0)
      r.object = persistent_object("android/hardware/display/DisplayManager",
                                   &g_display_manager);
    else
      r.object = new_object("java/lang/Object");
    return r;
  }
  if (is(member, "android/content/Context::getPackageManager")) {
    r.object = persistent_object("android/content/pm/PackageManager",
                                 &g_package_manager);
    return r;
  }
  if (is(member,
         "android/hardware/display/DisplayManager::getDisplay")) {
    (void)va_arg(ap, jint);
    r.object = persistent_object("android/view/Display", &g_display);
    return r;
  }
  if (is(member, "android/view/Display::getDisplayId")) {
    r.j = 0;
    return r;
  }
  if (is(member, "android/view/Display::getRotation")) {
    r.j = 0;
    return r;
  }
  if (is(member, "android/view/Display::getWidth")) {
    r.j = display_width();
    return r;
  }
  if (is(member, "android/view/Display::getHeight")) {
    r.j = display_height();
    return r;
  }
  if (is(member, "android/view/Display::getRealMetrics")) {
    (void)va_arg(ap, void *);
    return r;
  }
  if (is(member,
         "android/view/Display::getRefreshRate")) {
    r.d = 60.0;
    r.j = 60;
    return r;
  }
  if (is(member,
         "android/content/pm/PackageManager::getApplicationInfo")) {
    (void)va_arg(ap, void *);
    (void)va_arg(ap, jint);
    r.object = persistent_object("android/content/pm/ApplicationInfo",
                                 &g_application_info);
    return r;
  }
  if (is(member, "android/content/pm/PackageManager::hasSystemFeature")) {
    void *feature = va_arg(ap, void *);
    const char *name = string_utf(feature);
    r.j = strcmp(name, "android.hardware.audio.low_latency") == 0;
    ab_log("[jni] PackageManager.hasSystemFeature(%s) -> %d", name, (int)r.j);
    return r;
  }
  if (is(member, "android/os/Bundle::getString")) {
    void *key = va_arg(ap, void *);
    ab_log("[jni] metadata key=%s", string_utf(key));
    r.object = new_string("");
    return r;
  }
  if (strncmp(member->key, "android/app/AlertDialog$Builder::", 33) == 0) {
    if (is(member,
           "android/app/AlertDialog$Builder::setTitle")) {
      void *title = va_arg(ap, void *);
      ab_log("[jni] alert title=%s", string_utf(title));
    } else if (is(member,
                  "android/app/AlertDialog$Builder::setMessage")) {
      void *message = va_arg(ap, void *);
      ab_log("[jni] alert message=%s", string_utf(message));
    }
    return r;
  }
  if (is(member, "android/content/Context::getSharedPreferences")) {
    (void)va_arg(ap, void *); /* preference file name */
    (void)va_arg(ap, jint);  /* MODE_PRIVATE */
    r.object = persistent_object("android/content/SharedPreferences",
                                 &g_shared_preferences);
    return r;
  }
  if (is(member, "android/content/SharedPreferences::edit")) {
    r.object = persistent_object("android/content/SharedPreferences$Editor",
                                 &g_preferences_editor);
    return r;
  }
  if (is(member, "android/content/SharedPreferences::getInt")) {
    (void)va_arg(ap, void *); /* key */
    r.j = va_arg(ap, jint);   /* default value */
    return r;
  }
  if (is(member, "android/content/SharedPreferences::getBoolean")) {
    (void)va_arg(ap, void *);
    r.j = va_arg(ap, jint) != 0;
    return r;
  }
  if (is(member, "android/content/SharedPreferences::getAll")) {
    r.object = persistent_object("java/util/Map", &g_preferences_map);
    return r;
  }
  if (is(member, "java/util/Map::entrySet")) {
    r.object = persistent_object("java/util/Set", &g_preferences_set);
    return r;
  }
  if (is(member, "java/util/Set::iterator")) {
    r.object = persistent_object("java/util/Iterator", &g_preferences_iterator);
    return r;
  }
  if (is(member, "java/util/Iterator::hasNext")) {
    r.j = 0;
    return r;
  }
  if (is(member, "android/content/SharedPreferences$Editor::putInt")) {
    (void)va_arg(ap, void *); /* key */
    (void)va_arg(ap, jint);   /* value */
    r.object = persistent_object("android/content/SharedPreferences$Editor",
                                 &g_preferences_editor);
    return r;
  }
  if (is(member, "android/content/SharedPreferences$Editor::apply")) {
    return r;
  }
  if (is(member, "android/media/AudioManager::requestAudioFocus")) {
    (void)va_arg(ap, void *); /* listener */
    (void)va_arg(ap, jint);   /* stream */
    (void)va_arg(ap, jint);   /* duration hint */
    r.j = 1;                  /* AUDIOFOCUS_REQUEST_GRANTED */
    return r;
  }
  if (is(member, "android/media/AudioManager::getProperty")) {
    void *property = va_arg(ap, void *);
    ab_log("[jni] AudioManager.getProperty(%s) -> 256", string_utf(property));
    r.object = new_string("256");
    return r;
  }
  if (is(member, "android/media/AudioManager::isBluetoothA2dpOn")) {
    r.j = 0;
    return r;
  }
  if (is(member, "android/media/AudioSystem::getPrimaryOutputSamplingRate")) {
    r.j = 24000;
    return r;
  }
  if (is(member, "android/media/AudioSystem::getPrimaryOutputFrameCount")) {
    r.j = 256;
    return r;
  }
  if (is(member, "java/lang/Integer::parseInt")) {
    void *value = va_arg(ap, void *);
    r.j = strtol(string_utf(value), NULL, 10);
    return r;
  }
  if (is(member, "bitter/jnibridge/JNIBridge::newInterfaceProxy")) {
    jlong handle = va_arg(ap, jlong);
    void *interfaces = va_arg(ap, void *);
    AbObj *proxy = new_object("bitter/jnibridge/Proxy");
    SchedMeta *meta = sched_meta(proxy, 1);
    if (meta) {
      meta->native_handle = (void *)(uintptr_t)handle;
      meta->proxy_flags = proxy_interface_flags(interfaces);
    }
    if (meta && (meta->proxy_flags &
         (ZV_PROXY_HANDLER_CALLBACK | ZV_PROXY_FRAME_CALLBACK)) ==
        (ZV_PROXY_HANDLER_CALLBACK | ZV_PROXY_FRAME_CALLBACK))
      __atomic_store_n(&g_choreo_proxy, proxy, __ATOMIC_RELEASE);
    r.object = proxy;
    return r;
  }
  if (is(member, "com/unity3d/player/ReflectionHelper::getMethodID")) {
    void *target_class = va_arg(ap, void *);
    void *name_object = va_arg(ap, void *);
    void *signature_object = va_arg(ap, void *);
    int is_static = va_arg(ap, jint);
    (void)is_static;
    r.object = new_reflected_member("java/lang/reflect/Method", target_class,
                                    string_utf(name_object),
                                    string_utf(signature_object));
    return r;
  }
  if (is(member, "com/unity3d/player/ReflectionHelper::getConstructorID")) {
    void *target_class = va_arg(ap, void *);
    void *signature_object = va_arg(ap, void *);
    r.object = new_reflected_member("java/lang/reflect/Constructor",
                                    target_class, "<init>",
                                    string_utf(signature_object));
    return r;
  }
  if (is(member, "com/unity3d/player/ReflectionHelper::getFieldID")) {
    void *target_class = va_arg(ap, void *);
    void *name_object = va_arg(ap, void *);
    void *signature_object = va_arg(ap, void *);
    int is_static = va_arg(ap, jint);
    (void)is_static;
    r.object = new_reflected_member("java/lang/reflect/Field", target_class,
                                    string_utf(name_object),
                                    string_utf(signature_object));
    return r;
  }
  if (is(member, "android/app/Activity::getAssets") ||
      is(member, "android/content/Context::getAssets")) {
    r.object = new_object("android/content/res/AssetManager");
    return r;
  }

  /* ---------- Build ---------- */
  if (is(member, "android/os/Build$VERSION::SDK_INT")) {
    r.j = 26;
    return r;
  }

  /* ---------- com/rovio/rcs/core/Utils: identidade e rede ----------
   * getViewWidth/getViewHeight alimentam o layout da UI: precisam ser reais. */
  if (is(member, "com/rovio/rcs/core/Utils::getViewWidth")) {
    r.j = display_width();
    return r;
  }
  if (is(member, "com/rovio/rcs/core/Utils::getViewHeight")) {
    r.j = display_height();
    return r;
  }
  if (is(member, "com/rovio/rcs/core/Utils::getAndroidId")) {
    r.object = new_string("nextoszombievilleusa");
    return r;
  }
  if (is(member, "com/rovio/rcs/core/Utils::networkType")) {
    r.object = new_string("none");
    return r;
  }
  if (is(member, "com/rovio/rcs/core/Utils::getInstallSource")) {
    r.object = new_string("nextos");
    return r;
  }
  if (is(member, "com/rovio/rcs/core/Utils::userAgentString")) {
    r.object = new_string("ZombievilleUSA/1.1 (NextOS)");
    return r;
  }
  if (is(member, "com/rovio/rcs/core/Utils::advertisingTrackingEnabled") ||
      is(member, "com/rovio/rcs/core/Utils::queryNewPlayReferrer")) {
    r.j = 0;
    return r;
  }
  if (strncmp(member->key, "com/rovio/rcs/core/Utils::", 26) == 0) {
    /* o resto é analytics/ads: valor neutro, sem barulho no log */
    r.j = 0;
    r.d = 0.0;
    if (return_type(member->sig)[0] == 'L' ||
        return_type(member->sig)[0] == '[')
      r.object = neutral_object(member->sig);
    return r;
  }

  /* ---------- java/util/UUID ---------- */
  if (is(member, "java/util/UUID::randomUUID")) {
    r.object = new_object("java/util/UUID");
    return r;
  }
  if (is(member, "java/util/UUID::toString")) {
    r.object = new_string("6ca6d2ff-0000-4000-8000-6e6578744f53");
    return r;
  }

  /* ---------- periferia stubável: ads, billing, social, vídeo, webview,
   * notificações, Firebase, HockeyApp, Flurry. Tudo devolve "ok" para o fluxo
   * CONTINUAR; nada disso existe fora do Android. ---------- */
  {
    static const char *const stub_prefixes[] = {
        "com/rovio/rcs/ads/",
        "com/rovio/rcs/payment/",
        "com/rovio/rcs/socialnetwork/",
        "com/rovio/rcs/IdentityLoginUI::",
        "com/rovio/rcs/InstallReferrerReceiver::",
        "com/rovio/fusion/payment/",
        "com/rovio/fusion/WebViewWrapper::",
        "com/rovio/fusion/VideoPlayerBridge::",
        "com/rovio/fusion/LocalNotificationsWrapper::",
        "com/rovio/fusion/RemoteNotificationsClientWrapper::",
        "com/rovio/fusion/HockeyAppWrapper::",
        "com/rovio/fusion/AlertDialogWrapper::",
        "com/rovio/fusion/AppStoreLauncher::",
        "com/rovio/fusion/Launcher::",
        "com/rovio/fusion/TextInput::",
        "com/flurry/android/",
        "com/google/firebase/",
        "android/location/",
        "android/net/",
        "java/util/HashMap::",
        "java/util/ArrayList::",
        "java/util/List::",
        "java/util/Currency::",
        NULL};
    for (int i = 0; stub_prefixes[i]; i++) {
      size_t len = strlen(stub_prefixes[i]);
      if (strncmp(member->key, stub_prefixes[i], len) == 0) {
        const char *ret = return_type(member->sig);
        r.j = 0;
        r.d = 0.0;
        if (ret[0] == 'L' || ret[0] == '[')
          r.object = neutral_object(member->sig);
        return r;
      }
    }
  }

  /* ---------- EGLWrapper (contexto é nosso) ---------- */
  if (is(member, "com/rovio/fusion/EGLWrapper::init")) {
    return r;
  }
  if (is(member, "com/rovio/fusion/EGLWrapper::getCurrentContext")) {
    r.j = g_hooks.egl_current_context ? g_hooks.egl_current_context() : 0;
    return r;
  }
  if (is(member, "com/rovio/fusion/EGLWrapper::createSharedContext")) {
    jint handle = va_arg(ap, jint);
    r.j = g_hooks.egl_create_shared ? g_hooks.egl_create_shared(handle) : 0;
    return r;
  }
  if (is(member, "com/rovio/fusion/EGLWrapper::destroySharedContext")) {
    jint handle = va_arg(ap, jint);
    if (g_hooks.egl_destroy_shared)
      g_hooks.egl_destroy_shared(handle);
    return r;
  }
  if (is(member, "com/rovio/fusion/EGLWrapper::registerThread")) {
    jint handle = va_arg(ap, jint);
    r.j = g_hooks.egl_register_thread ? g_hooks.egl_register_thread(handle) : 0;
    return r;
  }
  if (is(member, "com/rovio/fusion/EGLWrapper::unregisterThread")) {
    if (g_hooks.egl_unregister_thread)
      g_hooks.egl_unregister_thread();
    return r;
  }

  /* ---------- SystemFontRenderer ----------
   * Pendência conhecida: o jogo tem fontes bitmap próprias em
   * assets/data/fonts, então este caminho é usado só em texto de sistema.
   * Devolvemos métricas coerentes e um bitmap transparente — nunca NULL. */
  if (is(member, "com/rovio/fusion/SystemFontRenderer::<init>")) {
    r.object = new_object("com/rovio/fusion/SystemFontRenderer");
    return r;
  }
  if (is(member, "com/rovio/fusion/SystemFontRenderer::drawString")) {
    r.object = new_array("[I", 1, 4);
    return r;
  }
  if (is(member, "com/rovio/fusion/SystemFontRenderer::getWidth")) {
    void *text = va_arg(ap, void *);
    r.j = (jint)(strlen(string_utf(text)) * 8);
    return r;
  }
  if (is(member, "com/rovio/fusion/SystemFontRenderer::getHeight")) {
    r.j = 16;
    return r;
  }
  if (is(member, "com/rovio/fusion/SystemFontRenderer::getAscender")) {
    r.j = 12;
    return r;
  }
  if (is(member, "com/rovio/fusion/SystemFontRenderer::getDescender")) {
    r.j = 4;
    return r;
  }
  if (strncmp(member->key, "com/rovio/fusion/SystemFontRenderer::", 37) == 0) {
    r.j = 0;
    return r;
  }

  r.handled = 0;
  return r;
}

/* Envolve o despacho e aplica o valor neutro quando não há handler. */
static AbResult call_member(void *method_id, va_list ap) {
  AbMember *member;
  AbResult r;
  jni_lock();
  if (!member_id_valid(method_id)) {
    ab_log("[jni] invalid method ID=%p", method_id);
    memset(&r, 0, sizeof(r));
    jni_unlock();
    return r;
  }
  member = method_id;
  if (ab_env_int("ZV_JNI_TRACE", 0))
    ab_log("[jni] call %s %s", member->key, member->sig);
  r = dispatch(member, ap);
  if (!r.handled) {
    r.j = 0;
    r.d = 0.0;
    r.object = NULL;
    jni_unlock();
    log_unhandled(member);
    return r;
  }
  jni_unlock();
  return r;
}

static void *call_object(void *method_id, va_list ap) {
  AbMember *member = member_id_valid(method_id) ? method_id : NULL;
  AbResult r = call_member(method_id, ap);
  if (r.null_object)
    return NULL;
  if (r.object)
    return r.object;
  /* 🚨 nunca NULL: string vazia / objeto genérico do tipo da assinatura */
  return neutral_object(member ? member->sig : "()Ljava/lang/Object;");
}

/* ==================== JNIEnv ==================== */

static jint SF jni_GetVersion(void *env) {
  (void)env;
  return 0x00010006;
}

static void *SF jni_FindClass(void *env, const char *name) {
  (void)env;
  if (ab_env_int("AB_JNI_LOG", 0))
    ab_log("[jni] FindClass(%s)", name);
  return class_ref(name);
}

static void *SF jni_GetObjectClass(void *env, void *object) {
  (void)env;
  return class_ref(obj_class(object));
}

static void *SF jni_FromReflectedMethod(void *env, void *method) {
  SchedMeta *meta;
  (void)env;
  if (member_id_valid(method))
    return method;
  meta = sched_meta(method, 0);
  return meta && member_id_valid(meta->method_member) ? meta->method_member
                                                       : NULL;
}

static void *SF jni_FromReflectedField(void *env, void *field) {
  SchedMeta *meta;
  (void)env;
  if (member_id_valid(field))
    return field;
  meta = sched_meta(field, 0);
  return meta && member_id_valid(meta->method_member) ? meta->method_member
                                                       : NULL;
}

static void *SF jni_GetMethodID(void *env, void *cls, const char *name,
                                const char *sig) {
  (void)env;
  if (ab_env_int("AB_JNI_LOG", 0))
    ab_log("[jni] GetMethodID(%s, %s, %s)", obj_class(cls), name, sig);
  return member_ref(obj_class(cls), name, sig);
}
static void *SF jni_GetStaticMethodID(void *env, void *cls, const char *name,
                                      const char *sig) {
  (void)env;
  if (ab_env_int("AB_JNI_LOG", 0))
    ab_log("[jni] GetStaticMethodID(%s, %s, %s)", obj_class(cls), name, sig);
  return member_ref(obj_class(cls), name, sig);
}
static void *SF jni_GetFieldID(void *env, void *cls, const char *name,
                               const char *sig) {
  (void)env;
  return member_ref(obj_class(cls), name, sig);
}
static void *SF jni_GetStaticFieldID(void *env, void *cls, const char *name,
                                     const char *sig) {
  (void)env;
  return member_ref(obj_class(cls), name, sig);
}

static void *SF jni_NewObject(void *env, void *cls, void *mid, ...) {
  va_list ap;
  void *object;
  void *previous_target;
  (void)env;
  object = new_object(obj_class(cls));
  previous_target = g_dispatch_target;
  g_dispatch_target = object;
  va_start(ap, mid);
  call_member(mid, ap);
  va_end(ap);
  g_dispatch_target = previous_target;
  return object;
}
static void *SF jni_NewObjectV(void *env, void *cls, void *mid, va_list ap) {
  void *object;
  void *previous_target;
  (void)env;
  object = new_object(obj_class(cls));
  previous_target = g_dispatch_target;
  g_dispatch_target = object;
  call_member(mid, ap);
  g_dispatch_target = previous_target;
  return object;
}
static void *SF jni_NewObjectA(void *env, void *cls, void *mid, void *args) {
  (void)env;
  (void)mid;
  (void)args;
  return new_object(obj_class(cls));
}
static void *SF jni_AllocObject(void *env, void *cls) {
  (void)env;
  return new_object(obj_class(cls));
}

#define CALL_BODY(result_expr)      \
  va_list ap;                       \
  AbResult r;                       \
  void *previous_target;            \
  (void)env;                        \
  previous_target = g_dispatch_target; \
  g_dispatch_target = target;       \
  va_start(ap, mid);                \
  r = call_member(mid, ap);         \
  va_end(ap);                       \
  g_dispatch_target = previous_target; \
  return result_expr

#define CALL_V_BODY(result_expr)  \
  AbResult r;                     \
  (void)env;                      \
  void *previous_target = g_dispatch_target; \
  g_dispatch_target = target;     \
  r = call_member(mid, ap);       \
  g_dispatch_target = previous_target; \
  return result_expr

#define DEFINE_CALL(prefix, type, result_expr)                                \
  static type SF jni_##prefix(void *env, void *target, void *mid, ...) {      \
    CALL_BODY(result_expr);                                                   \
  }                                                                           \
  static type SF jni_##prefix##V(void *env, void *target, void *mid,          \
                                 va_list ap) {                                \
    CALL_V_BODY(result_expr);                                                 \
  }                                                                           \
  static type SF jni_##prefix##A(void *env, void *target, void *mid,          \
                                 void *args) {                                \
    AbMember *member = mid;                                                   \
    (void)env;                                                                \
    (void)target;                                                             \
    (void)args;                                                               \
    log_unhandled(member);                                                    \
    return (type)0;                                                           \
  }

DEFINE_CALL(CallBooleanMethod, jboolean, (jboolean)(r.j != 0))
DEFINE_CALL(CallByteMethod, jbyte, (jbyte)r.j)
DEFINE_CALL(CallCharMethod, jchar, (jchar)r.j)
DEFINE_CALL(CallShortMethod, jshort, (jshort)r.j)
DEFINE_CALL(CallIntMethod, jint, (jint)r.j)
DEFINE_CALL(CallLongMethod, jlong, (jlong)r.j)
DEFINE_CALL(CallFloatMethod, jfloat, (jfloat)r.d)
DEFINE_CALL(CallDoubleMethod, jdouble, (jdouble)r.d)

DEFINE_CALL(CallStaticBooleanMethod, jboolean, (jboolean)(r.j != 0))
DEFINE_CALL(CallStaticByteMethod, jbyte, (jbyte)r.j)
DEFINE_CALL(CallStaticCharMethod, jchar, (jchar)r.j)
DEFINE_CALL(CallStaticShortMethod, jshort, (jshort)r.j)
DEFINE_CALL(CallStaticIntMethod, jint, (jint)r.j)
DEFINE_CALL(CallStaticLongMethod, jlong, (jlong)r.j)
DEFINE_CALL(CallStaticFloatMethod, jfloat, (jfloat)r.d)
DEFINE_CALL(CallStaticDoubleMethod, jdouble, (jdouble)r.d)

DEFINE_CALL(CallNonvirtualBooleanMethod, jboolean, (jboolean)(r.j != 0))
DEFINE_CALL(CallNonvirtualByteMethod, jbyte, (jbyte)r.j)
DEFINE_CALL(CallNonvirtualCharMethod, jchar, (jchar)r.j)
DEFINE_CALL(CallNonvirtualShortMethod, jshort, (jshort)r.j)
DEFINE_CALL(CallNonvirtualIntMethod, jint, (jint)r.j)
DEFINE_CALL(CallNonvirtualLongMethod, jlong, (jlong)r.j)
DEFINE_CALL(CallNonvirtualFloatMethod, jfloat, (jfloat)r.d)
DEFINE_CALL(CallNonvirtualDoubleMethod, jdouble, (jdouble)r.d)

static void SF jni_CallVoidMethod(void *env, void *target, void *mid, ...) {
  va_list ap;
  void *previous_target;
  (void)env;
  previous_target = g_dispatch_target;
  g_dispatch_target = target;
  va_start(ap, mid);
  call_member(mid, ap);
  va_end(ap);
  g_dispatch_target = previous_target;
}
static void SF jni_CallVoidMethodV(void *env, void *target, void *mid,
                                   va_list ap) {
  void *previous_target = g_dispatch_target;
  (void)env;
  g_dispatch_target = target;
  call_member(mid, ap);
  g_dispatch_target = previous_target;
}
static void SF jni_CallVoidMethodA(void *env, void *target, void *mid,
                                   void *args) {
  (void)env;
  (void)target;
  (void)args;
  log_unhandled(mid);
}

static void *SF jni_CallObjectMethod(void *env, void *target, void *mid, ...) {
  va_list ap;
  void *result;
  void *previous_target;
  (void)env;
  previous_target = g_dispatch_target;
  g_dispatch_target = target;
  va_start(ap, mid);
  result = call_object(mid, ap);
  va_end(ap);
  g_dispatch_target = previous_target;
  return result;
}
static void *SF jni_CallObjectMethodV(void *env, void *target, void *mid,
                                      va_list ap) {
  void *previous_target = g_dispatch_target;
  (void)env;
  g_dispatch_target = target;
  void *result = call_object(mid, ap);
  g_dispatch_target = previous_target;
  return result;
}
static void *SF jni_CallObjectMethodA(void *env, void *target, void *mid,
                                      void *args) {
  AbMember *member = member_id_valid(mid) ? mid : NULL;
  const ZvJValue *values = args;
  (void)env;
  if (member && values &&
      is(member, "com/unity3d/player/ReflectionHelper::getMethodID"))
    return new_reflected_member("java/lang/reflect/Method", values[0].l,
                                string_utf(values[1].l),
                                string_utf(values[2].l));
  if (member && values &&
      is(member, "com/unity3d/player/ReflectionHelper::getConstructorID"))
    return new_reflected_member("java/lang/reflect/Constructor", values[0].l,
                                "<init>", string_utf(values[1].l));
  if (member && values &&
      is(member, "com/unity3d/player/ReflectionHelper::getFieldID"))
    return new_reflected_member("java/lang/reflect/Field", values[0].l,
                                string_utf(values[1].l),
                                string_utf(values[2].l));
  (void)target;
  log_unhandled(member);
  return neutral_object(member ? member->sig : "()Ljava/lang/Object;");
}

/* Os estáticos de void/objeto compartilham o mesmo corpo. */
#define ALIAS_STATIC(name) name

/* ---------- campos ---------- */
static void *SF jni_GetObjectField(void *env, void *object, void *fid) {
  AbMember *member = fid;
  (void)env;
  (void)object;
  if (!member)
    return new_string("");
  if (is(member, "com/unity3d/player/UnityPlayer::currentActivity"))
    return g_activity;
  if (is(member, "android/os/Build::MANUFACTURER"))
    return new_string("NextOS");
  if (is(member, "android/os/Build::MODEL"))
    return new_string("NextOS Elite");
  if (is(member, "android/os/Build::DEVICE"))
    return new_string("nextos");
  if (is(member, "android/os/Build::BRAND"))
    return new_string("NextOS");
  if (is(member, "android/os/Build$VERSION::RELEASE"))
    return new_string("8.0.0");
  if (is(member, "android/content/Context::LOCATION_SERVICE"))
    return new_string("location");
  if (is(member, "android/content/Context::AUDIO_SERVICE"))
    return new_string("audio");
  if (is(member, "android/content/Context::DISPLAY_SERVICE"))
    return new_string("display");
  if (is(member, "android/media/AudioManager::PROPERTY_OUTPUT_FRAMES_PER_BUFFER"))
    return new_string("android.media.property.OUTPUT_FRAMES_PER_BUFFER");
  if (is(member, "android/content/pm/PackageItemInfo::metaData"))
    return persistent_object("android/os/Bundle", &g_application_metadata);
  if (is(member,
         "android/content/pm/PackageManager::FEATURE_AUDIO_LOW_LATENCY"))
    return new_string("android.hardware.audio.low_latency");
  log_unhandled(member);
  return neutral_object(member->sig);
}
static void *SF jni_GetStaticObjectField(void *env, void *cls, void *fid) {
  return jni_GetObjectField(env, cls, fid);
}

/* Leitura de campo: sem argumentos, então não há va_list envolvida. Os poucos
 * campos que o nativo realmente lê (Build$VERSION.SDK_INT) estão em
 * field_value(); o resto é logado e devolve 0 na largura certa. */
static jlong field_value(void *fid, int *handled) {
  AbMember *member = member_id_valid(fid) ? fid : NULL;
  *handled = 1;
  if (!member) {
    *handled = 0;
    return 0;
  }
  if (is(member, "android/os/Build$VERSION::SDK_INT"))
    return 26;
  if (is(member, "android/media/AudioManager::STREAM_MUSIC"))
    return 3;
  if (is(member, "android/media/AudioManager::AUDIOFOCUS_GAIN"))
    return 1;
  if (is(member, "android/content/Context::MODE_PRIVATE"))
    return 0;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_PORTRAIT"))
    return 1;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_REVERSE_PORTRAIT"))
    return 9;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_LANDSCAPE"))
    return 0;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_REVERSE_LANDSCAPE"))
    return 8;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_FULL_SENSOR"))
    return 10;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_SENSOR_PORTRAIT"))
    return 7;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_SENSOR_LANDSCAPE"))
    return 6;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_SENSOR"))
    return 4;
  if (is(member, "android/content/pm/ActivityInfo::SCREEN_ORIENTATION_UNSPECIFIED"))
    return -1;
  if (is(member, "android/util/DisplayMetrics::widthPixels"))
    return display_width();
  if (is(member, "android/util/DisplayMetrics::heightPixels"))
    return display_height();
  if (is(member, "android/util/DisplayMetrics::densityDpi") ||
      is(member, "android/util/DisplayMetrics::xdpi") ||
      is(member, "android/util/DisplayMetrics::ydpi"))
    return 160;
  *handled = 0;
  log_unhandled(member);
  return 0;
}

#define DEFINE_FIELD(prefix, type, result_expr)                          \
  static type SF jni_Get##prefix##Field(void *env, void *object,         \
                                        void *fid) {                     \
    AbResult r;                                                          \
    int handled = 0;                                                     \
    (void)env;                                                           \
    (void)object;                                                        \
    memset(&r, 0, sizeof(r));                                            \
    r.j = field_value(fid, &handled);                                    \
    r.d = (jdouble)r.j;                                                  \
    return result_expr;                                                   \
  }                                                                       \
  static type SF jni_GetStatic##prefix##Field(void *env, void *cls,      \
                                              void *fid) {                \
    return jni_Get##prefix##Field(env, cls, fid);                         \
  }                                                                       \
  static void SF jni_Set##prefix##Field(void *env, void *object, void *fid, \
                                        type value) {                     \
    (void)env;                                                            \
    (void)object;                                                         \
    (void)fid;                                                            \
    (void)value;                                                          \
  }                                                                       \
  static void SF jni_SetStatic##prefix##Field(void *env, void *cls,      \
                                              void *fid, type value) {    \
    (void)env;                                                            \
    (void)cls;                                                            \
    (void)fid;                                                            \
    (void)value;                                                          \
  }

DEFINE_FIELD(Boolean, jboolean, (jboolean)(r.j != 0))
DEFINE_FIELD(Byte, jbyte, (jbyte)r.j)
DEFINE_FIELD(Char, jchar, (jchar)r.j)
DEFINE_FIELD(Short, jshort, (jshort)r.j)
DEFINE_FIELD(Int, jint, (jint)r.j)
DEFINE_FIELD(Long, jlong, (jlong)r.j)
DEFINE_FIELD(Float, jfloat, (jfloat)r.d)
DEFINE_FIELD(Double, jdouble, (jdouble)r.d)

static void SF jni_SetObjectField(void *env, void *object, void *fid,
                                  void *value) {
  (void)env;
  (void)object;
  (void)fid;
  (void)value;
}
static void SF jni_SetStaticObjectField(void *env, void *cls, void *fid,
                                        void *value) {
  (void)env;
  (void)cls;
  (void)fid;
  (void)value;
}

/* ---------- strings ---------- */
static void *SF jni_NewStringUTF(void *env, const char *utf) {
  (void)env;
  return new_string(utf);
}
static const char *SF jni_GetStringUTFChars(void *env, void *string,
                                            jboolean *is_copy) {
  (void)env;
  if (is_copy)
    *is_copy = 0;
  return string_utf(string);
}
static void SF jni_ReleaseStringUTFChars(void *env, void *string,
                                         const char *chars) {
  (void)env;
  (void)string;
  (void)chars;
}
static jint SF jni_GetStringUTFLength(void *env, void *string) {
  (void)env;
  return (jint)strlen(string_utf(string));
}
static jint SF jni_GetStringLength(void *env, void *string) {
  (void)env;
  return (jint)strlen(string_utf(string));
}
static const jchar *SF jni_GetStringChars(void *env, void *string,
                                          jboolean *is_copy) {
  AbStr *s = string;
  const char *utf;
  size_t len;
  (void)env;
  if (is_copy)
    *is_copy = 0;
  if (!s || s->base.tag != TAG_STR)
    return NULL;
  if (s->utf16)
    return s->utf16;
  utf = s->utf ? s->utf : "";
  len = strlen(utf);
  s->utf16 = calloc(len + 1, sizeof(jchar));
  for (size_t i = 0; i < len; i++)
    s->utf16[i] = (jchar)(unsigned char)utf[i];
  return s->utf16;
}
static void SF jni_ReleaseStringChars(void *env, void *string,
                                      const jchar *chars) {
  (void)env;
  (void)string;
  (void)chars;
}
static void *SF jni_NewString(void *env, const jchar *chars, jint length) {
  char *utf = malloc((size_t)length + 1);
  void *result;
  (void)env;
  for (jint i = 0; i < length; i++)
    utf[i] = (char)(chars[i] & 0x7f);
  utf[length] = 0;
  result = new_string(utf);
  free(utf);
  return result;
}
static void SF jni_GetStringUTFRegion(void *env, void *string, jint start,
                                      jint length, char *buffer) {
  const char *utf = string_utf(string);
  size_t total = strlen(utf);
  (void)env;
  if (!buffer)
    return;
  if ((size_t)start > total)
    start = (jint)total;
  if ((size_t)(start + length) > total)
    length = (jint)(total - (size_t)start);
  memcpy(buffer, utf + start, (size_t)length);
  buffer[length] = 0;
}
static void SF jni_GetStringRegion(void *env, void *string, jint start,
                                   jint length, jchar *buffer) {
  const char *utf = string_utf(string);
  (void)env;
  for (jint i = 0; i < length; i++)
    buffer[i] = (jchar)(unsigned char)utf[start + i];
}

/* ---------- arrays ---------- */
static jint SF jni_GetArrayLength(void *env, void *array) {
  AbArr *a = array;
  (void)env;
  return (a && a->base.tag == TAG_ARR) ? a->length : 0;
}
#define DEFINE_ARRAY(prefix, tag_name, elem_size, type)                       \
  static void *SF jni_New##prefix##Array(void *env, jint length) {            \
    (void)env;                                                                \
    return new_array(tag_name, length, elem_size);                            \
  }                                                                           \
  static type *SF jni_Get##prefix##ArrayElements(void *env, void *array,      \
                                                 jboolean *is_copy) {         \
    AbArr *a = array;                                                         \
    (void)env;                                                                \
    if (is_copy)                                                              \
      *is_copy = 0;                                                           \
    return (a && a->base.tag == TAG_ARR) ? (type *)a->data : NULL;            \
  }                                                                           \
  static void SF jni_Release##prefix##ArrayElements(void *env, void *array,   \
                                                    type *elements,           \
                                                    jint mode) {              \
    (void)env;                                                                \
    (void)array;                                                              \
    (void)elements;                                                           \
    (void)mode;                                                               \
  }                                                                           \
  static void SF jni_Get##prefix##ArrayRegion(void *env, void *array,         \
                                              jint start, jint length,        \
                                              type *buffer) {                 \
    AbArr *a = array;                                                         \
    (void)env;                                                                \
    if (!a || a->base.tag != TAG_ARR || !buffer)                              \
      return;                                                                 \
    if (start < 0 || length < 0 || start + length > a->length)                \
      return;                                                                 \
    memcpy(buffer, (type *)a->data + start, (size_t)length * elem_size);      \
  }                                                                           \
  static void SF jni_Set##prefix##ArrayRegion(void *env, void *array,         \
                                              jint start, jint length,        \
                                              const type *buffer) {           \
    AbArr *a = array;                                                         \
    (void)env;                                                                \
    if (!a || a->base.tag != TAG_ARR || !buffer)                              \
      return;                                                                 \
    if (start < 0 || length < 0 || start + length > a->length)                \
      return;                                                                 \
    memcpy((type *)a->data + start, buffer, (size_t)length * elem_size);      \
  }

DEFINE_ARRAY(Boolean, "[Z", 1, jboolean)
DEFINE_ARRAY(Byte, "[B", 1, jbyte)
DEFINE_ARRAY(Char, "[C", 2, jchar)
DEFINE_ARRAY(Short, "[S", 2, jshort)
DEFINE_ARRAY(Int, "[I", 4, jint)
DEFINE_ARRAY(Long, "[J", 8, jlong)
DEFINE_ARRAY(Float, "[F", 4, jfloat)
DEFINE_ARRAY(Double, "[D", 8, jdouble)

static void *SF jni_NewObjectArray(void *env, jint length, void *cls,
                                   void *initial) {
  AbArr *a;
  (void)env;
  a = new_array("[Ljava/lang/Object;", length, (int)sizeof(void *));
  if (initial) {
    void **slots = a->data;
    for (jint i = 0; i < length; i++)
      slots[i] = initial;
  }
  (void)cls;
  return a;
}
static void *SF jni_GetObjectArrayElement(void *env, void *array, jint index) {
  AbArr *a = array;
  void **slots;
  (void)env;
  if (!a || a->base.tag != TAG_ARR || index < 0 || index >= a->length)
    return new_string("");
  slots = a->data;
  return slots[index] ? slots[index] : (void *)new_string("");
}
static void SF jni_SetObjectArrayElement(void *env, void *array, jint index,
                                         void *value) {
  AbArr *a = array;
  void **slots;
  (void)env;
  if (!a || a->base.tag != TAG_ARR || index < 0 || index >= a->length)
    return;
  slots = a->data;
  slots[index] = value;
}
static void *SF jni_GetPrimitiveArrayCritical(void *env, void *array,
                                              jboolean *is_copy) {
  AbArr *a = array;
  (void)env;
  if (is_copy)
    *is_copy = 0;
  return (a && a->base.tag == TAG_ARR) ? a->data : NULL;
}
static void SF jni_ReleasePrimitiveArrayCritical(void *env, void *array,
                                                 void *data, jint mode) {
  (void)env;
  (void)array;
  (void)data;
  (void)mode;
}

/* ---------- referências, exceções, monitores ---------- */
static void *SF jni_ref_passthrough(void *env, void *object) {
  (void)env;
  return object;
}
static void SF jni_ref_release(void *env, void *object) {
  (void)env;
  (void)object;
}
static jboolean SF jni_IsSameObject(void *env, void *a, void *b) {
  (void)env;
  return (jboolean)(a == b);
}
static jboolean SF jni_IsInstanceOf(void *env, void *object, void *cls) {
  (void)env;
  (void)object;
  (void)cls;
  return 1;
}
static jboolean SF jni_IsAssignableFrom(void *env, void *a, void *b) {
  (void)env;
  (void)a;
  (void)b;
  return 1;
}
static void *SF jni_ExceptionOccurred(void *env) {
  (void)env;
  return NULL;
}
static void SF jni_ExceptionClear(void *env) { (void)env; }
static void SF jni_ExceptionDescribe(void *env) { (void)env; }
static jboolean SF jni_ExceptionCheck(void *env) {
  (void)env;
  return 0;
}
static jint SF jni_Throw(void *env, void *throwable) {
  (void)env;
  (void)throwable;
  return 0;
}
static jint SF jni_ThrowNew(void *env, void *cls, const char *message) {
  (void)env;
  ab_log("[jni] ThrowNew(%s): %s", obj_class(cls), message ? message : "");
  return 0;
}
static void SF jni_FatalError(void *env, const char *message) {
  (void)env;
  ab_log("[jni] FatalError: %s", message ? message : "");
  ab_log_close();
  _Exit(1);
}
static jint SF jni_PushLocalFrame(void *env, jint capacity) {
  (void)env;
  (void)capacity;
  return 0;
}
static void *SF jni_PopLocalFrame(void *env, void *result) {
  (void)env;
  return result;
}
static jint SF jni_EnsureLocalCapacity(void *env, jint capacity) {
  (void)env;
  (void)capacity;
  return 0;
}
static jint SF jni_MonitorEnter(void *env, void *object) {
  (void)env;
  (void)object;
  return 0;
}
static jint SF jni_MonitorExit(void *env, void *object) {
  (void)env;
  (void)object;
  return 0;
}
static jint SF jni_RegisterNatives(void *env, void *cls, const void *methods,
                                   jint count) {
  const struct {
    const char *name;
    const char *sig;
    void *fn;
  } *entries = methods;
  (void)env;
  if (!entries || count < 0 || count > NATIVE_MAX - g_native_count)
    return -1;
  for (jint index = 0; index < count; index++) {
    AbNative *native = &g_natives[g_native_count++];
    native->cls = intern(obj_class(cls));
    native->name = intern(entries[index].name);
    native->sig = intern(entries[index].sig);
    native->fn = entries[index].fn;
    ab_log("[jni] RegisterNatives(%s, %s%s) -> %p", native->cls,
           native->name, native->sig, native->fn);
  }
  return 0;
}
static jint SF jni_UnregisterNatives(void *env, void *cls) {
  (void)env;
  (void)cls;
  return 0;
}
static void *SF jni_GetSuperclass(void *env, void *cls) {
  (void)env;
  (void)cls;
  return class_ref("java/lang/Object");
}
static void *SF jni_NewDirectByteBuffer(void *env, void *address,
                                        jlong capacity) {
  AbArr *a;
  (void)env;
  a = calloc(1, sizeof(AbArr));
  a->base.tag = TAG_ARR;
  a->base.cls = intern("java/nio/ByteBuffer");
  a->length = (int)capacity;
  a->elem_size = 1;
  a->data = address;
  return a;
}
static void *SF jni_GetDirectBufferAddress(void *env, void *buffer) {
  AbArr *a = buffer;
  (void)env;
  return (a && a->base.tag == TAG_ARR) ? a->data : NULL;
}
static jlong SF jni_GetDirectBufferCapacity(void *env, void *buffer) {
  AbArr *a = buffer;
  (void)env;
  return (a && a->base.tag == TAG_ARR) ? a->length : 0;
}
static jint SF jni_GetJavaVM(void *env, void **vm) {
  (void)env;
  if (vm)
    *vm = (void *)&g_vm;
  return 0;
}
static jint SF jni_GetObjectRefType(void *env, void *object) {
  (void)env;
  (void)object;
  return 2; /* JNIGlobalRefType */
}

/* ==================== JavaVM ==================== */

static jint SF vm_GetEnv(void *vm, void **env, jint version) {
  (void)vm;
  (void)version;
  if (env)
    *env = (void *)&g_env;
  return 0;
}
static jint SF vm_AttachCurrentThread(void *vm, void **env, void *args) {
  (void)vm;
  (void)args;
  if (env)
    *env = (void *)&g_env;
  return 0;
}
static jint SF vm_DetachCurrentThread(void *vm) {
  (void)vm;
  return 0;
}
static jint SF vm_DestroyJavaVM(void *vm) {
  (void)vm;
  return 0;
}

/* ==================== montagem das vtables ==================== */

void ab_jni_set_hooks(const ab_jni_hooks *hooks) {
  if (hooks)
    g_hooks = *hooks;
}

void *ab_jni_env(void) { return (void *)&g_env; }
void *ab_jni_vm(void) { return (void *)&g_vm; }

#define SLOT(index, fn) g_env_vtable[index] = (uintptr_t)(fn)

void ab_jni_init(void) {
  memset(g_env_vtable, 0, sizeof(g_env_vtable));
  memset(g_vm_vtable, 0, sizeof(g_vm_vtable));
  memset(g_input_events, 0, sizeof(g_input_events));
  memset(g_key_down_time, 0, sizeof(g_key_down_time));
  g_touch_down_time = 0;
  g_input_event_next = 0;
  g_gamepad_available = 0;
  memset(g_sched_meta, 0, sizeof(g_sched_meta));
  g_sched_meta_count = 0;
  memset(g_natives, 0, sizeof(g_natives));
  g_native_count = 0;
  g_activity = new_object("android/app/Activity");
  g_intent = new_object("android/content/Intent");
  g_intent_extras = new_object("android/os/Bundle");
  g_location_manager = new_object("android/location/LocationManager");
  g_audio_manager = new_object("android/media/AudioManager");
  g_touch_device = new_object("android/view/InputDevice");
  g_gamepad_device = new_object("android/view/InputDevice");
  g_shared_preferences = new_object("android/content/SharedPreferences");
  g_preferences_editor =
      new_object("android/content/SharedPreferences$Editor");
  g_preferences_map = new_object("java/util/Map");
  g_preferences_set = new_object("java/util/Set");
  g_preferences_iterator = new_object("java/util/Iterator");

  g_choreo_proxy = NULL;
  g_choreo_looper = NULL;
  g_choreo_object = NULL;
  g_choreo_message = NULL;
  g_choreo_frame_time = NULL;
  g_choreo_frame_method = NULL;
  g_choreo_handle_method = NULL;
  g_choreo_run_method = NULL;
  g_choreo_frame_args = NULL;
  g_choreo_handle_args = NULL;
  g_choreo_empty_args = NULL;
  g_choreo_enabled = !ab_env_int("ZV_DISABLE_CHOREO", 0);
  if (g_choreo_enabled) {
    g_choreo_looper = new_object("android/os/Looper");
    g_choreo_object = new_object("android/view/Choreographer");
    g_choreo_message = new_object("android/os/Message");
    g_choreo_frame_time = new_object("java/lang/Long");
    g_choreo_frame_method = new_object("java/lang/reflect/Method");
    sched_meta(g_choreo_frame_method, 1)->method_member =
        member_ref("android/view/Choreographer$FrameCallback", "doFrame",
                   "(J)V");
    g_choreo_handle_method = new_object("java/lang/reflect/Method");
    sched_meta(g_choreo_handle_method, 1)->method_member =
        member_ref("android/os/Handler$Callback", "handleMessage",
                   "(Landroid/os/Message;)Z");
    g_choreo_run_method = new_object("java/lang/reflect/Method");
    sched_meta(g_choreo_run_method, 1)->method_member =
        member_ref("java/lang/Runnable", "run", "()V");
    g_choreo_frame_args = new_array("[Ljava/lang/Object;", 1, sizeof(void *));
    g_choreo_handle_args = new_array("[Ljava/lang/Object;", 1, sizeof(void *));
    g_choreo_empty_args = new_array("[Ljava/lang/Object;", 0, sizeof(void *));
    ((void **)((AbArr *)g_choreo_frame_args)->data)[0] = g_choreo_frame_time;
    ((void **)((AbArr *)g_choreo_handle_args)->data)[0] = g_choreo_message;
  }
  __atomic_store_n(&g_choreo_message_pending, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&g_choreo_thread_started, 0, __ATOMIC_RELEASE);

  SLOT(4, jni_GetVersion);
  SLOT(6, jni_FindClass);
  SLOT(7, jni_FromReflectedMethod);
  SLOT(8, jni_FromReflectedField);
  SLOT(10, jni_GetSuperclass);
  SLOT(11, jni_IsAssignableFrom);
  SLOT(13, jni_Throw);
  SLOT(14, jni_ThrowNew);
  SLOT(15, jni_ExceptionOccurred);
  SLOT(16, jni_ExceptionDescribe);
  SLOT(17, jni_ExceptionClear);
  SLOT(18, jni_FatalError);
  SLOT(19, jni_PushLocalFrame);
  SLOT(20, jni_PopLocalFrame);
  SLOT(21, jni_ref_passthrough); /* NewGlobalRef */
  SLOT(22, jni_ref_release);     /* DeleteGlobalRef */
  SLOT(23, jni_ref_release);     /* DeleteLocalRef */
  SLOT(24, jni_IsSameObject);
  SLOT(25, jni_ref_passthrough); /* NewLocalRef */
  SLOT(26, jni_EnsureLocalCapacity);
  SLOT(27, jni_AllocObject);
  SLOT(28, jni_NewObject);
  SLOT(29, jni_NewObjectV);
  SLOT(30, jni_NewObjectA);
  SLOT(31, jni_GetObjectClass);
  SLOT(32, jni_IsInstanceOf);
  SLOT(33, jni_GetMethodID);

  SLOT(34, jni_CallObjectMethod);
  SLOT(35, jni_CallObjectMethodV);
  SLOT(36, jni_CallObjectMethodA);
  SLOT(37, jni_CallBooleanMethod);
  SLOT(38, jni_CallBooleanMethodV);
  SLOT(39, jni_CallBooleanMethodA);
  SLOT(40, jni_CallByteMethod);
  SLOT(41, jni_CallByteMethodV);
  SLOT(42, jni_CallByteMethodA);
  SLOT(43, jni_CallCharMethod);
  SLOT(44, jni_CallCharMethodV);
  SLOT(45, jni_CallCharMethodA);
  SLOT(46, jni_CallShortMethod);
  SLOT(47, jni_CallShortMethodV);
  SLOT(48, jni_CallShortMethodA);
  SLOT(49, jni_CallIntMethod);
  SLOT(50, jni_CallIntMethodV);
  SLOT(51, jni_CallIntMethodA);
  SLOT(52, jni_CallLongMethod);
  SLOT(53, jni_CallLongMethodV);
  SLOT(54, jni_CallLongMethodA);
  SLOT(55, jni_CallFloatMethod);
  SLOT(56, jni_CallFloatMethodV);
  SLOT(57, jni_CallFloatMethodA);
  SLOT(58, jni_CallDoubleMethod);
  SLOT(59, jni_CallDoubleMethodV);
  SLOT(60, jni_CallDoubleMethodA);
  SLOT(61, jni_CallVoidMethod);
  SLOT(62, jni_CallVoidMethodV);
  SLOT(63, jni_CallVoidMethodA);

  SLOT(64, jni_CallObjectMethod);
  SLOT(65, jni_CallObjectMethodV);
  SLOT(66, jni_CallObjectMethodA);
  SLOT(67, jni_CallNonvirtualBooleanMethod);
  SLOT(68, jni_CallNonvirtualBooleanMethodV);
  SLOT(69, jni_CallNonvirtualBooleanMethodA);
  SLOT(70, jni_CallNonvirtualByteMethod);
  SLOT(71, jni_CallNonvirtualByteMethodV);
  SLOT(72, jni_CallNonvirtualByteMethodA);
  SLOT(73, jni_CallNonvirtualCharMethod);
  SLOT(74, jni_CallNonvirtualCharMethodV);
  SLOT(75, jni_CallNonvirtualCharMethodA);
  SLOT(76, jni_CallNonvirtualShortMethod);
  SLOT(77, jni_CallNonvirtualShortMethodV);
  SLOT(78, jni_CallNonvirtualShortMethodA);
  SLOT(79, jni_CallNonvirtualIntMethod);
  SLOT(80, jni_CallNonvirtualIntMethodV);
  SLOT(81, jni_CallNonvirtualIntMethodA);
  SLOT(82, jni_CallNonvirtualLongMethod);
  SLOT(83, jni_CallNonvirtualLongMethodV);
  SLOT(84, jni_CallNonvirtualLongMethodA);
  SLOT(85, jni_CallNonvirtualFloatMethod);
  SLOT(86, jni_CallNonvirtualFloatMethodV);
  SLOT(87, jni_CallNonvirtualFloatMethodA);
  SLOT(88, jni_CallNonvirtualDoubleMethod);
  SLOT(89, jni_CallNonvirtualDoubleMethodV);
  SLOT(90, jni_CallNonvirtualDoubleMethodA);
  SLOT(91, jni_CallVoidMethod);
  SLOT(92, jni_CallVoidMethodV);
  SLOT(93, jni_CallVoidMethodA);

  SLOT(94, jni_GetFieldID);
  SLOT(95, jni_GetObjectField);
  SLOT(96, jni_GetBooleanField);
  SLOT(97, jni_GetByteField);
  SLOT(98, jni_GetCharField);
  SLOT(99, jni_GetShortField);
  SLOT(100, jni_GetIntField);
  SLOT(101, jni_GetLongField);
  SLOT(102, jni_GetFloatField);
  SLOT(103, jni_GetDoubleField);
  SLOT(104, jni_SetObjectField);
  SLOT(105, jni_SetBooleanField);
  SLOT(106, jni_SetByteField);
  SLOT(107, jni_SetCharField);
  SLOT(108, jni_SetShortField);
  SLOT(109, jni_SetIntField);
  SLOT(110, jni_SetLongField);
  SLOT(111, jni_SetFloatField);
  SLOT(112, jni_SetDoubleField);

  SLOT(113, jni_GetStaticMethodID);
  SLOT(114, jni_CallObjectMethod);
  SLOT(115, jni_CallObjectMethodV);
  SLOT(116, jni_CallObjectMethodA);
  SLOT(117, jni_CallStaticBooleanMethod);
  SLOT(118, jni_CallStaticBooleanMethodV);
  SLOT(119, jni_CallStaticBooleanMethodA);
  SLOT(120, jni_CallStaticByteMethod);
  SLOT(121, jni_CallStaticByteMethodV);
  SLOT(122, jni_CallStaticByteMethodA);
  SLOT(123, jni_CallStaticCharMethod);
  SLOT(124, jni_CallStaticCharMethodV);
  SLOT(125, jni_CallStaticCharMethodA);
  SLOT(126, jni_CallStaticShortMethod);
  SLOT(127, jni_CallStaticShortMethodV);
  SLOT(128, jni_CallStaticShortMethodA);
  SLOT(129, jni_CallStaticIntMethod);
  SLOT(130, jni_CallStaticIntMethodV);
  SLOT(131, jni_CallStaticIntMethodA);
  SLOT(132, jni_CallStaticLongMethod);
  SLOT(133, jni_CallStaticLongMethodV);
  SLOT(134, jni_CallStaticLongMethodA);
  SLOT(135, jni_CallStaticFloatMethod);
  SLOT(136, jni_CallStaticFloatMethodV);
  SLOT(137, jni_CallStaticFloatMethodA);
  SLOT(138, jni_CallStaticDoubleMethod);
  SLOT(139, jni_CallStaticDoubleMethodV);
  SLOT(140, jni_CallStaticDoubleMethodA);
  SLOT(141, jni_CallVoidMethod);
  SLOT(142, jni_CallVoidMethodV);
  SLOT(143, jni_CallVoidMethodA);

  SLOT(144, jni_GetStaticFieldID);
  SLOT(145, jni_GetStaticObjectField);
  SLOT(146, jni_GetStaticBooleanField);
  SLOT(147, jni_GetStaticByteField);
  SLOT(148, jni_GetStaticCharField);
  SLOT(149, jni_GetStaticShortField);
  SLOT(150, jni_GetStaticIntField);
  SLOT(151, jni_GetStaticLongField);
  SLOT(152, jni_GetStaticFloatField);
  SLOT(153, jni_GetStaticDoubleField);
  SLOT(154, jni_SetStaticObjectField);
  SLOT(155, jni_SetStaticBooleanField);
  SLOT(156, jni_SetStaticByteField);
  SLOT(157, jni_SetStaticCharField);
  SLOT(158, jni_SetStaticShortField);
  SLOT(159, jni_SetStaticIntField);
  SLOT(160, jni_SetStaticLongField);
  SLOT(161, jni_SetStaticFloatField);
  SLOT(162, jni_SetStaticDoubleField);

  SLOT(163, jni_NewString);
  SLOT(164, jni_GetStringLength);
  SLOT(165, jni_GetStringChars);
  SLOT(166, jni_ReleaseStringChars);
  SLOT(167, jni_NewStringUTF);
  SLOT(168, jni_GetStringUTFLength);
  SLOT(169, jni_GetStringUTFChars);
  SLOT(170, jni_ReleaseStringUTFChars);
  SLOT(171, jni_GetArrayLength);
  SLOT(172, jni_NewObjectArray);
  SLOT(173, jni_GetObjectArrayElement);
  SLOT(174, jni_SetObjectArrayElement);
  SLOT(175, jni_NewBooleanArray);
  SLOT(176, jni_NewByteArray);
  SLOT(177, jni_NewCharArray);
  SLOT(178, jni_NewShortArray);
  SLOT(179, jni_NewIntArray);
  SLOT(180, jni_NewLongArray);
  SLOT(181, jni_NewFloatArray);
  SLOT(182, jni_NewDoubleArray);
  SLOT(183, jni_GetBooleanArrayElements);
  SLOT(184, jni_GetByteArrayElements);
  SLOT(185, jni_GetCharArrayElements);
  SLOT(186, jni_GetShortArrayElements);
  SLOT(187, jni_GetIntArrayElements);
  SLOT(188, jni_GetLongArrayElements);
  SLOT(189, jni_GetFloatArrayElements);
  SLOT(190, jni_GetDoubleArrayElements);
  SLOT(191, jni_ReleaseBooleanArrayElements);
  SLOT(192, jni_ReleaseByteArrayElements);
  SLOT(193, jni_ReleaseCharArrayElements);
  SLOT(194, jni_ReleaseShortArrayElements);
  SLOT(195, jni_ReleaseIntArrayElements);
  SLOT(196, jni_ReleaseLongArrayElements);
  SLOT(197, jni_ReleaseFloatArrayElements);
  SLOT(198, jni_ReleaseDoubleArrayElements);
  SLOT(199, jni_GetBooleanArrayRegion);
  SLOT(200, jni_GetByteArrayRegion);
  SLOT(201, jni_GetCharArrayRegion);
  SLOT(202, jni_GetShortArrayRegion);
  SLOT(203, jni_GetIntArrayRegion);
  SLOT(204, jni_GetLongArrayRegion);
  SLOT(205, jni_GetFloatArrayRegion);
  SLOT(206, jni_GetDoubleArrayRegion);
  SLOT(207, jni_SetBooleanArrayRegion);
  SLOT(208, jni_SetByteArrayRegion);
  SLOT(209, jni_SetCharArrayRegion);
  SLOT(210, jni_SetShortArrayRegion);
  SLOT(211, jni_SetIntArrayRegion);
  SLOT(212, jni_SetLongArrayRegion);
  SLOT(213, jni_SetFloatArrayRegion);
  SLOT(214, jni_SetDoubleArrayRegion);
  SLOT(215, jni_RegisterNatives);
  SLOT(216, jni_UnregisterNatives);
  SLOT(217, jni_MonitorEnter);
  SLOT(218, jni_MonitorExit);
  SLOT(219, jni_GetJavaVM);
  SLOT(220, jni_GetStringRegion);
  SLOT(221, jni_GetStringUTFRegion);
  SLOT(222, jni_GetPrimitiveArrayCritical);
  SLOT(223, jni_ReleasePrimitiveArrayCritical);
  SLOT(224, jni_GetStringChars);          /* GetStringCritical */
  SLOT(225, jni_ReleaseStringChars);      /* ReleaseStringCritical */
  SLOT(226, jni_ref_passthrough);         /* NewWeakGlobalRef */
  SLOT(227, jni_ref_release);             /* DeleteWeakGlobalRef */
  SLOT(228, jni_ExceptionCheck);
  SLOT(229, jni_NewDirectByteBuffer);
  SLOT(230, jni_GetDirectBufferAddress);
  SLOT(231, jni_GetDirectBufferCapacity);
  SLOT(232, jni_GetObjectRefType);

  g_vm_vtable[3] = (uintptr_t)vm_DestroyJavaVM;
  g_vm_vtable[4] = (uintptr_t)vm_AttachCurrentThread;
  g_vm_vtable[5] = (uintptr_t)vm_DetachCurrentThread;
  g_vm_vtable[6] = (uintptr_t)vm_GetEnv;
  g_vm_vtable[7] = (uintptr_t)vm_AttachCurrentThread; /* AsDaemon */
}

/* ---- utilitários usados pelo main ---- */
void *ab_jni_new_object(const char *cls) {
  if (cls && strcmp(cls, "android/app/Activity") == 0)
    return g_activity ? g_activity : new_object(cls);
  return new_object(cls);
}
void *ab_jni_new_string(const char *utf) { return new_string(utf); }
void *ab_jni_new_byte_array(int length) { return new_array("[B", length, 1); }
void *ab_jni_native(const char *cls, const char *name) {
  for (int index = 0; index < g_native_count; index++) {
    if ((!cls || strcmp(g_natives[index].cls, cls) == 0) &&
        strcmp(g_natives[index].name, name ? name : "") == 0)
      return g_natives[index].fn;
  }
  return NULL;
}
void *ab_jni_array_data(void *array) {
  AbArr *a = array;
  return (a && a->base.tag == TAG_ARR) ? a->data : NULL;
}

void ab_jni_set_gamepad_available(int available) {
  g_gamepad_available = available != 0;
}

void *ab_jni_key_event(int action, int keycode, int scancode) {
  int64_t now = input_monotonic_millis();
  AbInputEvent *event;
  if (keycode < 0 || keycode >= (int)(sizeof(g_key_down_time) /
                                      sizeof(g_key_down_time[0])))
    keycode = 0;
  if (action == 0 || g_key_down_time[keycode] == 0)
    g_key_down_time[keycode] = now;
  event = input_event_new("android/view/KeyEvent", AB_INPUT_KEY);
  event->payload.action = action;
  event->payload.keycode = keycode;
  event->payload.source = 0x01000611; /* GAMEPAD | DPAD | JOYSTICK */
  event->payload.device_id = 1;
  event->payload.scancode = scancode;
  event->payload.event_time = now;
  event->payload.down_time = g_key_down_time[keycode];
  if (action == 1)
    g_key_down_time[keycode] = 0;
  return &event->object;
}

void *ab_jni_touch_event(int action, float x, float y) {
  int64_t now = input_monotonic_millis();
  AbInputEvent *event;
  if (action == 0 || g_touch_down_time == 0)
    g_touch_down_time = now;
  event = input_event_new("android/view/MotionEvent", AB_INPUT_MOTION);
  event->payload.action = action;
  event->payload.source = 0x00001002; /* InputDevice.SOURCE_TOUCHSCREEN */
  event->payload.device_id = 0;
  event->payload.event_time = now;
  event->payload.down_time = g_touch_down_time;
  event->payload.axis[0] = x;
  event->payload.axis[1] = y;
  if (action == 1 || action == 3)
    g_touch_down_time = 0;
  return &event->object;
}

void *ab_jni_motion_event(float lx, float ly, float rx, float ry, float lt,
                          float rt, float hat_x, float hat_y) {
  int64_t now = input_monotonic_millis();
  AbInputEvent *event = input_event_new("android/view/MotionEvent",
                                       AB_INPUT_MOTION);
  event->payload.action = 2; /* MotionEvent.ACTION_MOVE */
  event->payload.source = 0x01000010; /* InputDevice.SOURCE_JOYSTICK */
  event->payload.device_id = 1;
  event->payload.event_time = now;
  event->payload.down_time = now;
  event->payload.axis[0] = lx;   /* AXIS_X */
  event->payload.axis[1] = ly;   /* AXIS_Y */
  event->payload.axis[11] = rx;  /* AXIS_Z */
  event->payload.axis[14] = ry;  /* AXIS_RZ */
  event->payload.axis[17] = lt;  /* AXIS_LTRIGGER */
  event->payload.axis[18] = rt;  /* AXIS_RTRIGGER */
  event->payload.axis[15] = hat_x; /* AXIS_HAT_X */
  event->payload.axis[16] = hat_y; /* AXIS_HAT_Y */
  return &event->object;
}
