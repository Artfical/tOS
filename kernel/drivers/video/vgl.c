#include "vgl.h"
#include "virtio_gpu.h"
#include "klog.h"
#include "string.h"
#include "memory.h"
#include "paging.h"

/* The commands are those of Mesa's virgl driver (src/gallium/drivers/virgl/virgl_encode.c): a stream of dwords, each command a header
 * (command | object type << 8 | length << 16) and its words, sent inside a SUBMIT_3D to the host's renderer. Shaders go as TGSI text. */

#define VG_CMD_UNREF 0x0102
#define VG_CMD_SET_SCANOUT 0x0103
#define VG_CMD_FLUSH 0x0104
#define VG_CMD_ATTACH 0x0106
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
#define RES_SCREEN 1u                                     /* virtio_gpu.c's 2D screen */
#define RES_RT 0x1001u
#define RES_VBO 0x1002u
#define RES_TEX0 0x1100u
#define NTEX 8

enum { H_BLEND_OPQ = 1, H_BLEND_ALPHA, H_DSA, H_RS, H_VS, H_FS, H_VE, H_SS, H_SURF, H_SV0 = 0x20 };

static uint32_t *cs;                 /* the stream being made */
static uint32_t ncs, cs_cap = 4096;
static int is_open, scan_rt, sw, sh;
static uint32_t *vbo_mem;
static uint8_t *bufs[8];                              /* a buffer a frame is sent from, for each asynchronous slot (8 KB) */
#define BUF_BYTES 8192
static struct { int used; int w, h; uint32_t *mem; } tex[NTEX];

static void put(uint32_t v) { if (ncs < cs_cap) cs[ncs++] = v; }
static void cmd0(uint32_t cmd, uint32_t obj, uint32_t len) { put(cmd | (obj << 8) | (len << 16)); }

/* a fraction as the bits of a float (the kernel keeps clear of floating point): 16.16 fixed point first */
static uint32_t fxf(int32_t fx)
{
    if (fx == 0) return 0;
    uint32_t sign = fx < 0 ? 0x80000000u : 0, m = (uint32_t)(fx < 0 ? -fx : fx);
    int e = 31;
    while (!(m & (1u << e))) e--;
    uint32_t frac = e >= 23 ? (m >> (e - 23)) & 0x7fffff : (m << (23 - e)) & 0x7fffff;
    return sign | ((uint32_t)(e - 16 + 127) << 23) | frac;
}
static uint32_t ratio(int num, int den) { return fxf((int32_t)(((int64_t)num << 16) / den)); }
#define F_0 0u
#define F_1 0x3f800000u
#define F_HALF 0x3f000000u

static int host(void *c, uint32_t len)
{
    uint32_t resp[8];
    memset(resp, 0, sizeof(resp));
    if (virtio_gpu_command(c, len, resp, 24) != 0) return -1;
    return resp[0] >= 0x1100 && resp[0] < 0x1200 ? 0 : (int)resp[0];
}

static void hdr(uint32_t *c, uint32_t type, uint32_t ctx) { memset(c, 0, 24); c[0] = type; c[4] = ctx; }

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

