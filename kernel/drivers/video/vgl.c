#include "vgl.h"
#include "virtio_gpu.h"
#include "klog.h"
#include "string.h"
#include "memory.h"
#include "paging.h"

/* The commands are those of Mesa's virgl driver (src/gallium/drivers/virgl/virgl_encode.c): a stream of dwords, each command a header
 * (command | object type << 8 | length << 16) and its words, sent inside a SUBMIT_3D to the host's renderer. Shaders go as TGSI text. */

#define VG_CMD_UNREF 0x0102
#define VG_CMD_ATTACH 0x0106
#define VG_CMD_SET_SCANOUT 0x0103
#define VG_CMD_FLUSH 0x0104
#define VG_CMD_CTX_CREATE 0x0200
#define VG_CMD_CTX_DESTROY 0x0201
#define VG_CMD_CTX_ATTACH 0x0202
#define VG_CMD_CREATE_3D 0x0204
#define VG_CMD_TO_HOST_3D 0x0205
#define VG_CMD_SUBMIT_3D 0x0207

enum { CC_CREATE_OBJECT = 1, CC_BIND_OBJECT, CC_DESTROY_OBJECT, CC_SET_VIEWPORT_STATE, CC_SET_FRAMEBUFFER_STATE, CC_SET_VERTEX_BUFFERS, CC_CLEAR, CC_DRAW_VBO,
       CC_INLINE_WRITE, CC_SET_SAMPLER_VIEWS, CC_SET_INDEX_BUFFER, CC_SET_CONSTANT_BUFFER, CC_SET_STENCIL_REF, CC_SET_BLEND_COLOR, CC_SET_SCISSOR_STATE,
       CC_BLIT, CC_COPY_REGION, CC_BIND_SAMPLER_STATES,
       CC_SET_SUB_CTX = 28, CC_CREATE_SUB_CTX, CC_DESTROY_SUB_CTX, CC_BIND_SHADER };
enum { OB_BLEND = 1, OB_RASTERIZER, OB_DSA, OB_SHADER, OB_VERTEX_ELEMENTS, OB_SAMPLER_VIEW, OB_SAMPLER_STATE, OB_SURFACE };

#define BIND_RENDER_TARGET (1u << 1)
#define BIND_SAMPLER_VIEW (1u << 3)
#define BIND_VERTEX_BUFFER (1u << 4)
#define BIND_SCANOUT (1u << 18)
#define FMT_B8G8R8A8 1
#define FMT_R32G32_FLOAT 29
#define FMT_R8_UNORM 64

#define CTX 100u

static uint32_t *cs;                 /* the stream being made */
static uint32_t ncs, cs_cap;

static void put(uint32_t v) { if (ncs < cs_cap) cs[ncs++] = v; }
static void cmd0(uint32_t cmd, uint32_t obj, uint32_t len) { put(cmd | (obj << 8) | (len << 16)); }

/* a small integer as the bits of a float (the kernel keeps clear of floating point) */
static uint32_t fbits(int v)
{
    if (v == 0) return 0;
    uint32_t sign = v < 0 ? 0x80000000u : 0, m = (uint32_t)(v < 0 ? -v : v);
    int e = 31;
    while (!(m & (1u << e))) e--;
    uint32_t frac = e >= 23 ? (m >> (e - 23)) & 0x7fffff : (m << (23 - e)) & 0x7fffff;
    return sign | ((uint32_t)(e + 127) << 23) | frac;
}
#define F_0 0u
#define F_1 0x3f800000u
#define F_HALF 0x3f000000u
#define F_QUARTER 0x3e800000u
#define F_MHALF 0xbf000000u

static int host(void *c, uint32_t len)
{
    uint32_t resp[8];
    memset(resp, 0, sizeof(resp));
    if (virtio_gpu_command(c, len, resp, 24) != 0) return -1;
    return resp[0] >= 0x1100 && resp[0] < 0x1200 ? 0 : (int)resp[0];
}

static void hdr(uint32_t *c, uint32_t type, uint32_t ctx) { memset(c, 0, 24); c[0] = type; c[4] = ctx; }

static void say(const char *s, int v)
{
    char l[96] = "vgl: ";
    strcat(l, s);
    if (v) { char d[12]; int n = 0, neg = v < 0; uint32_t u = (uint32_t)(neg ? -v : v); do { d[n++] = (char)('0' + u % 10); u /= 10; } while (u); strcat(l, " "); if (neg) strcat(l, "-"); int k = (int)strlen(l); while (n) l[k++] = d[--n]; l[k] = 0; }
    strcat(l, "\n");
    klog_write(l);
}

/* the stream so far goes to the host's renderer */
static int flush_stream(void)
{
    if (!ncs) return 0;
    uint32_t bytes = ncs * 4, *c = (uint32_t *)malloc(32 + bytes);
    if (!c) return -1;
    memset(c, 0, 32);
    hdr(c, VG_CMD_SUBMIT_3D, CTX);
    c[6] = bytes;
    memcpy((uint8_t *)c + 32, cs, bytes);
    int r = host(c, 32 + bytes);
    free(c);
    ncs = 0;
    return r;
}

