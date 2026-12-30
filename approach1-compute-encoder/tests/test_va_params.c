/*
 * test_va_params.c - what an application can hand the encoder by mistake
 *
 * The buffers of VA-API are whatever the application made them: too short,
 * with no elements, of the wrong type, or full of values no codec has. None
 * of that may read or write past a buffer. The answers are checked where the
 * driver has to refuse; the rest is for a build with the address sanitizer:
 *
 *     cmake -DCMAKE_C_FLAGS="-fsanitize=address,undefined" ...
 *     test_va_params [rounds of random parameters] [seed]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "va_backend.h"

static struct VADriverContext ctx;
static struct VADriverVTable vt;
static int failures;

#define CHECK(cond, what) do {                                              \
        if (cond) printf("[PASS] %s\n", what);                              \
        else { printf("[FAIL] %s (line %d)\n", what, __LINE__); failures++; } \
    } while (0)

static uint32_t state = 1;
static uint32_t rnd(void)
{
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return state;
}

typedef struct {
    VAConfigID config;
    VAContextID context;
    VASurfaceID surface;
    int hevc;
} session_t;

static VASurfaceID surface(int w, int h, unsigned rt)
{
    VASurfaceID s = VA_INVALID_SURFACE;
    if (vt.vaCreateSurfaces2(&ctx, rt, (unsigned)w, (unsigned)h, &s, 1, NULL, 0)
        != VA_STATUS_SUCCESS)
        return VA_INVALID_SURFACE;
    return s;
}

static int open_session(session_t *s, VAProfile profile, unsigned rc, int w, int h)
{
    VAConfigAttrib a[2] = {
        { .type = VAConfigAttribRTFormat, .value = VA_RT_FORMAT_YUV420 },
        { .type = VAConfigAttribRateControl, .value = rc },
    };
    memset(s, 0, sizeof *s);
    s->hevc = profile == VAProfileHEVCMain;
    if (vt.vaCreateConfig(&ctx, profile, VAEntrypointEncSlice, a, 2, &s->config)
        != VA_STATUS_SUCCESS)
        return -1;
    s->surface = surface(w, h, VA_RT_FORMAT_YUV420);
    return vt.vaCreateContext(&ctx, s->config, w, h, VA_PROGRESSIVE, &s->surface, 1,
                              &s->context) == VA_STATUS_SUCCESS ? 0 : -1;
}

static void close_session(session_t *s)
{
    vt.vaDestroyContext(&ctx, s->context);
    vt.vaDestroySurfaces(&ctx, &s->surface, 1);
    vt.vaDestroyConfig(&ctx, s->config);
}

static VABufferID buffer(const session_t *s, VABufferType type, unsigned size,
                         unsigned n, const void *data)
{
    VABufferID b = VA_INVALID_ID;
    vt.vaCreateBuffer(&ctx, s->context, type, size, n, (void *)data, &b);
    return b;
}

static VABufferID picture(const session_t *s, VABufferID coded, int qp, int idr)
{
    if (s->hevc) {
        VAEncPictureParameterBufferHEVC p;
        memset(&p, 0, sizeof p);
        p.coded_buf = coded;
        p.pic_init_qp = (uint8_t)qp;
        p.pic_fields.bits.idr_pic_flag = (unsigned)idr;
        return buffer(s, VAEncPictureParameterBufferType, sizeof p, 1, &p);
    }
    VAEncPictureParameterBufferH264 p;
    memset(&p, 0, sizeof p);
    p.coded_buf = coded;
    p.pic_init_qp = (uint8_t)qp;
    p.pic_fields.bits.idr_pic_flag = (unsigned)idr;
    return buffer(s, VAEncPictureParameterBufferType, sizeof p, 1, &p);
}

/* One picture with the buffers given, which are destroyed afterwards. */
static VAStatus encode(const session_t *s, VASurfaceID target, VABufferID *b, int n)
{
    VAStatus st = vt.vaBeginPicture(&ctx, s->context, target);
    if (st == VA_STATUS_SUCCESS) {
        st = vt.vaRenderPicture(&ctx, s->context, b, n);
        VAStatus e = vt.vaEndPicture(&ctx, s->context);
        if (st == VA_STATUS_SUCCESS) st = e;
    }
    for (int i = 0; i < n; i++) vt.vaDestroyBuffer(&ctx, b[i]);
    return st;
}

static unsigned coded_size(VABufferID coded)
{
    VACodedBufferSegment *seg = NULL;
    if (vt.vaMapBuffer(&ctx, coded, (void **)&seg) != VA_STATUS_SUCCESS || !seg) return 0;
    const unsigned n = seg->size;
    vt.vaUnmapBuffer(&ctx, coded);
    return n;
}

