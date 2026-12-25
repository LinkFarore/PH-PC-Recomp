/* The high-resolution 3D picture drawn on the graphics card (OpenGL 3.3).
 *
 * The same polygon list the software renderer draws (gpu3d.c), with the DS's rules:
 * vertex colour and texture combined in 6-bit steps (modulate, decal, toon,
 * highlight), alpha test, translucent blending that replaces where nothing was
 * drawn yet, translucent polygon IDs that never draw twice on a pixel, shadow
 * volumes, w-buffering, depth-equal decals, fog and edge marking. The DS's
 * anti-aliasing is done with multisampling. The finished picture is read back into
 * the same buffers the software renderer fills (g_3d_hd), so the rest of the
 * presentation doesn't change. The software renderer stays as the reference; this
 * one is only used for the high-resolution picture, and anything that goes wrong
 * here (no OpenGL 3.3, a shader the driver won't take) switches back to software.
 *
 * Kept outside the save states (link_order.mk): the graphics card's objects belong
 * to this run.
 *
 * Per pixel the buffers hold:
 *   colour 0  RGB the colour (DS 5-bit / 31), A 1 where anything was drawn
 *   colour 1  R the DS alpha / 31, G 1 = no fog, B the opaque polygon ID / 63,
 *             A 1 = polygon edge (for edge marking)
 *   stencil   bit 7 shadow volume mask, bit 6 last drawn by a translucent polygon,
 *             bits 0-5 that polygon's ID
 */
#ifdef PH_SDL
#include <SDL2/SDL.h>          /* (before rt.h: windows.h and the recompiler's macros don't mix) */
#include <SDL2/SDL_opengl.h>
#endif
#include <math.h>
#include "rt.h"
#include "gpu3d_poly.h"
#include "perf.h"
#include "texfilter.h"

int g_gl3d = 1;
int g_tex_filter;   /* Settings > Display > Texture filter (texfilter.h); off by default */

#ifndef PH_SDL
int gl3d_render(const Poly *const *order, int n, const GlFrame *f) { (void)order; (void)n; (void)f; return 0; }
int gl3d_available(void) { return 0; }
const char *gl3d_info(void) { return "not in this build"; }
int glshow_start(void *w) { (void)w; return 0; }
int glshow_active(void) { return 0; }
const char *glshow_error(void) { return "not in this build"; }
int glshow_hd_compose(int slot, const u32 *lo, int W, int ext, const u8 *mk, const u8 *bl, int *w, int *h, int *scale) {
    (void)slot; (void)lo; (void)W; (void)ext; (void)mk; (void)bl; (void)w; (void)h; (void)scale; return 0;
}
const u32 *glshow_hd_pixels(int *w, int *h) { (void)w; (void)h; return NULL; }
int g_sun_shadows; float g_sun_clip[3], g_sun_reach; int g_sun_game; int g_glow;
int gl3d_fetch(int slot, u16 *out, u8 *out_alpha, int stride, int *w, int *S, int *ext) { (void)slot; (void)out; (void)out_alpha; (void)stride; (void)w; (void)S; (void)ext; return 0; }
int gl3d_fetch_ds(int slot, int x, int y, int w, int h, u32 *out, size_t cap, int *S_out) { (void)slot; (void)x; (void)y; (void)w; (void)h; (void)out; (void)cap; (void)S_out; return 0; }
u64 g_hd_cpu_used;
#else
u64 g_hd_cpu_used;

/* ---- the OpenGL functions (all looked up at run time: nothing to link) ---- */
#define GLFUNCS \
    X(const GLubyte *, GetString, (GLenum)) X(void, GetIntegerv, (GLenum, GLint *)) X(GLenum, GetError, (void)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) X(void, Clear, (GLbitfield)) X(void, ClearStencil, (GLint)) \
    X(void, Enable, (GLenum)) X(void, Disable, (GLenum)) X(void, DepthFunc, (GLenum)) X(void, DepthMask, (GLboolean)) \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, ColorMaski, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, StencilFunc, (GLenum, GLint, GLuint)) X(void, StencilOp, (GLenum, GLenum, GLenum)) X(void, StencilMask, (GLuint)) \
    X(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) X(void, BlendEquation, (GLenum)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) X(void, PixelStorei, (GLenum, GLint)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) X(void, Finish, (void)) \
    X(void, GenTextures, (GLsizei, GLuint *)) X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, BindTexture, (GLenum, GLuint)) X(void, ActiveTexture, (GLenum)) X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexImage2DMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean)) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) X(void, DeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) X(void, DrawBuffers, (GLsizei, const GLenum *)) \
    X(void, ClearBufferfv, (GLenum, GLint, const GLfloat *)) X(void, ClearBufferfi, (GLenum, GLint, GLfloat, GLint)) \
    X(GLuint, CreateShader, (GLenum)) X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) X(void, LinkProgram, (GLuint)) X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) X(void, UseProgram, (GLuint)) \
    X(void, DeleteShader, (GLuint)) X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
    X(void, Uniform1i, (GLint, GLint)) X(void, Uniform2i, (GLint, GLint, GLint)) X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, Uniform4i, (GLint, GLint, GLint, GLint, GLint)) X(void, Uniform1iv, (GLint, GLsizei, const GLint *)) \
    X(void, Uniform3fv, (GLint, GLsizei, const GLfloat *)) X(void, Uniform4fv, (GLint, GLsizei, const GLfloat *)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) X(void, BindVertexArray, (GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) X(void, ReadBuffer, (GLenum)) \
    X(void, PolygonOffset, (GLfloat, GLfloat))
#define X(ret, name, args) static ret (APIENTRY *q##name) args;
GLFUNCS
#undef X

static SDL_Window *g_win;
static SDL_GLContext g_ctx;
static SDL_Window *g_swin;         /* the game window and its context, when the window is drawn */
static SDL_GLContext g_sctx;       /* with OpenGL too (glshow_start): the 3D is then drawn there */
static int g_funcs_ok;
static int g_state = -1;           /* -1 not tried, 0 failed, 1 working */
static char g_info[160] = "not started yet";
int gl3d_available(void) { return g_state; }
const char *gl3d_info(void) { return g_info; }

static void fail(const char *why) {
    snprintf(g_info, sizeof g_info, "%s", why);
    fprintf(stderr, "[gl3d] %s: the high-resolution 3D is drawn in software\n", why);
    g_state = 0;
}

/* ---------------------------------------------------------------- shaders */
static const char *k_poly_vs =
    "#version 330 core\n"
    "layout(location=0) in vec4 a_pos;\n"     /* screen x, y (DS pixels), depth, w */
    "layout(location=1) in vec3 a_col;\n"
    "layout(location=2) in vec2 a_st;\n"
    "layout(location=3) in vec3 a_pp;\n"     /* the vertex before the divide (clip x, y, w): the sun's shadows are worked out there */
    "uniform vec2 u_size;\n"
    "uniform int u_light; uniform vec4 u_lm[3];\n"   /* the sun's view (the shadow map's pass) */
    "out vec3 v_col; out vec2 v_st; noperspective out float v_z; out vec3 v_pp;\n"
    "void main() {\n"
    "  float w = max(a_pos.w, 1.0);\n"
    "  v_col = a_col; v_st = a_st; v_z = a_pos.z; v_pp = a_pp;\n"
    "  if (u_light != 0) { vec4 p = vec4(a_pp, 1.0); gl_Position = vec4(dot(u_lm[0], p), dot(u_lm[1], p), dot(u_lm[2], p), 1.0); return; }\n"
    "  gl_Position = vec4((a_pos.x / u_size.x * 2.0 - 1.0) * w, (a_pos.y / u_size.y * 2.0 - 1.0) * w, 0.0, w);\n"
    "}\n";

static const char *k_poly_fs =
    "#version 330 core\n"
    "in vec3 v_col; in vec2 v_st; noperspective in float v_z; in vec3 v_pp;\n"
    "layout(location=0) out vec4 o0;\n"
    "layout(location=1) out vec4 o1;\n"
    "layout(location=2) out vec4 o2;\n"   /* light that glows (the glow pass): see-through polygons' bright colours */
    "uniform float u_glowlo, u_glowon;\n"
    "uniform usampler2D u_tex;\n"
    "uniform int u_pass;\n"     /* 0 opaque, 1 blend, 2 fill empty, 3 attributes, 4 stencil only, 5 replace */
    "uniform int u_mode, u_alpha, u_polyid, u_fmt, u_wrap, u_disp, u_aref, u_wbuf, u_zbias, u_nofog, u_S, u_nedge;\n"
    "uniform ivec2 u_tsize, u_rsize;\n"
    "uniform int u_smooth, u_hard;\n"
    "uniform ivec4 u_strect;\n"   /* the polygon's own texels (1/16 texel), when they lie within one tile of the texture */   /* the DS texture's size; the picture's (a replacement's) */
    "uniform int u_toon[32];\n"
    "uniform vec3 u_edge[10];\n"
    "uniform vec2 u_yr;\n"
    "uniform int u_sun; uniform vec4 u_lm[3]; uniform sampler2DShadow u_smap; uniform float u_sdark, u_stex, u_sbias, u_sreach;\n"
    "float sunlit() {\n"   /* how much of the sun reaches this point: 5 x 5 looks around it in the shadow map (soft edges) */
    "  if (u_sreach > 0.0 && v_pp.z > u_sreach) return 1.0;\n"
    "  vec4 p = vec4(v_pp, 1.0);\n"
    "  vec3 l = vec3(dot(u_lm[0], p), dot(u_lm[1], p), dot(u_lm[2], p)) * 0.5 + 0.5;\n"
    "  if (any(lessThan(l, vec3(0.0))) || any(greaterThan(l, vec3(1.0)))) return 1.0;\n"
    "  float s = 0.0;\n"
    "  for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) s += texture(u_smap, vec3(l.xy + vec2(i, j) * u_stex, l.z - u_sbias));\n"
    "  return s / 25.0;\n"
    "}\n"
    "int wrap(int c, int n, bool rep, bool mir) {\n"
    "  if (!rep) return clamp(c, 0, n - 1);\n"
    "  int m = mir ? 2 * n : n;\n"
    "  c = c - m * int(floor(float(c) / float(m)));\n"
    "  if (mir && c >= n) c = 2 * n - 1 - c;\n"
    "  return c;\n"
    "}\n"
    "int six(int c) { return c * 2 + (c > 0 ? 1 : 0); }\n"
    "void main() {\n"
    "  int vr = clamp(int(v_col.r + 0.5), 0, 31), vg = clamp(int(v_col.g + 0.5), 0, 31), vb = clamp(int(v_col.b + 0.5), 0, 31);\n"
    "  int r6 = six(vr), g6 = six(vg), b6 = six(vb), ca = u_alpha;\n"
    "  if (u_mode == 2) {\n"
    "    int t = u_toon[vr];\n"
    "    if ((u_disp & 2) != 0) { g6 = r6; b6 = r6; }\n"
    "    else { r6 = six(t & 31); g6 = six((t >> 5) & 31); b6 = six((t >> 10) & 31); }\n"
    "  }\n"
    "  if (u_fmt != 0) {\n"
    "    vec4 tx;\n"   /* the texel, 0..31 each */
    "    ivec2 R = u_rsize.x > 0 ? u_rsize : u_tsize;\n"   /* (an enlarged picture is sampled at its own size) */
    "    bool rx = (u_wrap & 1) != 0, ry = (u_wrap & 2) != 0, mx = (u_wrap & 4) != 0, my = (u_wrap & 8) != 0;\n"
    "    if (u_smooth != 0) {\n"   /* texture filter: the four nearest texels blended; see-through ones lend no colour */
    "      vec2 q = v_st / 16.0 * vec2(R) / vec2(u_tsize) - 0.5;\n"
    "      if (u_strect.z >= u_strect.x) {\n"   /* (no blending in texels the polygon doesn't use: a texture holding several parts) */
    "        vec2 k = vec2(R) / vec2(u_tsize) / 16.0, lo = vec2(u_strect.xy) * k, hi = vec2(u_strect.zw) * k;\n"
    "        q = clamp(q, lo, max(lo, hi - 1.0));\n"
    "      }\n"
    "      ivec2 i0 = ivec2(floor(q)); vec2 fr = q - floor(q);\n"
    "      int x0 = wrap(i0.x, R.x, rx, mx), x1 = wrap(i0.x + 1, R.x, rx, mx), y0 = wrap(i0.y, R.y, ry, my), y1 = wrap(i0.y + 1, R.y, ry, my);\n"
    "      vec4 a = vec4(texelFetch(u_tex, ivec2(x0, y0), 0)), b = vec4(texelFetch(u_tex, ivec2(x1, y0), 0));\n"
    "      vec4 c = vec4(texelFetch(u_tex, ivec2(x0, y1), 0)), d = vec4(texelFetch(u_tex, ivec2(x1, y1), 0));\n"
    "      vec4 w = vec4((1.0 - fr.x) * (1.0 - fr.y), fr.x * (1.0 - fr.y), (1.0 - fr.x) * fr.y, fr.x * fr.y);\n"
    "      vec4 v = w * vec4(a.a > 0.0, b.a > 0.0, c.a > 0.0, d.a > 0.0);\n"
    "      float sv = v.x + v.y + v.z + v.w;\n"
    "      tx.rgb = sv > 0.0 ? (a.rgb * v.x + b.rgb * v.y + c.rgb * v.z + d.rgb * v.w) / sv : a.rgb;\n"
    "      tx.a = a.a * w.x + b.a * w.y + c.a * w.z + d.a * w.w;\n"
    "      if (u_hard != 0) tx.a = tx.a >= 15.5 ? 31.0 : 0.0;\n"   /* (on / off transparency stays on / off) */
    "    } else {\n"
    "      int x, y;\n"
    "      if (u_rsize.x > 0) {\n"
    "        x = int(floor(v_st.x * float(R.x) / (16.0 * float(u_tsize.x))));\n"
    "        y = int(floor(v_st.y * float(R.y) / (16.0 * float(u_tsize.y))));\n"
    "      } else { x = int(v_st.x) >> 4; y = int(v_st.y) >> 4; }\n"
    "      tx = vec4(texelFetch(u_tex, ivec2(wrap(x, R.x, rx, mx), wrap(y, R.y, ry, my)), 0));\n"
    "    }\n"
    "    int ta = int(tx.a + 0.5), tr6 = six(int(tx.r + 0.5)), tg6 = six(int(tx.g + 0.5)), tb6 = six(int(tx.b + 0.5));\n"
    "    if (u_mode == 1) {\n"
    "      if (ta == 31) { r6 = tr6; g6 = tg6; b6 = tb6; }\n"
    "      else if (ta > 0) { r6 = (tr6 * ta + r6 * (31 - ta)) >> 5; g6 = (tg6 * ta + g6 * (31 - ta)) >> 5; b6 = (tb6 * ta + b6 * (31 - ta)) >> 5; }\n"
    "    } else {\n"
    "      r6 = ((tr6 + 1) * (r6 + 1) - 1) >> 6; g6 = ((tg6 + 1) * (g6 + 1) - 1) >> 6; b6 = ((tb6 + 1) * (b6 + 1) - 1) >> 6;\n"
    "      ca = ((ta + 1) * (u_alpha + 1) - 1) >> 5;\n"
    "    }\n"
    "  }\n"
    "  if (u_mode == 2 && (u_disp & 2) != 0) {\n"
    "    int t = u_toon[vr];\n"
    "    r6 = min(r6 + (t & 31) * 2, 63); g6 = min(g6 + ((t >> 5) & 31) * 2, 63); b6 = min(b6 + ((t >> 10) & 31) * 2, 63);\n"
    "  }\n"
    "  if (u_pass == 6) { if (ca < 16) discard; gl_FragDepth = gl_FragCoord.z; return; }\n"   /* (the shadow map: what blocks the sun) */
    "  if (u_pass != 4) {\n"
    "    if (ca == 0) discard;\n"
    "    if ((u_disp & 4) != 0 && ca <= u_aref) discard;\n"
    "    if (u_pass == 0 ? ca < 31 : ca == 31) discard;\n"
    "  }\n"
    "  float dz = u_wbuf != 0 ? 1.0 / gl_FragCoord.w : v_z;\n"
    "  int iz = clamp(int(max(dz, 0.0)) + u_zbias, 0, 0xFFFFFF);\n"
    "  gl_FragDepth = float(iz) / 16777216.0;\n"
    "  vec3 c = vec3(float(r6 >> 1), float(g6 >> 1), float(b6 >> 1)) / 31.0;\n"
    "  if (u_sun != 0 && u_pass != 3 && u_pass != 4) c *= mix(u_sdark, 1.0, sunlit());\n"
    "  float edge = 0.0;\n"
    "  vec2 p = gl_FragCoord.xy / float(u_S);\n"
    "  if (p.y < u_yr.x + 1.0 || p.y >= u_yr.y - 1.0) edge = 1.0;\n"
    "  for (int k = 0; k < u_nedge; k++) if (dot(u_edge[k], vec3(p, 1.0)) < 1.0) edge = 1.0;\n"
    "  o2 = vec4(0.0);\n"
    "  if (u_pass == 3) {\n"   /* (glow: how bright the light is, past a threshold, times how much of it shows) */
    "    float lum = max(max(c.r, c.g), c.b) * 0.6 + dot(c, vec3(0.3, 0.5, 0.2)) * 0.4;\n"
    "    o2 = vec4(c * smoothstep(u_glowlo, 1.0, lum) * pow(float(ca) / 31.0, 2.0) * u_glowon, 1.0);\n"
    "  }\n"
    "  if (u_pass == 0) { o0 = vec4(c, 1.0); o1 = vec4(1.0, float(u_nofog), float(u_polyid) / 63.0, edge); }\n"
    "  else if (u_pass == 1) { float k = float(ca + 1) / 32.0; o0 = vec4(c * k, k); o1 = vec4(0.0); }\n"
    "  else if (u_pass == 3) { o0 = vec4(0.0); o1 = vec4(float(ca) / 31.0, float(u_nofog), 0.0, float(u_polyid) / 255.0); }\n"   /* (alpha: a translucent polygon's ID, under 0.5; an opaque pixel's edge flag is 1 and stays: the larger is kept) */
    "  else { o0 = vec4(c, 1.0); o1 = vec4(0.0); }\n"
    "}\n";

static const char *k_post_vs =
    "#version 330 core\n"
    "void main() { vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

/* edge marking, fog, the samples averaged; out: RGB555 | 0x8000 (low, high byte), alpha */
static const char *k_post_fs =
    "#version 330 core\n"
    "uniform sampler2DMS u_c0, u_c1, u_z;\n"
    "uniform int u_ns, u_S, u_disp, u_cid, u_fogshift, u_fogofs;\n"
    "uniform ivec2 u_dim;\n"
    "uniform vec3 u_edgec[8];\n"
    "uniform int u_fogd[32];\n"
    "uniform vec4 u_fogc;\n"
    "out vec4 o;\n"
    "vec4 fog(vec4 ca, float z) {\n"   /* ca: rgb, alpha 0..31 */
    "  int dz = int(z * 16777216.0) >> 9, rel = dz - u_fogofs, step = max(0x400 >> u_fogshift, 1), d;\n"
    "  if (rel < 0) d = u_fogd[0];\n"
    "  else { int i = rel / step; d = i >= 31 ? u_fogd[31] : u_fogd[i] + (u_fogd[i + 1] - u_fogd[i]) * (rel % step) / step; }\n"
    "  if (d >= 127) d = 128;\n"
    "  float f = float(d);\n"
    "  if ((u_disp & 0x40) == 0) ca.rgb = floor((u_fogc.rgb * f + ca.rgb * (128.0 - f)) / 128.0);\n"
    "  ca.a = floor((u_fogc.a * f + ca.a * (128.0 - f)) / 128.0);\n"
    "  return ca;\n"
    "}\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  int ns = (u_disp & 0x10) != 0 ? u_ns : 1;\n"
    "  vec3 acc = vec3(0.0); float wn = 0.0, asum = 0.0;\n"
    "  for (int i = 0; i < ns; i++) {\n"
    "    vec4 c0 = texelFetch(u_c0, p, i), c1 = texelFetch(u_c1, p, i);\n"
    "    float z = texelFetch(u_z, p, i).r;\n"
    "    vec4 c = vec4(floor(c0.rgb * 31.0 + 0.5), floor(c1.r * 31.0 + 0.5));\n"
    "    bool e = false; vec4 nc = vec4(0.0);\n"
    "    if ((u_disp & 0x20) != 0 && c1.a > 0.5) {\n"
    "      int id = int(c1.b * 63.0 + 0.5);\n"
    "      for (int k = 0; k < 4 && !e; k++) {\n"
    "        ivec2 q = p + (k == 0 ? ivec2(-u_S, 0) : k == 1 ? ivec2(u_S, 0) : k == 2 ? ivec2(0, -u_S) : ivec2(0, u_S));\n"
    "        if (q.x < 0 || q.y < 0 || q.x >= u_dim.x || q.y >= u_dim.y) { if (id != u_cid) e = true; continue; }\n"
    "        vec4 n1 = texelFetch(u_c1, q, i);\n"
    "        if (int(n1.b * 63.0 + 0.5) != id && z < texelFetch(u_z, q, i).r) {\n"
    "          e = true; nc = vec4(floor(texelFetch(u_c0, q, i).rgb * 31.0 + 0.5), floor(n1.r * 31.0 + 0.5));\n"
    "        }\n"
    "      }\n"
    "      if (e) c.rgb = u_edgec[id >> 3];\n"
    "    }\n"
    "    if ((u_disp & 0x80) != 0 && c1.g < 0.5) c = fog(c, z);\n"
    "    if (e && (u_disp & 0x10) != 0) {\n"   /* the DS: an edge-marked pixel is half covered */
    "      if (nc.a > 0.0) c.rgb = floor((c.rgb * 17.0 + nc.rgb * 15.0) / 32.0);\n"
    "      c.a = floor((c.a * 17.0 + nc.a * 15.0) / 32.0);\n"
    "    }\n"
    "    if (c.a > 0.0) { acc += c.rgb; wn += 1.0; }\n"
    "    asum += c.a;\n"
    "  }\n"
    "  int a = int(asum / float(ns) + 0.5);\n"
    "  ivec3 ci = wn > 0.0 ? clamp(ivec3(acc / wn + 0.5), 0, 31) : ivec3(0);\n"
    "  int v = a > 0 ? (ci.r | ci.g << 5 | ci.b << 10 | 0x8000) : 0;\n"
    "  vec4 k1 = texelFetch(u_c1, p, 0);\n"   /* (alpha: whose pixel this is, for cut-outs: the translucent polygon's ID over it, else the opaque one's) */
    "  int tid = k1.a < 0.5 ? int(k1.a * 255.0 + 0.5) : 0;\n"
    "  o = vec4(float(v & 255), float(v >> 8), float(a), float(tid != 0 ? tid : int(k1.b * 63.0 + 0.5))) / 255.0;\n"
    "}\n";

static GLuint g_prog, g_post, g_vao, g_vbo;
enum { VTXF = 12 };   /* floats a vertex: screen x y depth w, colour, s t, clip x y w */
static struct { GLint size, pass, mode, alpha, polyid, fmt, wrap, disp, aref, wbuf, zbias, nofog, S, nedge, tsize, rsize, toon, edge, yr, tex, smooth, hard, strect, light, lm, sun, smap, sdark, stex, sbias, sreach, glowlo, glowon; } U;
static struct { GLint c0, c1, z, ns, S, disp, cid, fogshift, fogofs, dim, edgec, fogd, fogc; } P;

static GLuint compile(GLenum kind, const char *src) {
    GLuint s = qCreateShader(kind);
    qShaderSource(s, 1, &src, NULL);
    qCompileShader(s);
    GLint ok = 0; qGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; qGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "[gl3d] shader: %s\n", log); return 0; }
    return s;
}
static GLuint link(const char *vs, const char *fs) {
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    GLuint p = qCreateProgram();
    qAttachShader(p, v); qAttachShader(p, f); qLinkProgram(p);
    qDeleteShader(v); qDeleteShader(f);
    GLint ok = 0; qGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; qGetProgramInfoLog(p, sizeof log, NULL, log); fprintf(stderr, "[gl3d] link: %s\n", log); return 0; }
    return p;
}

