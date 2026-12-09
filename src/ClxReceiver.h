#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLX_MAX_DECKS 6
#define CLX_DEFAULT_PORT 3650

typedef struct ClxReceiver ClxReceiver;

typedef struct {
    bool hasTime;
    double pitch;
    double position;
    double position2;
    double progress;
    double bpm;
    double length;
    char title[512];
    char artist[512];
} ClxDeckState;

typedef void (*ClxDeckCallback)(void *context, int deck, const ClxDeckState *state);

ClxReceiver *ClxReceiver_use(int port, bool multicast);
void ClxReceiver_disuse(ClxReceiver *rx);
ClxReceiver *ClxReceiver_retarget(ClxReceiver *rx, int port, bool multicast);

int ClxReceiver_getLeader(ClxReceiver *rx);
int ClxReceiver_resolveDeck(ClxReceiver *rx, int deck);
bool ClxReceiver_getDeck(ClxReceiver *rx, int deck, ClxDeckState *out);

uint64_t ClxReceiver_getWaveformVersion(ClxReceiver *rx, int deck);
bool ClxReceiver_drawWaveform(ClxReceiver *rx, int deck, int width, int height, bool trackColors,
                              const float color[4], uint8_t *rgba);
void ClxReceiver_requestWaveform(ClxReceiver *rx, int deck);

void ClxReceiver_addListener(ClxReceiver *rx, ClxDeckCallback callback, void *context);
void ClxReceiver_removeListener(ClxReceiver *rx, void *context);

void ClxReceiver_handlePacket(ClxReceiver *rx, const uint8_t *data, int size, uint32_t ip, uint16_t port);
char *ClxReceiver_md5Hex(const char *text, char out[33]);

#ifdef __cplusplus
}
#endif
