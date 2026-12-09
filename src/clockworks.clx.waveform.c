#include "ClxReceiver.h"
#include <OpenGL/CGLMacro.h>

VuoModuleMetadata({
    "title" : "Make CLX Waveform Image",
    "description" : "Outputs the whole-track waveform of the track on a deck, drawn as an image, each time an event hits Refresh. Until the waveform arrives the image is empty.\n\nThe node asks the deck's sender for the waveform when a track loads, retrying every 5 seconds up to five times. Use Track Colors draws the sender's frequency colours where it has them; otherwise Color is used.\n\nDeck 0 follows the leader deck. For a playhead, use Check CLX Deck's Progress.",
    "keywords" : [ "clockworks", "dj", "deck", "track", "waveform", "overview", "peaks", "audio" ],
    "version" : "1.0.0",
    "dependencies" : [ "ClxReceiver" ],
    "node" : { "exampleCompositions" : [ "ShowClxDeck.vuo" ] }
});

struct nodeInstanceData {
    ClxReceiver *rx;
    VuoImage image;
    int deck, width, height;
    uint64_t version;
    bool trackColors;
    VuoColor color;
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
    VuoInputData(VuoInteger, {"default" : 1024, "suggestedMin" : 1, "suggestedMax" : 8192}) width,
    VuoInputData(VuoInteger, {"default" : 128, "suggestedMin" : 1, "suggestedMax" : 2048}) height,
    VuoInputData(VuoBoolean, {"default" : true}) useTrackColors,
    VuoInputData(VuoColor, {"default" : {"r" : 1, "g" : 1, "b" : 1, "a" : 1}}) color,
    VuoInputData(VuoInteger, {"default" : 3650, "suggestedMin" : 1, "suggestedMax" : 65535}) port,
    VuoInputData(VuoBoolean, {"default" : false}) multicast,
    VuoOutputData(VuoImage) image)
{
    struct nodeInstanceData *c = *ctx;
    c->rx = ClxReceiver_retarget(c->rx, (int)port, multicast);
    int w = (int)VuoInteger_clamp(width, 1, 16384), h = (int)VuoInteger_clamp(height, 1, 4096);
    int resolved = ClxReceiver_resolveDeck(c->rx, (int)deck);
    uint64_t version = ClxReceiver_getWaveformVersion(c->rx, resolved);

    if (resolved != c->deck || version != c->version || w != c->width || h != c->height ||
        useTrackColors != c->trackColors || !VuoColor_areEqual(color, c->color)) {
        c->deck = resolved;
        c->version = version;
        c->width = w;
        c->height = h;
        c->trackColors = useTrackColors;
        c->color = color;

        VuoRelease(c->image);
        c->image = NULL;
        unsigned char *pixels = malloc((size_t)w * h * 4);
        const float rgba[4] = {color.r, color.g, color.b, color.a};
        if (pixels && ClxReceiver_drawWaveform(c->rx, resolved, w, h, useTrackColors, rgba, pixels)) {
            c->image = VuoImage_makeFromBuffer(pixels, GL_RGBA, w, h, VuoImageColorDepth_8, ^(void *buffer) {
              free(buffer);
            });
            VuoRetain(c->image);
        } else {
            free(pixels);
        }
    }
    *image = c->image;
}

void nodeInstanceFini(VuoInstanceData(struct nodeInstanceData *) ctx)
{
    VuoRelease((*ctx)->image);
    ClxReceiver_disuse((*ctx)->rx);
}
