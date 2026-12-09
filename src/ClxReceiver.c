#include "ClxReceiver.h"

#ifdef VUO_COMPILER
#include "module.h"
VuoModuleMetadata({
    "title" : "ClxReceiver",
    "dependencies" : [ ]
});
#define CLX_LOG(...) VUserLog(__VA_ARGS__)
#else
#include <stdio.h>
#define CLX_LOG(fmt, ...) fprintf(stderr, "ClxReceiver: " fmt "\n", ##__VA_ARGS__)
#endif

#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// Vuo's compiler ships without these headers; the layouts are the macOS ABI.
#if __has_include(<netinet/in.h>)
#include <netinet/in.h>
#else
struct in_addr { uint32_t s_addr; };
struct sockaddr_in { uint8_t sin_len; sa_family_t sin_family; uint16_t sin_port; struct in_addr sin_addr; char sin_zero[8]; };
struct ip_mreq { struct in_addr imr_multiaddr, imr_interface; };
#define IPPROTO_IP 0
#define IPPROTO_UDP 17
#define IP_ADD_MEMBERSHIP 12
#define INADDR_ANY 0u
#define INADDR_LOOPBACK 0x7f000001u
#endif
#ifndef htons
#define htons(x) __builtin_bswap16(x)
#define htonl(x) __builtin_bswap32(x)
#endif

#define CLX_COMMAND_PORT 7000
#define CLX_MAX_WAVES 16
#define CLX_MAX_TRANSFERS 8
#define CLX_MAX_LISTENERS 32
#define CLX_MAX_PAYLOAD (64u * 1024u * 1024u)
#define CLX_TRANSFER_TIMEOUT 30.0
#define CLX_REQUEST_INTERVAL 5.0
#define CLX_MAX_REQUESTS 5
#define CLX_REJOIN_INTERVAL 5.0

typedef struct {
    ClxDeckState state;
    char hash[33];
    struct sockaddr_in source;
    bool hasSource;
    int requests;
    double nextRequest;
    uint64_t version;
} ClxDeck;

typedef struct {
    char hash[33];
    int32_t channels, length;
    int8_t *peaks;
    uint8_t *colors;
    uint64_t stamp;
} ClxWave;

typedef struct {
    uint8_t *data;
    uint32_t size;
    bool present;
} ClxPart;

typedef struct {
    bool active;
    char key[96];
    uint64_t total;
    uint32_t expected, count, maxOrder, capacity;
    uint64_t received;
    double startedAt;
    ClxPart *parts;
} ClxTransfer;

typedef struct {
    ClxDeckCallback callback;
    void *context;
} ClxListener;

struct ClxReceiver {
    int port, refs, fd;
    bool multicast;
    dispatch_queue_t queue;
    dispatch_source_t readSource, timer;
    dispatch_group_t sources;
    pthread_mutex_t lock;
    ClxDeck decks[CLX_MAX_DECKS];
    int leader;
    ClxWave waves[CLX_MAX_WAVES];
    uint64_t versionCounter, stampCounter;
    ClxTransfer transfers[CLX_MAX_TRANSFERS];
    ClxListener listeners[CLX_MAX_LISTENERS];
    int listenerCount;
    bool gotMeta;
    double lastJoin;
    uint8_t buffer[65536];
    struct ClxReceiver *next;
};

static pthread_mutex_t clxReceiversLock = PTHREAD_MUTEX_INITIALIZER;
static ClxReceiver *clxReceivers = NULL;