static const char *g_missing;
static int load_funcs(void) {
    if (g_funcs_ok) return 1;
#define X(ret, name, args) q##name = (ret (APIENTRY *) args)SDL_GL_GetProcAddress("gl" #name); if (!q##name) { g_missing = "gl" #name; return 0; }
    GLFUNCS
#undef X
    g_funcs_ok = 1;
    return 1;
}
static int init(void) {
    if (!SDL_WasInit(SDL_INIT_VIDEO) && SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) { fail("no video"); return 0; }
    if (g_sctx) {   /* the game window's context */
        g_win = g_swin; g_ctx = g_sctx;
        SDL_GL_MakeCurrent(g_win, g_ctx);
        goto have_context;
    }
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 0);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    SDL_GLContext before = SDL_GL_GetCurrentContext(); SDL_Window *bwin = SDL_GL_GetCurrentWindow();
    g_win = SDL_CreateWindow("ph-gl3d", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (g_win) g_ctx = SDL_GL_CreateContext(g_win);
    SDL_GL_ResetAttributes();
    if (!g_win || !g_ctx) {
        char why[128]; snprintf(why, sizeof why, "no OpenGL 3.3 (%s)", SDL_GetError()); fail(why);
        if (g_win) SDL_DestroyWindow(g_win);
        g_win = NULL;
        if (before) SDL_GL_MakeCurrent(bwin, before);
        return 0;
    }
have_context:
    if (!load_funcs()) { char why[96]; snprintf(why, sizeof why, "OpenGL is missing %s", g_missing); fail(why); return 0; }
    g_prog = link(k_poly_vs, k_poly_fs);
    g_post = link(k_post_vs, k_post_fs);
    if (!g_prog || !g_post) { fail("the shaders didn't compile"); return 0; }
#define L(f) U.f = qGetUniformLocation(g_prog, "u_" #f);
    L(size) L(pass) L(mode) L(alpha) L(polyid) L(fmt) L(wrap) L(disp) L(aref) L(wbuf) L(zbias) L(nofog) L(S) L(nedge)
    L(tsize) L(rsize) L(toon) L(edge) L(yr) L(tex) L(smooth) L(hard) L(strect) L(light) L(lm) L(sun) L(smap) L(sdark) L(stex) L(sbias) L(sreach) L(glowlo) L(glowon)
#undef L
#define L(f) P.f = qGetUniformLocation(g_post, "u_" #f);
    L(c0) L(c1) L(z) L(ns) L(S) L(disp) L(cid) L(fogshift) L(fogofs) L(dim) L(edgec) L(fogd) L(fogc)
#undef L
    qGenVertexArrays(1, &g_vao); qBindVertexArray(g_vao);
    qGenBuffers(1, &g_vbo); qBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    qVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)0);
    qVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)(4 * 4));
    qVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)(7 * 4));
    qVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)(9 * 4));
    qEnableVertexAttribArray(0); qEnableVertexAttribArray(1); qEnableVertexAttribArray(2); qEnableVertexAttribArray(3);
    snprintf(g_info, sizeof g_info, "%s", (const char *)qGetString(GL_RENDERER));
    fprintf(stderr, "[gl3d] %s, OpenGL %s\n", g_info, (const char *)qGetString(GL_VERSION));
    g_state = 1;
    return 1;
}

/* ---------------------------------------------------------------- targets */
static GLuint g_fbo, g_t0, g_t1, g_tz, g_t2, g_ofbo[3], g_otex[3];   /* (g_t2: light that glows) */   /* output pictures: front, back, and an in-between one (frame interpolation) */
static int g_tw, g_th, g_ns;
static struct { int w, h, S, ext; u64 frame; } g_opic[3];   /* what each output picture holds */
static int targets(int w, int h, int S) {
    int ns = S <= 2 ? 4 : S <= 4 ? 2 : 1;   /* (the DS's anti-aliasing; fewer samples where pixels are small) */
    GLint maxs = 1; qGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &maxs);
    GLint maxd = 1; qGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &maxd);
    if (ns > maxs) ns = maxs;
    if (ns > maxd) ns = maxd;
    if (ns < 1) ns = 1;
    if (w == g_tw && h == g_th && ns == g_ns) return 1;
    if (g_fbo) { qDeleteFramebuffers(1, &g_fbo); qDeleteFramebuffers(3, g_ofbo); GLuint t[7] = {g_t0, g_t1, g_tz, g_otex[0], g_otex[1], g_otex[2], g_t2}; qDeleteTextures(7, t); }
    memset(g_opic, 0, sizeof g_opic);
    qGenFramebuffers(1, &g_fbo); qBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    GLuint *tex[4] = {&g_t0, &g_t1, &g_tz, &g_t2};
    GLenum fmt[4] = {GL_RGBA8, GL_RGBA8, GL_DEPTH32F_STENCIL8, GL_RGBA8}, at[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_DEPTH_STENCIL_ATTACHMENT, GL_COLOR_ATTACHMENT2};
    for (int i = 0; i < 4; i++) {
        qGenTextures(1, tex[i]);
        qBindTexture(GL_TEXTURE_2D_MULTISAMPLE, *tex[i]);
        qTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, ns, fmt[i], w, h, GL_TRUE);
        qFramebufferTexture2D(GL_FRAMEBUFFER, at[i], GL_TEXTURE_2D_MULTISAMPLE, *tex[i], 0);
    }
    GLenum bufs[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    qDrawBuffers(3, bufs);
    if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fail("the graphics card won't draw into the picture buffers"); return 0; }
    qGenFramebuffers(3, g_ofbo); qGenTextures(3, g_otex);
    for (int i = 0; i < 3; i++) {
        qBindFramebuffer(GL_FRAMEBUFFER, g_ofbo[i]);
        qBindTexture(GL_TEXTURE_2D, g_otex[i]);
        qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        qFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_otex[i], 0);
        if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fail("the graphics card won't draw into the output picture"); return 0; }
    }
    g_tw = w; g_th = h; g_ns = ns;
    return 1;
}

/* ---------------------------------------------------------------- textures
 * Each texture is decoded once (the DS's own decoder, gpu3d.c) and kept on the card,
 * found again by what it looks like (its hash), so a texture that changes in VRAM is
 * decoded again and one that moves isn't. */
enum { NCACHE = 4096, NMEMO = 1024 };
typedef struct { u64 hash; GLuint id; int w, h; u64 used; u8 big; } CTex;   /* big: enlarged (a pack's picture or a filter): sampled by its own size */
static CTex g_cache[NCACHE];
static int g_ncached;
static struct { u32 key, pltt; u64 frame; const TexRepl *repl; CTex *t; } g_memo[NMEMO];
static u8 *g_dec;
static size_t g_decsz;

static CTex *cache_find(u64 h) {
    for (u32 i = (u32)h & (NCACHE - 1), n = 0; n < NCACHE; i = (i + 1) & (NCACHE - 1), n++) {
        if (!g_cache[i].id) return &g_cache[i];
        if (g_cache[i].hash == h) return &g_cache[i];
    }
    return NULL;
}
static void cache_evict(void) {   /* the ones not used for a minute */
    CTex keep[NCACHE]; int n = 0;
    for (int i = 0; i < NCACHE; i++) {
        if (!g_cache[i].id) continue;
        if (g_frames - g_cache[i].used > 3600) qDeleteTextures(1, &g_cache[i].id);
        else keep[n++] = g_cache[i];
    }
    memset(g_cache, 0, sizeof g_cache); g_ncached = 0;
    for (int i = 0; i < n; i++) { CTex *c = cache_find(keep[i].hash); *c = keep[i]; g_ncached++; }
    memset(g_memo, 0, sizeof g_memo);
}
static int g_uploads, g_draws;
static double g_tf_ms; static int g_tf_n;   /* time spent enlarging textures (PH_HDPROF) */
double g_tf_frame_ms;   /* ... and since gpu3d.c last looked (the speed check leaves it out) */
/* Textures that keep changing (animated ones: water, fire, flashing; the game rewrites the same
 * place in VRAM): a filter enlarges each new picture on the processor, many times a second,
 * which stutters. A place whose picture changed twice within two seconds is left unfiltered. */
