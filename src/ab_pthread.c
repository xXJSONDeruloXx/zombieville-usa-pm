/* ab_pthread.c — ponte pthread bionic→glibc (ARM32).
 *
 * No bionic pthread_mutex_t e pthread_cond_t têm 4 BYTES e pthread_rwlock_t 40;
 * no glibc são 24, 48 e 32. O jogo aloca esses objetos INLINE dentro das
 * próprias structs, então escrever o objeto do glibc lá esmaga o vizinho.
 * Tratamos o slot do convidado como guardando um PONTEIRO pro objeto real.
 *
 * Registro POR ENDEREÇO e sem free: re-init no mesmo endereço REUSA o objeto,
 * então waiters antigos continuam alcançáveis por signals futuros — igual ao
 * futex-por-endereço do bionic.
 *
 * As conds nascem com CLOCK_MONOTONIC porque a única espera temporizada que a
 * .so importa é `pthread_cond_timedwait_monotonic`.
 *
 * 🚨 pthread_key: o bionic NUNCA devolve a chave 0, e código que assume isso
 * trata 0 como "não inicializado". Queimamos a chave 0 na inicialização.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ab_port.h"

#define MIN_PTR ((uintptr_t)0x10000)

static pthread_mutex_t g_gate = PTHREAD_MUTEX_INITIALIZER;

static int __attribute__((pcs("aapcs"))) b_pthread_once(
    pthread_once_t *control, void (*init_routine)(void)) {
  int result;
  ab_log("[pthread] once control=%p init=%p", control, init_routine);
  result = pthread_once(control, init_routine);
  ab_log("[pthread] once result=%d control_value=%d", result,
         control ? *(int *)control : -1);
  return result;
}

#define REG_SIZE 4096
typedef struct {
  void *slot;
  void *object;
} RegEnt;
static RegEnt g_mutex_reg[REG_SIZE];
static RegEnt g_cond_reg[REG_SIZE];
static RegEnt g_rwlock_reg[REG_SIZE];
static RegEnt g_sem_reg[REG_SIZE];

/* sempre chamado com g_gate travado */
static RegEnt *reg_find(RegEnt *registry, void *slot) {
  uint32_t h = ((uint32_t)(uintptr_t)slot >> 2) * 2654435761u;
  for (unsigned i = 0; i < REG_SIZE; i++) {
    RegEnt *e = &registry[(h + i) & (REG_SIZE - 1)];
    if (e->slot == slot || e->slot == NULL)
      return e;
  }
  return NULL;
}

/* ---------------- mutex ---------------- */

static pthread_mutex_t *new_mutex(int type) {
  pthread_mutex_t *m = malloc(sizeof(*m));
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, type ? type : PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(m, &attr);
  pthread_mutexattr_destroy(&attr);
  return m;
}

static pthread_mutex_t *bridge_mutex_locked(void **slot, int type_hint) {
  RegEnt *e = reg_find(g_mutex_reg, (void *)slot);
  pthread_mutex_t *m;
  if (e && e->slot) {
    m = e->object;
    /* re-init num mutex ainda travado: só aí trocamos o objeto */
    int rc = pthread_mutex_trylock(m);
    if (rc == 0)
      pthread_mutex_unlock(m);
    else if (rc == EBUSY) {
      m = new_mutex(type_hint);
      e->object = m;
    }
  } else {
    m = new_mutex(type_hint);
    if (e) {
      e->slot = (void *)slot;
      e->object = m;
    }
  }
  __atomic_store_n((uintptr_t *)slot, (uintptr_t)m, __ATOMIC_RELEASE);
  return m;
}

static pthread_mutex_t *real_mutex(void **slot) {
  pthread_mutex_t *m;
  pthread_mutex_lock(&g_gate);
  {
    RegEnt *entry = reg_find(g_mutex_reg, (void *)slot);
    m = entry && entry->slot ? entry->object : bridge_mutex_locked(slot, 0);
  }
  pthread_mutex_unlock(&g_gate);
  return m;
}

