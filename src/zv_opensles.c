/* Minimal OpenSL ES -> SDL audio bridge for Unity 4.7.2 FMOD output. */
#define _GNU_SOURCE

#include <SDL.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ab_port.h"
#include "zv_opensles.h"

#if defined(__arm__)
#define ZV_SL_AAPCS __attribute__((pcs("aapcs")))
#else
#define ZV_SL_AAPCS
#endif

#define ZV_SL_PLAYSTATE_STOPPED 1u
#define ZV_SL_PLAYSTATE_PAUSED 2u
#define ZV_SL_PLAYSTATE_PLAYING 3u
#define ZV_SL_TIME_UNKNOWN 0xffffffffu
#define ZV_SL_PLAYEVENT_HEADATEND 1u
#define ZV_SL_DATAFORMAT_PCM 2u
#define ZV_SL_DATALOCATOR_BUFFERQUEUE 6u
#define ZV_SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE 0x800007bdu
#define ZV_SL_DATALOCATOR_ANDROIDBUFFERQUEUE 0x800007beu

#define ZV_SL_MAX_PLAYERS 4
#define ZV_SL_QUEUE_CAPACITY 64

typedef uint32_t (*ZvSlResultFn)(void) ZV_SL_AAPCS;
typedef void (*ZvSlBufferQueueCallback)(void *caller, void *context)
    ZV_SL_AAPCS;
typedef void (*ZvSlPlayCallback)(void *caller, void *context, uint32_t event)
    ZV_SL_AAPCS;

typedef struct ZvSlDataLocatorBufferQueue {
  uint32_t locator_type;
  uint32_t buffer_count;
} ZvSlDataLocatorBufferQueue;

typedef struct ZvSlDataFormatPcm {
  uint32_t format_type;
  uint32_t channels;
  uint32_t samples_per_second;
  uint32_t bits_per_sample;
  uint32_t container_size;
  uint32_t channel_mask;
  uint32_t endianness;
} ZvSlDataFormatPcm;

typedef struct ZvSlDataSource {
  void *locator;
  void *format;
} ZvSlDataSource;

typedef struct ZvSlPlayer {
  int active;
  void *object_vtable[10];
  void *object;
  void *play_vtable[8];
  void *play;
  void *volume_vtable[4];
  void *volume;
  void *queue_vtable[4];
  void *queue;
  void *stub_vtable[8];
  void *stub;
  SDL_AudioDeviceID audio;
  uint32_t sample_rate;
  uint32_t channels;
  uint32_t bits_per_sample;
  uint32_t queue_limit;
  uint32_t queue_sizes[ZV_SL_QUEUE_CAPACITY];
  uint32_t queue_head;
  uint32_t queue_tail;
  uint32_t queue_count;
  uint32_t observed_bytes;
  uint32_t completed_buffers;
  uint32_t play_state;
  uint32_t play_events;
  int32_t volume_level;
  ZvSlBufferQueueCallback queue_callback;
  void *queue_context;
  ZvSlPlayCallback play_callback;
  void *play_context;
  unsigned enqueue_logs;
  unsigned callback_logs;
  unsigned enqueue_count;
  unsigned first_nonzero_logged;
} ZvSlPlayer;

static const int g_iid_engine_tag = 1;
static const int g_iid_play_tag = 2;
static const int g_iid_volume_tag = 3;
static const int g_iid_bufferqueue_tag = 4;
static const int g_iid_androidconfiguration_tag = 6;
static const int g_iid_effectsend_tag = 7;
static const int g_iid_environmentalreverb_tag = 8;
static const int g_iid_record_tag = 9;
static const int g_iid_enginecapabilities_tag = 10;

const ZvSlInterfaceID zv_sl_iid_engine = &g_iid_engine_tag;
const ZvSlInterfaceID zv_sl_iid_play = &g_iid_play_tag;
const ZvSlInterfaceID zv_sl_iid_volume = &g_iid_volume_tag;
const ZvSlInterfaceID zv_sl_iid_bufferqueue = &g_iid_bufferqueue_tag;
const ZvSlInterfaceID zv_sl_iid_androidsimplebufferqueue =
    &g_iid_bufferqueue_tag;