static struct { u32 key, pltt; u64 h, at; u8 n; } g_place[1024];
static int changing(u32 key, u32 pltt, u64 h) {
    u32 i = ((key * 2654435761u) ^ (pltt * 2246822519u)) >> 22;
    if (g_place[i].key != key || g_place[i].pltt != pltt) {
        g_place[i].key = key; g_place[i].pltt = pltt; g_place[i].h = h; g_place[i].at = g_frames; g_place[i].n = 0;
        return 0;
    }
    if (g_place[i].h != h) {
        g_place[i].n = g_frames - g_place[i].at < 120 ? (g_place[i].n < 255 ? g_place[i].n + 1 : 255) : 1;
        g_place[i].h = h; g_place[i].at = g_frames;
    }
    return g_place[i].n >= 2;
}
/* debug: PH_TFDUMP=DIR writes each texture before and after its filter (KEY_PLTT_in / _out.png) */
static void tf_dump(const u8 *d, int w, int h, u32 key, u32 pltt, const char *what) {
    static const char *dir = (const char *)1;
    if (dir == (const char *)1) dir = getenv("PH_TFDUMP");
    if (!dir) return;
    int write_png_alpha(const char *path, const u32 *argb, int w, int h);
    u32 *px = malloc((size_t)w * h * 4); char fn[512];
    if (!px) return;
    for (int i = 0; i < w * h; i++)
        px[i] = ((u32)(d[i * 4 + 3] * 255 / 31) << 24) | ((u32)(d[i * 4] * 255 / 31) << 16) | ((u32)(d[i * 4 + 1] * 255 / 31) << 8) | (u32)(d[i * 4 + 2] * 255 / 31);
    snprintf(fn, sizeof fn, "%s/%08x_%05x_%s.png", dir, key, pltt, what);
    write_png_alpha(fn, px, w, h);
    free(px);
}
/* HD textures done in the background (texfilter.c) replace the plain ones they were made for */
static int hd_async(void) { static int e = -1; if (e < 0) { const char *v = getenv("PH_TFSYNC"); e = !(v && atoi(v)); } return e; }   /* (PH_TFSYNC=1: at once, for tests) */
static void hd_collect(void) {
    u64 tag; u8 *out; int ow, oh;
    double t0 = host_seconds();
    while (host_seconds() - t0 < 0.004 && texfilter_collect(&tag, &out, &ow, &oh)) {   /* (a few ms of uploads a frame) */
        CTex *c = NULL;
        for (u32 i = (u32)tag & (NCACHE - 1), n = 0; n < NCACHE; i = (i + 1) & (NCACHE - 1), n++) {
            if (!g_cache[i].id) break;
            if (g_cache[i].hash == tag) { c = &g_cache[i]; break; }
        }
        if (c && !c->big) {   /* (still cached: not dropped as unused meanwhile) */
            qActiveTexture(GL_TEXTURE0);
            qBindTexture(GL_TEXTURE_2D, c->id);
            qPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, ow, oh, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, out);
            c->w = ow; c->h = oh; c->big = 1; g_uploads++;
        }
        free(out);
    }
}
static CTex *texture(const Poly *p, const GlFrame *f) {
    u32 key = p->tex & 0x3FF0FFFFu, k = ((key * 2654435761u) ^ (p->pltt * 40503u)) & (NMEMO - 1);
    u32 mkey = p->tex & 0x3FFFFFFFu;   /* (the memo also tells the repeat modes apart: the HD filter's edges differ) */
    if (g_memo[k].frame == g_frames + 1 && g_memo[k].key == mkey && g_memo[k].pltt == p->pltt && g_memo[k].repl == p->repl) return g_memo[k].t;
    int tf = p->repl ? 0 : texfilter_scale(g_tex_filter) > 1 ? g_tex_filter : 0;   /* (a pack's picture is used as it is) */
    u64 h0 = f->hash(p);
    if (tf && changing(key, p->pltt, h0)) tf = 0;   /* (one that keeps changing isn't enlarged: smooth sampling instead) */
    int wrap = ((p->tex >> 16) & 1 ? TEXHD_WRAP_X : 0) | ((p->tex >> 17) & 1 ? TEXHD_WRAP_Y : 0)
             | ((p->tex >> 18) & 1 ? TEXHD_MIRROR_X : 0) | ((p->tex >> 19) & 1 ? TEXHD_MIRROR_Y : 0);   /* (how it repeats: the HD filter's edges) */
    if (tf != TF_HD4 && tf != TF_HD6) wrap = 0;
    u64 h = h0 ^ (p->repl ? 0x9E3779B97F4A7C15ull : 0) ^ ((u64)tf * 0xC2B2AE3D27D4EB4Full) ^ ((u64)wrap * 0x165667B19E3779F9ull);
    if (g_ncached > NCACHE * 3 / 4) cache_evict();
    CTex *c = cache_find(h);
    if (!c) return NULL;
    if (!c->id) {
        int w = 8 << ((p->tex >> 20) & 7), hh = 8 << ((p->tex >> 23) & 7);
        if (p->repl) { w = p->repl->w; hh = p->repl->h; }
        size_t need = (size_t)w * hh * 4;
        if (need > g_decsz) { free(g_dec); g_dec = malloc(need); g_decsz = g_dec ? need : 0; if (!g_dec) return NULL; }
        u8 *d = g_dec;
        if (p->repl) {
            const u8 *q = (const u8 *)p->repl->rgba;
            for (size_t i = 0; i < (size_t)w * hh; i++) { d[i * 4] = q[i * 4] >> 3; d[i * 4 + 1] = q[i * 4 + 1] >> 3; d[i * 4 + 2] = q[i * 4 + 2] >> 3; d[i * 4 + 3] = q[i * 4 + 3] >> 3; }
        } else {
            Poly tmp = *p; tmp.tex &= ~(0xFu << 16);   /* (no repeat: every texel as it is) */
            for (int y = 0; y < hh; y++)
                for (int x = 0; x < w; x++) {
                    int a; u16 cc = f->sample(&tmp, x << 4, y << 4, &a);
                    u8 *o = &d[(y * w + x) * 4];
                    o[0] = cc & 31; o[1] = (cc >> 5) & 31; o[2] = (cc >> 10) & 31; o[3] = (u8)a;
                }
        }
        c->big = p->repl != NULL;
        if (tf && hd_async() && (tf == TF_HD4 || tf == TF_HD6)) {   /* the HD filters run in the background: */
            int fmt = (p->tex >> 26) & 7;                                 /* the plain texture now, the HD one when ready */
            texfilter_async(tf, d, w, hh, fmt != 1 && fmt != 6, wrap, h);
            tf = 0;
        }
        if (tf) {   /* enlarged by the chosen filter (texfilter.c) */
            int fmt = (p->tex >> 26) & 7, ow, oh; u8 *big;
            double t0 = host_seconds();
            tf_dump(d, w, hh, key, p->pltt, "in");
            if (texfilter_run(tf, d, w, hh, fmt != 1 && fmt != 6, wrap, &big, &ow, &oh)) { d = big; w = ow; hh = oh; c->big = 1; tf_dump(d, w, hh, key, p->pltt, "out"); }
            { double d = (host_seconds() - t0) * 1e3; g_tf_ms += d; g_tf_frame_ms += d; } g_tf_n++;
        }
        qGenTextures(1, &c->id);
        qBindTexture(GL_TEXTURE_2D, c->id);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        qPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, w, hh, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, d);
        c->hash = h; c->w = w; c->h = hh;
        g_ncached++; g_uploads++;
    }
    c->used = g_frames;
    g_memo[k].key = mkey; g_memo[k].pltt = p->pltt; g_memo[k].frame = g_frames + 1; g_memo[k].repl = p->repl; g_memo[k].t = c;
    return c;
}

/* ---------------------------------------------------------------- drawing */
static float *g_vtx;
static int g_vtxcap;
static int g_prev_mask;

static inline u16 reg16(const GlFrame *f, u32 a) { u16 v; memcpy(&v, &f->regs[a - 0x300], 2); return v; }
static inline u32 reg32(const GlFrame *f, u32 a) { u32 v; memcpy(&v, &f->regs[a - 0x300], 4); return v; }

/* What the card was last told while one picture is drawn: most polygons repeat the
 * state of the one before, and every call not made is time the driver doesn't spend
 * (a picture is ~1,000 draws, and was ~25,000 calls). */
enum { K_PASS, K_MODE, K_ALPHA, K_ID, K_WBUF, K_ZBIAS, K_NOFOG, K_FMT, K_WRAP, K_NEDGE, K_TSIZE, K_RSIZE, K_SMOOTH, K_HARD, K_SUN, K_N };
#define GS_NONE 0x7FFFFFF1
static struct { float glowon; int u[K_N][2]; GLuint tex; int yr_open, cm[2], dmask, smask, dfunc, sfunc[3], sop[3], blend, beq, bfunc[4]; } GS;
static void gs_reset(void) {   /* (nothing is known) */
    for (int i = 0; i < K_N; i++) GS.u[i][0] = GS.u[i][1] = GS_NONE;
    GS.tex = 0xFFFFFFFFu; GS.yr_open = 0; GS.glowon = -1; GS.cm[0] = GS.cm[1] = GS_NONE;
    GS.dmask = GS.smask = GS.dfunc = GS.blend = GS.beq = GS_NONE;
    for (int i = 0; i < 3; i++) GS.sfunc[i] = GS.sop[i] = GS_NONE;
    for (int i = 0; i < 4; i++) GS.bfunc[i] = GS_NONE;
}
static inline void u1(int k, GLint loc, int v) { if (GS.u[k][0] != v) { GS.u[k][0] = v; qUniform1i(loc, v); } }
static inline void u2(int k, GLint loc, int a, int b) { if (GS.u[k][0] != a || GS.u[k][1] != b) { GS.u[k][0] = a; GS.u[k][1] = b; qUniform2i(loc, a, b); } }
/* the color masks of the two color buffers (bit 0 red ... bit 3 alpha) */
static int g_gmask = -1;
static inline void s_gmask(int on) { if (g_gmask != on) { g_gmask = on; qColorMaski(2, (GLboolean)on, (GLboolean)on, (GLboolean)on, (GLboolean)on); } }
static inline void s_cmask(int m0, int m1) {
    if (GS.cm[0] != m0) { GS.cm[0] = m0; qColorMaski(0, m0 & 1, (m0 >> 1) & 1, (m0 >> 2) & 1, (m0 >> 3) & 1); }
    if (GS.cm[1] != m1) { GS.cm[1] = m1; qColorMaski(1, m1 & 1, (m1 >> 1) & 1, (m1 >> 2) & 1, (m1 >> 3) & 1); }
}
static inline void s_dmask(int m) { m = m != 0; if (GS.dmask != m) { GS.dmask = m; qDepthMask((GLboolean)m); } }
static inline void s_smask(int m) { if (GS.smask != m) { GS.smask = m; qStencilMask((GLuint)m); } }
static inline void s_dfunc(GLenum f) { if (GS.dfunc != (int)f) { GS.dfunc = (int)f; qDepthFunc(f); } }
static inline void s_sfunc(GLenum f, int ref, int mask) {
    if (GS.sfunc[0] != (int)f || GS.sfunc[1] != ref || GS.sfunc[2] != mask) { GS.sfunc[0] = (int)f; GS.sfunc[1] = ref; GS.sfunc[2] = mask; qStencilFunc(f, ref, (GLuint)mask); }
}
static inline void s_sop(GLenum a, GLenum b, GLenum c) {
    if (GS.sop[0] != (int)a || GS.sop[1] != (int)b || GS.sop[2] != (int)c) { GS.sop[0] = (int)a; GS.sop[1] = (int)b; GS.sop[2] = (int)c; qStencilOp(a, b, c); }
}
static inline void s_blend(int on) { if (GS.blend != on) { GS.blend = on; if (on) qEnable(GL_BLEND); else qDisable(GL_BLEND); } }
static inline void s_beq(GLenum e) { if (GS.beq != (int)e) { GS.beq = (int)e; qBlendEquation(e); } }
static inline void s_bfunc(GLenum a, GLenum b, GLenum c, GLenum d) {
    if (GS.bfunc[0] != (int)a || GS.bfunc[1] != (int)b || GS.bfunc[2] != (int)c || GS.bfunc[3] != (int)d) {
        GS.bfunc[0] = (int)a; GS.bfunc[1] = (int)b; GS.bfunc[2] = (int)c; GS.bfunc[3] = (int)d; qBlendFuncSeparate(a, b, c, d);
    }
}

/* the state for one draw of a polygon */
enum { D_OPAQUE, D_BLEND, D_FILL, D_ATTR, D_STENCIL, D_REPLACE };
static void draw(const Poly *p, int first, int pass, GLenum prim) {
    g_draws++;
    u1(K_PASS, U.pass, pass);
    qDrawArrays(prim, first, p->nv);
}

/* ---- the sun's shadows (Settings > Display > Sun shadows; off by default) ----
 * The DS has no such thing: its characters stand on round "shadow polygons" (mode 3). Here a
 * sun at a fixed place above and to the left of the view casts every solid polygon's shadow on
 * the others, as in the remasters people make: the polygons are drawn once more from the sun
 * (orthographic, depth only: a shadow map), then each pixel of the picture looks up whether
 * the sun reaches it (5 x 5 looks, for soft edges) and is darkened where it doesn't. The DS's
 * round shadows are then left out.
 * Where: the polygons' clip coordinates (x, y, w before the divide). The game's camera and
 * lens map the world into them by a linear map, which keeps straight lines straight and
 * parallel ones parallel, so a sun's parallel rays there are parallel rays in the world too:
 * the shadows come out right without knowing the game's matrices. Polygons drawn with a flat
 * (orthographic) lens, w = 1 everywhere (2D-like parts), neither cast nor receive. */
int g_sun_shadows;
/* A game layer may steer the sun each frame (PH: assist.c sun_frame): g_sun_clip, the way the light goes in clip
 * space (x, y, w), worked out from a fixed direction in the world through the game's camera, so shadows stay put
 * when the camera turns; and g_sun_reach, how far from the camera (clip w) shadows are cast and received, so the
 * sky and the far sea are left alone (fitted to everything, the sun's view at sea took in the sky: dark wedges
 * across it, and a coarse map). g_sun_game 0: the fixed default below. */
float g_sun_clip[3], g_sun_reach; int g_sun_game;
/* (a game layer that keeps gl3d.c's own sun may still give a reach: Spirit Tracks on the train, where the sun's view
 * fitted to the whole realm out to the horizon put a coarse map's stray shading on the far cliffs and the sky, playtest
 * 2026-12-21: "lighting while on the train is very buggy, weird shaded geometry is visible in the sky") */
float g_sun_reach_own;
/* A game layer may also say where a fixed point of the world is in clip space this frame (Spirit Tracks: assist_st.c); the
 * map's texel grid is then laid from it, so it moves with the world as the camera follows the player (else it stays put
 * on the screen while the world slides through it, and shadows' edges crawl) */
int (*g_sun_anchor)(float clip[3]);
/* and a game layer may give the sun's way in clip space this frame, from a way kept in the world (Spirit Tracks:
 * assist_st.c), so shadows stay put when the camera turns; else the fixed way below, across the picture */
int (*g_sun_dir)(float clip[3]);
enum { SMAP = 2048 };
static GLuint g_sfbo, g_stex;
static float g_lm[12];
static int persp(const Poly *p) { for (int k = 0; k < p->nv; k++) if (p->v[k].w != 4096) return 1; return 0; }

/* Polygons wholly outside the view, kept as sun-shadow casters (gpu3d.c hands each one here as it drops it). The DS
 * drops them, so a house just off the picture cast no shadow, and parts of it came and went as the camera moved: its
 * shadow on the ground in view changed shape near the picture's edges (playtest 2026-12-19, walking in Castle Town).
 * Kept per polygon list (the game builds one while the other is drawn), only while sun shadows are on, and drawn into
 * the shadow map only; the picture, the DS's counts and everything else never see them. */
#define OFFMAX 6144
static Poly *g_off[2]; static int g_noff[2], g_off_use = -1;
/* (and the sun's way and the world's origin for each list, taken from the game's camera when the list is finished (the
 * swap), not when it is drawn: by then the game may have moved its camera on for the next picture, and a shadow map
 * placed by the next picture's camera but filled with this picture's polygons slid by the camera's step, back and forth
 * as Link walked: the shadows' edges jumped) */
