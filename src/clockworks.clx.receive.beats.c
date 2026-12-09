#include "ClxReceiver.h"
#include <math.h>

VuoModuleMetadata({
    "title" : "Receive CLX Beats",
    "description" : "Fires on every beat and every bar of a playing deck from a Clockworks CLX sender.\n\nBeat fires with the beat within the bar (1 to 4); Bar fires on each downbeat with the bar number, counted from 1. Both follow CLX Position2, the position in bars, so they don't fire while the deck is stopped or when it jumps.\n\nDeck 0 follows the leader deck.",
    "keywords" : [ "clockworks", "dj", "deck", "beat", "bar", "downbeat", "tempo", "bpm", "metronome", "pulse" ],
    "version" : "1.0.0",
    "dependencies" : [ "ClxReceiver" ],
    "node" : { "exampleCompositions" : [ "ShowClxDeck.vuo" ] }
});

struct nodeInstanceData {
    ClxReceiver *rx;
    volatile int deck;
    int lastDeck;
    long long lastBeat;
    bool hasBeat;
    void (*beat)(VuoInteger);
    void (*bar)(VuoInteger);
};

static void received(void *context, int deck, const ClxDeckState *s)
{
    struct nodeInstanceData *c = context;
    if (deck != ClxReceiver_resolveDeck(c->rx, c->deck)) return;

    long long index = (long long)floor(s->position2 * 4);
    bool step = c->hasBeat && c->lastDeck == deck && s->pitch != 0 && index > c->lastBeat && index - c->lastBeat <= 2;
    c->hasBeat = true;
    c->lastDeck = deck;
    c->lastBeat = index;
    if (!step) return;

    long long inBar = ((index % 4) + 4) % 4;
    c->beat(inBar + 1);
    if (inBar == 0) c->bar((VuoInteger)floor(s->position2) + 1);
}

struct nodeInstanceData *nodeInstanceInit(VuoInputData(VuoInteger) deck, VuoInputData(VuoInteger) port,
                                          VuoInputData(VuoBoolean) multicast)
{
    struct nodeInstanceData *ctx = calloc(1, sizeof *ctx);
    VuoRegister(ctx, free);
    ctx->deck = (int)deck;
    ctx->rx = ClxReceiver_use((int)port, multicast);
    return ctx;
}

void nodeInstanceTriggerStart(VuoInstanceData(struct nodeInstanceData *) ctx, VuoOutputTrigger(beat, VuoInteger),
                              VuoOutputTrigger(bar, VuoInteger))
{
    (*ctx)->beat = beat;
    (*ctx)->bar = bar;
    (*ctx)->hasBeat = false;
    ClxReceiver_addListener((*ctx)->rx, received, *ctx);
}

static void update(struct nodeInstanceData *c, VuoInteger deck, VuoInteger port, VuoBoolean multicast)
{
    c->deck = (int)deck;
    ClxReceiver *rx = ClxReceiver_use((int)port, multicast);
    if (rx == c->rx) {
        ClxReceiver_disuse(rx);
        return;
    }
    ClxReceiver_removeListener(c->rx, c);
    ClxReceiver_disuse(c->rx);
    c->rx = rx;
    c->hasBeat = false;
    ClxReceiver_addListener(c->rx, received, c);
}

void nodeInstanceTriggerUpdate(
    VuoInstanceData(struct nodeInstanceData *) ctx,
    VuoInputData(VuoInteger) deck,
    VuoInputData(VuoInteger) port,
    VuoInputData(VuoBoolean) multicast)
{
    update(*ctx, deck, port, multicast);
}

void nodeInstanceEvent(
    VuoInstanceData(struct nodeInstanceData *) ctx,
    VuoInputData(VuoInteger, {"default" : 1, "suggestedMin" : 0, "suggestedMax" : 6}) deck,
    VuoInputData(VuoInteger, {"default" : 3650, "suggestedMin" : 1, "suggestedMax" : 65535}) port,
    VuoInputData(VuoBoolean, {"default" : false}) multicast,
    VuoOutputTrigger(beat, VuoInteger),
    VuoOutputTrigger(bar, VuoInteger))
{
    update(*ctx, deck, port, multicast);
}

void nodeInstanceTriggerStop(VuoInstanceData(struct nodeInstanceData *) ctx)
{
    ClxReceiver_removeListener((*ctx)->rx, *ctx);
}

void nodeInstanceFini(VuoInstanceData(struct nodeInstanceData *) ctx)
{
    ClxReceiver_disuse((*ctx)->rx);
}
