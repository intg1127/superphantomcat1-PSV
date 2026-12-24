#ifndef MIN_SLES_OPENSLES_H
#define MIN_SLES_OPENSLES_H

/* Minimal OpenSLES declarations: just enough for the boilerplate's dynlib.c.
 * We only need the types and the interface IDs that the loader table refers to. */

#include <stdint.h>

typedef int32_t   SLint32;
typedef uint32_t  SLuint32;
typedef int16_t   SLint16;
typedef uint16_t  SLuint16;
typedef int8_t    SLint8;
typedef uint8_t   SLuint8;
typedef uint32_t  SLboolean;
typedef uint32_t  SLresult;
typedef uint32_t  SLmillisecond;
typedef uint32_t  SLmilliHertz;

#define SL_BOOLEAN_FALSE 0
#define SL_BOOLEAN_TRUE  1
#define SL_RESULT_SUCCESS 0

typedef const void *SLInterfaceID;
typedef struct SLObjectItf_ *SLObjectItf;
typedef struct SLEngineItf_ *SLEngineItf;
typedef struct SLPlayItf_ *SLPlayItf;
typedef struct SLSeekItf_ *SLSeekItf;
typedef struct SLVolumeItf_ *SLVolumeItf;
typedef struct SLAndroidSimpleBufferQueueItf_ *SLAndroidSimpleBufferQueueItf;
typedef struct SLBufferQueueItf_ *SLBufferQueueItf;
typedef struct SLPitchItf_ *SLPitchItf;
typedef struct SLMetadataExtractionItf_ *SLMetadataExtractionItf;
typedef struct SLPrefetchStatusItf_ *SLPrefetchStatusItf;

typedef struct SLEngineOption {
    SLuint32 feature;
    SLuint32 data;
} SLEngineOption;

extern const SLInterfaceID SL_IID_ENGINE;
extern const SLInterfaceID SL_IID_PLAY;
extern const SLInterfaceID SL_IID_SEEK;
extern const SLInterfaceID SL_IID_VOLUME;
extern const SLInterfaceID SL_IID_BUFFERQUEUE;
extern const SLInterfaceID SL_IID_ANDROIDSIMPLEBUFFERQUEUE;
extern const SLInterfaceID SL_IID_PREFETCHSTATUS;
extern const SLInterfaceID SL_IID_PITCH;
extern const SLInterfaceID SL_IID_METADATAEXTRACTION;

SLresult slCreateEngine(SLObjectItf *pEngine, SLuint32 numOptions,
                        const SLEngineOption *pEngineOptions,
                        SLuint32 numInterfaces, const SLInterfaceID *pInterfaceIds,
                        const SLboolean *pInterfaceRequired);

#endif