const ZvSlInterfaceID zv_sl_iid_androidconfiguration =
    &g_iid_androidconfiguration_tag;
const ZvSlInterfaceID zv_sl_iid_effectsend = &g_iid_effectsend_tag;
const ZvSlInterfaceID zv_sl_iid_environmentalreverb =
    &g_iid_environmentalreverb_tag;
const ZvSlInterfaceID zv_sl_iid_record = &g_iid_record_tag;
const ZvSlInterfaceID zv_sl_iid_enginecapabilities =
    &g_iid_enginecapabilities_tag;

static ZvSlPlayer g_players[ZV_SL_MAX_PLAYERS];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_pump_thread;
static int g_pump_started;
static int g_pump_running;
static SDL_AudioDeviceID g_audio;
static int g_audio_initialized;
static void *g_engine_vtable[10];
static void *g_engine;
static void *g_engine_interface_vtable[16];
static void *g_engine_interface;
static void *g_output_mix_vtable[10];
static void *g_output_mix;
static void *g_stub_vtable[8];
static void *g_stub;

static uint32_t ZV_SL_AAPCS sl_success(void) { return ZV_SL_RESULT_SUCCESS; }

static uint32_t ZV_SL_AAPCS sl_unsupported(void) {
  return ZV_SL_RESULT_FEATURE_UNSUPPORTED;
}

static int iid_is(ZvSlInterfaceID left, ZvSlInterfaceID right) {
  return left == right;
}

static int player_from_object(void *self) {
  for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++)
    if (self == &g_players[index].object)
      return index;
  return -1;
}

static int player_from_play(void *self) {
  for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++)
    if (self == &g_players[index].play)
      return index;
  return -1;
}

static int player_from_volume(void *self) {
  for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++)
    if (self == &g_players[index].volume)
      return index;
  return -1;
}

static int player_from_queue(void *self) {
  for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++)
    if (self == &g_players[index].queue)
      return index;
  return -1;
}

static void queue_reset_locked(ZvSlPlayer *player) {
  player->queue_head = 0;
  player->queue_tail = 0;
  player->queue_count = 0;
  player->observed_bytes = 0;
  player->completed_buffers = 0;
  memset(player->queue_sizes, 0, sizeof(player->queue_sizes));
  if (player->audio)
    SDL_ClearQueuedAudio(player->audio);
}

static void queue_refresh_locked(ZvSlPlayer *player) {
  uint32_t current;
  uint32_t consumed;
  if (!player->audio)
    return;
  current = SDL_GetQueuedAudioSize(player->audio);
  if (current >= player->observed_bytes) {
    player->observed_bytes = current;
    return;
  }
  consumed = player->observed_bytes - current;
  player->observed_bytes = current;
  while (consumed && player->queue_count) {
    uint32_t head = player->queue_head % ZV_SL_QUEUE_CAPACITY;
    uint32_t size = player->queue_sizes[head];
    if (consumed < size) {
      player->queue_sizes[head] = size - consumed;
      consumed = 0;
      break;
    }
    consumed -= size;
    player->queue_sizes[head] = 0;
    player->queue_head++;
    player->queue_count--;
    player->completed_buffers++;
  }
  if (consumed && player->queue_count == 0)
    player->completed_buffers++;
}

static int queue_push_locked(ZvSlPlayer *player, uint32_t size) {
  uint32_t tail;
  if (player->queue_count >= ZV_SL_QUEUE_CAPACITY)
    return 0;
  tail = player->queue_tail % ZV_SL_QUEUE_CAPACITY;
  player->queue_sizes[tail] = size;
  player->queue_tail++;
  player->queue_count++;
  return 1;
}