static double clxNow(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// ---------------------------------------------------------------- msgpack

typedef enum { MP_NIL, MP_BOOL, MP_INT, MP_FLOAT, MP_STR, MP_BIN, MP_ARRAY, MP_MAP, MP_EXT } MpType;

typedef struct {
    MpType type;
    double num;
    int64_t i;
    const uint8_t *ptr;
    uint32_t len;
} MpValue;

static uint64_t mpBE(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | p[i];
    return v;
}

static bool mpRead(const uint8_t **p, const uint8_t *end, MpValue *v)
{
    if (*p >= end) return false;
    uint8_t b = *(*p)++;
    memset(v, 0, sizeof *v);
    int n = 0;
    uint32_t len = 0;

    if (b <= 0x7f || b >= 0xe0) {
        v->type = MP_INT;
        v->i = (int8_t)b;
        if (b <= 0x7f) v->i = b;
        v->num = (double)v->i;
        return true;
    }
    if ((b & 0xf0) == 0x80 || (b & 0xf0) == 0x90) {
        v->type = (b & 0xf0) == 0x80 ? MP_MAP : MP_ARRAY;
        v->len = b & 0x0f;
        v->ptr = *p;
        return true;
    }
    if ((b & 0xe0) == 0xa0) {
        v->type = MP_STR;
        len = b & 0x1f;
        goto bytes;
    }
    switch (b) {
        case 0xc0: v->type = MP_NIL; return true;
        case 0xc2: case 0xc3: v->type = MP_BOOL; v->i = b == 0xc3; v->num = v->i; return true;
        case 0xc4: case 0xc5: case 0xc6:
            v->type = MP_BIN;
            n = 1 << (b - 0xc4);
            goto length;
        case 0xd9: case 0xda: case 0xdb:
            v->type = MP_STR;
            n = 1 << (b - 0xd9);
            goto length;
        case 0xc7: case 0xc8: case 0xc9:
            v->type = MP_EXT;
            n = 1 << (b - 0xc7);
            if (end - *p < n + 1) return false;
            len = (uint32_t)mpBE(*p, n) + 1;
            *p += n;
            goto bytes;
        case 0xd4: case 0xd5: case 0xd6: case 0xd7: case 0xd8:
            v->type = MP_EXT;
            len = (1u << (b - 0xd4)) + 1;
            goto bytes;
        case 0xca: {
            if (end - *p < 4) return false;
            uint32_t bits = (uint32_t)mpBE(*p, 4);
            float f;
            memcpy(&f, &bits, 4);
            *p += 4;
            v->type = MP_FLOAT;
            v->num = f;
            v->i = (int64_t)f;
            return true;
        }
        case 0xcb: {
            if (end - *p < 8) return false;
            uint64_t bits = mpBE(*p, 8);
            double d;
            memcpy(&d, &bits, 8);
            *p += 8;
            v->type = MP_FLOAT;
            v->num = d;
            v->i = (int64_t)d;
            return true;
        }
        case 0xcc: case 0xcd: case 0xce: case 0xcf:
            n = 1 << (b - 0xcc);
            if (end - *p < n) return false;
            v->type = MP_INT;
            v->i = (int64_t)mpBE(*p, n);
            v->num = (double)(uint64_t)mpBE(*p, n);
            *p += n;
            return true;
        case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            n = 1 << (b - 0xd0);
            if (end - *p < n) return false;
            uint64_t raw = mpBE(*p, n);
            int shift = 64 - 8 * n;
            v->type = MP_INT;
            v->i = (int64_t)(raw << shift) >> shift;
            v->num = (double)v->i;
            *p += n;
            return true;
        }
        case 0xdc: case 0xdd: case 0xde: case 0xdf:
            n = (b & 1) ? 4 : 2;
            if (end - *p < n) return false;
            v->type = b <= 0xdd ? MP_ARRAY : MP_MAP;
            v->len = (uint32_t)mpBE(*p, n);
            *p += n;
            v->ptr = *p;
            return true;
        default:
            return false;
    }

length:
    if (end - *p < n) return false;
    len = (uint32_t)mpBE(*p, n);
    *p += n;
bytes:
    if ((uint64_t)(end - *p) < len) return false;
    v->ptr = *p;
    v->len = len;
    *p += len;
    return true;
}

static bool mpSkip(const uint8_t **p, const uint8_t *end, int depth)
{
    MpValue v;
    if (depth > 32 || !mpRead(p, end, &v)) return false;
    uint64_t items = v.type == MP_ARRAY ? v.len : v.type == MP_MAP ? 2ull * v.len : 0;
    for (uint64_t i = 0; i < items; i++)
        if (!mpSkip(p, end, depth + 1)) return false;
    return true;
}

static bool mpFind(const uint8_t *data, size_t size, const char *key, MpValue *out)
{
    const uint8_t *p = data, *end = data + size;
    MpValue map, k;
    if (!mpRead(&p, end, &map) || map.type != MP_MAP) return false;
    size_t keyLen = strlen(key);
    for (uint32_t i = 0; i < map.len; i++) {
        if (!mpRead(&p, end, &k)) return false;
        if (k.type == MP_STR && k.len == keyLen && memcmp(k.ptr, key, keyLen) == 0) {
            return mpRead(&p, end, out);
        }
        if (k.type == MP_ARRAY || k.type == MP_MAP) return false;
        if (!mpSkip(&p, end, 0)) return false;
    }
    return false;
}

static double mpNumber(const uint8_t *data, size_t size, const char *key, double fallback)
{
    MpValue v;
    if (!mpFind(data, size, key, &v)) return fallback;
    if (v.type == MP_INT || v.type == MP_FLOAT || v.type == MP_BOOL) return v.num;
    return fallback;
}

static void mpString(const uint8_t *data, size_t size, const char *key, char *out, size_t cap)
{
    MpValue v;
    out[0] = 0;
    if (!mpFind(data, size, key, &v) || v.type != MP_STR) return;
    size_t n = v.len < cap - 1 ? v.len : cap - 1;
    if (n < v.len)
        while (n > 0 && (v.ptr[n] & 0xc0) == 0x80) n--;
    memcpy(out, v.ptr, n);
    out[n] = 0;
}