static int b_mutex_init(void **slot, const void *attr) {
  int type = PTHREAD_MUTEX_RECURSIVE;
  if (attr) {
    int declared = *(const int *)attr;
    if (declared == 2)
      type = PTHREAD_MUTEX_ERRORCHECK;
  }
  pthread_mutex_lock(&g_gate);
  *slot = 0;
  bridge_mutex_locked(slot, type);
  pthread_mutex_unlock(&g_gate);
  if (ab_env_int("ZV_SYNC_TRACE", 0))
    ab_log("[sync] mutex_init slot=%p words=%08x,%08x,%08x,%08x", slot,
           ((const uint32_t *)slot)[0], ((const uint32_t *)slot)[1],
           ((const uint32_t *)slot)[2], ((const uint32_t *)slot)[3]);
  return 0;
}
static int b_mutex_destroy(void **slot) {
  (void)slot;
  return 0;
}
static int b_mutex_lock(void **slot) { return pthread_mutex_lock(real_mutex(slot)); }
static int b_mutex_unlock(void **slot) { return pthread_mutex_unlock(real_mutex(slot)); }
static int b_mutex_trylock(void **slot) { return pthread_mutex_trylock(real_mutex(slot)); }

/* ---------------- cond ---------------- */

static pthread_cond_t *new_cond(void) {
  pthread_cond_t *c = malloc(sizeof(*c));
  pthread_condattr_t attr;
  pthread_condattr_init(&attr);
  pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
  pthread_cond_init(c, &attr);
  pthread_condattr_destroy(&attr);
  return c;
}

static pthread_cond_t *bridge_cond_locked(void **slot) {
  RegEnt *e = reg_find(g_cond_reg, (void *)slot);
  pthread_cond_t *c;
  if (e && e->slot) {
    c = e->object; /* reusa SEMPRE: waiters antigos precisam de signals novos */
  } else {
    c = new_cond();
    if (e) {
      e->slot = (void *)slot;
      e->object = c;
    }
  }
  __atomic_store_n((uintptr_t *)slot, (uintptr_t)c, __ATOMIC_RELEASE);
  return c;
}

static pthread_cond_t *real_cond(void **slot) {
  pthread_cond_t *c;
  pthread_mutex_lock(&g_gate);
  {
    RegEnt *entry = reg_find(g_cond_reg, (void *)slot);
    c = entry && entry->slot ? entry->object : bridge_cond_locked(slot);
  }
  pthread_mutex_unlock(&g_gate);
  return c;
}

static int b_cond_init(void **slot, const void *attr) {
  (void)attr;
  pthread_mutex_lock(&g_gate);
  *slot = 0;
  bridge_cond_locked(slot);
  pthread_mutex_unlock(&g_gate);
  if (ab_env_int("ZV_SYNC_TRACE", 0))
    ab_log("[sync] cond_init slot=%p words=%08x,%08x,%08x,%08x", slot,
           ((const uint32_t *)slot)[0], ((const uint32_t *)slot)[1],
           ((const uint32_t *)slot)[2], ((const uint32_t *)slot)[3]);
  return 0;
}
static int b_cond_destroy(void **slot) {
  (void)slot;
  return 0;
}
static int b_cond_signal(void **slot) { return pthread_cond_signal(real_cond(slot)); }
static int b_cond_broadcast(void **slot) { return pthread_cond_broadcast(real_cond(slot)); }
static int b_cond_wait(void **cond_slot, void **mutex_slot) {
  return pthread_cond_wait(real_cond(cond_slot), real_mutex(mutex_slot));
}
static int b_cond_timedwait_monotonic(void **cond_slot, void **mutex_slot,
                                      const struct timespec *abstime) {
  if (!abstime)
    return pthread_cond_wait(real_cond(cond_slot), real_mutex(mutex_slot));
  return pthread_cond_timedwait(real_cond(cond_slot), real_mutex(mutex_slot),
                                abstime);
}
/* A variante relativa do bionic recebe um intervalo, não um instante. */
static int b_cond_timedwait_relative(void **cond_slot, void **mutex_slot,
                                     const struct timespec *reltime) {
  struct timespec deadline;
  if (!reltime)
    return pthread_cond_wait(real_cond(cond_slot), real_mutex(mutex_slot));
  clock_gettime(CLOCK_MONOTONIC, &deadline);
  deadline.tv_sec += reltime->tv_sec;
  deadline.tv_nsec += reltime->tv_nsec;
  if (deadline.tv_nsec >= 1000000000L) {
    deadline.tv_nsec -= 1000000000L;
    deadline.tv_sec++;
  }
  return pthread_cond_timedwait(real_cond(cond_slot), real_mutex(mutex_slot),
                                &deadline);
}
static int b_condattr_init(void *attr) {
  if (attr)
    *(int *)attr = 0;
  return 0;
}
static int b_condattr_destroy(void *attr) {
  (void)attr;
  return 0;
}