static float g_list_dir[2][3], g_list_anchor[2][3]; static int g_list_has[2];
void gl3d_offview_begin(int list) {
    list &= 1; g_noff[list] = 0;
    int prev = list ^ 1; g_list_has[prev] = 0;   /* (the list just finished: its camera now) */
    if (g_sun_shadows && !getenv("PH_SUNLATE")) {
        if (g_sun_dir && g_sun_dir(g_list_dir[prev])) g_list_has[prev] |= 1;
        if (g_sun_anchor && g_sun_anchor(g_list_anchor[prev])) g_list_has[prev] |= 2;
    }
}
void gl3d_offview_use(int list) { g_off_use = list & 1; }
void gl3d_offview(const Vtx *in, int n, u32 attr, u32 tex, u32 pltt, int list) {
    list &= 1;
    if (!g_sun_shadows || n < 3 || n > 4 || g_noff[list] >= OFFMAX) return;
    int alpha = (attr >> 16) & 31, mode = (attr >> 4) & 3;
    if (alpha != 31 || mode == 3) return;   /* (only what would cast: solid, not the DS's own shadows) */
    int flat = 1; for (int k = 0; k < n; k++) if (in[k].w != 4096) flat = 0;
    if (flat) return;
    /* (only what lies beside the view, in front of the camera and before the far plane, within three times the view's
     * width: never what is behind the camera (a room's wall behind it would shade the whole room) nor far away) */
    for (int k = 0; k < n; k++) {
        s32 w = in[k].w;
        if (w <= 0 || in[k].z < -w || in[k].z > w) return;
        if (in[k].x > 3 * w || in[k].x < -3 * w || in[k].y > 3 * w || in[k].y < -3 * w) return;
    }
    if (!g_off[list] && !(g_off[list] = calloc(OFFMAX, sizeof(Poly)))) return;
    Poly *p = &g_off[list][g_noff[list]++];
    p->nv = 0; p->nin = (u8)n; memcpy(p->in, in, sizeof(Vtx) * (size_t)n);
    p->attr = attr; p->tex = tex; p->pltt = pltt; p->repl = NULL; p->clipped = 1; p->translucent = 0;
}
#ifndef GL_TEXTURE_COMPARE_MODE
#define GL_TEXTURE_COMPARE_MODE 0x884C
#define GL_TEXTURE_COMPARE_FUNC 0x884D
#define GL_COMPARE_REF_TO_TEXTURE 0x884E
#endif
static CTex *texture(const Poly *p, const GlFrame *f);
static int sun_pass(const Poly *const *order, int n, const GlFrame *f) {
    static float L[3] = { 0.85f, -0.65f, 0.45f }; static int got;   /* the way the light goes (PH_SUNDIR=x,y,z for tests) */
    if (!got) { got = 1; const char *e = getenv("PH_SUNDIR"); if (e) sscanf(e, "%f,%f,%f", &L[0], &L[1], &L[2]); }
    float Lw[3]; int lu = g_off_use;
    const float *Ls = g_sun_game ? g_sun_clip : lu >= 0 && (g_list_has[lu] & 1) ? g_list_dir[lu] : g_sun_dir && g_sun_dir(Lw) ? Lw : L;
    float reach = g_sun_game && g_sun_reach > 0 ? g_sun_reach * 1.3f : !g_sun_game && g_sun_reach_own > 0 ? g_sun_reach_own * 1.3f : 0;
    float ln = sqrtf(Ls[0] * Ls[0] + Ls[1] * Ls[1] + Ls[2] * Ls[2]); if (ln < 1e-6f) return 0;
    float d[3] = { Ls[0] / ln, Ls[1] / ln, Ls[2] / ln };
    float up0[3] = { 0, 1, 0 }; if (fabsf(d[1]) > 0.95f) { up0[0] = 1; up0[1] = 0; }
    float r[3] = { d[1] * up0[2] - d[2] * up0[1], d[2] * up0[0] - d[0] * up0[2], d[0] * up0[1] - d[1] * up0[0] };
    float rn = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]); r[0] /= rn; r[1] /= rn; r[2] /= rn;
    float u[3] = { r[1] * d[2] - r[2] * d[1], r[2] * d[0] - r[0] * d[2], r[0] * d[1] - r[1] * d[0] };
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    int any = 0;
    for (int i = 0; i < n; i++) {
        const Poly *p = order[i];
        if (!persp(p)) continue;
        for (int k = 0; k < p->nv; k++) {
            float P[3] = { p->v[k].x / 4096.0f, p->v[k].y / 4096.0f, p->v[k].w / 4096.0f };
            if (reach > 0 && P[2] > reach) continue;   /* (beyond the shadows' reach) */
            float a[3] = { P[0] * r[0] + P[1] * r[1] + P[2] * r[2], P[0] * u[0] + P[1] * u[1] + P[2] * u[2], P[0] * d[0] + P[1] * d[1] + P[2] * d[2] };
            for (int j = 0; j < 3; j++) { if (a[j] < lo[j]) lo[j] = a[j]; if (a[j] > hi[j]) hi[j] = a[j]; }
            any = 1;
        }
    }
    if (!any) return 0;
    /* Casters are drawn whole, as they were before the DS clipped them to the view (Poly.in): a thing half out of the
     * picture (the train's front, a pillar at the edge) still casts all of its shadow, which stays the same while the
     * camera moves. Clipped, its shadow changed shape with every step of the camera and vanished with the thing
     * (playtest: "jittery and flickering", the left side of the train's shadow in the Tower). Where the map lies across
     * the sun's view stays fitted to what is seen (a shadow falls along the sun's way, so the casters that matter are
     * over it); its depth takes in the whole casters over it. */
    int whole = !getenv("PH_SUNCLIPPED");
    if (whole)
        for (int i = 0; i < n; i++) {
            const Poly *p = order[i];
            if (p->nin < 3 || !p->clipped || !persp(p)) continue;
            for (int k = 0; k < p->nin; k++) {
                float P[3] = { p->in[k].x / 4096.0f, p->in[k].y / 4096.0f, p->in[k].w / 4096.0f };
                float a[3] = { P[0] * r[0] + P[1] * r[1] + P[2] * r[2], P[0] * u[0] + P[1] * u[1] + P[2] * u[2], P[0] * d[0] + P[1] * d[1] + P[2] * d[2] };
                if (a[0] < lo[0] || a[0] > hi[0] || a[1] < lo[1] || a[1] > hi[1]) continue;
                if (a[2] < lo[2]) lo[2] = a[2]; if (a[2] > hi[2]) hi[2] = a[2];
            }
        }
    int noff = g_off_use >= 0 && g_off[g_off_use] && !getenv("PH_SUNNOOFF") ? g_noff[g_off_use] : 0;
    const Poly *off = noff ? g_off[g_off_use] : NULL;
    for (int i = 0; i < noff; i++)   /* (the casters outside the view: the same for the depth) */
        for (int k = 0; k < off[i].nin; k++) {
            float P[3] = { off[i].in[k].x / 4096.0f, off[i].in[k].y / 4096.0f, off[i].in[k].w / 4096.0f };
            float a[3] = { P[0] * r[0] + P[1] * r[1] + P[2] * r[2], P[0] * u[0] + P[1] * u[1] + P[2] * u[2], P[0] * d[0] + P[1] * d[1] + P[2] * d[2] };
            if (a[0] < lo[0] || a[0] > hi[0] || a[1] < lo[1] || a[1] > hi[1]) continue;
            if (a[2] < lo[2]) lo[2] = a[2]; if (a[2] > hi[2]) hi[2] = a[2];
        }
    const float *ax[3] = { r, u, d };
    /* The map's square across the sun's view, kept steady (playtest, Spirit Tracks' Tower by the train: "the shadows are
     * very jittery and flickering"). Fitted afresh to the polygons each frame, the map's size and place followed every
     * polygon that came or went and every step of the camera, so each shadow's edge was cut from a different grid of
     * map texels every frame: edges crawled and stepped. Now one size for both directions, changed only when what is
     * drawn no longer fits or has shrunk well inside it (steps of 15%), and the square's middle moved in whole texels,
     * so a still scene keeps its grid and a moving one slides by whole texels. */
    /* (2026-12-19, playtest in Castle Town: "the shadows jumping near the edges of the screen" while walking. Each change
     * of size moves every shadow edge by part of a texel, and walking among the town's houses brought things in and out
     * of the picture's edges, so the size stepped up and down every few seconds. Now it grows at once when what is drawn
     * needs it, and shrinks only after 4 seconds of needing less than half: once a place has been walked about a little
     * the size stays) */
    static float s_half[2]; static int s_small[2]; float exd[2];
    float A[3], an[3] = {0, 0, 0}, texel[2];
    for (int j = 0; j < 2; j++) {
        float ex = (hi[j] - lo[j]) * 0.5f * 1.02f + 1e-3f; exd[j] = ex;
        s_small[j] = s_half[j] > 0 && ex < s_half[j] * 0.5f ? s_small[j] + 1 : 0;
        if (s_half[j] <= 0 || ex > s_half[j] || s_small[j] > 240) {   /* (the next of the steps 1.15^n at or above it; no new maths
                                                                            * imports: they would move the save states' memory, twin-notes 111) */
            s_small[j] = 0;
            float q = 1.0f;
            while (q < ex) q *= 1.15f;
            while (q / 1.15f >= ex) q /= 1.15f;
            s_half[j] = q;
        }
        texel[j] = 2.0f * s_half[j] / SMAP;
    }
    if (lu >= 0 && (g_list_has[lu] & 2) && !getenv("PH_SUNNOANCHOR")) { for (int j = 0; j < 2; j++) an[j] = g_list_anchor[lu][0] * ax[j][0] + g_list_anchor[lu][1] * ax[j][1] + g_list_anchor[lu][2] * ax[j][2]; }
    else if (g_sun_anchor && !getenv("PH_SUNNOANCHOR") && g_sun_anchor(A))
        for (int j = 0; j < 2; j++) an[j] = A[0] * ax[j][0] + A[1] * ax[j][1] + A[2] * ax[j][2];
    for (int j = 0; j < 3; j++) {
        float c = (lo[j] + hi[j]) * 0.5f, h = (hi[j] - lo[j]) * 0.5f * 1.02f + 1e-3f;
        if (j < 2 && !getenv("PH_SUNFREE")) { h = s_half[j]; c = an[j] + (float)lrintf((c - an[j]) / texel[j]) * texel[j]; }
        if (j == 2 && !getenv("PH_SUNFREE")) {   /* (the depth range held the same way: every change of it moved where each surface's
                                                  * depth fell between the map's steps, and the self-shadowing pattern swam) */
            static float s_dh, s_dc; static int s_dsmall;
            s_dsmall = s_dh > 0 && h < s_dh * 0.5f ? s_dsmall + 1 : 0;
            if (s_dh <= 0 || h > s_dh || s_dsmall > 240) {
                s_dsmall = 0;
                float q = 1.0f; while (q < h * 1.1f) q *= 1.15f; while (q / 1.15f >= h * 1.1f) q /= 1.15f;
                s_dh = q; s_dc = c;
            }
            if (c - h < s_dc - s_dh || c + h > s_dc + s_dh) { s_dc = c; }   /* (what is drawn left the range: centred again) */
            h = s_dh; c = s_dc;
        }
        g_lm[j * 4] = ax[j][0] / h; g_lm[j * 4 + 1] = ax[j][1] / h; g_lm[j * 4 + 2] = ax[j][2] / h; g_lm[j * 4 + 3] = -c / h;
    }
    { static int dbg = -1; if (dbg < 0) { const char *e = getenv("PH_SUNDBG"); dbg = e ? atoi(e) : 0; }
      if (dbg > 1) { float A2[3] = {0, 0, 0}; if (g_sun_anchor) g_sun_anchor(A2);
          fprintf(stderr, "[sunfit] f%llu need %.3f %.3f half %.3f %.3f list %d anchor %.3f %.3f %.3f now %.3f %.3f %.3f\n", (unsigned long long)g_frames, exd[0], exd[1], s_half[0], s_half[1], lu,
                  lu >= 0 ? g_list_anchor[lu][0] : 0, lu >= 0 ? g_list_anchor[lu][1] : 0, lu >= 0 ? g_list_anchor[lu][2] : 0, A2[0], A2[1], A2[2]); } }
    if (!g_sfbo) {
        qGenTextures(1, &g_stex); qBindTexture(GL_TEXTURE_2D, g_stex);
        qTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, SMAP, SMAP, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        qGenFramebuffers(1, &g_sfbo); qBindFramebuffer(GL_FRAMEBUFFER, g_sfbo);
        qFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_stex, 0);
        GLenum none = GL_NONE; qDrawBuffers(1, &none);
        if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "[gl3d] no shadow map on this card\n"); g_sun_shadows = 0; return 0; }
    }
    qBindFramebuffer(GL_FRAMEBUFFER, g_sfbo);
    qViewport(0, 0, SMAP, SMAP);
    qDisable(GL_SCISSOR_TEST); qDisable(GL_CULL_FACE); qDisable(GL_BLEND); qDisable(GL_STENCIL_TEST); qDisable(GL_MULTISAMPLE);
    qEnable(GL_DEPTH_TEST); qDepthFunc(GL_LESS); qDepthMask(1);
    qClear(GL_DEPTH_BUFFER_BIT);
    /* (depths pushed back by the polygon's slope: surfaces facing away from the sun no longer shadow themselves in a dotted,
     * crawling pattern) */
    if (qPolygonOffset) { qEnable(0x8037 /* GL_POLYGON_OFFSET_FILL */); qPolygonOffset(2.0f, 4.0f); }
    qUseProgram(g_prog);
    gs_reset();
    qUniform1i(U.light, 1); qUniform1i(U.sun, 0); qUniform4fv(U.lm, 3, g_lm);
    qUniform1i(U.tex, 0); qUniform4i(U.strect, 1, 0, 0, 0); qUniform2f(U.yr, -1e9f, 1e9f);
    qActiveTexture(GL_TEXTURE0);
    u32 disp = f->disp3d;
    /* the casters' corners (whole where the DS clipped them) in a buffer of their own */
    static GLuint svao, svbo; static float *sv; static int svcap;
    if (!svao) {
        qGenVertexArrays(1, &svao); qBindVertexArray(svao);
        qGenBuffers(1, &svbo); qBindBuffer(GL_ARRAY_BUFFER, svbo);
        qVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)0);
        qVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)(4 * 4));
        qVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)(7 * 4));
        qVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, VTXF * 4, (void *)(9 * 4));
        qEnableVertexAttribArray(0); qEnableVertexAttribArray(1); qEnableVertexAttribArray(2); qEnableVertexAttribArray(3);
    }
    int ns = 0;
    for (int i = 0; i < n; i++) ns += order[i]->nv > 4 ? order[i]->nv : 4;
    ns += noff * 4;
    if (ns * VTXF > svcap) { free(sv); svcap = ns * VTXF + VTXF * 1024; sv = malloc((size_t)svcap * 4); if (!sv) { svcap = 0; qBindVertexArray(g_vao); qBindBuffer(GL_ARRAY_BUFFER, g_vbo); return 0; } }
    static int *sfirst, *scount; static int scap;
    if (n + noff > scap) { free(sfirst); free(scount); scap = n + noff + 1024; sfirst = malloc(sizeof(int) * (size_t)scap); scount = malloc(sizeof(int) * (size_t)scap); if (!sfirst || !scount) { scap = 0; return 0; } }
    {
        float *q = sv; int at = 0;
        for (int i = 0; i < n + noff; i++) {
            const Poly *p = i < n ? order[i] : &off[i - n];
            int use_in = whole && p->clipped && p->nin >= 3;
            const Vtx *vv = use_in ? p->in : p->v; int nv = use_in ? p->nin : p->nv;
            sfirst[i] = at; scount[i] = nv;
            for (int k = 0; k < nv; k++) {
                const Vtx *v = &vv[k];
                *q++ = v->sx; *q++ = v->sy; *q++ = v->sz; *q++ = (float)v->w;
                *q++ = (float)v->r; *q++ = (float)v->g; *q++ = (float)v->b; *q++ = (float)v->s; *q++ = (float)v->t;
                *q++ = (float)v->x / 4096.0f; *q++ = (float)v->y / 4096.0f; *q++ = (float)v->w / 4096.0f;
            }
            at += nv;
        }
        qBindVertexArray(svao); qBindBuffer(GL_ARRAY_BUFFER, svbo);
        qBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)at * VTXF * 4, sv, GL_STREAM_DRAW);
    }
    for (int i = 0; i < n + noff; i++) {
        const Poly *p = i < n ? order[i] : &off[i - n];
        int alpha = (p->attr >> 16) & 31, mode = (p->attr >> 4) & 3;
        if (alpha != 31 || mode == 3 || (i < n && !persp(p))) continue;   /* (solid ones cast: not see-through, not the DS's shadows) */
        if (reach > 0) { int far_ = 0; const Vtx *rv = i < n ? p->v : p->in; int rn = i < n ? p->nv : p->nin;
                         for (int k = 0; k < rn; k++) if (rv[k].w / 4096.0f > reach) far_ = 1; if (far_) continue; }
        int fmt = (disp & 1) ? (p->tex >> 26) & 7 : 0;
        /* (nor glows: a texture with see-through steps (A3I5, A5I3) is light or haze, as for taking shadows below. Its
         * half-clear parts cast, so a fairy's glow put a round dark patch on the floor and on the wall behind it (PH,
         * Ciela getting her memories back after Crayk, playtest 2026-12-22: "clouds having weird looking shadows") */
        { static int all = -1; if (all < 0) all = getenv("PH_SUNALL") != NULL;
          if (!all && (fmt == 1 || fmt == 6)) continue; }
        CTex *t = NULL;
        if (fmt) { int up = g_uploads; t = texture(p, f); if (g_uploads != up) GS.tex = 0xFFFFFFFFu; }
        if (fmt && !t) fmt = 0;
        u1(K_MODE, U.mode, mode); u1(K_ALPHA, U.alpha, alpha); u1(K_FMT, U.fmt, fmt); u1(K_NEDGE, U.nedge, 0);
        if (t) {
            if (GS.tex != t->id) { GS.tex = t->id; qBindTexture(GL_TEXTURE_2D, t->id); }
            u2(K_TSIZE, U.tsize, 8 << ((p->tex >> 20) & 7), 8 << ((p->tex >> 23) & 7));
            u2(K_RSIZE, U.rsize, t->big ? t->w : 0, t->big ? t->h : 0);
            u1(K_WRAP, U.wrap, (int)((p->tex >> 16) & 15));
            u1(K_SMOOTH, U.smooth, 0);
            u1(K_HARD, U.hard, 1);
        }
        g_draws++; u1(K_PASS, U.pass, 6); qDrawArrays(GL_TRIANGLE_FAN, sfirst[i], scount[i]);
    }
    qBindVertexArray(g_vao); qBindBuffer(GL_ARRAY_BUFFER, g_vbo);   /* (the picture's own corners again) */
    qUniform1i(U.light, 0);
    if (qPolygonOffset) qDisable(0x8037);
    qEnable(GL_MULTISAMPLE);
    { static int dbg = -1; if (dbg < 0) { const char *e = getenv("PH_SUNDBG"); dbg = e ? (atoi(e) > 1 ? 2 : 1) : 0; }
      if (dbg && (dbg > 1 || g_frames % 60 == 0)) {
          int na = 0, nm = 0, no = 0, nc = 0;
          for (int i = 0; i < n; i++) { const Poly *p = order[i]; int alpha = (p->attr >> 16) & 31, mode = (p->attr >> 4) & 3;
              if (alpha != 31) na++; else if (mode == 3) nm++; else if (!persp(p)) no++; else nc++;
              if (dbg && p->v[0].sx > 110 && p->v[0].sx < 150 && p->v[0].sy > 60 && p->v[0].sy < 110)
                  fprintf(stderr, "[sun] poly %d at %.0f,%.0f alpha %d mode %d w %d %d attr %08x\n", i, p->v[0].sx, p->v[0].sy, alpha, mode, p->v[0].w, p->v[1].w, p->attr); }
          fprintf(stderr, "[sun] %d polys: %d see-through, %d DS shadows, %d flat lens, %d cast\n", n, na, nm, no, nc); } }
    return 1;
}

/* ---------------------------------------------------------------- glow
 * An enhancement (Settings > Display > Glow: Off / Soft / Strong; the graphics card only), after the remaster videos:
 * bright light softly lights up what is around it. The light that glows is the bright colour of see-through polygons
 * (the game draws its lights that way: fairies, sparkles, orbs, flames, magic, beams), kept in a third colour buffer as
 * the polygons are drawn (the attribute pass, GL_MAX; a solid polygon drawn in front puts it out). After the picture is
 * finished it is shrunk to a quarter, blurred twice each way (a wide and a narrow bell), and added back onto the
 * picture's colours, which are then packed again as the rest of the port reads them (RGB555 in red / green). */
int g_glow;   /* setting: 0 off, 1 soft, 2 strong */
static GLuint g_gfbo[3], g_gtex[3], g_gprog_b, g_gprog_blur, g_gprog_apply;
static int g_gw, g_gh, g_gok = -1;
static struct { GLint src, S; } GB;
static struct { GLint src, dir, sz; } GL_;
static struct { GLint pic, glow, k, gsz; } GA;
static const char *k_glow_b_fs =
    "#version 330 core\n"
    "uniform sampler2DMS u_src; uniform int u_S;\n"
    "out vec4 o;\n"
    "void main() {\n"   /* a quarter-size picture of the light: the mean of a 4 x 4 block's samples */
    "  ivec2 p = ivec2(gl_FragCoord.xy) * 4; vec3 a = vec3(0.0);\n"
    "  for (int j = 0; j < 4; j += 1) for (int i = 0; i < 4; i += 1) a += texelFetch(u_src, p + ivec2(i, j), 0).rgb;\n"
    "  o = vec4(a / 16.0, 1.0);\n"
    "}\n";