/* a resource on the host, with the memory behind it (contiguous kernel memory: one entry) */
static int res_make(uint32_t res, uint32_t target, uint32_t fmt, uint32_t bind, uint32_t w, uint32_t h, const void *mem, uint32_t bytes)
{
    uint32_t c[20];
    memset(c, 0, sizeof(c));
    hdr(c, VG_CMD_CREATE_3D, CTX);
    c[6] = res; c[7] = target; c[8] = fmt; c[9] = bind; c[10] = w; c[11] = h; c[12] = 1; c[13] = 1; c[14] = 0; c[15] = 0; c[16] = 0;
    int r = host(c, 72);
    if (r) return r;
    if (mem) {
        uint32_t a[12];
        memset(a, 0, sizeof(a));
        hdr(a, VG_CMD_ATTACH, 0);
        a[6] = res; a[7] = 1;
        uint64_t p = V2P(mem);
        a[8] = (uint32_t)p; a[9] = (uint32_t)(p >> 32); a[10] = bytes;
        r = host(a, 48);
        if (r) return r;
    }
    memset(c, 0, sizeof(c));
    hdr(c, VG_CMD_CTX_ATTACH, CTX);
    c[6] = res;
    return host(c, 32);
}

/* the memory behind a resource goes to the host's copy of it */
static int res_upload(uint32_t res, uint32_t w, uint32_t h, uint32_t stride)
{
    uint32_t c[20];
    memset(c, 0, sizeof(c));
    hdr(c, VG_CMD_TO_HOST_3D, CTX);
    c[6] = 0; c[7] = 0; c[8] = 0; c[9] = w; c[10] = h; c[11] = 1;       /* the box */
    c[14] = res; c[15] = 0; c[16] = stride; c[17] = 0;
    return host(c, 72);
}

static void shader(uint32_t handle, uint32_t type, const char *text)
{
    uint32_t n = (uint32_t)strlen(text) + 1, words = (n + 3) / 4;
    cmd0(CC_CREATE_OBJECT, OB_SHADER, 5 + words);
    put(handle); put(type); put(n); put(300); put(0);                   /* handle, stage, text length, room for the tokens, no stream output */
    uint32_t base = ncs;
    for (uint32_t i = 0; i < words && base + i < cs_cap; i++) cs[base + i] = 0;
    memcpy(&cs[base], text, n);
    ncs += words;
}

