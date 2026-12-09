#include "ClxReceiver.h"

VuoModuleMetadata({
    "title" : "Check CLX Leader",
    "description" : "Outputs the leader (live) deck a Clockworks Viewer announces over CLX, each time an event hits Refresh. 0 means none yet.\n\nThe node listens for UDP on Port, and joins the 239.0.0.1 multicast group when Multicast is on. The Viewer sends the leader by multicast only.",
    "keywords" : [ "clockworks", "dj", "deck", "live", "master", "leader", "active" ],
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
    VuoInputData(VuoInteger, {"default" : 3650, "suggestedMin" : 1, "suggestedMax" : 65535}) port,
    VuoInputData(VuoBoolean, {"default" : false}) multicast,
    VuoOutputData(VuoInteger) leaderDeck)
{
    (*ctx)->rx = ClxReceiver_retarget((*ctx)->rx, (int)port, multicast);
    *leaderDeck = ClxReceiver_getLeader((*ctx)->rx);
}

void nodeInstanceFini(VuoInstanceData(struct nodeInstanceData *) ctx)
{
    ClxReceiver_disuse((*ctx)->rx);
}