// Bin, str, or an array of small ints (the Viewer's envelope Hash).
static size_t mpBytes(const MpValue *v, const uint8_t *end, uint8_t *out, size_t cap)
{
    if (v->type == MP_BIN || v->type == MP_STR) {
        size_t n = v->len < cap ? v->len : cap;
        memcpy(out, v->ptr, n);
        return n;
    }
    if (v->type != MP_ARRAY) return 0;
    const uint8_t *p = v->ptr;
    size_t n = 0;
    for (uint32_t i = 0; i < v->len && n < cap; i++) {
        MpValue item;
        if (!mpRead(&p, end, &item) || item.type != MP_INT) return 0;
        out[n++] = (uint8_t)item.i;
    }
    return n;
}

// ---------------------------------------------------------------- MD5 (RFC 1321)

static void md5Block(uint32_t h[4], const uint8_t *p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int S[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
    uint32_t m[16];
    for (int i = 0; i < 16; i++)
        m[i] = p[i * 4] | p[i * 4 + 1] << 8 | p[i * 4 + 2] << 16 | (uint32_t)p[i * 4 + 3] << 24;
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        uint32_t x = a + f + K[i] + m[g];
        int s = S[(i / 16) * 4 + i % 4];
        uint32_t next = b + ((x << s) | (x >> (32 - s)));
        a = d; d = c; c = b; b = next;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

char *ClxReceiver_md5Hex(const char *text, char out[33])
{
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    const uint8_t *bytes = (const uint8_t *)text;
    size_t size = strlen(text), whole = size / 64 * 64;
    for (size_t i = 0; i < whole; i += 64) md5Block(h, bytes + i);
    uint8_t tail[128] = {0};
    size_t rest = size - whole, tailSize = rest < 56 ? 64 : 128;
    memcpy(tail, bytes + whole, rest);
    tail[rest] = 0x80;
    uint64_t bits = (uint64_t)size * 8;
    for (int i = 0; i < 8; i++) tail[tailSize - 8 + i] = (uint8_t)(bits >> (8 * i));
    md5Block(h, tail);
    if (tailSize == 128) md5Block(h, tail + 64);
    static const char hex[] = "0123456789abcdef";
    for (int w = 0; w < 4; w++)
        for (int i = 0; i < 4; i++) {
            uint8_t byte = (uint8_t)(h[w] >> (8 * i));
            out[w * 8 + i * 2] = hex[byte >> 4];
            out[w * 8 + i * 2 + 1] = hex[byte & 15];
        }
    out[32] = 0;
    return out;
}

static bool normalizeHash(const uint8_t *hash, size_t len, char out[33])
{
    while (len > 0 && (hash[len - 1] == 0 || hash[len - 1] == ' ')) len--;
    if (len != 32) return false;
    for (int i = 0; i < 32; i++) {
        uint8_t c = hash[i];
        if (c >= 'A' && c <= 'F') c = c - 'A' + 'a';
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        out[i] = (char)c;
    }
    out[32] = 0;
    return true;
}

// ---------------------------------------------------------------- sending

static void sendTo(ClxReceiver *rx, const struct sockaddr_in *to, uint16_t port, const uint8_t *data, size_t size)
{
    if (rx->fd < 0) return;
    struct sockaddr_in addr = *to;
    addr.sin_port = htons(port);
    sendto(rx->fd, data, size, 0, (const struct sockaddr *)&addr, sizeof addr);
}

static void sendJoin(ClxReceiver *rx, const struct sockaddr_in *to)
{
    const uint8_t join = 0x09;
    sendTo(rx, to, CLX_COMMAND_PORT, &join, 1);
    rx->lastJoin = clxNow();
}

static void sendWaveformRequests(ClxReceiver *rx)
{
    double now = clxNow();
    for (int i = 0; i < CLX_MAX_DECKS; i++) {
        struct sockaddr_in to;
        pthread_mutex_lock(&rx->lock);
        ClxDeck *deck = &rx->decks[i];
        bool have = false;
        for (int w = 0; w < CLX_MAX_WAVES; w++)
            have |= rx->waves[w].peaks && strcmp(rx->waves[w].hash, deck->hash) == 0;
        bool send = deck->hash[0] && deck->hasSource && !have && deck->requests < CLX_MAX_REQUESTS &&
                    now >= deck->nextRequest;
        if (send) {
            deck->requests++;
            deck->nextRequest = now + CLX_REQUEST_INTERVAL;
            to = deck->source;
        }
        pthread_mutex_unlock(&rx->lock);
        if (send) {
            const uint8_t request[2] = {0x03, (uint8_t)(i + 1)};
            sendTo(rx, &to, CLX_COMMAND_PORT, request, 2);
            if (rx->port != CLX_COMMAND_PORT) sendTo(rx, &to, (uint16_t)rx->port, request, 2);
        }
    }
}

// ---------------------------------------------------------------- waveforms

static void transferReset(ClxTransfer *t)
{
    for (uint32_t i = 0; i < t->capacity; i++) free(t->parts[i].data);
    free(t->parts);
    memset(t, 0, sizeof *t);
}

static void transferRestart(ClxTransfer *t, uint64_t total, uint32_t expected, double now)
{
    char key[sizeof t->key];
    memcpy(key, t->key, sizeof key);
    transferReset(t);
    memcpy(t->key, key, sizeof key);
    t->active = true;
    t->total = total;
    t->expected = expected;
    t->startedAt = now;
}

// Returns a malloc'ed payload once the last missing fragment arrives.
static uint8_t *reassemble(ClxReceiver *rx, const char *key, uint64_t total, uint32_t order, uint32_t totalPackets,
                           const uint8_t *data, uint32_t size, uint32_t *outSize)
{
    double now = clxNow();
    if (total > CLX_MAX_PAYLOAD || (totalPackets && order >= totalPackets) || order > 1000000) return NULL;

    ClxTransfer *t = NULL, *oldest = NULL;
    for (int i = 0; i < CLX_MAX_TRANSFERS; i++) {
        ClxTransfer *c = &rx->transfers[i];
        if (c->active && now - c->startedAt >= CLX_TRANSFER_TIMEOUT) transferReset(c);
        if (c->active && strcmp(c->key, key) == 0) t = c;
    }
    if (!t) {
        for (int i = 0; i < CLX_MAX_TRANSFERS && !t; i++)
            if (!rx->transfers[i].active) t = &rx->transfers[i];
        if (!t) {
            for (int i = 0; i < CLX_MAX_TRANSFERS; i++)
                if (!oldest || rx->transfers[i].startedAt < oldest->startedAt) oldest = &rx->transfers[i];
            transferReset(t = oldest);
        }
        snprintf(t->key, sizeof t->key, "%s", key);
        transferRestart(t, total, totalPackets, now);
    }

    bool sameShape = total == t->total && (!totalPackets || !t->expected || totalPackets == t->expected);
    bool differs = order < t->capacity && t->parts[order].present &&
                   (t->parts[order].size != size || memcmp(t->parts[order].data, data, size) != 0);
    if (!sameShape || differs) transferRestart(t, total, totalPackets, now);
    if (!t->expected) t->expected = totalPackets;

    if (order >= t->capacity) {
        uint32_t cap = t->capacity ? t->capacity : 16;
        while (cap <= order) cap *= 2;
        ClxPart *parts = realloc(t->parts, cap * sizeof *parts);
        if (!parts) return NULL;
        memset(parts + t->capacity, 0, (cap - t->capacity) * sizeof *parts);
        t->parts = parts;
        t->capacity = cap;
    }
    if (!t->parts[order].present) {
        t->parts[order].data = malloc(size ? size : 1);
        if (!t->parts[order].data) return NULL;
        memcpy(t->parts[order].data, data, size);
        t->parts[order].size = size;
        t->parts[order].present = true;
        t->count++;
        t->received += size;
        if (order > t->maxOrder) t->maxOrder = order;
        if (t->received > CLX_MAX_PAYLOAD) {
            transferReset(t);
            return NULL;
        }
    }

    bool complete = t->expected ? t->count == t->expected
                                : t->received == t->total && t->count == t->maxOrder + 1;
    if (!complete) return NULL;

    uint8_t *payload = malloc(t->received ? t->received : 1);
    uint32_t at = 0;
    if (payload)
        for (uint32_t i = 0; i < t->capacity; i++)
            if (t->parts[i].present) {
                memcpy(payload + at, t->parts[i].data, t->parts[i].size);
                at += t->parts[i].size;
            }
    *outSize = at;
    transferReset(t);
    return payload;
}

static int32_t readInt32(const uint8_t *p)
{
    return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

// .rwf: int32 version, channels, sampleRate, samplesPerPixel, bits, length; int8 min/max per channel per pixel;
// optional "CLRS", int32 count, rgb per pixel.
static bool parseRwf(const uint8_t *data, size_t size, ClxWave *out)
{
    if (size < 24) return false;
    int32_t channels = readInt32(data + 4), bits = readInt32(data + 16), length = readInt32(data + 20);
    if (length <= 0 || length > 256 * 1024 * 1024 || channels <= 0 || channels > 64 || bits != 8) return false;
    uint64_t peakBytes = (uint64_t)length * channels * 2;
    if (peakBytes > size - 24) return false;
    out->peaks = malloc(peakBytes);
    if (!out->peaks) return false;
    memcpy(out->peaks, data + 24, peakBytes);
    out->channels = channels;
    out->length = length;
    out->colors = NULL;
    size_t marker = 24 + peakBytes;
    if (size >= marker + 8 && memcmp(data + marker, "CLRS", 4) == 0) {
        int64_t count = readInt32(data + marker + 4);
        if (count > length) count = length;
        if (count > 0 && (uint64_t)count * 3 <= size - marker - 8) {
            out->colors = calloc((size_t)length, 3);
            if (out->colors) memcpy(out->colors, data + marker + 8, (size_t)count * 3);
        }
    }
    return true;
}

static void handleWaveform(ClxReceiver *rx, const uint8_t *payload, uint32_t size)
{
    MpValue hashValue, dataValue, replaceValue;
    uint8_t hashBytes[64];
    char hash[33];
    const uint8_t *end = payload + size;
    if (!mpFind(payload, size, "Hash", &hashValue) || !mpFind(payload, size, "Data", &dataValue)) return;
    if (!normalizeHash(hashBytes, mpBytes(&hashValue, end, hashBytes, sizeof hashBytes), hash)) return;
    if (dataValue.type != MP_BIN && dataValue.type != MP_STR) return;
    bool replace = mpFind(payload, size, "Replace", &replaceValue) && replaceValue.type == MP_BOOL && replaceValue.i;

    pthread_mutex_lock(&rx->lock);
    int slot = -1;
    for (int i = 0; i < CLX_MAX_WAVES; i++)
        if (rx->waves[i].peaks && strcmp(rx->waves[i].hash, hash) == 0) slot = i;
    pthread_mutex_unlock(&rx->lock);
    if (slot >= 0 && !replace) return;

    ClxWave wave;
    memset(&wave, 0, sizeof wave);
    if (!parseRwf(dataValue.ptr, dataValue.len, &wave)) {
        CLX_LOG("Received a waveform that didn't parse");
        return;
    }
    memcpy(wave.hash, hash, sizeof hash);

    pthread_mutex_lock(&rx->lock);
    if (slot < 0) {
        uint64_t oldestStamp = UINT64_MAX;
        for (int i = 0; i < CLX_MAX_WAVES; i++) {
            if (!rx->waves[i].peaks) { slot = i; break; }
            bool loaded = false;
            for (int d = 0; d < CLX_MAX_DECKS; d++) loaded |= strcmp(rx->decks[d].hash, rx->waves[i].hash) == 0;
            if (!loaded && rx->waves[i].stamp < oldestStamp) { oldestStamp = rx->waves[i].stamp; slot = i; }
        }
        if (slot < 0) slot = 0;
    }
    free(rx->waves[slot].peaks);
    free(rx->waves[slot].colors);
    wave.stamp = ++rx->stampCounter;
    rx->waves[slot] = wave;
    for (int d = 0; d < CLX_MAX_DECKS; d++)
        if (strcmp(rx->decks[d].hash, hash) == 0) rx->decks[d].version = ++rx->versionCounter;
    pthread_mutex_unlock(&rx->lock);
}

// ---------------------------------------------------------------- packets

static void handleDeck(ClxReceiver *rx, const uint8_t *m, size_t n, const struct sockaddr_in *from)
{
    int index = (int)mpNumber(m, n, "Deck", 0) - 1;
    if (index < 0 || index >= CLX_MAX_DECKS) return;

    pthread_mutex_lock(&rx->lock);
    ClxDeckState *s = &rx->decks[index].state;
    s->hasTime = true;
    s->pitch = mpNumber(m, n, "Pitch", 0);
    s->position = mpNumber(m, n, "Position", 0);
    s->position2 = mpNumber(m, n, "Position2", 0);
    s->progress = mpNumber(m, n, "NormalizedPosition", 0);
    s->bpm = mpNumber(m, n, "BPM", 0);
    s->length = mpNumber(m, n, "Length", 0);
    ClxDeckState copy = *s;
    bool join = !rx->gotMeta && clxNow() - rx->lastJoin >= CLX_REJOIN_INTERVAL;
    pthread_mutex_unlock(&rx->lock);

    // A sender only names its tracks again after a join.
    if (join) sendJoin(rx, from);

    for (int i = 0; i < rx->listenerCount; i++)
        rx->listeners[i].callback(rx->listeners[i].context, index + 1, &copy);
}

static void handleMeta(ClxReceiver *rx, const uint8_t *m, size_t n, const struct sockaddr_in *from)
{
    int index = (int)mpNumber(m, n, "Deck", 0) - 1;
    if (index < 0 || index >= CLX_MAX_DECKS) return;
    char title[512], artist[512], hash[33] = "";
    mpString(m, n, "Title", title, sizeof title);
    mpString(m, n, "Artist", artist, sizeof artist);
    if (title[0]) ClxReceiver_md5Hex(title, hash);

    pthread_mutex_lock(&rx->lock);
    rx->gotMeta = true;
    ClxDeck *deck = &rx->decks[index];
    memcpy(deck->state.title, title, sizeof title);
    memcpy(deck->state.artist, artist, sizeof artist);
    deck->source = *from;
    deck->hasSource = true;
    if (strcmp(deck->hash, hash) != 0) {
        memcpy(deck->hash, hash, sizeof hash);
        deck->requests = 0;
        deck->nextRequest = 0;
        deck->version = ++rx->versionCounter;
    }
    pthread_mutex_unlock(&rx->lock);
}

static void handleData(ClxReceiver *rx, const uint8_t *m, size_t n, const struct sockaddr_in *from)
{
    MpValue type, hashValue, data;
    const uint8_t *end = m + n;
    if (!mpFind(m, n, "Type", &type) || type.type != MP_STR || !mpFind(m, n, "Data", &data)) return;
    if (data.type != MP_BIN && data.type != MP_STR) return;
    bool isLeader = type.len == 6 && memcmp(type.ptr, "leader", 6) == 0;
    bool isWaveform = type.len == 8 && memcmp(type.ptr, "waveform", 8) == 0;

    if (isLeader) {
        int live = (int)mpNumber(data.ptr, data.len, "LiveDeck", -1);
        if (live >= 0 && live <= CLX_MAX_DECKS) {
            pthread_mutex_lock(&rx->lock);
            rx->leader = live;
            pthread_mutex_unlock(&rx->lock);
        }
        return;
    }
    if (!isWaveform) return;

    uint8_t hash[64];
    size_t hashLen = mpFind(m, n, "Hash", &hashValue) ? mpBytes(&hashValue, end, hash, sizeof hash) : 0;
    char key[96];
    int at = snprintf(key, sizeof key, "%08x:%u/", from->sin_addr.s_addr, (unsigned)type.len);
    for (size_t i = 0; i < hashLen && at < (int)sizeof key - 3; i++) at += snprintf(key + at, 3, "%02x", hash[i]);

    uint32_t size = 0;
    uint8_t *payload = reassemble(rx, key, (uint64_t)mpNumber(m, n, "Total", 0), (uint32_t)mpNumber(m, n, "Order", 0),
                                  (uint32_t)mpNumber(m, n, "TotalPackets", 0), data.ptr, data.len, &size);
    if (!payload) return;
    handleWaveform(rx, payload, size);
    free(payload);
}

void ClxReceiver_handlePacket(ClxReceiver *rx, const uint8_t *data, int size, uint32_t ip, uint16_t port)
{
    if (size < 2) return;
    struct sockaddr_in from;
    memset(&from, 0, sizeof from);
    from.sin_family = AF_INET;
    from.sin_addr.s_addr = ip;
    from.sin_port = port;
    switch (data[0]) {
        case 0x01: handleDeck(rx, data + 1, (size_t)size - 1, &from); break;
        case 0x02: handleMeta(rx, data + 1, (size_t)size - 1, &from); break;
        case 0x05: handleData(rx, data + 1, (size_t)size - 1, &from); break;
    }
}

// ---------------------------------------------------------------- socket

static void readPackets(void *context)
{
    ClxReceiver *rx = context;
    for (;;) {
        struct sockaddr_in from;
        socklen_t fromLen = sizeof from;
        ssize_t n = recvfrom(rx->fd, rx->buffer, sizeof rx->buffer, 0, (struct sockaddr *)&from, &fromLen);
        if (n <= 0) break;
        if (from.sin_family == AF_INET) ClxReceiver_handlePacket(rx, rx->buffer, (int)n, from.sin_addr.s_addr, from.sin_port);
    }
}

static void tick(void *context)
{
    sendWaveformRequests(context);
}

static void joinMulticast(ClxReceiver *rx)
{
    struct ip_mreq request;
    request.imr_multiaddr.s_addr = htonl(0xef000001u);
    request.imr_interface.s_addr = htonl(INADDR_ANY);
    if (rx->fd >= 0 && setsockopt(rx->fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &request, sizeof request) == 0)
        rx->multicast = true;
    else
        CLX_LOG("Couldn't join 239.0.0.1: %s", strerror(errno));
}

static void startSocket(ClxReceiver *rx)
{
    rx->fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (rx->fd < 0) return;
    int yes = 1;
    setsockopt(rx->fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    setsockopt(rx->fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof yes);
    int bufferSize = 4 * 1024 * 1024;
    setsockopt(rx->fd, SOL_SOCKET, SO_RCVBUF, &bufferSize, sizeof bufferSize);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)rx->port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(rx->fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        CLX_LOG("Couldn't listen on UDP port %d: %s", rx->port, strerror(errno));
        close(rx->fd);
        rx->fd = -1;
        return;
    }
    fcntl(rx->fd, F_SETFL, fcntl(rx->fd, F_GETFL) | O_NONBLOCK);

    rx->sources = dispatch_group_create();
    rx->readSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)rx->fd, 0, rx->queue);
    dispatch_set_context(rx->readSource, rx);
    dispatch_source_set_event_handler_f(rx->readSource, readPackets);
    rx->timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, rx->queue);
    dispatch_set_context(rx->timer, rx);
    dispatch_source_set_timer(rx->timer, dispatch_time(DISPATCH_TIME_NOW, 0), NSEC_PER_SEC / 10, NSEC_PER_SEC / 50);
    dispatch_source_set_event_handler_f(rx->timer, tick);
    dispatch_group_enter(rx->sources);
    dispatch_group_enter(rx->sources);
    dispatch_source_set_cancel_handler(rx->readSource, ^{ dispatch_group_leave(rx->sources); });
    dispatch_source_set_cancel_handler(rx->timer, ^{ dispatch_group_leave(rx->sources); });
    dispatch_resume(rx->readSource);
    dispatch_resume(rx->timer);

    // A sender on this Mac doesn't hear a broadcast join, so ask it directly.
    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendJoin(rx, &local);
}