static const char *k_glow_blur_fs =
    "#version 330 core\n"
    "uniform sampler2D u_src; uniform vec2 u_dir, u_sz;\n"
    "out vec4 o;\n"
    "void main() {\n"   /* a bell 15 taps wide, sigma 4 (in quarter-size pixels) */
    "  vec2 uv = gl_FragCoord.xy / u_sz; vec3 a = vec3(0.0); float ws = 0.0;\n"
    "  for (int k = -7; k <= 7; k++) { float w = exp(-float(k * k) / 32.0); a += texture(u_src, uv + u_dir * float(k) / u_sz).rgb * w; ws += w; }\n"
    "  o = vec4(a / ws, 1.0);\n"
    "}\n";
static const char *k_glow_apply_fs =
    "#version 330 core\n"
    "uniform sampler2D u_pic, u_glow; uniform float u_k; uniform vec2 u_gsz;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  vec4 t = texelFetch(u_pic, p, 0);\n"
    "  ivec4 b = ivec4(t * 255.0 + 0.5);\n"
    "  int v = b.r | (b.g << 8);\n"
    "  if ((v & 0x8000) == 0) { o = t; return; }\n"   /* (no 3D here: left as it is) */
    "  vec3 c = vec3(v & 31, (v >> 5) & 31, (v >> 10) & 31) / 31.0;\n"
    "  vec3 g = texture(u_glow, (vec2(p) + 0.5) / u_gsz).rgb * u_k;\n"
    "  c = 1.0 - (1.0 - c) * (1.0 - min(g, vec3(1.0)));\n"   /* (screen blend: bright areas don't burn out to white) */
    "  ivec3 q = clamp(ivec3(c * 31.0 + 0.5), 0, 31);\n"
    "  int w = q.r | (q.g << 5) | (q.b << 10) | 0x8000;\n"
    "  o = vec4(float(w & 255) / 255.0, float(w >> 8) / 255.0, t.b, t.a);\n"
    "}\n";
static int glow_ready(void) {
    if (g_gok == 0) return 0;
    if (g_gok < 0) {
        g_gprog_b = link(k_post_vs, k_glow_b_fs); g_gprog_blur = link(k_post_vs, k_glow_blur_fs); g_gprog_apply = link(k_post_vs, k_glow_apply_fs);
        if (!g_gprog_b || !g_gprog_blur || !g_gprog_apply) { fprintf(stderr, "[gl3d] the glow's shaders didn't compile: no glow\n"); g_gok = 0; return 0; }
        GB.src = qGetUniformLocation(g_gprog_b, "u_src"); GB.S = qGetUniformLocation(g_gprog_b, "u_S");
        GL_.src = qGetUniformLocation(g_gprog_blur, "u_src"); GL_.dir = qGetUniformLocation(g_gprog_blur, "u_dir"); GL_.sz = qGetUniformLocation(g_gprog_blur, "u_sz");
        GA.pic = qGetUniformLocation(g_gprog_apply, "u_pic"); GA.glow = qGetUniformLocation(g_gprog_apply, "u_glow");
        GA.k = qGetUniformLocation(g_gprog_apply, "u_k"); GA.gsz = qGetUniformLocation(g_gprog_apply, "u_gsz");
        g_gok = 1;
    }
    if (g_gw != g_tw || g_gh != g_th) {   /* the picture between (full size) and two quarter-size ones */
        if (g_gfbo[0]) { qDeleteFramebuffers(3, g_gfbo); qDeleteTextures(3, g_gtex); }
        qGenFramebuffers(3, g_gfbo); qGenTextures(3, g_gtex);
        for (int i = 0; i < 3; i++) {
            int w = i ? (g_tw + 3) / 4 : g_tw, h = i ? (g_th + 3) / 4 : g_th;
            qBindTexture(GL_TEXTURE_2D, g_gtex[i]);
            qTexImage2D(GL_TEXTURE_2D, 0, i ? GL_RGBA16F : GL_RGBA8, w, h, 0, GL_RGBA, i ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, i ? GL_LINEAR : GL_NEAREST);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, i ? GL_LINEAR : GL_NEAREST);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[i]);
            qFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_gtex[i], 0);
            GLenum b0 = GL_COLOR_ATTACHMENT0; qDrawBuffers(1, &b0);
            if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "[gl3d] no glow buffers on this card: no glow\n"); g_gok = 0; return 0; }
        }
        g_gw = g_tw; g_gh = g_th;
    }
    return 1;
}
/* ---------------------------------------------------------------- focus in cutscenes
 * An enhancement (Settings > Display > Cutscene focus, Off by default; the graphics card only): in the game's own
 * letterboxed scenes (single.c says when: g_cine_now) what is far nearer or farther than the point the scene looks at
 * is softly blurred, as a film camera's focus does; play itself is never blurred. The focus is the depth at the middle
 * of the nearest thing over the middle of the picture (who the scene looks at); the blur grows with the distance
 * in depth from it. Done after the picture is finished (and after the glow): the picture is shrunk to a quarter and
 * blurred (the glow's own blur), then mixed back by each pixel's distance from the focus, and packed again as the
 * rest of the port reads it. Phantom Tracks has the same idea (cinema bars and depth of field); our widescreen
 * cutscenes already have the game's bars across the width (2.37:1), so only the focus is added. */
int g_dof, g_cine_now;
static GLuint g_dfbo, g_dtex, g_dprog_down, g_dprog_apply;
static int g_dw, g_dh, g_dok = -1;
static struct { GLint pic; } DD;
static struct { GLint pic, blur, z, focus, k, gsz; } DA;
static const char *k_dof_down_fs =
    "#version 330 core\n"
    "uniform sampler2D u_pic;\n"
    "out vec4 o;\n"
    "vec3 dec(vec4 t) { ivec4 b = ivec4(t * 255.0 + 0.5); int v = b.r | (b.g << 8); return vec3(v & 31, (v >> 5) & 31, (v >> 10) & 31) / 31.0; }\n"
    "void main() {\n"   /* a quarter-size picture: the mean of a 4 x 4 block */
    "  ivec2 p = ivec2(gl_FragCoord.xy) * 4; vec3 a = vec3(0.0);\n"
    "  for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) a += dec(texelFetch(u_pic, p + ivec2(i, j), 0));\n"
    "  o = vec4(a / 16.0, 1.0);\n"
    "}\n";
static const char *k_dof_apply_fs =
    "#version 330 core\n"
    "uniform sampler2D u_pic, u_blur; uniform sampler2DMS u_z; uniform ivec2 u_focus; uniform float u_k; uniform vec2 u_gsz;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  vec4 t = texelFetch(u_pic, p, 0);\n"
    "  ivec4 b = ivec4(t * 255.0 + 0.5);\n"
    "  int v = b.r | (b.g << 8);\n"
    "  if ((v & 0x8000) == 0) { o = t; return; }\n"
    "  vec3 c = vec3(v & 31, (v >> 5) & 31, (v >> 10) & 31) / 31.0;\n"
    "  float z = texelFetch(u_z, p, 0).r, fz = 1.0;\n"
    /* the focus: the nearest thing on a 5 x 5 grid over the middle of the picture (the sky and what the scene's
     * clear depth leaves are skipped): whoever the scene is looking at is usually the nearest thing there */
    "  for (int j = 0; j < 5; j++) for (int i = 0; i < 5; i++) {\n"
    "    ivec2 q = ivec2(u_gsz * vec2(0.25 + 0.125 * float(i), 0.20 + 0.14 * float(j)));\n"
    "    float d = texelFetch(u_z, q, 0).r; if (d < 0.999 && d < fz) fz = d;\n"
    "  }\n"
    "  if (fz >= 1.0) fz = texelFetch(u_z, u_focus, 0).r;\n"
    "  float coc = clamp((abs(z - fz) - 0.002) * u_k, 0.0, 1.0);\n"
    "  vec3 bl = texture(u_blur, (vec2(p) + 0.5) / u_gsz).rgb;\n"
    "  c = mix(c, bl, coc);\n"
    "  ivec3 q = clamp(ivec3(c * 31.0 + 0.5), 0, 31);\n"
    "  int w = q.r | (q.g << 5) | (q.b << 10) | 0x8000;\n"
    "  o = vec4(float(w & 255) / 255.0, float(w >> 8) / 255.0, t.b, t.a);\n"
    "}\n";
static int glow_ready(void);
static int dof_ready(void) {
    if (g_dok == 0 || !glow_ready()) return 0;   /* (the glow's quarter-size buffers and blur are shared) */
    if (g_dok < 0) {
        g_dprog_down = link(k_post_vs, k_dof_down_fs); g_dprog_apply = link(k_post_vs, k_dof_apply_fs);
        if (!g_dprog_down || !g_dprog_apply) { fprintf(stderr, "[gl3d] the focus's shaders didn't compile: no cutscene focus\n"); g_dok = 0; return 0; }
        DD.pic = qGetUniformLocation(g_dprog_down, "u_pic");
        DA.pic = qGetUniformLocation(g_dprog_apply, "u_pic"); DA.blur = qGetUniformLocation(g_dprog_apply, "u_blur");
        DA.z = qGetUniformLocation(g_dprog_apply, "u_z"); DA.focus = qGetUniformLocation(g_dprog_apply, "u_focus");
        DA.k = qGetUniformLocation(g_dprog_apply, "u_k"); DA.gsz = qGetUniformLocation(g_dprog_apply, "u_gsz");
        g_dok = 1;
    }
    if (g_dw != g_tw || g_dh != g_th) {   /* the finished picture, kept for the mix */
        if (g_dfbo) { qDeleteFramebuffers(1, &g_dfbo); qDeleteTextures(1, &g_dtex); }
        qGenFramebuffers(1, &g_dfbo); qGenTextures(1, &g_dtex);
        qBindTexture(GL_TEXTURE_2D, g_dtex);
        qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_tw, g_th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        qBindFramebuffer(GL_FRAMEBUFFER, g_dfbo);
        qFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_dtex, 0);
        GLenum b0 = GL_COLOR_ATTACHMENT0; qDrawBuffers(1, &b0);
        if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "[gl3d] no focus buffer on this card: no cutscene focus\n"); g_dok = 0; return 0; }
        g_dw = g_tw; g_dh = g_th;
    }
    return 1;
}
static void dof_pass(GLuint dst, int PW, int PH, int S) {
    int qw = (PW + 3) / 4, qh = (PH + 3) / 4;
    qBindVertexArray(g_vao);
    qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[1]); qViewport(0, 0, qw, qh);   /* a quarter the size */
    qUseProgram(g_dprog_down);
    qActiveTexture(GL_TEXTURE0); qBindTexture(GL_TEXTURE_2D, g_dtex); qUniform1i(DD.pic, 0);
    qDrawArrays(GL_TRIANGLES, 0, 3);
    qUseProgram(g_gprog_blur);   /* blurred, across then down (the glow's bell, a little narrower) */
    qUniform1i(GL_.src, 0); qUniform2f(GL_.sz, (float)qw, (float)qh);
    float k = (float)S / 4.0f; if (k < 0.5f) k = 0.5f;
    qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[2]); qBindTexture(GL_TEXTURE_2D, g_gtex[1]); qUniform2f(GL_.dir, k, 0.0f); qDrawArrays(GL_TRIANGLES, 0, 3);
    qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[1]); qBindTexture(GL_TEXTURE_2D, g_gtex[2]); qUniform2f(GL_.dir, 0.0f, k); qDrawArrays(GL_TRIANGLES, 0, 3);
    qBindFramebuffer(GL_FRAMEBUFFER, dst); qViewport(0, 0, PW, PH);   /* mixed by the distance from the focus */
    qUseProgram(g_dprog_apply);
    qActiveTexture(GL_TEXTURE0); qBindTexture(GL_TEXTURE_2D, g_dtex);
    qActiveTexture(GL_TEXTURE1); qBindTexture(GL_TEXTURE_2D, g_gtex[1]);
    qActiveTexture(GL_TEXTURE2); qBindTexture(GL_TEXTURE_2D_MULTISAMPLE, g_tz);
    qActiveTexture(GL_TEXTURE0);
    static float kk = -1; if (kk < 0) { const char *e = getenv("PH_DOFK"); kk = e ? (float)atof(e) : 40.0f; }
    qUniform1i(DA.pic, 0); qUniform1i(DA.blur, 1); qUniform1i(DA.z, 2);
    qUniform2i(DA.focus, PW / 2, PH * 45 / 100);   /* (GL rows start at the bottom: 55% down the picture) */
    qUniform1f(DA.k, kk); qUniform2f(DA.gsz, (float)qw * 4.0f, (float)qh * 4.0f);
    qDrawArrays(GL_TRIANGLES, 0, 3);
}
static void glow_pass(GLuint dst, int PW, int PH, int S) {
    int qw = (PW + 3) / 4, qh = (PH + 3) / 4;
    qBindVertexArray(g_vao);
    /* the light, a quarter the size */
    qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[1]); qViewport(0, 0, qw, qh);
    qUseProgram(g_gprog_b);
    qActiveTexture(GL_TEXTURE0); qBindTexture(GL_TEXTURE_2D_MULTISAMPLE, g_t2);
    qUniform1i(GB.src, 0); qUniform1i(GB.S, S);
    qDrawArrays(GL_TRIANGLES, 0, 3);
    /* blurred: across, then down (the bell's width grows with the 3D's scale, so it covers the same part of the picture) */
    qUseProgram(g_gprog_blur);
    qUniform1i(GL_.src, 0); qUniform2f(GL_.sz, (float)qw, (float)qh);
    float st = (float)S / 3.0f; if (st < 0.5f) st = 0.5f;
    for (int pass = 0; pass < 2; pass++) {
        float k = pass ? st * 0.45f : st;   /* (a wide bell, then a narrow one over it: a soft core and a long tail) */
        qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[2]); qBindTexture(GL_TEXTURE_2D, g_gtex[1]);
        qUniform2f(GL_.dir, k, 0.0f); qDrawArrays(GL_TRIANGLES, 0, 3);
        qBindFramebuffer(GL_FRAMEBUFFER, g_gfbo[1]); qBindTexture(GL_TEXTURE_2D, g_gtex[2]);
        qUniform2f(GL_.dir, 0.0f, k); qDrawArrays(GL_TRIANGLES, 0, 3);
    }
    /* added onto the picture */
    qBindFramebuffer(GL_FRAMEBUFFER, dst); qViewport(0, 0, PW, PH);
    qUseProgram(g_gprog_apply);
    qActiveTexture(GL_TEXTURE0); qBindTexture(GL_TEXTURE_2D, g_gtex[0]);
    qActiveTexture(GL_TEXTURE1); qBindTexture(GL_TEXTURE_2D, g_gtex[1]);
    qActiveTexture(GL_TEXTURE0);
    static float ks = -1, kg = -1;
    if (ks < 0) { const char *e = getenv("PH_GLOWK"); ks = e ? (float)atof(e) : 1.0f; kg = ks * 1.8f; }
    qUniform1i(GA.pic, 0); qUniform1i(GA.glow, 1); qUniform1f(GA.k, g_glow >= 2 ? kg : ks); qUniform2f(GA.gsz, (float)qw * 4.0f, (float)qh * 4.0f);
    qDrawArrays(GL_TRIANGLES, 0, 3);
}