/* Images that do not go with the surface. */
static void images(const session_t *s, const char *name)
{
    char what[128];
    VAImage im;
    VAImageFormat nv12 = { .fourcc = VA_FOURCC_NV12 }, p010 = { .fourcc = VA_FOURCC_P010 };
    VASurfaceID deep = surface(128, 128, VA_RT_FORMAT_YUV420_10);

    if (vt.vaCreateImage(&ctx, &nv12, 128, 128, &im) == VA_STATUS_SUCCESS) {
        const VAStatus own = vt.vaGetImage(&ctx, s->surface, 0, 0, 128, 128, im.image_id);
        const VAStatus other = vt.vaGetImage(&ctx, deep, 0, 0, 128, 128, im.image_id);
        const VAStatus back = vt.vaPutImage(&ctx, deep, im.image_id, 0, 0, 128, 128, 0, 0, 128, 128);
        snprintf(what, sizeof what, "%s: an image of another format is refused", name);
        CHECK(own == VA_STATUS_SUCCESS && other != VA_STATUS_SUCCESS && back != VA_STATUS_SUCCESS, what);
        vt.vaDestroyImage(&ctx, im.image_id);
    }
    if (deep != VA_INVALID_SURFACE) vt.vaDestroySurfaces(&ctx, &deep, 1);

    snprintf(what, sizeof what, "%s: an image whose size does not fit in a number is refused", name);
    CHECK(vt.vaCreateImage(&ctx, &nv12, 65536, 65536, &im) != VA_STATUS_SUCCESS
          && vt.vaCreateImage(&ctx, &p010, 0, 0, &im) != VA_STATUS_SUCCESS
          && vt.vaCreateImage(&ctx, &nv12, -16, 16, &im) != VA_STATUS_SUCCESS, what);
}

static void precise(VAProfile profile, const char *name)
{
    session_t s;
    char what[128];
#define SAY(text) (snprintf(what, sizeof what, "%s: %s", name, text), what)
    if (open_session(&s, profile, VA_RC_CBR, 128, 128) != 0) {
        CHECK(0, SAY("a context"));
        return;
    }
    VABufferID coded = buffer(&s, VAEncCodedBufferType, 4096, 1, NULL);
    VABufferID b[4];

    b[0] = picture(&s, coded, 26, 1);
    CHECK(encode(&s, s.surface, b, 1) == VA_STATUS_SUCCESS && coded_size(coded) > 0,
          SAY("a plain picture is encoded"));

    /* Somewhere to write that was not made to be written to. */
    uint8_t junk[512];
    memset(junk, 0x5a, sizeof junk);
    VABufferID wrong = buffer(&s, VAEncPackedHeaderDataBufferType, sizeof junk, 1, junk);
    b[0] = picture(&s, wrong, 26, 1);
    CHECK(encode(&s, s.surface, b, 1) != VA_STATUS_SUCCESS,
          SAY("a coded buffer of another type is refused"));
    void *back = NULL;
    vt.vaMapBuffer(&ctx, wrong, &back);
    CHECK(back && memcmp(back, junk, sizeof junk) == 0,
          SAY("and what was in it is still there"));
    vt.vaDestroyBuffer(&ctx, wrong);

    /* A header that announces a parameter and stops there. */
    static const VAEncMiscParameterType kinds[] = {
        VAEncMiscParameterTypeRateControl, VAEncMiscParameterTypeFrameRate,
        VAEncMiscParameterTypeQualityLevel, VAEncMiscParameterTypeMaxFrameSize,
    };
    int bad = 0;
    for (unsigned k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        VAEncMiscParameterBuffer head;
        memset(&head, 0, sizeof head);
        head.type = kinds[k];
        b[0] = buffer(&s, VAEncMiscParameterBufferType, sizeof head, 1, &head);
        b[1] = picture(&s, coded, 26, 0);
        bad += encode(&s, s.surface, b, 2) != VA_STATUS_SUCCESS;
    }
    CHECK(!bad, SAY("a parameter cut short does no harm"));

    /* A size, and no elements of it. */
    b[0] = buffer(&s, VAEncSequenceParameterBufferType, 2048, 0, NULL);
    b[1] = buffer(&s, VAEncMiscParameterBufferType, 256, 0, NULL);
    b[2] = buffer(&s, VAEncSliceParameterBufferType, 2048, 0, NULL);
    b[3] = picture(&s, coded, 26, 0);
    CHECK(encode(&s, s.surface, b, 4) == VA_STATUS_SUCCESS,
          SAY("buffers with no elements do no harm"));

    /* A picture smaller than the context, and one of the wrong depth. */
    VASurfaceID small = surface(32, 32, VA_RT_FORMAT_YUV420);
    b[0] = picture(&s, coded, 26, 1);
    printf("[INFO] %s: a smaller surface: status %d\n", name,
           (int)encode(&s, small, b, 1));
    vt.vaDestroySurfaces(&ctx, &small, 1);
    VASurfaceID deep = surface(128, 128, VA_RT_FORMAT_YUV420_10);
    if (deep != VA_INVALID_SURFACE) {
        b[0] = picture(&s, coded, 26, 1);
        CHECK(encode(&s, deep, b, 1) != VA_STATUS_SUCCESS,
              SAY("a ten-bit surface is refused by an eight-bit encoder"));
        vt.vaDestroySurfaces(&ctx, &deep, 1);
    }

    images(&s, name);

    b[0] = picture(&s, coded, 26, 1);
    CHECK(encode(&s, s.surface, b, 1) == VA_STATUS_SUCCESS && coded_size(coded) > 0,
          SAY("and a plain picture is still encoded"));

    vt.vaDestroyBuffer(&ctx, coded);
    close_session(&s);

    VAContextID none = VA_INVALID_ID;
    VAConfigID config;
    if (vt.vaCreateConfig(&ctx, profile, VAEntrypointEncSlice, NULL, 0, &config)
        == VA_STATUS_SUCCESS) {
        CHECK(vt.vaCreateContext(&ctx, config, 0, 0, 0, NULL, 0, &none) != VA_STATUS_SUCCESS
              && vt.vaCreateContext(&ctx, config, -64, -64, 0, NULL, 0, &none) != VA_STATUS_SUCCESS,
              SAY("a context without a size is refused"));
        vt.vaDestroyConfig(&ctx, config);
    }
#undef SAY
}

