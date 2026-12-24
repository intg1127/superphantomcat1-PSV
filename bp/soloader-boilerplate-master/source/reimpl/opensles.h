#ifndef SC_OPENSLES_H
#define SC_OPENSLES_H

/* Minimal OpenSLES surface used by cocos2d-x's AudioEngineImpl. */
extern const void *sc_SL_IID_ENGINE;
extern const void *sc_SL_IID_PLAY;
extern const void *sc_SL_IID_BUFFERQUEUE;
extern const void *sc_SL_IID_ANDROIDSIMPLEBUFFERQUEUE;
extern const void *sc_SL_IID_VOLUME;
extern const void *sc_SL_IID_SEEK;
extern const void *sc_SL_IID_PREFETCHSTATUS;
extern const void *sc_SL_IID_METADATAEXTRACTION;

int sc_slCreateEngine(void **pEngine, unsigned numOptions, const void *options,
                      unsigned numInterfaces, const void **ids, const int *required);

#endif