static void res_unref(uint32_t res)
{
    uint32_t c[8];
    memset(c, 0, sizeof(c));
    hdr(c, VG_CMD_UNREF, 0);
    c[6] = res;
    host(c, 32);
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

/* a quad is four corners of the unit square, placed and textured by two constants: where on the screen and which part of the picture */
static const char vs_text[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0..1]\n"
    "DCL TEMP[0..1]\n"
    "IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }\n"
    "  0: MAD TEMP[0].xy, IN[0].xyyy, CONST[0].zwww, CONST[0].xyyy\n"
    "  1: MOV TEMP[0].zw, IMM[0].xyxy\n"
    "  2: MOV OUT[0], TEMP[0]\n"
    "  3: MAD TEMP[1].xy, IN[0].xyyy, CONST[1].zwww, CONST[1].xyyy\n"
    "  4: MOV OUT[1], TEMP[1]\n"
    "  5: END\n";
static const char fs_text[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL CONST[0]\n"
    "DCL TEMP[0]\n"
    "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "  1: MOV OUT[0].xyz, TEMP[0].xyzx\n"
    "  2: MUL OUT[0].w, TEMP[0].wwww, CONST[0].xxxx\n"
    "  3: END\n";

int vgl_ok(void) { return is_open; }

int vgl_open(int w, int h)
{
    if (is_open) return 0;
    if (!virtio_gpu_3d() || w < 64 || h < 64) return -1;
    sw = w; sh = h; scan_rt = 0;
    cs = (uint32_t *)malloc(cs_cap * 4);
    vbo_mem = (uint32_t *)malloc(64);
    if (!cs || !vbo_mem) goto fail;
    for (int i = 1; i < 8; i++) { if (!bufs[i]) bufs[i] = (uint8_t *)malloc(BUF_BYTES); if (!bufs[i]) goto fail; }
    static const uint32_t quad[8] = { F_0, F_0, F_1, F_0, F_0, F_1, F_1, F_1 };     /* a strip: (0,0) (1,0) (0,1) (1,1) */
    memset(vbo_mem, 0, 64);
    memcpy(vbo_mem, quad, 32);

    uint32_t cc[24];
    memset(cc, 0, sizeof(cc));
    hdr(cc, VG_CMD_CTX_CREATE, CTX); cc[6] = 3; memcpy(&cc[8], "tOS", 4);
    if (host(cc, 96)) goto fail;
    if (res_make(RES_RT, 2, FMT_B8G8R8A8, BIND_RENDER_TARGET | BIND_SCANOUT, (uint32_t)w, (uint32_t)h, 0, 0)) goto fail;
    if (res_make(RES_VBO, 0, FMT_R8_UNORM, BIND_VERTEX_BUFFER, 64, 1, vbo_mem, 64)) goto fail;
    {
        uint32_t c[20];                                                       /* the corners go to the host */
        memset(c, 0, sizeof(c));
        hdr(c, VG_CMD_TO_HOST_3D, CTX);
        c[9] = 64; c[10] = 1; c[11] = 1; c[14] = RES_VBO;
        if (host(c, 72)) goto fail;
    }

    ncs = 0;
    cmd0(CC_CREATE_SUB_CTX, 0, 1); put(1);
    cmd0(CC_SET_SUB_CTX, 0, 1); put(1);

    cmd0(CC_CREATE_OBJECT, OB_BLEND, 11); put(H_BLEND_OPQ); put(0); put(0);
    put(0xfu << 27);                                                          /* colour 0: no blending, all channels written */
    for (int i = 1; i < 8; i++) put(0);
    cmd0(CC_CREATE_OBJECT, OB_BLEND, 11); put(H_BLEND_ALPHA); put(0); put(0);
    put(1u | (0u << 1) | (3u << 4) | (19u << 9) | (0u << 14) | (1u << 17) | (19u << 22) | (0xfu << 27));     /* source alpha over, alpha adds up */
    for (int i = 1; i < 8; i++) put(0);

    cmd0(CC_CREATE_OBJECT, OB_DSA, 5); put(H_DSA); put(0); put(0); put(0); put(0);

    cmd0(CC_CREATE_OBJECT, OB_RASTERIZER, 9); put(H_RS);
    put((1u << 1) | (1u << 29) | (1u << 30));                                 /* depth clip, half pixel centre, bottom edge rule */
    put(F_1); put(0); put(0); put(F_1); put(0); put(0); put(0);

    shader(H_VS, 0, vs_text);
    shader(H_FS, 1, fs_text);

    cmd0(CC_CREATE_OBJECT, OB_VERTEX_ELEMENTS, 5); put(H_VE);
    put(0); put(0); put(0); put(FMT_R32G32_FLOAT);

    cmd0(CC_CREATE_OBJECT, OB_SAMPLER_STATE, 9); put(H_SS);
    put((2u << 0) | (2u << 3) | (2u << 6));                                   /* clamp to the edge, nearest: a picture goes over as it is */
    put(0); put(0); put(0); put(0); put(0); put(0); put(0);

    cmd0(CC_CREATE_OBJECT, OB_SURFACE, 5); put(H_SURF); put(RES_RT); put(FMT_B8G8R8A8); put(0); put(0);
    if (flush_stream()) goto fail;
    is_open = 1;
    return 0;
fail:
    klog_write("vgl: the card refused the set-up\n");
    free(cs); cs = 0; free(vbo_mem); vbo_mem = 0;
    return -1;
}

void vgl_close(void)
{
    if (!is_open) return;
    vgl_hide();
    for (int i = 0; i < NTEX; i++) if (tex[i].used) vgl_tex_free(i + 1);
    uint32_t c[8];
    memset(c, 0, sizeof(c));
    hdr(c, VG_CMD_CTX_DESTROY, CTX);
    host(c, 24);
    res_unref(RES_RT); res_unref(RES_VBO);
    free(cs); cs = 0; free(vbo_mem); vbo_mem = 0;
    is_open = 0;
}

int vgl_tex_new(int w, int h, uint32_t **pixels)
{
    if (!is_open || w < 1 || h < 1) return 0;
    int i;
    for (i = 0; i < NTEX && tex[i].used; i++) ;
    if (i == NTEX) return 0;
    uint32_t *mem = (uint32_t *)malloc((size_t)w * h * 4);
    if (!mem) return 0;
    if (res_make(RES_TEX0 + (uint32_t)i, 2, FMT_B8G8R8A8, BIND_SAMPLER_VIEW, (uint32_t)w, (uint32_t)h, mem, (uint32_t)w * (uint32_t)h * 4)) { free(mem); return 0; }
    ncs = 0;
    cmd0(CC_CREATE_OBJECT, OB_SAMPLER_VIEW, 6); put(H_SV0 + (uint32_t)i); put(RES_TEX0 + (uint32_t)i); put(FMT_B8G8R8A8 | (2u << 24)); put(0); put(0);
    put(0 | (1u << 3) | (2u << 6) | (3u << 9));
    if (flush_stream()) { res_unref(RES_TEX0 + (uint32_t)i); free(mem); return 0; }
    tex[i].used = 1; tex[i].w = w; tex[i].h = h; tex[i].mem = mem;
    *pixels = mem;
    return i + 1;
}

int vgl_tex_up(int t, int x, int y, int w, int h)
{
    if (!is_open || t < 1 || t > NTEX || !tex[t - 1].used) return -1;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > tex[t - 1].w) w = tex[t - 1].w - x;
    if (y + h > tex[t - 1].h) h = tex[t - 1].h - y;
    if (w <= 0 || h <= 0) return 0;
    uint32_t c[20];
    memset(c, 0, sizeof(c));
    hdr(c, VG_CMD_TO_HOST_3D, CTX);
    c[6] = (uint32_t)x; c[7] = (uint32_t)y; c[8] = 0; c[9] = (uint32_t)w; c[10] = (uint32_t)h; c[11] = 1;       /* the box */
    uint64_t off = ((uint64_t)y * (uint32_t)tex[t - 1].w + (uint32_t)x) * 4;
    memcpy(&c[12], &off, 8);
    c[14] = RES_TEX0 + (uint32_t)(t - 1); c[15] = 0; c[16] = (uint32_t)tex[t - 1].w * 4; c[17] = 0;
    return host(c, 72);
}

void vgl_tex_free(int t)
{
    if (!is_open || t < 1 || t > NTEX || !tex[t - 1].used) return;
    ncs = 0;
    cmd0(CC_DESTROY_OBJECT, OB_SAMPLER_VIEW, 1); put(H_SV0 + (uint32_t)(t - 1));
    flush_stream();
    res_unref(RES_TEX0 + (uint32_t)(t - 1));
    virtio_gpu_wait_idle();
    free(tex[t - 1].mem);
    memset(&tex[t - 1], 0, sizeof(tex[t - 1]));
}

void vgl_begin(void)
{
    if (!is_open) return;
    ncs = 0;
    cmd0(CC_SET_FRAMEBUFFER_STATE, 0, 3); put(1); put(0); put(H_SURF);
    cmd0(CC_SET_VIEWPORT_STATE, 0, 7); put(0); put(ratio(sw, 2)); put(ratio(sh, 2)); put(F_HALF); put(ratio(sw, 2)); put(ratio(sh, 2)); put(F_HALF);
    cmd0(CC_BIND_OBJECT, OB_DSA, 1); put(H_DSA);
    cmd0(CC_BIND_OBJECT, OB_RASTERIZER, 1); put(H_RS);
    cmd0(CC_BIND_OBJECT, OB_VERTEX_ELEMENTS, 1); put(H_VE);
    cmd0(CC_BIND_SHADER, 0, 2); put(H_VS); put(0);
    cmd0(CC_BIND_SHADER, 0, 2); put(H_FS); put(1);
    cmd0(CC_SET_VERTEX_BUFFERS, 0, 3); put(8); put(0); put(RES_VBO);
    cmd0(CC_BIND_SAMPLER_STATES, 0, 3); put(1); put(0); put(H_SS);
}

void vgl_quad(int t, int dx, int dy, int dw, int dh, int sx, int sy, int sw_, int sh_, int alpha, int blend)
{
    if (!is_open || t < 1 || t > NTEX || !tex[t - 1].used) return;
    int tw = tex[t - 1].w, th = tex[t - 1].h;
    cmd0(CC_SET_SAMPLER_VIEWS, 0, 3); put(1); put(0); put(H_SV0 + (uint32_t)(t - 1));
    cmd0(CC_BIND_OBJECT, OB_BLEND, 1); put(blend ? H_BLEND_ALPHA : H_BLEND_OPQ);
    cmd0(CC_SET_CONSTANT_BUFFER, 0, 10); put(0); put(0);                      /* the vertex shader: where on the screen (x y w h) and which part of the picture */
    put(ratio(2 * dx - sw, sw)); put(ratio(2 * dy - sh, sh)); put(ratio(2 * dw, sw)); put(ratio(2 * dh, sh));
    put(ratio(sx, tw)); put(ratio(sy, th)); put(ratio(sw_, tw)); put(ratio(sh_, th));
    cmd0(CC_SET_CONSTANT_BUFFER, 0, 6); put(1); put(0);                       /* the fragment shader: how opaque */
    put(ratio(alpha, 255)); put(0); put(0); put(0);
    cmd0(CC_DRAW_VBO, 0, 12); put(0); put(4); put(5); put(0); put(1); put(0); put(0); put(0); put(0); put(0); put(0xffffffffu); put(0);
}

int vgl_show(void)
{
    if (!is_open) return -1;
    int r;
    uint32_t cc[16];
    if (scan_rt && ncs * 4 + 32 <= BUF_BYTES) {                       /* the frame goes to the host and is shown without waiting for either */
        int s = virtio_gpu_async_slot();
        if (s >= 1) {
            uint32_t *c = (uint32_t *)bufs[s], bytes = ncs * 4;
            memset(c, 0, 32);
            hdr(c, VG_CMD_SUBMIT_3D, CTX);
            c[6] = bytes;
            memcpy((uint8_t *)c + 32, cs, bytes);
            ncs = 0;
            virtio_gpu_async_send(s, c, 32 + bytes);
            virtio_gpu_flush_resource(RES_RT, 0, 0, sw, sh);
            return 0;
        }
    }
    r = flush_stream();
    if (r) return r;
    if (!scan_rt) {
        memset(cc, 0, sizeof(cc));
        hdr((uint32_t *)cc, VG_CMD_SET_SCANOUT, 0);
        cc[6] = 0; cc[7] = 0; cc[8] = (uint32_t)sw; cc[9] = (uint32_t)sh; cc[10] = 0; cc[11] = RES_RT;
        r = host(cc, 48);
        if (r) return r;
        scan_rt = 1;
    }
    memset(cc, 0, sizeof(cc));
    hdr((uint32_t *)cc, VG_CMD_FLUSH, 0);
    cc[6] = 0; cc[7] = 0; cc[8] = (uint32_t)sw; cc[9] = (uint32_t)sh; cc[10] = RES_RT;
    return host(cc, 48);
}

void vgl_hide(void)
{
    if (!is_open || !scan_rt) return;
    uint32_t cc[16];
    memset(cc, 0, sizeof(cc));
    hdr((uint32_t *)cc, VG_CMD_SET_SCANOUT, 0);
    cc[6] = 0; cc[7] = 0; cc[8] = (uint32_t)sw; cc[9] = (uint32_t)sh; cc[10] = 0; cc[11] = RES_SCREEN;
    host(cc, 48);
    scan_rt = 0;
    virtio_gpu_flush(0, 0, sw, sh);                                           /* the whole 2D screen goes to the host again */
}