/* the read-back picture into the software renderer's buffers, in bands of rows */
typedef struct { const u8 *rb; const GlFrame *f; int PW, PH; } RbJob;
static void rb_band(void *ctx, int k, int n) {
    const RbJob *J = ctx;
    for (int y = J->PH * k / n; y < J->PH * (k + 1) / n; y++) {
        const u8 *s = J->rb + (size_t)y * J->PW * 4;
        u16 *o = J->f->out + (size_t)y * J->f->stride; u8 *oa = J->f->out_alpha + (size_t)y * J->f->stride;
        for (int x = 0; x < J->PW; x++) { o[x] = (u16)(s[x * 4] | s[x * 4 + 1] << 8); oa[x] = s[x * 4 + 2]; }
    }
}
/* the bound picture (PW x PH) into out / out_alpha */
static int read_bound(u16 *out, u8 *out_alpha, int stride, int PW, int PH) {
    static u8 *rb; static size_t rbsz;
    size_t need = (size_t)PW * PH * 4;
    if (need > rbsz) { free(rb); rb = malloc(need); rbsz = rb ? need : 0; if (!rb) return 0; }
    qPixelStorei(GL_PACK_ALIGNMENT, 4);
    qReadPixels(0, 0, PW, PH, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    GlFrame f = {0}; f.out = out; f.out_alpha = out_alpha; f.stride = stride;
    RbJob J = {rb, &f, PW, PH};
    void pool_run(void (*fn)(void *, int, int), void *ctx);
    pool_run(rb_band, &J);   /* (on every core: millions of pixels at 6x-8x) */
    return 1;
}
/* A picture that was kept on the card (GlFrame.readback 0) is wanted in memory after
 * all (a scene that draws with it began): bring output picture `slot` back now.
 * 1 and its size / scale / widening when there was one. */
int gl3d_fetch(int slot, u16 *out, u8 *out_alpha, int stride, int *w, int *S, int *ext) {
    slot &= 1;
    if (g_state != 1 || g_opic[slot].S < 2) return 0;
    SDL_GLContext before = SDL_GL_GetCurrentContext(); SDL_Window *bwin = SDL_GL_GetCurrentWindow();
    if (before != g_ctx && SDL_GL_MakeCurrent(g_win, g_ctx) != 0) return 0;
    double t0 = host_seconds();
    qBindFramebuffer(GL_FRAMEBUFFER, g_ofbo[slot]);
    int ok = read_bound(out, out_alpha, stride, g_opic[slot].w, g_opic[slot].h);
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    perf_add(PF_GL_READ, host_seconds() - t0);
    if (before && before != g_ctx) SDL_GL_MakeCurrent(bwin, before);
    *w = g_opic[slot].w; *S = g_opic[slot].S; *ext = g_opic[slot].ext;
    return ok;
}
/* A piece of output picture `slot`, given in DS pixels of the screen (x may run into
 * the widescreen margins): each pixel as 0xIIRRGGBB, II = 0x80 | polygon ID where
 * something was drawn, 0 where nothing was. The piece is w*S x h*S; S is returned. */
int gl3d_fetch_ds(int slot, int x, int y, int w, int h, u32 *out, size_t cap, int *S_out) {
    slot &= 1;
    int S = g_opic[slot].S;
    if (g_state != 1 || S < 2) return 0;
    int px = (x + g_opic[slot].ext) * S, py = y * S, pw = w * S, ph = h * S;
    if (px < 0 || py < 0 || px + pw > g_opic[slot].w || py + ph > g_opic[slot].h || (size_t)pw * ph > cap) return 0;
    SDL_GLContext before = SDL_GL_GetCurrentContext(); SDL_Window *bwin = SDL_GL_GetCurrentWindow();
    if (before != g_ctx && SDL_GL_MakeCurrent(g_win, g_ctx) != 0) return 0;
    double t0 = host_seconds();
    qBindFramebuffer(GL_FRAMEBUFFER, g_ofbo[slot]);
    qPixelStorei(GL_PACK_ALIGNMENT, 4);
    qReadPixels(px, py, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, out);
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    for (size_t i = 0, n = (size_t)pw * ph; i < n; i++) {
        const u8 *s = (const u8 *)&out[i];
        u32 v = (u32)s[0] | (u32)s[1] << 8, id = s[3] & 63;
        if (!(v & 0x8000)) { out[i] = 0; continue; }
        u32 r = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31;
        out[i] = (0x80u | id) << 24 | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
    }
    perf_add(PF_GL_READ, host_seconds() - t0);
    if (before && before != g_ctx) SDL_GL_MakeCurrent(bwin, before);
    *S_out = S;
    return 1;
}
int gl3d_render(const Poly *const *order, int n, const GlFrame *f) {
    static int env = -1; if (env < 0) { const char *e = getenv("PH_GL3D"); env = e ? atoi(e) : 1; }   /* PH_GL3D=0: software */
    { static int tfe = -1; if (tfe < 0) { const char *e = getenv("PH_TEXFILTER"); tfe = e ? atoi(e) : 0; if (e) g_tex_filter = tfe; } }   /* (tests: a texture filter without the menu) */
    { static int se = -1; if (se < 0) { const char *e = getenv("PH_SUN"); se = e ? atoi(e) : 0; if (e) g_sun_shadows = se; } }   /* (tests: sun shadows without the menu) */
    { static int he = -1; if (he < 0) { extern int g_hd2d; const char *e = getenv("PH_HD2D"); he = e ? atoi(e) : 0; if (e) g_hd2d = he; } }
    { static int tf = -1; if (tf < 0) { extern int g_text_font; const char *e = getenv("PH_TEXTFONT"); tf = e ? atoi(e) : 0; if (e) g_text_font = tf; } }   /* (tests: the text font without the menu) */
    { static int hs = -1; if (hs < 0) { extern int g_hd2d_style; const char *e = getenv("PH_HD2DSTYLE"); hs = e ? atoi(e) : 0; if (e) g_hd2d_style = hs; } }   /* (tests: the 2D filter without the menu) */
    if (!g_gl3d || !env || g_state == 0) return 0;
    SDL_GLContext before = SDL_GL_GetCurrentContext(); SDL_Window *bwin = SDL_GL_GetCurrentWindow();
    if (g_state < 0 && !init()) return 0;
    if (before != g_ctx && SDL_GL_MakeCurrent(g_win, g_ctx) != 0) { fail("couldn't switch to the OpenGL context"); return 0; }
    double t_start = host_seconds();
    int S = f->S, W = 256 + 2 * f->ext, PW = W * S, PH = 192 * S;
    u32 disp = f->disp3d;
    if (!targets(PW, PH, S)) goto out_fail;
    hd_collect();
    GS.tex = 0xFFFFFFFFu;   /* (an upload above may have bound another texture) */

    /* the vertices */
    int nvtx = 0;
    for (int i = 0; i < n; i++) nvtx += order[i]->nv;
    if (nvtx * VTXF > g_vtxcap) { free(g_vtx); g_vtxcap = nvtx * VTXF + VTXF * 1024; g_vtx = malloc((size_t)g_vtxcap * 4); if (!g_vtx) { g_vtxcap = 0; goto out_fail; } }
    float *q = g_vtx;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < order[i]->nv; k++) {
            const Vtx *v = &order[i]->v[k];
            *q++ = v->sx; *q++ = v->sy; *q++ = v->sz; *q++ = (float)v->w;
            *q++ = (float)v->r; *q++ = (float)v->g; *q++ = (float)v->b; *q++ = (float)v->s; *q++ = (float)v->t;
            *q++ = (float)v->x / 4096.0f; *q++ = (float)v->y / 4096.0f; *q++ = (float)v->w / 4096.0f;
        }
    qBindVertexArray(g_vao);
    qBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    qBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)nvtx * VTXF * 4, g_vtx, GL_STREAM_DRAW);
    int sun = g_sun_shadows && sun_pass(order, n, f);   /* (the sun's shadow map, before this picture) */
    { static int ge = -2; if (ge == -2) { const char *e = getenv("PH_GLOW"); ge = e ? atoi(e) : -1; if (ge >= 0) g_glow = ge; } }   /* (tests) */
    int glow = g_glow > 0 && glow_ready();

    /* clear */
    qBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    qViewport(0, 0, PW, PH);
    qDisable(GL_SCISSOR_TEST); qDisable(GL_CULL_FACE); qDisable(GL_BLEND);
    qEnable(GL_MULTISAMPLE);
    qColorMask(1, 1, 1, 1); qDepthMask(1); qStencilMask(0xFF);
    u32 clr = reg32(f, 0x350);
    int cid = (clr >> 24) & 63, ca = (clr >> 16) & 31;
    u32 cdepth = reg16(f, 0x354) & 0x7FFF;
    cdepth = (cdepth * 0x200) + ((cdepth + 1) / 0x8000) * 0x1FF;
    {
        float c0[4] = {(clr & 31) / 31.0f, ((clr >> 5) & 31) / 31.0f, ((clr >> 10) & 31) / 31.0f, ca ? 1.0f : 0.0f};
        float c1[4] = {ca / 31.0f, (clr >> 15) & 1 ? 0.0f : 1.0f, cid / 63.0f, 0.0f};
        qClearBufferfv(GL_COLOR, 0, c0); qClearBufferfv(GL_COLOR, 1, c1);
        { static const float z4[4] = {0, 0, 0, 0}; qClearBufferfv(GL_COLOR, 2, z4); }
        g_gmask = -1; s_gmask(0);
        qClearBufferfi(GL_DEPTH_STENCIL, 0, (float)cdepth / 16777216.0f, 0);
    }

    /* the polygons, in the DS's order */
    qUseProgram(g_prog);
    qUniform2f(U.size, (float)W, 192.0f);
    qUniform1i(U.disp, (int)disp);
    qUniform1i(U.aref, f->regs[0x340 - 0x300] & 31);
    qUniform1i(U.S, S);
    qUniform1i(U.tex, 0);
    { GLint toon[32]; for (int i = 0; i < 32; i++) toon[i] = reg16(f, 0x380 + i * 2); qUniform1iv(U.toon, 32, toon); }
    qUniform1i(U.light, 0);
    qUniform1f(U.glowlo, 0.42f);
    if (sun) {   /* the shadow map, and how dark a shadow is */
        static float dark = -1, bias = -1;
        if (dark < 0) { const char *e = getenv("PH_SUNDARK"); dark = e ? (float)atof(e) : 0.55f; e = getenv("PH_SUNBIAS"); bias = e ? (float)atof(e) : 0.002f; }
        qActiveTexture(GL_TEXTURE5); qBindTexture(GL_TEXTURE_2D, g_stex);
        qUniform1i(U.smap, 5); qUniform4fv(U.lm, 3, g_lm); qUniform1f(U.sdark, dark); qUniform1f(U.stex, 1.0f / SMAP); qUniform1f(U.sbias, bias);
        qUniform1f(U.sreach, g_sun_game ? g_sun_reach : g_sun_reach_own);
    }
    qActiveTexture(GL_TEXTURE0);
    qEnable(GL_DEPTH_TEST); qEnable(GL_STENCIL_TEST);
    g_prev_mask = 0;
    gs_reset();
    qUniform1i(U.sun, 0);
    int first = 0;
    for (int i = 0; i < n; first += order[i]->nv, i++) {
        const Poly *p = order[i];
        int alpha = (p->attr >> 16) & 31, mode = (p->attr >> 4) & 3, id = (p->attr >> 24) & 63;
        int fmt = (disp & 1) ? (p->tex >> 26) & 7 : 0;
        int wire = alpha == 0; if (wire) alpha = 31;
        int is_mask = mode == 3 && id == 0, is_shadow = mode == 3 && id != 0;
        if (sun && mode == 3) continue;   /* (the DS's round shadows: the sun's take their place) */
        /* (light and see-through things take no shadow: a glow, a beam or a haze is light itself, and what is behind a
         * see-through surface has had its own shadow already, so it was darkened twice. Playtest, the Tower: the glowing
         * light below the rim had the shadows of a pole and the rim across it. PH_SUNALL gives the old way) */
        { static int all = -1; if (all < 0) all = getenv("PH_SUNALL") != NULL;
          int see = alpha != 31 || fmt == 1 || fmt == 6;
          u1(K_SUN, U.sun, sun && persp(p) && (all || !see)); }
        int depth_eq = (p->attr >> 14) & 1;
        GLenum prim = wire ? GL_LINE_LOOP : GL_TRIANGLE_FAN;
        u1(K_MODE, U.mode, mode); u1(K_ALPHA, U.alpha, alpha); u1(K_ID, U.polyid, id);
        u1(K_WBUF, U.wbuf, p->wbuffer); u1(K_ZBIAS, U.zbias, depth_eq ? -0x200 : 0);
        u1(K_NOFOG, U.nofog, (p->attr >> 15) & 1 ? 0 : 1);
        s_dfunc(depth_eq ? GL_LEQUAL : GL_LESS);
        /* texture */
        CTex *t = NULL;
        if (fmt) { int up = g_uploads; t = texture(p, f); if (g_uploads != up) GS.tex = 0xFFFFFFFFu; }   /* (an upload binds) */
        if (fmt && !t) fmt = 0;
        u1(K_FMT, U.fmt, fmt);
        if (t) {
            if (GS.tex != t->id) { GS.tex = t->id; qBindTexture(GL_TEXTURE_2D, t->id); }
            u2(K_TSIZE, U.tsize, 8 << ((p->tex >> 20) & 7), 8 << ((p->tex >> 23) & 7));
            u2(K_RSIZE, U.rsize, t->big ? t->w : 0, t->big ? t->h : 0);
            u1(K_WRAP, U.wrap, (int)((p->tex >> 16) & 15));
            u1(K_SMOOTH, U.smooth, g_tex_filter != TF_OFF);
            u1(K_HARD, U.hard, !p->repl && fmt != 1 && fmt != 6);
            if (g_tex_filter != TF_OFF) {   /* the texels this polygon covers, if within one tile */
                int s0 = p->v[0].s, s1 = s0, t0 = p->v[0].t, t1 = t0;
                for (int k = 1; k < p->nv; k++) { int a = p->v[k].s, b = p->v[k].t; if (a < s0) s0 = a; if (a > s1) s1 = a; if (b < t0) t0 = b; if (b > t1) t1 = b; }
                int TW = (8 << ((p->tex >> 20) & 7)) * 16, TH = (8 << ((p->tex >> 23) & 7)) * 16;
                #define FDIV(a, b) ((a) >= 0 ? (a) / (b) : -((-(a) + (b) - 1) / (b)))
                int one = FDIV(s0, TW) == FDIV(s1 - 1, TW) && FDIV(t0, TH) == FDIV(t1 - 1, TH) && s1 > s0 && t1 > t0;
                #undef FDIV
                if (one) qUniform4i(U.strect, s0, t0, s1, t1);   /* (as the polygon's coordinates: wrapped after clamping) */
                else qUniform4i(U.strect, 0, 0, -1, -1);
            }
        }
        /* the polygon's edges (edge marking), inside positive, in DS pixels */
        if (disp & 0x30) {
            float area = 0, e[30];
            for (int k = 0; k < p->nv; k++) { const Vtx *a = &p->v[k], *b = &p->v[(k + 1) % p->nv]; area += a->sx * b->sy - b->sx * a->sy; }
            int ne = 0;
            for (int k = 0; k < p->nv; k++) {
                const Vtx *a = &p->v[k], *b = &p->v[(k + 1) % p->nv];
                float A = -(b->sy - a->sy), B = b->sx - a->sx, C = (b->sy - a->sy) * a->sx - (b->sx - a->sx) * a->sy;
                float m = fabsf(A) > fabsf(B) ? fabsf(A) : fabsf(B);
                if (m < 1e-6f) continue;
                float sg = area > 0 ? 1.0f : -1.0f;
                e[ne * 3] = A * sg / m; e[ne * 3 + 1] = B * sg / m; e[ne * 3 + 2] = C * sg / m; ne++;
            }
            u1(K_NEDGE, U.nedge, ne);
            if (ne) qUniform3fv(U.edge, ne, e);
            GS.yr_open = 0; qUniform2f(U.yr, p->ymin, p->ymax);
        } else { u1(K_NEDGE, U.nedge, 0); if (!GS.yr_open) { GS.yr_open = 1; qUniform2f(U.yr, -1e9f, 1e9f); } }

        if (is_mask) {   /* marks the stencil where it fails the depth test */
            if (!g_prev_mask) { s_smask(0x80); qClearStencil(0); qClear(GL_STENCIL_BUFFER_BIT); }
            g_prev_mask = 1;
            s_cmask(0, 0); s_dmask(0); s_smask(0x80);
            s_sfunc(GL_ALWAYS, 0x80, 0x80); s_sop(GL_KEEP, GL_REPLACE, GL_KEEP);
            draw(p, first, D_STENCIL, prim);
            s_cmask(15, 15);
            continue;
        }
        g_prev_mask = 0;
        if (is_shadow) {   /* not on its own caster: unmark the pixels with its ID */
            s_cmask(0, 0); s_dmask(0); s_smask(0x80); s_dfunc(GL_ALWAYS);
            s_sfunc(GL_EQUAL, id, 0x3F); s_sop(GL_KEEP, GL_KEEP, GL_ZERO);
            draw(p, first, D_STENCIL, prim);
            s_cmask(15, 15); s_dfunc(depth_eq ? GL_LEQUAL : GL_LESS);
        }
        int tfmt = t ? fmt : 0;
        int can_opaque = alpha == 31;
        int can_trans = alpha < 31 || (tfmt && mode != 1 && (tfmt == 1 || tfmt == 6 || p->repl));
        if (can_opaque) {
            s_blend(0); s_dmask(1); s_smask(0x7F);
            if (is_shadow) s_sfunc(GL_EQUAL, 0x80 | id, 0x80); else s_sfunc(GL_ALWAYS, id, 0x7F);
            s_sop(GL_KEEP, GL_KEEP, GL_REPLACE);
            if (glow) s_gmask(1);   /* (a solid polygon in front puts out the glow behind it) */
            draw(p, first, D_OPAQUE, prim);
            if (glow) s_gmask(0);
        }
        if (can_trans) {
            int ref = is_shadow ? 0xC0 | id : 0x40 | id;
            if (is_shadow) s_sfunc(GL_EQUAL, ref, 0x80); else s_sfunc(GL_NOTEQUAL, ref, 0x7F);
            s_smask(0); s_dmask(0);
            s_cmask(15, 0);
            if (disp & 8) {
                /* over something: c*(a+1)/32 + under*(31-a)/32; over nothing: c */
                s_blend(1); s_beq(GL_FUNC_ADD);
                s_bfunc(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                draw(p, first, D_BLEND, prim);
                s_bfunc(GL_ONE_MINUS_DST_ALPHA, GL_ONE, GL_ONE, GL_ONE);
                draw(p, first, D_FILL, prim);
            } else {
                s_blend(0);
                draw(p, first, D_REPLACE, prim);
            }
            /* alpha = the larger, fog only if both fogged, then the depth and stencil */
            s_cmask(0, 11);   /* (alpha, fog flag, and the ID in the alpha channel) */
            s_blend(1); s_beq(GL_MAX);
            s_dmask((p->attr >> 11) & 1); s_smask(0x7F); s_sop(GL_KEEP, GL_KEEP, GL_REPLACE);
            if (glow) {   /* (its glow: the brighter of it and what glowed there, GL_MAX). Only small lights glow: a sky,
                           * a sea, a beam of light filling a doorway are see-through and bright too, and would wash the
                           * picture out: a polygon whose box on the screen is over 40 x 40 DS pixels (or 1,200 of area)
                           * gives none */
                float bx0 = 1e9f, bx1 = -1e9f;
                for (int k = 0; k < p->nv; k++) { if (p->v[k].sx < bx0) bx0 = p->v[k].sx; if (p->v[k].sx > bx1) bx1 = p->v[k].sx; }
                float bw = bx1 - bx0, bh = p->ymax - p->ymin;
                float on = (bw <= 40 && bh <= 40 && bw * bh <= 1200) ? 1.0f : 0.0f;
                if (on != GS.glowon) { GS.glowon = on; qUniform1f(U.glowon, on); }
                s_gmask(1);
            }
            draw(p, first, D_ATTR, prim);
            if (glow) s_gmask(0);
            s_beq(GL_FUNC_ADD); s_blend(0);
            s_cmask(15, 15);
        }
    }

    /* edge marking, fog, anti-aliasing: the finished picture */
    qDisable(GL_DEPTH_TEST); qDisable(GL_STENCIL_TEST); qDisable(GL_BLEND);
    qColorMask(1, 1, 1, 1);
    int slot = f->slot == 2 ? 2 : f->slot & 1;
    { static int de = -2; if (de == -2) { const char *e = getenv("PH_DOF"); de = e ? atoi(e) : -1; } if (de >= 0) { g_dof = de != 0; if (de == 2) g_cine_now = 1; } }   /* (tests; 2: as if a cutscene) */
    int dof = g_dof && g_cine_now && dof_ready();
    GLuint out1 = dof ? g_dfbo : g_ofbo[slot];   /* (with the focus: the finished picture goes to its buffer first, see dof_pass) */
    qBindFramebuffer(GL_FRAMEBUFFER, glow ? g_gfbo[0] : out1);   /* (with the glow: a picture between, see glow_pass) */
    qViewport(0, 0, PW, PH);
    qUseProgram(g_post);
    qActiveTexture(GL_TEXTURE0); qBindTexture(GL_TEXTURE_2D_MULTISAMPLE, g_t0);
    qActiveTexture(GL_TEXTURE1); qBindTexture(GL_TEXTURE_2D_MULTISAMPLE, g_t1);
    qActiveTexture(GL_TEXTURE2); qBindTexture(GL_TEXTURE_2D_MULTISAMPLE, g_tz);
    qActiveTexture(GL_TEXTURE0);
    qUniform1i(P.c0, 0); qUniform1i(P.c1, 1); qUniform1i(P.z, 2);
    qUniform1i(P.ns, g_ns); qUniform1i(P.S, S); qUniform1i(P.disp, (int)disp); qUniform1i(P.cid, cid);
    qUniform2i(P.dim, PW, PH);
    { float ec[24]; for (int i = 0; i < 8; i++) { u16 c = reg16(f, 0x330 + i * 2); ec[i * 3] = c & 31; ec[i * 3 + 1] = (c >> 5) & 31; ec[i * 3 + 2] = (c >> 10) & 31; }
      qUniform3fv(P.edgec, 8, ec); }
    { GLint d[32]; for (int i = 0; i < 32; i++) d[i] = f->regs[0x360 - 0x300 + i] & 0x7F; qUniform1iv(P.fogd, 32, d);
      u32 fc = reg32(f, 0x358); float c[4] = {fc & 31, (fc >> 5) & 31, (fc >> 10) & 31, (fc >> 16) & 31}; qUniform4fv(P.fogc, 1, c);
      qUniform1i(P.fogshift, (disp >> 8) & 15); qUniform1i(P.fogofs, reg16(f, 0x35C) & 0x7FFF); }
    qDrawArrays(GL_TRIANGLES, 0, 3);
    if (glow) glow_pass(out1, PW, PH, S);
    if (dof) dof_pass(g_ofbo[slot], PW, PH, S);

    /* back to the CPU: row y of the picture is row y of the DS's screen */
    g_opic[slot].w = PW; g_opic[slot].h = PH; g_opic[slot].S = S; g_opic[slot].ext = f->ext; g_opic[slot].frame = g_frames;
    double t_read = host_seconds();
    perf_add(PF_GL_DRAW, t_read - t_start); perf_count(n, g_draws);
    int did_read = 0;
    if (f->readback) {
        did_read = 1;
        if (!read_bound(f->out, f->out_alpha, f->stride, PW, PH)) goto out_fail;
    }
    {
        /* (asked now and then: the question makes the driver wait for the card) */
        static u32 checks;
        GLenum err = (checks++ < 30 || checks % 120 == 0) ? qGetError() : GL_NO_ERROR;
        if (err != GL_NO_ERROR) { char why[64]; snprintf(why, sizeof why, "OpenGL error %04x", err); fail(why); }
    }
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    perf_add(PF_GL_READ, host_seconds() - t_read);
    {   static int on = -1, k; static long up, dr; if (on < 0) on = getenv("PH_HDPROF") != NULL;
        if (on) { up += g_uploads; dr += g_draws; if (++k == 50) { fprintf(stderr, "[gl3d] per frame: %ld draws, %.1f texture uploads, %d cached; filter %.1f ms for %d textures in 50 frames\n", dr / 50, up / 50.0, g_ncached, g_tf_ms, g_tf_n); k = 0; up = dr = 0; g_tf_ms = 0; g_tf_n = 0; } }
        g_uploads = g_draws = 0; }
    if (before && before != g_ctx) SDL_GL_MakeCurrent(bwin, before);
    return g_state == 1 ? (did_read ? 1 : 2) : 0;   /* 2: drawn, kept on the card only */
out_fail:
    if (before && before != g_ctx) SDL_GL_MakeCurrent(bwin, before);
    return 0;
}
/* ================================================================ the window
 * See gpu3d_poly.h (glshow_*). Pictures are textures with row 0 at the top; the
 * window is addressed in pixels from its top-left corner. */