/* Android's sem_t is smaller than glibc's sem_t.  Keep the host object in
 * the same address registry used for the other bionic synchronization types
 * so sem_init cannot overwrite the following fields in a guest struct. */
static sem_t *real_sem_locked(void *slot) {
  RegEnt *entry = reg_find(g_sem_reg, slot);
  sem_t *sem;
  if (entry && entry->slot) {
    sem = entry->object;
  } else {
    sem = malloc(sizeof(*sem));
    if (sem && entry) {
      entry->slot = slot;
      entry->object = sem;
    }
  }
  if (slot)
    __atomic_store_n((uintptr_t *)slot, (uintptr_t)sem, __ATOMIC_RELEASE);
  return sem;
}

static sem_t *real_sem(void *slot) {
  sem_t *sem;
  pthread_mutex_lock(&g_gate);
  sem = real_sem_locked(slot);
  pthread_mutex_unlock(&g_gate);
  return sem;
}

static int b_sem_init(void *slot, int pshared, unsigned int value) {
  sem_t *sem;
  int result;
  (void)pshared;
  pthread_mutex_lock(&g_gate);
  sem = real_sem_locked(slot);
  if (!sem) {
    pthread_mutex_unlock(&g_gate);
    return ENOMEM;
  }
  result = sem_init(sem, 0, value);
  pthread_mutex_unlock(&g_gate);
  return result;
}

static int b_sem_destroy(void *slot) {
  sem_t *sem = real_sem(slot);
  return sem ? sem_destroy(sem) : EINVAL;
}

static int b_sem_wait(void *slot) { return sem_wait(real_sem(slot)); }
static int b_sem_trywait(void *slot) { return sem_trywait(real_sem(slot)); }
static int b_sem_post(void *slot) { return sem_post(real_sem(slot)); }
static int b_sem_getvalue(void *slot, int *value) {
  return sem_getvalue(real_sem(slot), value);
}
static int b_sem_timedwait(void *slot, const struct timespec *timeout) {
  return sem_timedwait(real_sem(slot), timeout);
}

/* ---------------- rwlock (40 B no bionic, ponteiro na 1ª palavra) -------- */

static pthread_rwlock_t *real_rwlock(void **slot) {
  pthread_rwlock_t *l;
  RegEnt *e;
  pthread_mutex_lock(&g_gate);
  e = reg_find(g_rwlock_reg, (void *)slot);
  if (e && e->slot) {
    l = e->object;
  } else {
    l = malloc(sizeof(*l));
    pthread_rwlock_init(l, NULL);
    if (e) {
      e->slot = (void *)slot;
      e->object = l;
    }
  }
  __atomic_store_n((uintptr_t *)slot, (uintptr_t)l, __ATOMIC_RELEASE);
  pthread_mutex_unlock(&g_gate);
  return l;
}

static int b_rwlock_init(void **slot, const void *attr) {
  (void)attr;
  pthread_mutex_lock(&g_gate);
  *slot = 0;
  pthread_mutex_unlock(&g_gate);
  real_rwlock(slot);
  return 0;
}
static int b_rwlock_destroy(void **slot) {
  (void)slot;
  return 0;
}
static int b_rwlock_rdlock(void **slot) { return pthread_rwlock_rdlock(real_rwlock(slot)); }
static int b_rwlock_wrlock(void **slot) { return pthread_rwlock_wrlock(real_rwlock(slot)); }
static int b_rwlock_unlock(void **slot) { return pthread_rwlock_unlock(real_rwlock(slot)); }

/* bionic pthread_attr_t is guest storage, not glibc's opaque host object. */
typedef struct {
  uint32_t flags;
  void *stack_base;
  size_t stack_size;
  size_t guard_size;
  int32_t sched_policy;
  int32_t sched_priority;
} BionicAttr;

#define BIONIC_ATTR_DETACHED UINT32_C(1)

static int b_attr_init(void *attribute) {
  BionicAttr *value = attribute;
  if (!value)
    return EINVAL;
  memset(value, 0, sizeof(*value));
  value->stack_size = 1024 * 1024;
  value->guard_size = (size_t)getpagesize();
  return 0;
}

static int b_attr_destroy(void *attribute) {
  (void)attribute;
  return 0;
}