static const char vs_text[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: MOV OUT[1], IN[1]\n"
    "  2: END\n";
static const char fs_text[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n"
    "  1: END\n";

int vgl_selftest(int w, int h)
{
    if (!virtio_gpu_3d() || w < 64 || h < 64) return -1;
    enum { TEX = 0x1001, RT = 0x1002, VBO = 0x1003, TS = 256 };
    int fail = 0;
    cs_cap = 4096; ncs = 0;
    cs = (uint32_t *)malloc(cs_cap * 4);
    uint32_t *tex = (uint32_t *)malloc(TS * TS * 4), *vb = (uint32_t *)malloc(64);
    if (!cs || !tex || !vb) { say("no memory", 0); return -1; }

    /* the picture: a gradient with a red square at the top left and a white frame */
    for (int y = 0; y < TS; y++)
        for (int x = 0; x < TS; x++) {
            uint32_t px = 0xff000000u | ((uint32_t)x << 8) | (uint32_t)y;          /* blue grows with y, green with x */
            if (x < 64 && y < 64) px = 0xffff0000u;
            if (x < 4 || y < 4 || x >= TS - 4 || y >= TS - 4) px = 0xffffffffu;
            tex[y * TS + x] = px;
        }
    static const uint32_t quad[16] = {               /* x y u v: a strip */
        F_MHALF, F_MHALF, F_0, F_0,   F_HALF, F_MHALF, F_1, F_0,   F_MHALF, F_HALF, F_0, F_1,   F_HALF, F_HALF, F_1, F_1 };
    memcpy(vb, quad, 64);

    uint32_t cc[24];
    memset(cc, 0, sizeof(cc));
    hdr(cc, VG_CMD_CTX_CREATE, CTX); cc[6] = 3; memcpy(&cc[8], "tOS", 4);
    int r = host(cc, 96);
    if (r) { say("context", r); fail++; }
    r = res_make(TEX, 2, FMT_B8G8R8A8, BIND_SAMPLER_VIEW, TS, TS, tex, TS * TS * 4);
    if (r) { say("texture", r); fail++; }
    r = res_make(RT, 2, FMT_B8G8R8A8, BIND_RENDER_TARGET | BIND_SCANOUT, (uint32_t)w, (uint32_t)h, 0, 0);
    if (r) { say("render target", r); fail++; }
    r = res_make(VBO, 0, FMT_R8_UNORM, BIND_VERTEX_BUFFER, 64, 1, vb, 64);
    if (r) { say("vertex buffer", r); fail++; }
    r = res_upload(TEX, TS, TS, TS * 4);
    if (r) { say("texture upload", r); fail++; }
    r = res_upload(VBO, 64, 1, 0);
    if (r) { say("vertex upload", r); fail++; }

    /* state objects: handles are the program's own numbers */
    enum { H_BLEND = 1, H_DSA, H_RS, H_VS, H_FS, H_VE, H_SV, H_SS, H_SURF };
    cmd0(CC_CREATE_SUB_CTX, 0, 1); put(1);
    cmd0(CC_SET_SUB_CTX, 0, 1); put(1);

    cmd0(CC_CREATE_OBJECT, OB_BLEND, 11); put(H_BLEND); put(0); put(0);
    put(0xfu << 27);                                                    /* colour 0: no blending, all channels written */
    for (int i = 1; i < 8; i++) put(0);

    cmd0(CC_CREATE_OBJECT, OB_DSA, 5); put(H_DSA); put(0); put(0); put(0); put(0);

    cmd0(CC_CREATE_OBJECT, OB_RASTERIZER, 9); put(H_RS);
    put((1u << 1) | (1u << 29) | (1u << 30));                            /* depth clip, half pixel centre, bottom edge rule */
    put(F_1); put(0); put(0); put(F_1); put(0); put(0); put(0);          /* point size, sprites, stipple, line width, offsets */

    shader(H_VS, 0, vs_text);
    shader(H_FS, 1, fs_text);

    cmd0(CC_CREATE_OBJECT, OB_VERTEX_ELEMENTS, 9); put(H_VE);
    put(0); put(0); put(0); put(FMT_R32G32_FLOAT);                      /* position: offset 0 */
    put(8); put(0); put(0); put(FMT_R32G32_FLOAT);                      /* texture coordinates: offset 8 */

    cmd0(CC_CREATE_OBJECT, OB_SAMPLER_VIEW, 6); put(H_SV); put(TEX); put(FMT_B8G8R8A8 | (2u << 24)); put(0); put(0);
    put(0 | (1u << 3) | (2u << 6) | (3u << 9));

    cmd0(CC_CREATE_OBJECT, OB_SAMPLER_STATE, 9); put(H_SS);
    put((2u << 0) | (2u << 3) | (2u << 6) | (1u << 9) | (1u << 13));    /* clamp to the edge, linear */
    put(0); put(0); put(0); put(0); put(0); put(0); put(0);

    cmd0(CC_CREATE_OBJECT, OB_SURFACE, 5); put(H_SURF); put(RT); put(FMT_B8G8R8A8); put(0); put(0);

    r = flush_stream();
    if (r) { say("objects", r); fail++; }

    /* a frame */
    cmd0(CC_SET_FRAMEBUFFER_STATE, 0, 3); put(1); put(0); put(H_SURF);
    cmd0(CC_SET_VIEWPORT_STATE, 0, 7); put(0); put(fbits(w / 2)); put(fbits(h / 2)); put(F_HALF); put(fbits(w / 2)); put(fbits(h / 2)); put(F_HALF);
    cmd0(CC_BIND_OBJECT, OB_BLEND, 1); put(H_BLEND);
    cmd0(CC_BIND_OBJECT, OB_DSA, 1); put(H_DSA);
    cmd0(CC_BIND_OBJECT, OB_RASTERIZER, 1); put(H_RS);
    cmd0(CC_BIND_SHADER, 0, 2); put(H_VS); put(0);
    cmd0(CC_BIND_SHADER, 0, 2); put(H_FS); put(1);
    cmd0(CC_BIND_OBJECT, OB_VERTEX_ELEMENTS, 1); put(H_VE);
    cmd0(CC_SET_VERTEX_BUFFERS, 0, 3); put(16); put(0); put(VBO);
    cmd0(CC_SET_SAMPLER_VIEWS, 0, 3); put(1); put(0); put(H_SV);
    cmd0(CC_BIND_SAMPLER_STATES, 0, 3); put(1); put(0); put(H_SS);
    cmd0(CC_CLEAR, 0, 8); put(4); put(F_0); put(F_QUARTER); put(F_HALF); put(F_1); put(0); put(0); put(0);   /* colour 0: dark blue */
    cmd0(CC_DRAW_VBO, 0, 12); put(0); put(4); put(5); put(0); put(1); put(0); put(0); put(0); put(0); put(0); put(0xffffffffu); put(0);
    r = flush_stream();
    if (r) { say("draw", r); fail++; }

    /* and on the screen */
    memset(cc, 0, sizeof(cc));
    hdr(cc, VG_CMD_SET_SCANOUT, 0);
    cc[6] = 0; cc[7] = 0; cc[8] = (uint32_t)w; cc[9] = (uint32_t)h; cc[10] = 0; cc[11] = RT;
    r = host(cc, 48);
    if (r) { say("scanout", r); fail++; }
    memset(cc, 0, sizeof(cc));
    hdr(cc, VG_CMD_FLUSH, 0);
    cc[6] = 0; cc[7] = 0; cc[8] = (uint32_t)w; cc[9] = (uint32_t)h; cc[10] = RT;
    r = host(cc, 48);
    if (r) { say("flush", r); fail++; }
    say(fail ? "selftest FAILED, steps:" : "selftest all commands accepted", fail);
    return fail ? -1 : 0;
}
