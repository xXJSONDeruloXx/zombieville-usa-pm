/* Minimal OpenSL ES provider for Unity/FMOD's Android output path. */
#ifndef ZV_OPENSLES_H
#define ZV_OPENSLES_H

#include <stdint.h>

typedef uint32_t ZvSlResult;
typedef uint32_t ZvSlBoolean;
typedef uint32_t ZvSlInterfaceId;

#define ZV_SL_RESULT_SUCCESS ((ZvSlResult)0)
#define ZV_SL_RESULT_RESOURCE_ERROR ((ZvSlResult)13)
#define ZV_SL_RESULT_FEATURE_UNSUPPORTED ((ZvSlResult)12)

typedef const void *ZvSlInterfaceID;

#if defined(__arm__)
#define ZV_OPENSL_AAPCS __attribute__((pcs("aapcs")))
#else
#define ZV_OPENSL_AAPCS
#endif

extern const ZvSlInterfaceID zv_sl_iid_engine;
extern const ZvSlInterfaceID zv_sl_iid_play;
extern const ZvSlInterfaceID zv_sl_iid_volume;
extern const ZvSlInterfaceID zv_sl_iid_bufferqueue;
extern const ZvSlInterfaceID zv_sl_iid_androidsimplebufferqueue;
extern const ZvSlInterfaceID zv_sl_iid_androidconfiguration;
extern const ZvSlInterfaceID zv_sl_iid_effectsend;
extern const ZvSlInterfaceID zv_sl_iid_environmentalreverb;
extern const ZvSlInterfaceID zv_sl_iid_record;
extern const ZvSlInterfaceID zv_sl_iid_enginecapabilities;

/* These are data symbols in libOpenSLES; dlsym returns their addresses. */
void *zv_opensles_symbol(const char *name);
uint32_t ZV_OPENSL_AAPCS zv_opensles_create_engine(
    void **engine, uint32_t option_count, const void *options,
    uint32_t interface_count, const ZvSlInterfaceID *interface_ids,
    const ZvSlBoolean *interface_required);

void zv_opensles_shutdown(void);

#endif