static int b_attr_setstacksize(void *attribute, size_t size) {
  if (attribute)
    ((BionicAttr *)attribute)->stack_size = size;
  return 0;
}

static int b_attr_getstacksize(void *attribute, size_t *size) {
  if (!attribute || !size)
    return EINVAL;
  *size = ((BionicAttr *)attribute)->stack_size;
  return 0;
}

static int b_attr_setguardsize(void *attribute, size_t size) {
  if (attribute)
    ((BionicAttr *)attribute)->guard_size = size;
  return 0;
}

static int b_attr_setdetachstate(void *attribute, int state) {
  if (attribute) {
    BionicAttr *value = attribute;
    if (state == PTHREAD_CREATE_DETACHED)
      value->flags |= BIONIC_ATTR_DETACHED;
    else
      value->flags &= ~BIONIC_ATTR_DETACHED;
  }
  return 0;
}

static int b_attr_getdetachstate(void *attribute, int *state) {
  if (!attribute || !state)
    return EINVAL;
  *state = ((BionicAttr *)attribute)->flags & BIONIC_ATTR_DETACHED
               ? PTHREAD_CREATE_DETACHED
               : PTHREAD_CREATE_JOINABLE;
  return 0;
}

static int b_attr_setschedparam(void *attribute, const void *param) {
  if (attribute && param)
    ((BionicAttr *)attribute)->sched_priority = *(const int *)param;
  return 0;
}

static int b_attr_setschedpolicy(void *attribute, int policy) {
  if (attribute)
    ((BionicAttr *)attribute)->sched_policy = policy;
  return 0;
}

static int b_attr_getstack(void *attribute, void **base, size_t *size) {
  if (!attribute || !base || !size)
    return EINVAL;
  *base = ((BionicAttr *)attribute)->stack_base;
  *size = ((BionicAttr *)attribute)->stack_size;
  return 0;
}

static int b_pthread_getattr_np(pthread_t thread, void *attribute) {
  pthread_attr_t host_attribute;
  BionicAttr *value = attribute;
  void *base = NULL;
  size_t size = 0;
  if (!value || b_attr_init(value) != 0)
    return EINVAL;
  if (pthread_getattr_np(thread, &host_attribute) != 0)
    return 0;
  pthread_attr_getstack(&host_attribute, &base, &size);
  value->stack_base = base;
  value->stack_size = size;
  pthread_attr_destroy(&host_attribute);
  return 0;
}

/* ---------------- threads ---------------- */

typedef void *(*BionicThreadStart)(void *) __attribute__((pcs("aapcs")));
typedef struct {
  BionicThreadStart start;
  void *argument;
} BionicThreadStartData;

static void *b_thread_trampoline(void *opaque) {
  BionicThreadStartData *data = opaque;
  BionicThreadStart start = data ? data->start : NULL;
  void *argument = data ? data->argument : NULL;
  void *result = start ? start(argument) : NULL;
  free(data);
  return result;
}

static int b_pthread_create(pthread_t *thread, void **attr_slot,
                            BionicThreadStart start, void *arg) {
  pthread_attr_t attr;
  BionicThreadStartData *start_data;
  int rc;
  const BionicAttr *guest_attr = (const BionicAttr *)attr_slot;
  start_data = malloc(sizeof(*start_data));
  if (!start_data)
    return ENOMEM;
  start_data->start = start;
  start_data->argument = arg;
  pthread_attr_init(&attr);
  if (guest_attr && guest_attr->stack_size >= 16384)
    pthread_attr_setstacksize(&attr, guest_attr->stack_size);
  else
    pthread_attr_setstacksize(&attr, 1024 * 1024);
  if (guest_attr && (guest_attr->flags & BIONIC_ATTR_DETACHED))
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  if (ab_env_int("ZV_THREAD_TRACE", 0))
    ab_log("[pthread] create guest_attr=%p stack=%zu flags=%#x start=%p arg=%p",
           attr_slot, guest_attr ? guest_attr->stack_size : 0,
           guest_attr ? guest_attr->flags : 0, (void *)start, arg);
  if (ab_env_int("ZV_THREAD_TRACE", 0) && arg)
    ab_log("[pthread] create arg_words=%08x,%08x,%08x,%08x",
           ((const uint32_t *)arg)[0], ((const uint32_t *)arg)[1],
           ((const uint32_t *)arg)[2], ((const uint32_t *)arg)[3]);
  if (ab_env_int("ZV_THREAD_TRACE", 0) && arg && ((const uint32_t *)arg)[1]) {
    const uint32_t *start_argument =
        (const uint32_t *)(uintptr_t)((const uint32_t *)arg)[1];
    ab_log("[pthread] start_arg_words=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x",
           start_argument[0], start_argument[1], start_argument[2],
           start_argument[3], start_argument[4], start_argument[5],
           start_argument[6], start_argument[7]);
  }
  if (ab_env_int("ZV_DIRECT_PTHREAD", 0)) {
    free(start_data);
    start_data = NULL;
    rc = pthread_create(thread, &attr, (void *(*)(void *))start, arg);
  } else {
    rc = pthread_create(thread, &attr, b_thread_trampoline, start_data);
  }
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    ab_log("[pthread] create falhou rc=%d", rc);
    free(start_data);
    if (thread)
      *thread = 0;
  }
  if (ab_env_int("ZV_THREAD_TRACE", 0))
    ab_log("[pthread] create result=%d thread=%p", rc,
           thread ? (void *)(uintptr_t)*thread : NULL);
  return rc;
}

