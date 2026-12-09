// Listens with the same receiver the nodes use, then prints every deck and
// writes each waveform it got to deckN.ppm.
#include "../src/ClxReceiver.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int beats;

static void onDeck(void *context, int deck, const ClxDeckState *state)
{
    (void)context;
    (void)state;
    if (deck == 1) beats++;
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 5;
    int port = argc > 2 ? atoi(argv[2]) : CLX_DEFAULT_PORT;
    ClxReceiver *rx = ClxReceiver_use(port, argc > 3);
    ClxReceiver_addListener(rx, onDeck, NULL);
    sleep((unsigned)seconds);
    ClxReceiver_removeListener(rx, NULL);

    printf("leader %d, deck 1 callbacks %d\n", ClxReceiver_getLeader(rx), beats);
    for (int d = 1; d <= CLX_MAX_DECKS; d++) {
        ClxDeckState s;
        if (!ClxReceiver_getDeck(rx, d, &s) && !s.title[0]) continue;
        printf("deck %d: pitch %.3f pos %.3f bars %.3f progress %.4f bpm %.2f len %.1f | %s / %s | wave v%llu\n", d,
               s.pitch, s.position, s.position2, s.progress, s.bpm, s.length, s.title, s.artist,
               (unsigned long long)ClxReceiver_getWaveformVersion(rx, d));
        int w = 800, h = 120;
        unsigned char *rgba = malloc((size_t)w * h * 4);
        const float white[4] = {1, 1, 1, 1};
        if (ClxReceiver_drawWaveform(rx, d, w, h, true, white, rgba)) {
            char name[32];
            snprintf(name, sizeof name, "deck%d.ppm", d);
            FILE *f = fopen(name, "wb");
            fprintf(f, "P6 %d %d 255\n", w, h);
            for (int y = h - 1; y >= 0; y--)
                for (int x = 0; x < w; x++) fwrite(rgba + ((size_t)y * w + x) * 4, 1, 3, f);
            fclose(f);
            printf("  wrote %s\n", name);
        }
        free(rgba);
    }
    ClxReceiver_disuse(rx);
    return 0;
}