static uint32_t ZV_SL_AAPCS sl_queue_enqueue(void *self, const void *buffer,
                                               uint32_t size) {
  int index = player_from_queue(self);
  ZvSlPlayer *player;
  if (index < 0 || !buffer || size == 0)
    return ZV_SL_RESULT_RESOURCE_ERROR;
  player = &g_players[index];
  pthread_mutex_lock(&g_lock);
  if (!player->active || !player->audio || !queue_push_locked(player, size)) {
    pthread_mutex_unlock(&g_lock);
    return ZV_SL_RESULT_RESOURCE_ERROR;
  }
  if (SDL_QueueAudio(player->audio, buffer, size) != 0) {
    player->queue_tail--;
    player->queue_count--;
    pthread_mutex_unlock(&g_lock);
    ab_log("[opensles] SDL queue failed: %s", SDL_GetError());
    return ZV_SL_RESULT_RESOURCE_ERROR;
  }
  player->observed_bytes = SDL_GetQueuedAudioSize(player->audio);
  player->enqueue_count++;
  if (ab_env_int("ZV_AUDIO_TRACE", 0)) {
    const unsigned char *bytes = (const unsigned char *)buffer;
    unsigned nonzero = 0;
    unsigned peak = 0;
    for (uint32_t offset = 0; offset < size; offset++) {
      unsigned value = bytes[offset] > 127 ? 255u - bytes[offset] : bytes[offset];
      if (bytes[offset] != 0)
        nonzero++;
      if (value > peak)
        peak = value;
    }
    if (nonzero && !player->first_nonzero_logged) {
      player->first_nonzero_logged = 1;
      ab_log("[opensles] first nonzero PCM enqueue=%u nonzero=%u peak_byte=%u",
             player->enqueue_count, nonzero, peak);
    }
    if (player->enqueue_logs < 16 ||
        (player->enqueue_count % 500u) == 0) {
      player->enqueue_logs++;
      ab_log("[opensles] Enqueue PCM #%u size=%u queued=%u count=%u nonzero=%u peak_byte=%u",
             player->enqueue_count, size, player->observed_bytes,
             player->queue_count, nonzero, peak);
    }
  }
  pthread_mutex_unlock(&g_lock);
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_queue_clear(void *self) {
  int index = player_from_queue(self);
  if (index < 0)
    return ZV_SL_RESULT_SUCCESS;
  pthread_mutex_lock(&g_lock);
  queue_reset_locked(&g_players[index]);
  pthread_mutex_unlock(&g_lock);
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_queue_state(void *self, void *state_ptr) {
  int index = player_from_queue(self);
  uint32_t *state = (uint32_t *)state_ptr;
  if (index < 0)
    return ZV_SL_RESULT_SUCCESS;
  pthread_mutex_lock(&g_lock);
  queue_refresh_locked(&g_players[index]);
  if (state) {
    state[0] = g_players[index].queue_count;
    state[1] = g_players[index].queue_head % ZV_SL_QUEUE_CAPACITY;
  }
  pthread_mutex_unlock(&g_lock);
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_queue_register(void *self,
                                               ZvSlBufferQueueCallback callback,
                                               void *context) {
  int index = player_from_queue(self);
  if (index >= 0) {
    pthread_mutex_lock(&g_lock);
    g_players[index].queue_callback = callback;
    g_players[index].queue_context = context;
    pthread_mutex_unlock(&g_lock);
    ab_log("[opensles] BufferQueue callback=%p", (void *)callback);
  }
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_play_set_state(void *self, uint32_t state) {
  int index = player_from_play(self);
  if (index < 0)
    return ZV_SL_RESULT_SUCCESS;
  pthread_mutex_lock(&g_lock);
  if (state == ZV_SL_PLAYSTATE_STOPPED)
    queue_reset_locked(&g_players[index]);
  g_players[index].play_state = state;
  pthread_mutex_unlock(&g_lock);
  ab_log("[opensles] SetPlayState=%u", state);
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_play_get_state(void *self, uint32_t *state) {
  int index = player_from_play(self);
  if (state)
    *state = index >= 0 ? g_players[index].play_state : ZV_SL_PLAYSTATE_STOPPED;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_play_get_duration(void *self, uint32_t *msec) {
  (void)self;
  if (msec)
    *msec = ZV_SL_TIME_UNKNOWN;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_play_get_position(void *self, uint32_t *msec) {
  (void)self;
  if (msec)
    *msec = 0;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_play_register(void *self,
                                              ZvSlPlayCallback callback,
                                              void *context) {
  int index = player_from_play(self);
  if (index >= 0) {
    g_players[index].play_callback = callback;
    g_players[index].play_context = context;
  }
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_play_events(void *self, uint32_t events) {
  int index = player_from_play(self);
  if (index >= 0)
    g_players[index].play_events = events;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_volume_set(void *self, int32_t level) {
  int index = player_from_volume(self);
  if (index >= 0) {
    pthread_mutex_lock(&g_lock);
    g_players[index].volume_level = level;
    pthread_mutex_unlock(&g_lock);
  }
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_volume_get(void *self, int32_t *level) {
  int index = player_from_volume(self);
  if (level) {
    pthread_mutex_lock(&g_lock);
    *level = index >= 0 ? g_players[index].volume_level : 0;
    pthread_mutex_unlock(&g_lock);
  }
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_object_realize(void *self, ZvSlBoolean async) {
  (void)self;
  (void)async;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_object_state(void *self, uint32_t *state) {
  (void)self;
  if (state)
    *state = 2;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_player_interface(void *self,
                                                 ZvSlInterfaceID iid,
                                                 void **interface_ptr) {
  int index = player_from_object(self);
  ZvSlPlayer *player;
  if (index < 0 || !interface_ptr)
    return ZV_SL_RESULT_RESOURCE_ERROR;
  player = &g_players[index];
  if (iid_is(iid, zv_sl_iid_play))
    *interface_ptr = &player->play;
  else if (iid_is(iid, zv_sl_iid_volume))
    *interface_ptr = &player->volume;
  else if (iid_is(iid, zv_sl_iid_bufferqueue) ||
           iid_is(iid, zv_sl_iid_androidsimplebufferqueue))
    *interface_ptr = &player->queue;
  else
    *interface_ptr = &player->stub;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS sl_player_destroy(void *self) {
  int index = player_from_object(self);
  if (index >= 0) {
    pthread_mutex_lock(&g_lock);
    queue_reset_locked(&g_players[index]);
    g_players[index].active = 0;
    pthread_mutex_unlock(&g_lock);
  }
  return ZV_SL_RESULT_SUCCESS;
}

static void setup_player(ZvSlPlayer *player) {
  for (int index = 0; index < 10; index++)
    player->object_vtable[index] = (void *)sl_success;
  player->object_vtable[0] = (void *)sl_object_realize;
  player->object_vtable[2] = (void *)sl_object_state;
  player->object_vtable[3] = (void *)sl_player_interface;
  player->object_vtable[6] = (void *)sl_player_destroy;
  player->object = player->object_vtable;

  for (int index = 0; index < 8; index++)
    player->play_vtable[index] = (void *)sl_success;
  player->play_vtable[0] = (void *)sl_play_set_state;
  player->play_vtable[1] = (void *)sl_play_get_state;
  player->play_vtable[2] = (void *)sl_play_get_duration;
  player->play_vtable[3] = (void *)sl_play_get_position;
  player->play_vtable[4] = (void *)sl_play_register;
  player->play_vtable[5] = (void *)sl_play_events;
  player->play = player->play_vtable;

  for (int index = 0; index < 4; index++)
    player->volume_vtable[index] = (void *)sl_success;
  player->volume_vtable[0] = (void *)sl_volume_set;
  player->volume_vtable[1] = (void *)sl_volume_get;
  player->volume_vtable[2] = (void *)sl_volume_get;
  player->volume = player->volume_vtable;

  player->queue_vtable[0] = (void *)sl_queue_enqueue;
  player->queue_vtable[1] = (void *)sl_queue_clear;
  player->queue_vtable[2] = (void *)sl_queue_state;
  player->queue_vtable[3] = (void *)sl_queue_register;
  player->queue = player->queue_vtable;

  for (int index = 0; index < 8; index++)
    player->stub_vtable[index] = (void *)sl_success;
  player->stub = player->stub_vtable;
}

static void *ZV_SL_AAPCS opensles_pump(void *unused) {
  (void)unused;
  while (__atomic_load_n(&g_pump_running, __ATOMIC_ACQUIRE)) {
    for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++) {
      ZvSlPlayer *player = &g_players[index];
      ZvSlBufferQueueCallback callback = NULL;
      void *context = NULL;
      unsigned before_enqueue = 0;
      unsigned callback_number = 0;
      unsigned queued = 0;
      unsigned completed = 0;
      unsigned enqueued;
      unsigned callbacks = 0;
      for (;;) {
        callback = NULL;
        callback_number = 0;
        pthread_mutex_lock(&g_lock);
        if (player->active && player->play_state == ZV_SL_PLAYSTATE_PLAYING) {
          queue_refresh_locked(player);
          if (player->completed_buffers || player->queue_count == 0) {
            completed = player->completed_buffers;
            player->completed_buffers = 0;
            callback = player->queue_callback;
            context = player->queue_context;
            before_enqueue = player->enqueue_count;
            queued = player->queue_count;
            if (ab_env_int("ZV_AUDIO_TRACE", 0) &&
                player->callback_logs < 16)
              callback_number = ++player->callback_logs;
          } else {
            callback = NULL;
          }
        } else {
          callback = NULL;
        }
        pthread_mutex_unlock(&g_lock);
        if (!callback || callbacks >= 4)
          break;
        if (callback_number)
          ab_log("[opensles] pump callback #%u queued=%u completed=%u",
                 callback_number, queued, completed);
        callback(&player->queue, context);
        callbacks++;
        pthread_mutex_lock(&g_lock);
        enqueued = player->enqueue_count != before_enqueue;
        pthread_mutex_unlock(&g_lock);
        if (!enqueued)
          break;
      }
    }
    usleep(4000);
  }
  return NULL;
}

static void ensure_stub(void) {
  static int initialized;
  if (initialized)
    return;
  initialized = 1;
  for (int index = 0; index < 8; index++)
    g_stub_vtable[index] = (void *)sl_success;
  g_stub = g_stub_vtable;
}

static void ensure_audio(uint32_t rate, uint32_t channels, uint32_t frames) {
  SDL_AudioSpec wanted;
  SDL_AudioSpec actual;
  if (g_audio_initialized)
    return;
  if (SDL_WasInit(SDL_INIT_AUDIO) == 0 &&
      SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
    ab_log("[opensles] SDL audio init failed: %s", SDL_GetError());
    g_audio_initialized = 1;
    return;
  }
  memset(&wanted, 0, sizeof(wanted));
  wanted.freq = (int)(rate ? rate : 24000);
  wanted.format = AUDIO_S16SYS;
  wanted.channels = (Uint8)(channels == 1 ? 1 : 2);
  wanted.samples = (Uint16)(frames >= 64 && frames <= 4096 ? frames : 512);
  g_audio = SDL_OpenAudioDevice(NULL, 0, &wanted, &actual,
                                SDL_AUDIO_ALLOW_FREQUENCY_CHANGE |
                                    SDL_AUDIO_ALLOW_CHANNELS_CHANGE |
                                    SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
  g_audio_initialized = 1;
  if (!g_audio) {
    ab_log("[opensles] SDL output unavailable: %s", SDL_GetError());
    return;
  }
  SDL_PauseAudioDevice(g_audio, 0);
  ab_log("[opensles] SDL output rate=%d channels=%d samples=%d driver=%s",
         actual.freq, actual.channels, actual.samples,
         SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
  g_pump_running = 1;
  if (pthread_create(&g_pump_thread, NULL, opensles_pump, NULL) == 0)
    g_pump_started = 1;
  else
    g_pump_running = 0;
}

static uint32_t ZV_SL_AAPCS engine_create_player(
    void *self, void **player_ptr, void *source, void *sink,
    uint32_t interface_count, const ZvSlInterfaceID *interface_ids,
    const ZvSlBoolean *interface_required) {
  ZvSlDataSource *data_source = (ZvSlDataSource *)source;
  ZvSlPlayer *player = NULL;
  uint32_t rate = 24000;
  uint32_t channels = 2;
  uint32_t bits = 16;
  uint32_t frames = 256;
  (void)self;
  (void)sink;
  (void)interface_count;
  (void)interface_ids;
  (void)interface_required;

  if (data_source && data_source->format) {
    ZvSlDataFormatPcm *format = (ZvSlDataFormatPcm *)data_source->format;
    if (format->format_type == ZV_SL_DATAFORMAT_PCM) {
      channels = format->channels ? format->channels : channels;
      rate = format->samples_per_second > 192000u
                 ? format->samples_per_second / 1000u
                 : format->samples_per_second;
      bits = format->bits_per_sample ? format->bits_per_sample : bits;
    }
  }
  if (data_source && data_source->locator) {
    ZvSlDataLocatorBufferQueue *locator =
        (ZvSlDataLocatorBufferQueue *)data_source->locator;
    if (locator->locator_type == ZV_SL_DATALOCATOR_BUFFERQUEUE ||
        locator->locator_type == ZV_SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE ||
        locator->locator_type == ZV_SL_DATALOCATOR_ANDROIDBUFFERQUEUE)
      frames = locator->buffer_count ? locator->buffer_count : frames;
  }

  pthread_mutex_lock(&g_lock);
  for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++) {
    if (!g_players[index].active) {
      player = &g_players[index];
      memset(player, 0, sizeof(*player));
      player->active = 1;
      player->sample_rate = rate;
      player->channels = channels;
      player->bits_per_sample = bits;
      player->queue_limit = frames;
      player->play_state = ZV_SL_PLAYSTATE_STOPPED;
      setup_player(player);
      break;
    }
  }
  pthread_mutex_unlock(&g_lock);
  if (!player) {
    ab_log("[opensles] no player slots");
    if (player_ptr)
      *player_ptr = NULL;
    return ZV_SL_RESULT_RESOURCE_ERROR;
  }
  ensure_audio(rate, channels, 256);
  player->audio = g_audio;
  ab_log("[opensles] CreateAudioPlayer rate=%u channels=%u bits=%u buffers=%u",
         rate, channels, bits, frames);
  if (player_ptr)
    *player_ptr = &player->object;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS engine_create_output_mix(
    void *self, void **mix_ptr, uint32_t interface_count,
    const ZvSlInterfaceID *interface_ids, const ZvSlBoolean *interface_required) {
  (void)self;
  (void)interface_count;
  (void)interface_ids;
  (void)interface_required;
  if (mix_ptr)
    *mix_ptr = &g_output_mix;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS engine_interface(void *self, ZvSlInterfaceID iid,
                                              void **interface_ptr) {
  (void)self;
  if (interface_ptr)
    *interface_ptr = iid_is(iid, zv_sl_iid_engine) ? &g_engine_interface : &g_stub;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS engine_destroy(void *self) {
  (void)self;
  return ZV_SL_RESULT_SUCCESS;
}

static uint32_t ZV_SL_AAPCS output_mix_destroy(void *self) {
  (void)self;
  return ZV_SL_RESULT_SUCCESS;
}

static void setup_engine(void) {
  static int initialized;
  if (initialized)
    return;
  initialized = 1;
  ensure_stub();
  for (int index = 0; index < 10; index++)
    g_engine_vtable[index] = (void *)sl_success;
  g_engine_vtable[0] = (void *)sl_object_realize;
  g_engine_vtable[2] = (void *)sl_object_state;
  g_engine_vtable[3] = (void *)engine_interface;
  g_engine_vtable[6] = (void *)engine_destroy;
  g_engine = g_engine_vtable;

  for (int index = 0; index < 16; index++)
    g_engine_interface_vtable[index] = (void *)sl_unsupported;
  g_engine_interface_vtable[2] = (void *)engine_create_player;
  g_engine_interface_vtable[7] = (void *)engine_create_output_mix;
  g_engine_interface = g_engine_interface_vtable;

  for (int index = 0; index < 10; index++)
    g_output_mix_vtable[index] = (void *)sl_success;
  g_output_mix_vtable[0] = (void *)sl_object_realize;
  g_output_mix_vtable[2] = (void *)sl_object_state;
  g_output_mix_vtable[6] = (void *)output_mix_destroy;
  g_output_mix = g_output_mix_vtable;
}

uint32_t ZV_SL_AAPCS zv_opensles_create_engine(
    void **engine, uint32_t option_count, const void *options,
    uint32_t interface_count, const ZvSlInterfaceID *interface_ids,
    const ZvSlBoolean *interface_required) {
  (void)option_count;
  (void)options;
  (void)interface_count;
  (void)interface_ids;
  (void)interface_required;
  setup_engine();
  if (engine)
    *engine = &g_engine;
  ab_log("[opensles] slCreateEngine");
  return ZV_SL_RESULT_SUCCESS;
}

void *zv_opensles_symbol(const char *name) {
  if (!name)
    return NULL;
  if (strcmp(name, "slCreateEngine") == 0)
    return (void *)zv_opensles_create_engine;
  if (strcmp(name, "SL_IID_ENGINE") == 0)
    return (void *)&zv_sl_iid_engine;
  if (strcmp(name, "SL_IID_PLAY") == 0)
    return (void *)&zv_sl_iid_play;
  if (strcmp(name, "SL_IID_VOLUME") == 0)
    return (void *)&zv_sl_iid_volume;
  if (strcmp(name, "SL_IID_BUFFERQUEUE") == 0)
    return (void *)&zv_sl_iid_bufferqueue;
  if (strcmp(name, "SL_IID_ANDROIDSIMPLEBUFFERQUEUE") == 0)
    return (void *)&zv_sl_iid_androidsimplebufferqueue;
  if (strcmp(name, "SL_IID_ANDROIDCONFIGURATION") == 0)
    return (void *)&zv_sl_iid_androidconfiguration;
  if (strcmp(name, "SL_IID_EFFECTSEND") == 0)
    return (void *)&zv_sl_iid_effectsend;
  if (strcmp(name, "SL_IID_ENVIRONMENTALREVERB") == 0)
    return (void *)&zv_sl_iid_environmentalreverb;
  if (strcmp(name, "SL_IID_RECORD") == 0)
    return (void *)&zv_sl_iid_record;
  if (strcmp(name, "SL_IID_ENGINECAPABILITIES") == 0)
    return (void *)&zv_sl_iid_enginecapabilities;
  return NULL;
}

void zv_opensles_shutdown(void) {
  __atomic_store_n(&g_pump_running, 0, __ATOMIC_RELEASE);
  if (g_pump_started) {
    pthread_join(g_pump_thread, NULL);
    g_pump_started = 0;
  }
  pthread_mutex_lock(&g_lock);
  for (int index = 0; index < ZV_SL_MAX_PLAYERS; index++) {
    g_players[index].active = 0;
    if (g_players[index].audio)
      SDL_ClearQueuedAudio(g_players[index].audio);
  }
  if (g_audio) {
    SDL_CloseAudioDevice(g_audio);
    g_audio = 0;
  }
  g_audio_initialized = 0;
  pthread_mutex_unlock(&g_lock);
}