static int b_pthread_join(pthread_t thread, void **retval) {
  if (!thread) {
    if (retval)
      *retval = NULL;
    return ESRCH;
  }
  return pthread_join(thread, retval);
}

static int b_pthread_setname_np(pthread_t thread, const char *name) {
  char shortname[16];
  if (!name)
    return 0;
  snprintf(shortname, sizeof(shortname), "%s", name);
  return pthread_setname_np(thread, shortname);
}

/* Android ARM32 stores sigset_t as one 32-bit mask.  glibc's sigset_t is
 * larger, so pthread_sigmask needs the same conversion as sigprocmask. */
static void b_signal_mask_to_host(uint32_t guest_mask, sigset_t *host_mask) {
  sigemptyset(host_mask);
  for (int signum = 1; signum <= 32; signum++)
    if (guest_mask & (UINT32_C(1) << (signum - 1)))
      sigaddset(host_mask, signum);
}

static uint32_t b_signal_mask_from_host(const sigset_t *host_mask) {
  uint32_t guest_mask = 0;
  for (int signum = 1; signum <= 32; signum++)
    if (sigismember(host_mask, signum) == 1)
      guest_mask |= UINT32_C(1) << (signum - 1);
  return guest_mask;
}

static int b_pthread_sigmask(int how, const void *set, void *old) {
  const uint32_t *guest_set = set;
  uint32_t *guest_old = old;
  sigset_t host_set;
  sigset_t host_old;
  sigset_t *host_set_ptr = NULL;
  sigset_t *host_old_ptr = guest_old ? &host_old : NULL;
  int result;

  if (ab_env_int("ZV_SIGNAL_TRACE", 0))
    ab_log("[signal] pthread_sigmask how=%d set=%08x old=%p", how,
           guest_set ? *guest_set : 0, old);
  if (guest_set) {
    b_signal_mask_to_host(*guest_set, &host_set);
    host_set_ptr = &host_set;
  }
  result = pthread_sigmask(how, host_set_ptr, host_old_ptr);
  if (result == 0 && guest_old)
    *guest_old = b_signal_mask_from_host(&host_old);
  if (ab_env_int("ZV_SIGNAL_TRACE", 0))
    ab_log("[signal] pthread_sigmask result=%d old=%08x", result,
           guest_old ? *guest_old : 0);
  return result;
}

/* bionic stores pthread_mutexattr_t as one integer containing the type bits;
 * glibc's opaque object cannot be passed through the guest ABI directly. */
static int b_mutexattr_init(int *attr) {
  if (attr)
    *attr = 0;
  return 0;
}

static int b_mutexattr_destroy(int *attr) {
  (void)attr;
  return 0;
}

static int b_mutexattr_settype(int *attr, int type) {
  if (attr)
    *attr = (type & 3) << 14;
  return 0;
}

/* ---------------- tabela ---------------- */