ClxReceiver *ClxReceiver_use(int port, bool multicast)
{
    if (port <= 0 || port > 65535) port = CLX_DEFAULT_PORT;
    pthread_mutex_lock(&clxReceiversLock);
    ClxReceiver *rx = clxReceivers;
    while (rx && rx->port != port) rx = rx->next;
    if (rx) {
        rx->refs++;
    } else {
        rx = calloc(1, sizeof *rx);
        rx->port = port;
        rx->refs = 1;
        rx->fd = -1;
        rx->lastJoin = -1e9;
        pthread_mutex_init(&rx->lock, NULL);
        rx->queue = dispatch_queue_create("live.clockworks.clx.receiver", DISPATCH_QUEUE_SERIAL);
        dispatch_sync(rx->queue, ^{ startSocket(rx); });
        rx->next = clxReceivers;
        clxReceivers = rx;
    }
    if (multicast && !rx->multicast) dispatch_sync(rx->queue, ^{ joinMulticast(rx); });
    pthread_mutex_unlock(&clxReceiversLock);
    return rx;
}

void ClxReceiver_disuse(ClxReceiver *rx)
{
    if (!rx) return;
    pthread_mutex_lock(&clxReceiversLock);
    if (--rx->refs > 0) {
        pthread_mutex_unlock(&clxReceiversLock);
        return;
    }
    ClxReceiver **link = &clxReceivers;
    while (*link && *link != rx) link = &(*link)->next;
    if (*link) *link = rx->next;
    pthread_mutex_unlock(&clxReceiversLock);

    if (rx->readSource) {
        dispatch_source_cancel(rx->readSource);
        dispatch_source_cancel(rx->timer);
        dispatch_group_wait(rx->sources, DISPATCH_TIME_FOREVER);
        dispatch_release(rx->readSource);
        dispatch_release(rx->timer);
        dispatch_release(rx->sources);
    }
    dispatch_sync(rx->queue, ^{});
    if (rx->fd >= 0) close(rx->fd);
    dispatch_release(rx->queue);
    for (int i = 0; i < CLX_MAX_TRANSFERS; i++) transferReset(&rx->transfers[i]);
    for (int i = 0; i < CLX_MAX_WAVES; i++) {
        free(rx->waves[i].peaks);
        free(rx->waves[i].colors);
    }
    pthread_mutex_destroy(&rx->lock);
    free(rx);
}