/* Fill a structure at random, mostly with small numbers. */
static void scribble(void *p, size_t n)
{
    uint32_t *w = p;
    for (size_t i = 0; i < n / 4; i++) {
        const uint32_t r = rnd();
        w[i] = r % 4 == 0 ? rnd() : r % 4 == 1 ? rnd() % 64 : 0;
    }
}

static void at_random(VAProfile profile, int rounds)
{
    static const unsigned modes[] = { VA_RC_CQP, VA_RC_CBR, VA_RC_VBR };
    for (int r = 0; r < rounds; r++) {
        session_t s;
        const int w = 16 + (int)(rnd() % 160), h = 16 + (int)(rnd() % 160);
        if (open_session(&s, profile, modes[rnd() % 3], w, h) != 0) continue;
        VABufferID coded = buffer(&s, VAEncCodedBufferType, 1 + rnd() % 8192, 1, NULL);
        for (int f = 0; f < 4; f++) {
            VABufferID b[6];
            int n = 0;
            union {
                VAEncSequenceParameterBufferH264 a;
                VAEncSequenceParameterBufferHEVC h;
                uint32_t w[256];
            } seq;
            scribble(&seq, sizeof seq);
            if (rnd() & 1)
                b[n++] = buffer(&s, VAEncSequenceParameterBufferType, sizeof seq, 1, &seq);
            for (int m = rnd() % 3; m > 0; m--) {
                uint32_t misc[32];
                scribble(misc, sizeof misc);
                misc[0] = rnd() % 16;
                b[n++] = buffer(&s, VAEncMiscParameterBufferType, 4 + rnd() % 125, 1, misc);
            }
            if (rnd() & 1) {
                VAEncPackedHeaderParameterBuffer ph;
                memset(&ph, 0, sizeof ph);
                ph.type = VAEncPackedHeaderSequence;
                uint8_t bytes[64];
                for (size_t i = 0; i < sizeof bytes; i++) bytes[i] = (uint8_t)rnd();
                static const uint8_t start[2][6] = { { 0, 0, 0, 1, 0x67, 0x64 },
                                                     { 0, 0, 0, 1, 0x42, 0x01 } };
                memcpy(bytes, start[s.hevc], 6);
                b[n++] = buffer(&s, VAEncPackedHeaderParameterBufferType, sizeof ph, 1, &ph);
                b[n++] = buffer(&s, VAEncPackedHeaderDataBufferType,
                                1 + rnd() % (unsigned)sizeof bytes, 1, bytes);
            }
            if (n < 6)
                b[n++] = picture(&s, rnd() % 8 ? coded : rnd() % 64, (int)rnd(), rnd() & 1);
            encode(&s, s.surface, b, n);
        }
        vt.vaDestroyBuffer(&ctx, coded);
        close_session(&s);
    }
}

int main(int argc, char **argv)
{
    int major = 0, minor = 0;
    const int rounds = argc > 1 ? atoi(argv[1]) : 6;
    if (argc > 2 && atoi(argv[2]) != 0) state = (uint32_t)atoi(argv[2]);

    ctx.vtable = &vt;
    if (bc250_Initialize(&ctx, &major, &minor) != VA_STATUS_SUCCESS) {
        printf("[SKIP] no Vulkan device\n");
        return 0;
    }
    precise(VAProfileH264Main, "H.264");
    precise(VAProfileHEVCMain, "HEVC");
    at_random(VAProfileH264Main, rounds);
    at_random(VAProfileHEVCMain, rounds);
    printf("[PASS] %d rounds of random parameters\n", 2 * rounds);
    vt.vaTerminate(&ctx);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