nxloader_result ab_add_pthread_provider(nxloader_registry *registry) {
  static nxloader_symbol symbols[64];
  size_t count = 0;
  nxloader_provider provider;
  pthread_key_t burned;

  /* 🚨 o bionic nunca devolve a chave 0; queimamos a primeira do glibc */
  if (pthread_key_create(&burned, NULL) == 0 && burned != 0)
    pthread_key_delete(burned);

#define ADD(sym_name, sym_addr)                     \
  do {                                              \
    symbols[count].name = (sym_name);               \
    symbols[count].address = (uintptr_t)(sym_addr); \
    symbols[count].flags = 0;                       \
    count++;                                        \
  } while (0)

  ADD("pthread_mutex_init", b_mutex_init);
  ADD("pthread_mutex_destroy", b_mutex_destroy);
  ADD("pthread_mutex_lock", b_mutex_lock);
  ADD("pthread_mutex_unlock", b_mutex_unlock);
  ADD("pthread_mutex_trylock", b_mutex_trylock);
  ADD("pthread_mutexattr_init", b_mutexattr_init);
  ADD("pthread_mutexattr_destroy", b_mutexattr_destroy);
  ADD("pthread_mutexattr_settype", b_mutexattr_settype);
  ADD("pthread_attr_init", b_attr_init);
  ADD("pthread_attr_destroy", b_attr_destroy);
  ADD("pthread_attr_setstacksize", b_attr_setstacksize);
  ADD("pthread_attr_getstacksize", b_attr_getstacksize);
  ADD("pthread_attr_setguardsize", b_attr_setguardsize);
  ADD("pthread_attr_setdetachstate", b_attr_setdetachstate);
  ADD("pthread_attr_getdetachstate", b_attr_getdetachstate);
  ADD("pthread_attr_setschedparam", b_attr_setschedparam);
  ADD("pthread_attr_setschedpolicy", b_attr_setschedpolicy);
  ADD("pthread_attr_getstack", b_attr_getstack);
  ADD("pthread_getattr_np", b_pthread_getattr_np);
  ADD("pthread_cond_init", b_cond_init);
  ADD("pthread_cond_destroy", b_cond_destroy);
  ADD("pthread_cond_signal", b_cond_signal);
  ADD("pthread_cond_broadcast", b_cond_broadcast);
  ADD("pthread_cond_wait", b_cond_wait);
  ADD("pthread_cond_timedwait", b_cond_timedwait_monotonic);
  ADD("pthread_cond_timedwait_monotonic", b_cond_timedwait_monotonic);
  ADD("pthread_cond_timedwait_monotonic_np", b_cond_timedwait_monotonic);
  ADD("pthread_cond_timedwait_relative_np", b_cond_timedwait_relative);
  ADD("pthread_condattr_init", b_condattr_init);
  ADD("pthread_condattr_destroy", b_condattr_destroy);
  ADD("sem_init", b_sem_init);
  ADD("sem_destroy", b_sem_destroy);
  ADD("sem_wait", b_sem_wait);
  ADD("sem_trywait", b_sem_trywait);
  ADD("sem_post", b_sem_post);
  ADD("sem_getvalue", b_sem_getvalue);
  ADD("sem_timedwait", b_sem_timedwait);
  ADD("pthread_rwlock_init", b_rwlock_init);
  ADD("pthread_rwlock_destroy", b_rwlock_destroy);
  ADD("pthread_rwlock_rdlock", b_rwlock_rdlock);
  ADD("pthread_rwlock_wrlock", b_rwlock_wrlock);
  ADD("pthread_rwlock_unlock", b_rwlock_unlock);
  ADD("pthread_create", b_pthread_create);
  ADD("pthread_join", b_pthread_join);
  ADD("pthread_setname_np", b_pthread_setname_np);
  ADD("pthread_sigmask", b_pthread_sigmask);
  /* tipos idênticos entre bionic e glibc no ARM32 */
  ADD("pthread_detach", pthread_detach);
  ADD("pthread_equal", pthread_equal);
  ADD("pthread_self", pthread_self);
  ADD("pthread_once", b_pthread_once);
  ADD("pthread_key_create", pthread_key_create);
  ADD("pthread_key_delete", pthread_key_delete);
  ADD("pthread_getspecific", pthread_getspecific);
  ADD("pthread_setspecific", pthread_setspecific);
  ADD("pthread_getschedparam", pthread_getschedparam);
  ADD("pthread_setschedparam", pthread_setschedparam);
#undef ADD

  memset(&provider, 0, sizeof(provider));
  provider.struct_size = sizeof(provider);
  provider.name = "zombieville-pthread";
  provider.symbols = symbols;
  provider.symbol_count = count;
  provider.priority = 20;
  return nxloader_registry_add_provider(registry, &provider, NULL);
}
