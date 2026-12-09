#include "ClxReceiver.h"
#include <math.h>
#include <stdio.h>

VuoModuleMetadata({
    "title" : "Check CLX Deck",
    "description" : "Outputs the latest state of one deck from a Clockworks CLX sender (Clockworks Server, Viewer or Gateway), each time an event hits Refresh.\n\nDeck 0 follows the leader deck. Position and Length are in seconds, Progress runs from 0 to 1, Bars is the position in bars (CLX Position2), and Timecode is the position as HH:MM:SS:FF.\n\nThe node listens for UDP on Port, and joins the 239.0.0.1 multicast group when Multicast is on.",
    "keywords" : [ "clockworks", "dj", "deck", "track", "title", "artist", "bpm", "tempo", "timecode", "serato", "rekordbox", "position", "bars", "beats" ],
    "version" : "1.0.0",
    "dependencies" : [ "ClxReceiver" ],
    "node" : { "exampleCompositions" : [ "ShowClxDeck.vuo" ] }
});

struct nodeInstanceData {
    ClxReceiver *rx;
};

struct nodeInstanceData *nodeInstanceInit(VuoInputData(VuoInteger) port, VuoInputData(VuoBoolean) multicast)
{
    struct nodeInstanceData *ctx = calloc(1, sizeof *ctx);
    VuoRegister(ctx, free);
    ctx->rx = ClxReceiver_use((int)port, multicast);
    return ctx;
}

void nodeInstanceEvent(
    VuoInstanceData(struct nodeInstanceData *) ctx,
    VuoInputData(VuoInteger, {"default" : 1, "suggestedMin" : 0, "suggestedMax" : 6}) deck,
    VuoInputData(VuoInteger, {"default" : 30, "suggestedMin" : 1, "suggestedMax" : 60}) framesPerSecond,
    VuoInputData(VuoInteger, {"default" : 3650, "suggestedMin" : 1, "suggestedMax" : 65535}) port,
    VuoInputData(VuoBoolean, {"default" : false}) multicast,
    VuoOutputData(VuoText) title,
    VuoOutputData(VuoText) artist,
    VuoOutputData(VuoBoolean) isPlaying,
    VuoOutputData(VuoReal) position,
    VuoOutputData(VuoReal) progress,
    VuoOutputData(VuoReal) length,
    VuoOutputData(VuoReal) bpm,
    VuoOutputData(VuoReal) bars,
    VuoOutputData(VuoText) timecode)
{
    (*ctx)->rx = ClxReceiver_retarget((*ctx)->rx, (int)port, multicast);
    ClxDeckState s;
    ClxReceiver_getDeck((*ctx)->rx, (int)deck, &s);

    *title = VuoText_make(s.title);
    *artist = VuoText_make(s.artist);
    *isPlaying = s.pitch != 0;
    *position = s.position;
    *progress = s.progress;
    *length = s.length;
    *bpm = s.bpm;
    *bars = s.position2;

    long fps = framesPerSecond > 0 ? (long)framesPerSecond : 30;
    long frames = (long)floor(fmax(s.position, 0) * fps);
    char text[32];
    snprintf(text, sizeof text, "%02ld:%02ld:%02ld:%02ld", frames / (fps * 3600), frames / (fps * 60) % 60,
             frames / fps % 60, frames % fps);
    *timecode = VuoText_make(text);
}

void nodeInstanceFini(VuoInstanceData(struct nodeInstanceData *) ctx)
{
    ClxReceiver_disuse((*ctx)->rx);
}