static int g_show;                 /* the window is drawn here */
static char g_show_err[160];
static GLuint g_qprog, g_cprog, g_svao;
static struct { GLint dst, screen, src, mode, alpha, color, tex; } Q;
static struct { GLint hd, lo, mk, bl, S, ov, ovon; } C;
enum { NSLOT = 8 };
static struct { GLuint id; int w, h; } g_st[NSLOT];
static int g_ow, g_oh;
static GLuint g_ctex, g_cfbo, g_lotex, g_mktex, g_bltex, g_ovtex;
static const u32 *g_ov, *g_ovlo; static const u8 *g_ovmk; static u64 g_ovframe = ~0ull; static int g_ovw, g_ovh, g_ovtw, g_ovth, g_ovlive; static u32 g_ovver = ~0u, g_ovup = ~0u;   /* g_ov: to send; g_ovlive: the card's copy is this 2D's */
static int g_cw_, g_ch_, g_low, g_cS; static u64 g_cframe = ~0ull;

static const char *k_quad_vs =
    "#version 330 core\n"
    "uniform vec4 u_dst, u_src; uniform vec2 u_screen;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  vec2 p = u_dst.xy + c * u_dst.zw;\n"
    "  v_uv = u_src.xy + c * u_src.zw;\n"
    "  gl_Position = vec4(p.x / u_screen.x * 2.0 - 1.0, 1.0 - p.y / u_screen.y * 2.0, 0.0, 1.0);\n"
    "}\n";
static const char *k_quad_fs =
    "#version 330 core\n"
    "uniform sampler2D u_tex; uniform int u_mode; uniform float u_alpha; uniform vec4 u_color;\n"
    "in vec2 v_uv; out vec4 o;\n"
    "void main() {\n"
    "  if (u_mode == 3) { o = u_color; return; }\n"
    "  vec4 c = texture(u_tex, v_uv);\n"
    "  if (u_mode == 0) o = vec4(c.rgb, 1.0);\n"
    "  else if (u_mode == 1) o = vec4(c.rgb, c.a * u_alpha);\n"
    "  else o = c * u_alpha;\n"
    "}\n";
/* gpu2d.c hd_band, per pixel of the high-resolution picture: the 2D picture where
 * the 3D layer isn't on top, else the 3D colour, blended and brightened as the 2D
 * engine would (5-bit arithmetic, the same steps) */
static const char *k_comp_fs =
    "#version 330 core\n"
    "uniform sampler2D u_hd, u_lo, u_mk, u_bl, u_ov; uniform int u_S, u_ovon;\n"
    "out vec4 o;\n"
    "ivec3 bright(ivec3 c, int ev, bool up) { return up ? c + (((ivec3(31) - c) * ev) >> 4) : c - ((c * ev) >> 4); }\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy), q = p / u_S;\n"
    "  ivec4 mk = ivec4(texelFetch(u_mk, q, 0) * 255.0 + 0.5);\n"
    "  if (mk.r == 0 && u_ovon != 0) {\n"   /* the 2D filter: its picture over the 3D under this 2D (else the 2D as it was) */
    "    ivec4 t = ivec4(texelFetch(u_hd, p, 0) * 255.0 + 0.5); int h = t.r | (t.g << 8);\n"
    "    vec3 base = (h & 0x8000) != 0 ? vec3((ivec3(h & 31, (h >> 5) & 31, (h >> 10) & 31) << 3) | (ivec3(h & 31, (h >> 5) & 31, (h >> 10) & 31) >> 2)) / 255.0 : texelFetch(u_lo, q, 0).rgb;\n"
    "    vec4 v = texture(u_ov, (vec2(p) + 0.5) / vec2(textureSize(u_lo, 0) * u_S));\n"
    "    o = vec4(mix(base, v.rgb, v.a), 1.0); return;\n"
    "  }\n"
    "  if (mk.r == 0) { o = vec4(texelFetch(u_lo, q, 0).rgb, 1.0); return; }\n"
    "  ivec4 bl = ivec4(texelFetch(u_bl, q, 0) * 255.0 + 0.5);\n"
    "  int below = bl.r | (bl.g << 8);\n"
    "  ivec3 b3 = ivec3(below & 31, (below >> 5) & 31, (below >> 10) & 31);\n"
    "  ivec4 t = ivec4(texelFetch(u_hd, p, 0) * 255.0 + 0.5);\n"
    "  int h = t.r | (t.g << 8), a = t.b, k = mk.r;\n"
    "  ivec3 c = ivec3(h & 31, (h >> 5) & 31, (h >> 10) & 31);\n"
    "  if ((h & 0x8000) == 0) c = b3;\n"
    "  else if (k == 2 || (k == 1 && a < 31 && a > 0)) { if (a < 31) c = (c * (a + 1) + b3 * (31 - a)) >> 5; }\n"
    "  else if (k == 3) c = min((c * mk.b + b3 * mk.a) >> 4, ivec3(31));\n"
    "  if (mk.g != 0) c = bright(c, mk.g & 31, (mk.g & 0x20) != 0);\n"
    "  if (bl.a == 1) c = bright(c, bl.b, true);\n"
    "  else if (bl.a == 2) c = bright(c, bl.b, false);\n"
    "  o = vec4(vec3((c << 3) | (c >> 2)) / 255.0, 1.0);\n"
    "}\n";

/* ---------------------------------------------------------------- screen filters (Settings > Display)
 * The window is drawn into a picture of its own size, then onto the window through one pass: edge smoothing (an
 * FXAA-style blend along edges at the window's pixels; the DS's own pixel steps are the 2D and texture filters'
 * work), DS screen colours, and a screen look over the DS pixel grid (scanlines, an LCD grid or a CRT's lines, mask,
 * glow and darker corners). Written for the port. All off by default; the graphics card's
 * window only (Compatible shows none). The grid comes from the frontend (glshow_post_grid): where the game's picture
 * starts and how many window pixels a DS pixel is, so the lines follow the DS's 192 rows however the picture is sized. */
int g_screen_fx, g_screen_fx_k = 75, g_ds_colors, g_edge_aa;   /* look 0 off / 1 scanlines / 2 LCD grid / 3 CRT; strength %; 0/1; 0/1 */
static GLuint g_pprog, g_ptex, g_pfbo; static int g_ptw, g_pth, g_pon, g_pdone;
static struct { GLint src, size, fx, k, aa, ds, grid, st; } SF;
static float g_grid[3] = {0, 0, 4};
void glshow_post_grid(float ox, float oy, float pitch) { g_grid[0] = ox; g_grid[1] = oy; g_grid[2] = pitch > 0.5f ? pitch : 4; }
static const char *k_screen_fs =
    "#version 330 core\n"
    "uniform sampler2D u_src; uniform vec2 u_size; uniform int u_fx, u_aa, u_ds; uniform float u_k, u_st; uniform vec3 u_grid;\n"
    "out vec4 o;\n"
    "vec3 at(vec2 p) { return texture(u_src, p / u_size).rgb; }\n"
    "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    /* edge smoothing: where the contrast round a pixel is high, blend along the edge's direction (the direction from the
     * diagonal neighbours' lightness, the blend kept inside the neighbourhood's range so text and thin lines hold) */
    "vec3 smoothed(vec2 p) {\n"
    "  vec3 c = at(p); float l = lum(c), t = u_st;\n"
    "  float n = lum(at(p + vec2(0, t))), s = lum(at(p - vec2(0, t))), e = lum(at(p + vec2(t, 0))), w = lum(at(p - vec2(t, 0)));\n"
    "  float lo = min(l, min(min(n, s), min(e, w))), hi = max(l, max(max(n, s), max(e, w)));\n"
    "  if (hi - lo < max(0.05, hi * 0.125)) return c;\n"
    "  float nw = lum(at(p + vec2(-t, t))), ne = lum(at(p + vec2(t, t))), sw = lum(at(p + vec2(-t, -t))), se = lum(at(p + vec2(t, -t)));\n"
    "  vec2 d = vec2((sw + se) - (nw + ne), (nw + sw) - (ne + se));\n"
    "  float r = 1.0 / (min(abs(d.x), abs(d.y)) + max((nw + ne + sw + se) * 0.03, 0.008));\n"
    "  d = clamp(d * r, vec2(-6.0), vec2(6.0)) * t;\n"
    "  vec3 a = 0.5 * (at(p - d / 6.0) + at(p + d / 6.0));\n"
    "  vec3 b = 0.5 * a + 0.25 * (at(p - d * 0.5) + at(p + d * 0.5));\n"
    "  float lb = lum(b);\n"
    "  return (lb < lo || lb > hi) ? a : b;\n"
    "}\n"
    /* the DS's screen: its colours in light (gamma 2.2) mixed a little into each other and the range narrowed (a
     * backlit TN screen of 2004-08: duller reds and greens, greyer blacks, whites not quite white), shown again at a
     * flatter gamma. An approximation by eye, not a measured profile. */
    "vec3 ds(vec3 c) {\n"
    "  vec3 l = pow(c, vec3(2.2));\n"
    "  l = mat3(0.86, 0.04, 0.02,  0.10, 0.86, 0.08,  0.04, 0.10, 0.90) * l;\n"
    "  vec3 o = pow(clamp(l, 0.0, 1.0), vec3(1.0 / 2.15));\n"
    "  o = mix(vec3(dot(o, vec3(0.299, 0.587, 0.114))), o, 0.88);\n"   /* a little less saturated */
    "  return 0.025 + 0.95 * o;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = gl_FragCoord.xy;\n"
    "  vec3 c = u_aa != 0 ? smoothed(p) : at(p);\n"
    "  if (u_ds != 0) c = ds(c);\n"
    "  if (u_fx != 0) {\n"
    "    float pitch = u_grid.z, k = u_k * clamp((pitch - 1.5) / 1.5, 0.0, 1.0);\n"   /* (fades out where a DS pixel is under 3 window pixels) */
    "    vec2 g = (vec2(p.x, u_size.y - p.y) - u_grid.xy) / pitch;\n"   /* DS pixels from the picture's top-left */
    "    vec2 f = fract(g);\n"
    "    if (u_fx == 2) {\n"   /* LCD grid: thin dark lines between the DS's pixels, both ways */
    "      vec2 e = min(f, 1.0 - f) * pitch;\n"
    "      float lw = max(0.7, pitch * 0.11), m = smoothstep(0.0, lw, min(e.x, e.y));\n"
    "      c *= mix(1.0, 0.45 + 0.55 * m, k) * (1.0 + 0.10 * k);\n"
    "    } else {\n"   /* scanlines: each DS row bright in the middle, dark at its edges */
    "      float s = max(sin(3.14159265 * f.y), 0.0);\n"
    "      float kl = k * (u_fx == 3 ? 0.85 : 0.9), line = mix(1.0, 0.18 + 0.82 * sqrt(s), kl), mean = 1.0 - kl * 0.1035;\n"
    "      vec3 lit = c;\n"
    "      if (u_fx == 3) {\n"   /* CRT: a little glow of the neighbouring light, an aperture-grille mask, darker corners */
    "        vec3 glow = (at(p + vec2(2, 0)) + at(p - vec2(2, 0)) + at(p + vec2(0, 2)) + at(p - vec2(0, 2))) * 0.25;\n"
    "        lit = c + max(glow - 0.35, 0.0) * 0.35 * k;\n"
    "        int i = int(mod(p.x, 3.0));\n"
    "        vec3 mask = i == 0 ? vec3(1.0, 0.72, 0.72) : i == 1 ? vec3(0.72, 1.0, 0.72) : vec3(0.72, 0.72, 1.0);\n"
    "        lit *= mix(vec3(1.0), mask, 0.55 * k) / (1.0 - 0.55 * k * 0.1867);\n"
    "        vec2 q = p / u_size - 0.5;\n"
    "        lit *= 1.0 - 0.35 * k * pow(clamp(length(q * vec2(1.0, 1.25)) * 1.25, 0.0, 1.0), 3.0);\n"
    "      }\n"
    "      c = lit * line / mean;\n"
    "    }\n"
    "  }\n"
    "  o = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";