ClxReceiver *ClxReceiver_retarget(ClxReceiver *rx, int port, bool multicast)
{
    if (port <= 0 || port > 65535) port = CLX_DEFAULT_PORT;
    if (rx && rx->port == port && (rx->multicast || !multicast)) return rx;
    ClxReceiver *next = ClxReceiver_use(port, multicast);
    ClxReceiver_disuse(rx);
    return next;
}

// ---------------------------------------------------------------- readers

int ClxReceiver_getLeader(ClxReceiver *rx)
{
    pthread_mutex_lock(&rx->lock);
    int leader = rx->leader;
    pthread_mutex_unlock(&rx->lock);
    return leader;
}

int ClxReceiver_resolveDeck(ClxReceiver *rx, int deck)
{
    if (deck == 0) deck = ClxReceiver_getLeader(rx);
    return deck >= 1 && deck <= CLX_MAX_DECKS ? deck : 0;
}

bool ClxReceiver_getDeck(ClxReceiver *rx, int deck, ClxDeckState *out)
{
    memset(out, 0, sizeof *out);
    deck = ClxReceiver_resolveDeck(rx, deck);
    if (!deck) return false;
    pthread_mutex_lock(&rx->lock);
    *out = rx->decks[deck - 1].state;
    pthread_mutex_unlock(&rx->lock);
    return out->hasTime;
}

uint64_t ClxReceiver_getWaveformVersion(ClxReceiver *rx, int deck)
{
    deck = ClxReceiver_resolveDeck(rx, deck);
    if (!deck) return 0;
    pthread_mutex_lock(&rx->lock);
    uint64_t version = rx->decks[deck - 1].version;
    pthread_mutex_unlock(&rx->lock);
    return version;
}

void ClxReceiver_requestWaveform(ClxReceiver *rx, int deck)
{
    deck = ClxReceiver_resolveDeck(rx, deck);
    if (!deck) return;
    pthread_mutex_lock(&rx->lock);
    rx->decks[deck - 1].requests = 0;
    rx->decks[deck - 1].nextRequest = 0;
    pthread_mutex_unlock(&rx->lock);
}

static uint8_t toByte(float v)
{
    return (uint8_t)lroundf(fminf(fmaxf(v, 0.f), 1.f) * 255.f);
}

// RGBA8, bottom row first; each column filled from its lowest to its highest peak.
bool ClxReceiver_drawWaveform(ClxReceiver *rx, int deck, int width, int height, bool trackColors,
                              const float color[4], uint8_t *rgba)
{
    memset(rgba, 0, (size_t)width * height * 4);
    deck = ClxReceiver_resolveDeck(rx, deck);
    if (!deck || width <= 0 || height <= 0) return false;
    pthread_mutex_lock(&rx->lock);
    const ClxWave *wave = NULL;
    for (int i = 0; i < CLX_MAX_WAVES; i++)
        if (rx->waves[i].peaks && rx->decks[deck - 1].hash[0] && strcmp(rx->waves[i].hash, rx->decks[deck - 1].hash) == 0)
            wave = &rx->waves[i];
    if (!wave) {
        pthread_mutex_unlock(&rx->lock);
        return false;
    }
    int64_t length = wave->length;
    int channels = wave->channels;
    for (int x = 0; x < width; x++) {
        int64_t first = (int64_t)x * length / width, last = (int64_t)(x + 1) * length / width;
        if (last <= first) last = first + 1;
        if (last > length) last = length;
        int lo = 127, hi = -128;
        uint64_t r = 0, g = 0, b = 0;
        for (int64_t p = first; p < last; p++) {
            for (int c = 0; c < channels; c++) {
                const int8_t *peak = wave->peaks + (p * channels + c) * 2;
                if (peak[0] < lo) lo = peak[0];
                if (peak[1] > hi) hi = peak[1];
            }
            if (wave->colors) {
                r += wave->colors[p * 3];
                g += wave->colors[p * 3 + 1];
                b += wave->colors[p * 3 + 2];
            }
        }
        float own = (float)(last - first) * 255.f;
        bool useOwn = trackColors && wave->colors;
        uint8_t px[4] = {toByte(useOwn ? r / own : color[0]), toByte(useOwn ? g / own : color[1]),
                         toByte(useOwn ? b / own : color[2]), toByte(color[3])};
        int y0 = (int)floorf((lo / 128.f + 1.f) * 0.5f * (height - 1) + 0.5f);
        int y1 = (int)floorf((hi / 128.f + 1.f) * 0.5f * (height - 1) + 0.5f);
        if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
        if (y0 < 0) y0 = 0;
        if (y1 > height - 1) y1 = height - 1;
        for (int y = y0; y <= y1; y++) memcpy(rgba + ((size_t)y * width + x) * 4, px, 4);
    }
    pthread_mutex_unlock(&rx->lock);
    return true;
}

// ---------------------------------------------------------------- listeners

void ClxReceiver_addListener(ClxReceiver *rx, ClxDeckCallback callback, void *context)
{
    dispatch_sync(rx->queue, ^{
        if (rx->listenerCount < CLX_MAX_LISTENERS)
            rx->listeners[rx->listenerCount++] = (ClxListener){callback, context};
    });
}

void ClxReceiver_removeListener(ClxReceiver *rx, void *context)
{
    dispatch_sync(rx->queue, ^{
        for (int i = 0; i < rx->listenerCount; i++)
            if (rx->listeners[i].context == context) {
                rx->listeners[i--] = rx->listeners[--rx->listenerCount];
            }
    });
}