static void tex_params_post(void);
static int post_wanted(void) { return g_pprog && (g_screen_fx || g_ds_colors || g_edge_aa); }
/* the window's own picture, while a filter is on (size kept with the window) */
static void post_target(void) {
    { static int te = 0; if (!te) { te = 1; const char *e = getenv("PH_SCREENFX");   /* (tests: look,colours,smoothing,strength) */
        if (e) { int v[4] = {0, 0, 0, 75}; sscanf(e, "%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]); g_screen_fx = v[0] & 3; g_ds_colors = v[1]; g_edge_aa = v[2]; g_screen_fx_k = v[3] < 25 ? 25 : v[3] > 100 ? 100 : v[3]; } } }
    if (!post_wanted()) { g_pon = 0; return; }
    static int fail_w = -1, fail_h = -1;
    if (g_ow == fail_w && g_oh == fail_h) { g_pon = 0; return; }   /* (that size failed: the plain window, no retry each frame) */
    if (!g_ptex || g_ptw != g_ow || g_pth != g_oh) {
        if (!g_ptex) { qGenTextures(1, &g_ptex); qGenFramebuffers(1, &g_pfbo); }
        qActiveTexture(GL_TEXTURE0);
        qBindTexture(GL_TEXTURE_2D, g_ptex);
        qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_ow, g_oh, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
        tex_params_post();
        qBindFramebuffer(GL_FRAMEBUFFER, g_pfbo);
        qFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_ptex, 0);
        if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            qBindFramebuffer(GL_FRAMEBUFFER, 0); g_pon = 0; g_ptw = 0;
            if (g_ow > 0 && g_oh > 0) fprintf(stderr, "[show] no screen filters at %dx%d (the card took no picture that size)\n", g_ow, g_oh);
            fail_w = g_ow; fail_h = g_oh; return;
        }
        g_ptw = g_ow; g_pth = g_oh;
    }
    g_pon = 1;
}
/* the picture through the filters onto the window (once a frame: before it is read or shown) */
static void post_finish(void) {
    if (!g_pon || g_pdone) return;
    g_pdone = 1;
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    qViewport(0, 0, g_ow, g_oh);
    qDisable(GL_BLEND); qDisable(GL_DEPTH_TEST); qDisable(GL_STENCIL_TEST); qDisable(GL_SCISSOR_TEST);
    qColorMask(1, 1, 1, 1);
    qBindVertexArray(g_svao);
    qUseProgram(g_pprog);
    qActiveTexture(GL_TEXTURE0);
    qBindTexture(GL_TEXTURE_2D, g_ptex);
    qUniform1i(SF.src, 0);
    qUniform2f(SF.size, (float)g_ow, (float)g_oh);
    qUniform1i(SF.fx, g_screen_fx & 3);
    qUniform1f(SF.k, (float)(g_screen_fx_k < 10 ? 10 : g_screen_fx_k > 100 ? 100 : g_screen_fx_k) / 100.0f);
    qUniform1i(SF.aa, g_edge_aa != 0);
    qUniform1f(SF.st, 1.0f);   /* (the step in window pixels: wider steps speckle text and don't round the DS's own pixel steps) */
    qUniform1i(SF.ds, g_ds_colors != 0);
    qUniform3fv(SF.grid, 1, g_grid);
    qDrawArrays(GL_TRIANGLES, 0, 3);
    qColorMask(1, 1, 1, 0);
}

int glshow_active(void) { return g_show; }
const char *glshow_error(void) { return g_show_err; }
int glshow_start(void *sdl_window) {
    SDL_Window *w = sdl_window;
    static int env = -2; if (env == -2) { const char *e = getenv("PH_GLSHOW"); env = e ? atoi(e) : -1; }
    if (env == 0) { snprintf(g_show_err, sizeof g_show_err, "switched off (PH_GLSHOW=0)"); return 0; }
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    SDL_GLContext c = SDL_GL_CreateContext(w);
    SDL_GL_ResetAttributes();
    if (!c) { snprintf(g_show_err, sizeof g_show_err, "no OpenGL 3.3 (%s)", SDL_GetError()); return 0; }
    SDL_GL_MakeCurrent(w, c);
    if (!load_funcs()) { snprintf(g_show_err, sizeof g_show_err, "OpenGL is missing %s", g_missing); SDL_GL_DeleteContext(c); return 0; }
    g_qprog = link(k_quad_vs, k_quad_fs);
    g_cprog = link(k_post_vs, k_comp_fs);
    if (!g_qprog || !g_cprog) { snprintf(g_show_err, sizeof g_show_err, "the window's shaders didn't compile"); SDL_GL_DeleteContext(c); return 0; }
    g_pprog = link(k_post_vs, k_screen_fs);   /* (the screen filters: none without it) */
    if (g_pprog) {
#define L(f) SF.f = qGetUniformLocation(g_pprog, "u_" #f);
        L(src) L(size) L(fx) L(k) L(aa) L(ds) L(grid) L(st)
#undef L
    } else fprintf(stderr, "[show] the screen filters' shader didn't compile: no screen filters\n");
#define L(f) Q.f = qGetUniformLocation(g_qprog, "u_" #f);
    L(dst) L(screen) L(src) L(mode) L(alpha) L(color) L(tex)
#undef L
#define L(f) C.f = qGetUniformLocation(g_cprog, "u_" #f);
    L(hd) L(lo) L(mk) L(bl) L(S) L(ov) L(ovon)
#undef L
    qGenVertexArrays(1, &g_svao);
    SDL_GL_SetSwapInterval(0);   /* (the frame loop paces itself) */
    g_swin = w; g_sctx = c; g_show = 1;
    fprintf(stderr, "[show] the window is drawn with OpenGL: %s, %s\n", (const char *)qGetString(GL_RENDERER), (const char *)qGetString(GL_VERSION));
    return 1;
}
/* the state every draw here relies on (the 3D renderer leaves its own behind) */
static void show_state(void) {
    qBindFramebuffer(GL_FRAMEBUFFER, g_pon ? g_pfbo : 0);
    qViewport(0, 0, g_ow, g_oh);
    qDisable(GL_DEPTH_TEST); qDisable(GL_STENCIL_TEST); qDisable(GL_SCISSOR_TEST); qDisable(GL_CULL_FACE); qDisable(GL_MULTISAMPLE);
    qColorMask(1, 1, 1, 0); qDepthMask(0);
    qBindVertexArray(g_svao);
    qUseProgram(g_qprog);
    qActiveTexture(GL_TEXTURE0);
    qUniform1i(Q.tex, 0);
    qUniform2f(Q.screen, (float)g_ow, (float)g_oh);
    qBlendEquation(GL_FUNC_ADD);
}
void glshow_begin(int ow, int oh) {
    g_ow = ow; g_oh = oh;
    post_target(); g_pdone = 0;
    show_state();
    qDisable(GL_BLEND);
    qColorMask(1, 1, 1, 1);
    qClearColor(0, 0, 0, 1);
    qClear(GL_COLOR_BUFFER_BIT);
    qColorMask(1, 1, 1, 0);   /* (the window stays opaque whatever the pictures' alpha: some desktops show through it) */
}
static void tex_params_post(void) {
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}
static void tex_params(int smooth) {
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}
int glshow_texture(int slot, int w, int h) {
    if (slot < 0 || slot >= NSLOT) return 0;
    if (g_st[slot].id && g_st[slot].w == w && g_st[slot].h == h) return 0;
    if (!g_st[slot].id) qGenTextures(1, &g_st[slot].id);
    qActiveTexture(GL_TEXTURE0);
    qBindTexture(GL_TEXTURE_2D, g_st[slot].id);
    qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    tex_params(1);
    g_st[slot].w = w; g_st[slot].h = h;
    return 1;
}
void glshow_upload(int slot, int x, int y, int w, int h, const u32 *argb, int stride) {
    if (slot < 0 || slot >= NSLOT || !g_st[slot].id || w <= 0 || h <= 0) return;
    qActiveTexture(GL_TEXTURE0);
    qBindTexture(GL_TEXTURE_2D, g_st[slot].id);
    qPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    qPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
    qTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_BGRA, GL_UNSIGNED_BYTE, argb);
    qPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}
static void quad(GLuint tex, int tw, int th, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, int blend, int alpha, int smooth) {
    show_state();
    qBindTexture(GL_TEXTURE_2D, tex);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    if (blend == 0) qDisable(GL_BLEND);
    else {
        qEnable(GL_BLEND);
        if (blend == 1) qBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        else qBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    qUniform1i(Q.mode, blend);
    qUniform1f(Q.alpha, (float)alpha / 255.0f);
    qUniform4f(Q.dst, dx, dy, dw, dh);
    qUniform4f(Q.src, sx / tw, sy / th, sw / tw, sh / th);
    qDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
void glshow_draw(int slot, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, int blend, int alpha, int smooth) {
    if (slot < 0 || slot >= NSLOT || !g_st[slot].id) return;
    quad(g_st[slot].id, g_st[slot].w, g_st[slot].h, sx, sy, sw, sh, dx, dy, dw, dh, blend, alpha, smooth);
}
void glshow_fill(float x, float y, float w, float h, u32 argb) {
    show_state();
    float a = (float)(argb >> 24) / 255.0f;
    if (a >= 0.999f) qDisable(GL_BLEND);
    else { qEnable(GL_BLEND); qBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
    qUniform1i(Q.mode, 3);
    qUniform4f(Q.color, (float)((argb >> 16) & 255) / 255.0f, (float)((argb >> 8) & 255) / 255.0f, (float)(argb & 255) / 255.0f, a);
    qUniform4f(Q.dst, x, y, w, h);
    qDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
void glshow_present(void) { post_finish(); SDL_GL_SwapWindow(g_swin); }
int glshow_read(u32 *argb, int w, int h) {
    if (!g_show || w != g_ow || h != g_oh) return 0;
    post_finish();
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    qReadBuffer(GL_BACK);
    qPixelStorei(GL_PACK_ALIGNMENT, 4);
    qReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, argb);
    for (int y = 0; y < h / 2; y++)   /* (the window's rows run bottom-up) */
        for (int x = 0; x < w; x++) { u32 t = argb[y * w + x]; argb[y * w + x] = argb[(h - 1 - y) * w + x]; argb[(h - 1 - y) * w + x] = t; }
    for (int i = 0; i < w * h; i++) argb[i] |= 0xFF000000u;
    return 1;
}

/* a DS-size helper texture for the composition (RGBA8, nearest) */
static void small_tex(GLuint *id, int unit, int w, int h, int realloc, GLenum fmt, const void *px) {
    qActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    if (!*id) { qGenTextures(1, id); realloc = 1; }
    qBindTexture(GL_TEXTURE_2D, *id);
    qPixelStorei(GL_UNPACK_ALIGNMENT, 4); qPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (realloc) { qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, fmt, GL_UNSIGNED_BYTE, px); tex_params(0); }
    else qTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, GL_UNSIGNED_BYTE, px);
}
/* The 2D filter (Settings > Display > 2D filter, single.c): the 2D where the 3D isn't on top (the
 * notes' kind 0) enlarged by the HD filter to this picture's scale and laid over it, edges blended
 * into the 3D under them. Worked out here from the composition's own inputs, so the 2D engine's
 * code (gpu2d.c, part of the save states' fixed core) is unchanged. NULL when off, or with "all
 * but the HUD" while playing (then this picture holds the field HUD). */
const u32 *single_hd2d(const u32 *src, int w, int h, int k, int hud, int *k_out, u32 *version);
int gs_mode(void);
static void glshow_hd_overlay(const u32 *ov, int w, int h, u32 version);
static void hd2d_overlay(const u32 *lo, const u8 *mk, int W, int S) {
    extern int g_hd2d; int tf_active(void);
    static u32 *src; static int cap;
    const u32 *ov = NULL; int k = 0; u32 ver = 0;
    if ((g_hd2d || tf_active()) && S >= 2) {
        if (W * 192 > cap) { free(src); src = malloc((size_t)W * 192 * 4); cap = src ? W * 192 : 0; }
        if (src) {
            for (int i = 0; i < W * 192; i++) src[i] = mk[i * 4] ? 0 : (lo[i] | 0xFF000000u);
            ov = single_hd2d(src, W, 192, S, gs_mode() == 2, &k, &ver);
        }
    }
    glshow_hd_overlay(ov, ov ? W * k : 0, ov ? 192 * k : 0, ver);
}
static void glshow_hd_overlay(const u32 *ov, int w, int h, u32 version) { g_ov = ov; g_ovlive = ov != NULL; if (ov) { g_ovw = w; g_ovh = h; g_ovver = version; } }
int glshow_hd_compose(int slot, const u32 *lo, int W, int ext, const u8 *mk, const u8 *bl, int *w, int *h, int *scale) {
    slot = slot == 2 ? 2 : slot & 1;
    if (!g_show || g_state != 1) { if (getenv("PH_GLDBG")) fprintf(stderr, "[show] hd: show %d state %d\n", g_show, g_state); return 0; }
    int S = g_opic[slot].S;
    if (S < 2 || g_opic[slot].w != W * S || g_opic[slot].ext != ext) {
        if (getenv("PH_GLDBG")) fprintf(stderr, "[show] hd slot %d: S %d w %d (want %d) ext %d (want %d) age %d\n", slot, S, g_opic[slot].w, W * S, g_opic[slot].ext, ext, (int)(g_frames - g_opic[slot].frame));
        return 0;
    }
    double t0 = host_seconds();
    int PW = W * S, PH = 192 * S;
    if (!g_ctex || g_cw_ != PW || g_ch_ != PH) {
        if (!g_ctex) { qGenTextures(1, &g_ctex); qGenFramebuffers(1, &g_cfbo); }
        qActiveTexture(GL_TEXTURE0);
        qBindTexture(GL_TEXTURE_2D, g_ctex);
        qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, PW, PH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        tex_params(1);
        qBindFramebuffer(GL_FRAMEBUFFER, g_cfbo);
        qFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_ctex, 0);
        if (qCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { g_cw_ = 0; return 0; }
        g_cw_ = PW; g_ch_ = PH;
    }
    if (lo != g_ovlo || mk != g_ovmk || g_frames != g_ovframe) { hd2d_overlay(lo, mk, W, S); g_ovlo = lo; g_ovmk = mk; g_ovframe = g_frames; }   /* (once per composition: the pictures in between reuse it) */
    int re = g_low != W;
    small_tex(&g_lotex, 1, W, 192, re, GL_BGRA, lo);
    small_tex(&g_mktex, 2, W, 192, re, GL_RGBA, mk);
    small_tex(&g_bltex, 3, W, 192, re, GL_RGBA, bl);
    g_low = W;
    qBindFramebuffer(GL_FRAMEBUFFER, g_cfbo);
    qViewport(0, 0, PW, PH);
    qDisable(GL_DEPTH_TEST); qDisable(GL_STENCIL_TEST); qDisable(GL_SCISSOR_TEST); qDisable(GL_CULL_FACE); qDisable(GL_BLEND);
    qColorMask(1, 1, 1, 1);
    qBindVertexArray(g_svao);
    qUseProgram(g_cprog);
    qActiveTexture(GL_TEXTURE0); qBindTexture(GL_TEXTURE_2D, g_otex[slot]);
    qUniform1i(C.hd, 0); qUniform1i(C.lo, 1); qUniform1i(C.mk, 2); qUniform1i(C.bl, 3); qUniform1i(C.S, S);
    if (g_ov) {   /* the 2D filter's picture (glshow_hd_overlay), sent again only when it changed */
        qActiveTexture(GL_TEXTURE4);
        if (!g_ovtex) qGenTextures(1, &g_ovtex);
        qBindTexture(GL_TEXTURE_2D, g_ovtex);
        qPixelStorei(GL_UNPACK_ALIGNMENT, 4); qPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (g_ovtw != g_ovw || g_ovth != g_ovh) {
            qTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_ovw, g_ovh, 0, GL_BGRA, GL_UNSIGNED_BYTE, g_ov);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            qTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            g_ovtw = g_ovw; g_ovth = g_ovh; g_ovup = g_ovver;
        } else if (g_ovup != g_ovver) { qTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g_ovw, g_ovh, GL_BGRA, GL_UNSIGNED_BYTE, g_ov); g_ovup = g_ovver; }
        g_ov = NULL;   /* (sent: the pictures in between use the card's copy; the memory may go) */
    } else if (g_ovlive) { qActiveTexture(GL_TEXTURE4); qBindTexture(GL_TEXTURE_2D, g_ovtex); }
    qUniform1i(C.ov, 4); qUniform1i(C.ovon, g_ovlive);
    qDrawArrays(GL_TRIANGLES, 0, 3);
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    qActiveTexture(GL_TEXTURE0);
    g_cframe = g_frames; g_cS = S;
    *w = PW; *h = PH; *scale = S;
    perf_add(PF_HDPIC, host_seconds() - t0);
    return 1;
}
void glshow_hd_draw(float dx, float dy, float dw, float dh, int smooth) {
    if (!g_ctex || !g_cw_) return;
    quad(g_ctex, g_cw_, g_ch_, 0, 0, (float)g_cw_, (float)g_ch_, dx, dy, dw, dh, 0, 255, smooth);
}
const u32 *glshow_hd_pixels(int *w, int *h) {
    static u32 *buf; static size_t cap;
    if (!g_show || !g_ctex || !g_cw_) return NULL;
    size_t n = (size_t)g_cw_ * g_ch_;
    if (n > cap) { free(buf); buf = malloc(n * 4); cap = buf ? n : 0; if (!buf) return NULL; }
    qBindFramebuffer(GL_FRAMEBUFFER, g_cfbo);
    qReadBuffer(GL_COLOR_ATTACHMENT0);
    qPixelStorei(GL_PACK_ALIGNMENT, 4);
    qReadPixels(0, 0, g_cw_, g_ch_, GL_BGRA, GL_UNSIGNED_BYTE, buf);
    qBindFramebuffer(GL_FRAMEBUFFER, 0);
    *w = g_cw_; *h = g_ch_;
    return buf;
}
#endif
