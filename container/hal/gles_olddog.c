// SPDX-License-Identifier: Apache-2.0
//
// OldDog freestanding EGL 1.4 + OpenGL ES 2.0/1.1 implementation
// (`libGLES_olddog.so`).
//
// Loaded by Android's /system/lib64/libEGL.so when ro.hardware.egl=olddog.
// Enables SurfaceFlinger (RenderEngine GLES backend), ZygoteInit preloadOpenGL,
// BootAnimation, and HWUI/GLES clients to initialize EGL/GLES cleanly inside
// the rootless container and present frames into /dev/socket/olddog_fb.raw.

#include "../src/sys.h"
#include "../src/display_proto.h"

#define EXPORT __attribute__((visibility("default")))

// ---- EGL types & constants ---------------------------------------------------

typedef i32 EGLint;
typedef u32 EGLBoolean;
typedef u32 EGLenum;
typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLSurface;
typedef void* EGLContext;
typedef void* EGLClientBuffer;
typedef void* EGLImageKHR;
typedef void* EGLSyncKHR;
typedef void* EGLNativeWindowType;
typedef void* EGLNativePixmapType;
typedef void* EGLNativeDisplayType;
typedef u64 EGLTimeKHR;
typedef void (*__eglMustCastToProperFunctionPointerType)(void);

#define EGL_FALSE 0
#define EGL_TRUE  1
#define EGL_NO_DISPLAY ((EGLDisplay)0)
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_NO_SURFACE ((EGLSurface)0)
#define EGL_NO_IMAGE_KHR ((EGLImageKHR)0)
#define EGL_NO_SYNC_KHR ((EGLSyncKHR)0)
#define EGL_DEFAULT_DISPLAY ((EGLNativeDisplayType)0)

#define EGL_SUCCESS             0x3000
#define EGL_NOT_INITIALIZED     0x3001
#define EGL_BAD_ACCESS          0x3002
#define EGL_BAD_ALLOC           0x3003
#define EGL_BAD_ATTRIBUTE       0x3004
#define EGL_BAD_CONFIG          0x3005
#define EGL_BAD_CONTEXT         0x3006
#define EGL_BAD_CURRENT_SURFACE 0x3007
#define EGL_BAD_DISPLAY         0x3008
#define EGL_BAD_MATCH           0x3009
#define EGL_BAD_NATIVE_PIXMAP   0x300A
#define EGL_BAD_NATIVE_WINDOW   0x300B
#define EGL_BAD_PARAMETER       0x300C
#define EGL_BAD_SURFACE         0x300D

#define EGL_BUFFER_SIZE         0x3020
#define EGL_ALPHA_SIZE          0x3021
#define EGL_BLUE_SIZE           0x3022
#define EGL_GREEN_SIZE          0x3023
#define EGL_RED_SIZE            0x3024
#define EGL_DEPTH_SIZE          0x3025
#define EGL_STENCIL_SIZE        0x3026
#define EGL_CONFIG_CAVEAT       0x3027
#define EGL_CONFIG_ID           0x3028
#define EGL_LEVEL               0x3029
#define EGL_MAX_PBUFFER_HEIGHT  0x302A
#define EGL_MAX_PBUFFER_PIXELS  0x302B
#define EGL_MAX_PBUFFER_WIDTH   0x302C
#define EGL_NATIVE_RENDERABLE   0x302D
#define EGL_NATIVE_VISUAL_ID    0x302E
#define EGL_NATIVE_VISUAL_TYPE  0x302F
#define EGL_SAMPLES             0x3031
#define EGL_SAMPLE_BUFFERS      0x3032
#define EGL_SURFACE_TYPE        0x3033
#define EGL_TRANSPARENT_TYPE    0x3034
#define EGL_NONE                0x3038
#define EGL_BIND_TO_TEXTURE_RGB 0x3039
#define EGL_BIND_TO_TEXTURE_RGBA 0x303A
#define EGL_MIN_SWAP_INTERVAL   0x303B
#define EGL_MAX_SWAP_INTERVAL   0x303C
#define EGL_LUMINANCE_SIZE      0x303D
#define EGL_ALPHA_MASK_SIZE     0x303E
#define EGL_COLOR_BUFFER_TYPE   0x303F
#define EGL_RENDERABLE_TYPE     0x3040
#define EGL_CONFORMANT          0x3042

#define EGL_VENDOR              0x3053
#define EGL_VERSION             0x3054
#define EGL_EXTENSIONS          0x3055
#define EGL_CLIENT_APIS         0x308D

#define EGL_HEIGHT              0x3056
#define EGL_WIDTH               0x3057
#define EGL_LARGEST_PBUFFER     0x3058
#define EGL_TEXTURE_FORMAT      0x3080
#define EGL_TEXTURE_TARGET      0x3081
#define EGL_MIPMAP_TEXTURE      0x3082
#define EGL_SWAP_BEHAVIOR       0x3093
#define EGL_BUFFER_PRESERVED    0x3094
#define EGL_BUFFER_DESTROYED    0x3095
#define EGL_HORIZONTAL_RESOLUTION 0x3090
#define EGL_VERTICAL_RESOLUTION   0x3091
#define EGL_PIXEL_ASPECT_RATIO    0x3092

#define EGL_PBUFFER_BIT         0x0001
#define EGL_PIXMAP_BIT          0x0002
#define EGL_WINDOW_BIT          0x0004
#define EGL_OPENGL_ES_BIT       0x0001
#define EGL_OPENGL_ES2_BIT      0x0004
#define EGL_OPENGL_ES3_BIT      0x0040
#define EGL_RGB_BUFFER          0x308E
#define EGL_OPENGL_ES_API       0x30A0
#define EGL_CONTEXT_CLIENT_TYPE 0x3097
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_RECORDABLE_ANDROID  0x3142
#define EGL_FRAMEBUFFER_TARGET_ANDROID 0x3147
#define EGL_CONDITION_SATISFIED_KHR 0x30F6
#define EGL_SYNC_STATUS_KHR     0x30F1
#define EGL_SIGNALED_KHR        0x30F2
#define EGL_SYNC_TYPE_KHR       0x30F7
#define EGL_SYNC_FENCE_KHR      0x30F9
#define EGL_SYNC_CONDITION_KHR  0x30F8
#define EGL_SYNC_PRIOR_COMMANDS_COMPLETE_KHR 0x30F0

// ---- GLES types & constants --------------------------------------------------

typedef u32 GLenum;
typedef u8  GLboolean;
typedef u32 GLbitfield;
typedef i8  GLbyte;
typedef i16 GLshort;
typedef i32 GLint;
typedef i32 GLsizei;
typedef u8  GLubyte;
typedef u16 GLushort;
typedef u32 GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef i32 GLfixed;
typedef i64 GLintptr;
typedef i64 GLsizeiptr;
typedef char GLchar;

#define GL_FALSE 0
#define GL_TRUE  1
#define GL_NO_ERROR 0
#define GL_VENDOR     0x1F00
#define GL_RENDERER   0x1F01
#define GL_VERSION    0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_COLOR_BUFFER_BIT   0x00004000
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_COMPILE_STATUS     0x8B81
#define GL_LINK_STATUS        0x8B82
#define GL_VALIDATE_STATUS    0x8B83
#define GL_INFO_LOG_LENGTH    0x8B84
#define GL_MAX_TEXTURE_SIZE   0x0D33
#define GL_MAX_VIEWPORT_DIMS  0x0D3A
#define GL_MAX_RENDERBUFFER_SIZE 0x84E8
#define GL_MAX_VERTEX_ATTRIBS 0x8869
#define GL_MAX_VERTEX_UNIFORM_VECTORS 0x8DFB
#define GL_MAX_VARYING_VECTORS 0x8DFC
#define GL_MAX_FRAGMENT_UNIFORM_VECTORS 0x8DFD
#define GL_MAX_TEXTURE_IMAGE_UNITS 0x8872
#define GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS 0x8B4C
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D
#define GL_MAX_CUBE_MAP_TEXTURE_SIZE 0x851C
#define GL_SUBPIXEL_BITS      0x0D50
#define GL_RED_BITS           0x0D52
#define GL_GREEN_BITS         0x0D53
#define GL_BLUE_BITS          0x0D54
#define GL_ALPHA_BITS         0x0D55
#define GL_DEPTH_BITS         0x0D56
#define GL_STENCIL_BITS       0x0D57
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS 0x86A2
#define GL_NUM_SHADER_BINARY_FORMATS 0x8DF9
#define GL_NUM_EXTENSIONS     0x821D
#define GL_MAJOR_VERSION      0x821B
#define GL_MINOR_VERSION      0x821C
#define GL_VIEWPORT           0x0BA2
#define GL_SCISSOR_BOX        0x0C10
#define GL_IMPLEMENTATION_COLOR_READ_TYPE   0x8B9A
#define GL_IMPLEMENTATION_COLOR_READ_FORMAT 0x8B9B
#define GL_UNSIGNED_BYTE      0x1401
#define GL_RGBA               0x1908

// ---- Internal state ----------------------------------------------------------

typedef struct {
  int in_use;
  int is_window;
  u32 width;
  u32 height;
  void* native_win;
  u32* pixels;
  u64 pixels_bytes;
} OdSurface;

typedef struct {
  int in_use;
  EGLint client_version;
} OdContext;

static int g_initialized = 0;
static EGLint g_egl_err = EGL_SUCCESS;
static EGLenum g_api = EGL_OPENGL_ES_API;
static OdSurface g_surfaces[64];
static OdContext g_contexts[32];
static OdSurface* g_cur_draw = NULL;
static OdSurface* g_cur_read = NULL;
static OdContext* g_cur_ctx = NULL;
static u32 g_next_obj = 1;
static u32 g_clear_rgba = 0xff000000u;
static GLint g_vp[4] = { 0, 0, 540, 960 };

// Shared framebuffer mapping to /dev/socket/olddog_fb.raw for eglSwapBuffers presentation.
static struct od_fb_header* g_fb = NULL;
static u64 g_fb_map_size = 0;

static void open_fb_if_needed(void) {
  if (g_fb) return;
  i64 fd = S4(NR_openat, AT_FDCWD, "/dev/socket/olddog_fb.raw", O_RDWR | O_CLOEXEC, 0);
  if (fd < 0) return;
  struct od_fb_header hdr;
  if (S3(NR_read, fd, &hdr, sizeof hdr) != (i64)sizeof hdr || hdr.magic != OD_FB_MAGIC) {
    S1(NR_close, fd);
    return;
  }
  u64 frame_bytes = (u64)hdr.stride * (u64)hdr.height;
  u64 total = OD_FB_HEADER_SIZE + frame_bytes * 2;
  i64 map = xmmap(0, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  S1(NR_close, fd);
  if (map < 0) return;
  g_fb = (struct od_fb_header*)map;
  g_fb_map_size = total;
}

static u32 fb_width(void) {
  open_fb_if_needed();
  return g_fb ? g_fb->width : 540;
}
static u32 fb_height(void) {
  open_fb_if_needed();
  return g_fb ? g_fb->height : 960;
}

static u32 pack_rgba(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
  if (r < 0.f) r = 0.f; else if (r > 1.f) r = 1.f;
  if (g < 0.f) g = 0.f; else if (g > 1.f) g = 1.f;
  if (b < 0.f) b = 0.f; else if (b > 1.f) b = 1.f;
  if (a < 0.f) a = 0.f; else if (a > 1.f) a = 1.f;
  u32 R = (u32)(r * 255.f + 0.5f);
  u32 G = (u32)(g * 255.f + 0.5f);
  u32 B = (u32)(b * 255.f + 0.5f);
  u32 A = (u32)(a * 255.f + 0.5f);
  return (A << 24) | (B << 16) | (G << 8) | R;
}

static OdSurface* alloc_surface(u32 w, u32 h, int is_window, void* win) {
  for (int i = 0; i < 64; ++i) {
    if (!g_surfaces[i].in_use) {
      OdSurface* s = &g_surfaces[i];
      mset(s, 0, sizeof *s);
      s->in_use = 1;
      s->is_window = is_window;
      s->width = w ? w : 1;
      s->height = h ? h : 1;
      s->native_win = win;
      u64 bytes = (u64)s->width * (u64)s->height * 4;
      if (bytes < 4096) bytes = 4096;
      if (bytes <= (32ul << 20)) {
        i64 m = xmmap(0, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m >= 0) {
          s->pixels = (u32*)m;
          s->pixels_bytes = bytes;
        }
      }
      return s;
    }
  }
  return NULL;
}

// ---- EGL 1.4 entry points ----------------------------------------------------

EXPORT EGLint eglGetError(void) {
  EGLint e = g_egl_err;
  g_egl_err = EGL_SUCCESS;
  return e;
}

EXPORT EGLDisplay eglGetDisplay(EGLNativeDisplayType display_id) {
  (void)display_id;
  g_egl_err = EGL_SUCCESS;
  return (EGLDisplay)1;
}

EXPORT EGLDisplay eglGetPlatformDisplay(EGLenum platform, void* native_display, const i64* attrib_list) {
  (void)platform; (void)native_display; (void)attrib_list;
  g_egl_err = EGL_SUCCESS;
  return (EGLDisplay)1;
}

EXPORT EGLBoolean eglInitialize(EGLDisplay dpy, EGLint* major, EGLint* minor) {
  if (!dpy) { g_egl_err = EGL_BAD_DISPLAY; return EGL_FALSE; }
  open_fb_if_needed();
  g_initialized = 1;
  if (major) *major = 1;
  if (minor) *minor = 4;
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLBoolean eglTerminate(EGLDisplay dpy) {
  (void)dpy;
  g_initialized = 0;
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT const char* eglQueryString(EGLDisplay dpy, EGLint name) {
  (void)dpy;
  g_egl_err = EGL_SUCCESS;
  switch (name) {
    case EGL_VENDOR: return "OldDog";
    case EGL_VERSION: return "1.4 OldDog";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    case EGL_EXTENSIONS:
      return "EGL_KHR_image EGL_KHR_image_base EGL_KHR_fence_sync EGL_KHR_wait_sync "
             "EGL_KHR_surfaceless_context EGL_KHR_no_config_context "
             "EGL_ANDROID_image_native_buffer EGL_ANDROID_native_fence_sync "
             "EGL_ANDROID_recordable EGL_ANDROID_framebuffer_target "
             "EGL_ANDROID_presentation_time EGL_EXT_create_context_robustness";
    default: return "";
  }
}

EXPORT EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig* configs, EGLint config_size, EGLint* num_config) {
  (void)dpy;
  if (!num_config) { g_egl_err = EGL_BAD_PARAMETER; return EGL_FALSE; }
  if (!configs || config_size <= 0) {
    *num_config = 1;
    g_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
  }
  configs[0] = (EGLConfig)1;
  *num_config = 1;
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint* attrib_list, EGLConfig* configs,
                                  EGLint config_size, EGLint* num_config) {
  (void)attrib_list;
  return eglGetConfigs(dpy, configs, config_size, num_config);
}

EXPORT EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute, EGLint* value) {
  (void)dpy; (void)config;
  if (!value) { g_egl_err = EGL_BAD_PARAMETER; return EGL_FALSE; }
  g_egl_err = EGL_SUCCESS;
  switch (attribute) {
    case EGL_BUFFER_SIZE: *value = 32; break;
    case EGL_RED_SIZE: *value = 8; break;
    case EGL_GREEN_SIZE: *value = 8; break;
    case EGL_BLUE_SIZE: *value = 8; break;
    case EGL_ALPHA_SIZE: *value = 8; break;
    case EGL_DEPTH_SIZE: *value = 24; break;
    case EGL_STENCIL_SIZE: *value = 8; break;
    case EGL_CONFIG_ID: *value = 1; break;
    case EGL_CONFIG_CAVEAT: *value = EGL_NONE; break;
    case EGL_LEVEL: *value = 0; break;
    case EGL_MAX_PBUFFER_WIDTH: *value = 4096; break;
    case EGL_MAX_PBUFFER_HEIGHT: *value = 4096; break;
    case EGL_MAX_PBUFFER_PIXELS: *value = 4096 * 4096; break;
    case EGL_NATIVE_RENDERABLE: *value = EGL_TRUE; break;
    case EGL_NATIVE_VISUAL_ID: *value = 1; break;  // HAL_PIXEL_FORMAT_RGBA_8888
    case EGL_NATIVE_VISUAL_TYPE: *value = 0; break;
    case EGL_SAMPLES: *value = 0; break;
    case EGL_SAMPLE_BUFFERS: *value = 0; break;
    case EGL_SURFACE_TYPE: *value = EGL_WINDOW_BIT | EGL_PBUFFER_BIT | EGL_PIXMAP_BIT; break;
    case EGL_TRANSPARENT_TYPE: *value = EGL_NONE; break;
    case EGL_BIND_TO_TEXTURE_RGB: *value = EGL_TRUE; break;
    case EGL_BIND_TO_TEXTURE_RGBA: *value = EGL_TRUE; break;
    case EGL_MIN_SWAP_INTERVAL: *value = 0; break;
    case EGL_MAX_SWAP_INTERVAL: *value = 1; break;
    case EGL_LUMINANCE_SIZE: *value = 0; break;
    case EGL_ALPHA_MASK_SIZE: *value = 0; break;
    case EGL_COLOR_BUFFER_TYPE: *value = EGL_RGB_BUFFER; break;
    case EGL_RENDERABLE_TYPE: *value = EGL_OPENGL_ES_BIT | EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT; break;
    case EGL_CONFORMANT: *value = EGL_OPENGL_ES_BIT | EGL_OPENGL_ES2_BIT; break;
    case EGL_RECORDABLE_ANDROID: *value = EGL_TRUE; break;
    case EGL_FRAMEBUFFER_TARGET_ANDROID: *value = EGL_TRUE; break;
    default: *value = 0; break;
  }
  return EGL_TRUE;
}

EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, EGLNativeWindowType win,
                                         const EGLint* attrib_list) {
  (void)dpy; (void)config; (void)attrib_list;
  OdSurface* s = alloc_surface(fb_width(), fb_height(), 1, win);
  if (!s) { g_egl_err = EGL_BAD_ALLOC; return EGL_NO_SURFACE; }
  g_egl_err = EGL_SUCCESS;
  return (EGLSurface)s;
}

EXPORT EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig config, void* native_window,
                                                 const i64* attrib_list) {
  (void)attrib_list;
  return eglCreateWindowSurface(dpy, config, native_window, NULL);
}

EXPORT EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint* attrib_list) {
  (void)dpy; (void)config;
  u32 w = 1, h = 1;
  if (attrib_list) {
    for (int i = 0; attrib_list[i] != EGL_NONE; i += 2) {
      if (attrib_list[i] == EGL_WIDTH && attrib_list[i + 1] > 0) w = (u32)attrib_list[i + 1];
      if (attrib_list[i] == EGL_HEIGHT && attrib_list[i + 1] > 0) h = (u32)attrib_list[i + 1];
    }
  }
  OdSurface* s = alloc_surface(w, h, 0, NULL);
  if (!s) { g_egl_err = EGL_BAD_ALLOC; return EGL_NO_SURFACE; }
  g_egl_err = EGL_SUCCESS;
  return (EGLSurface)s;
}

EXPORT EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig config, EGLNativePixmapType pixmap,
                                         const EGLint* attrib_list) {
  (void)pixmap;
  return eglCreatePbufferSurface(dpy, config, attrib_list);
}

EXPORT EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface) {
  (void)dpy;
  OdSurface* s = (OdSurface*)surface;
  if (s && s >= g_surfaces && s < g_surfaces + 64 && s->in_use) {
    if (s->pixels && s->pixels_bytes) S2(NR_munmap, s->pixels, s->pixels_bytes);
    s->in_use = 0;
    if (g_cur_draw == s) g_cur_draw = NULL;
    if (g_cur_read == s) g_cur_read = NULL;
  }
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint* value) {
  (void)dpy;
  if (!value) { g_egl_err = EGL_BAD_PARAMETER; return EGL_FALSE; }
  OdSurface* s = (OdSurface*)surface;
  u32 w = (s && s->in_use) ? s->width : fb_width();
  u32 h = (s && s->in_use) ? s->height : fb_height();
  g_egl_err = EGL_SUCCESS;
  switch (attribute) {
    case EGL_WIDTH: *value = (EGLint)w; break;
    case EGL_HEIGHT: *value = (EGLint)h; break;
    case EGL_CONFIG_ID: *value = 1; break;
    case EGL_LARGEST_PBUFFER: *value = EGL_FALSE; break;
    case EGL_SWAP_BEHAVIOR: *value = EGL_BUFFER_DESTROYED; break;
    case EGL_HORIZONTAL_RESOLUTION: *value = 320 * 10000; break;
    case EGL_VERTICAL_RESOLUTION: *value = 320 * 10000; break;
    case EGL_PIXEL_ASPECT_RATIO: *value = 10000; break;
    default: *value = 0; break;
  }
  return EGL_TRUE;
}

EXPORT EGLBoolean eglBindAPI(EGLenum api) { g_api = api; g_egl_err = EGL_SUCCESS; return EGL_TRUE; }
EXPORT EGLenum eglQueryAPI(void) { return g_api; }
EXPORT EGLBoolean eglWaitClient(void) { return EGL_TRUE; }
EXPORT EGLBoolean eglWaitGL(void) { return EGL_TRUE; }
EXPORT EGLBoolean eglWaitNative(EGLint engine) { (void)engine; return EGL_TRUE; }
EXPORT EGLBoolean eglReleaseThread(void) { return EGL_TRUE; }
EXPORT EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attr, EGLint val) {
  (void)dpy; (void)surface; (void)attr; (void)val;
  return EGL_TRUE;
}
EXPORT EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
  (void)dpy; (void)interval;
  return EGL_TRUE;
}

EXPORT EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context,
                                   const EGLint* attrib_list) {
  (void)dpy; (void)config; (void)share_context;
  EGLint ver = 2;
  if (attrib_list) {
    for (int i = 0; attrib_list[i] != EGL_NONE; i += 2) {
      if (attrib_list[i] == EGL_CONTEXT_CLIENT_VERSION) ver = attrib_list[i + 1];
    }
  }
  for (int i = 0; i < 32; ++i) {
    if (!g_contexts[i].in_use) {
      g_contexts[i].in_use = 1;
      g_contexts[i].client_version = ver;
      g_egl_err = EGL_SUCCESS;
      return (EGLContext)&g_contexts[i];
    }
  }
  g_egl_err = EGL_BAD_ALLOC;
  return EGL_NO_CONTEXT;
}

EXPORT EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
  (void)dpy;
  OdContext* c = (OdContext*)ctx;
  if (c && c >= g_contexts && c < g_contexts + 32) {
    c->in_use = 0;
    if (g_cur_ctx == c) g_cur_ctx = NULL;
  }
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
  (void)dpy;
  g_cur_draw = (OdSurface*)draw;
  g_cur_read = (OdSurface*)read;
  g_cur_ctx = (OdContext*)ctx;
  if (g_cur_draw && g_cur_draw->in_use) {
    g_vp[0] = 0; g_vp[1] = 0;
    g_vp[2] = (GLint)g_cur_draw->width;
    g_vp[3] = (GLint)g_cur_draw->height;
  }
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLContext eglGetCurrentContext(void) { return (EGLContext)g_cur_ctx; }
EXPORT EGLSurface eglGetCurrentSurface(EGLint readdraw) {
  return (readdraw == 0x305A) ? (EGLSurface)g_cur_read : (EGLSurface)g_cur_draw;
}
EXPORT EGLDisplay eglGetCurrentDisplay(void) { return g_cur_ctx ? (EGLDisplay)1 : EGL_NO_DISPLAY; }

EXPORT EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute, EGLint* value) {
  (void)dpy;
  if (!value) { g_egl_err = EGL_BAD_PARAMETER; return EGL_FALSE; }
  OdContext* c = (OdContext*)ctx;
  if (attribute == EGL_CONTEXT_CLIENT_TYPE) *value = EGL_OPENGL_ES_API;
  else if (attribute == EGL_CONTEXT_CLIENT_VERSION) *value = (c && c->in_use) ? c->client_version : 2;
  else if (attribute == EGL_CONFIG_ID) *value = 1;
  else *value = 0;
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
  (void)dpy;
  OdSurface* s = (OdSurface*)surface;
  if (s && s->in_use && s->is_window && s->pixels) {
    open_fb_if_needed();
    if (g_fb && g_fb->magic == OD_FB_MAGIC) {
      u32 w = s->width < g_fb->width ? s->width : g_fb->width;
      u32 h = s->height < g_fb->height ? s->height : g_fb->height;
      u32 back = g_fb->active_buffer ^ 1u;
      u64 frame_bytes = (u64)g_fb->stride * (u64)g_fb->height;
      u8* dst = (u8*)g_fb + OD_FB_HEADER_SIZE + (u64)back * frame_bytes;
      for (u32 y = 0; y < h; ++y) {
        mcpy(dst + (u64)y * g_fb->stride, s->pixels + (u64)y * s->width, (u64)w * 4);
      }
      g_fb->compositor_active = 1;
      __sync_synchronize();
      g_fb->active_buffer = back;
      __sync_fetch_and_add(&g_fb->frame_seq, 1);
    }
  }
  g_egl_err = EGL_SUCCESS;
  return EGL_TRUE;
}

EXPORT EGLBoolean eglCopyBuffers(EGLDisplay dpy, EGLSurface surface, EGLNativePixmapType target) {
  (void)dpy; (void)surface; (void)target;
  return EGL_TRUE;
}
EXPORT EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
  (void)dpy; (void)surface; (void)buffer;
  return EGL_TRUE;
}
EXPORT EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
  (void)dpy; (void)surface; (void)buffer;
  return EGL_TRUE;
}

// KHR / ANDROID extensions
EXPORT EGLImageKHR eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                     EGLClientBuffer buffer, const EGLint* attrib_list) {
  (void)dpy; (void)ctx; (void)target; (void)attrib_list;
  return buffer ? (EGLImageKHR)buffer : (EGLImageKHR)1;
}
EXPORT EGLBoolean eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image) {
  (void)dpy; (void)image;
  return EGL_TRUE;
}
EXPORT EGLSyncKHR eglCreateSyncKHR(EGLDisplay dpy, EGLenum type, const EGLint* attrib_list) {
  (void)dpy; (void)type; (void)attrib_list;
  return (EGLSyncKHR)1;
}
EXPORT EGLBoolean eglDestroySyncKHR(EGLDisplay dpy, EGLSyncKHR sync) {
  (void)dpy; (void)sync;
  return EGL_TRUE;
}
EXPORT EGLint eglClientWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags, EGLTimeKHR timeout) {
  (void)dpy; (void)sync; (void)flags; (void)timeout;
  return EGL_CONDITION_SATISFIED_KHR;
}
EXPORT EGLint eglWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags) {
  (void)dpy; (void)sync; (void)flags;
  return EGL_TRUE;
}
EXPORT EGLBoolean eglGetSyncAttribKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint attr, EGLint* val) {
  (void)dpy; (void)sync;
  if (!val) return EGL_FALSE;
  if (attr == EGL_SYNC_STATUS_KHR) *val = EGL_SIGNALED_KHR;
  else if (attr == EGL_SYNC_TYPE_KHR) *val = EGL_SYNC_FENCE_KHR;
  else if (attr == EGL_SYNC_CONDITION_KHR) *val = EGL_SYNC_PRIOR_COMMANDS_COMPLETE_KHR;
  else *val = 0;
  return EGL_TRUE;
}
EXPORT EGLint eglDupNativeFenceFDANDROID(EGLDisplay dpy, EGLSyncKHR sync) {
  (void)dpy; (void)sync;
  return -1;
}
EXPORT EGLBoolean eglPresentationTimeANDROID(EGLDisplay dpy, EGLSurface surface, i64 time) {
  (void)dpy; (void)surface; (void)time;
  return EGL_TRUE;
}

// ---- GLES 2.0 / 1.1 entry points ---------------------------------------------

EXPORT GLenum glGetError(void) { return GL_NO_ERROR; }

EXPORT const GLubyte* glGetString(GLenum name) {
  switch (name) {
    case GL_VENDOR: return (const GLubyte*)"OldDog";
    case GL_RENDERER: return (const GLubyte*)"OldDog Software GLES";
    case GL_VERSION: return (const GLubyte*)"OpenGL ES 2.0 OldDog";
    case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte*)"OpenGL ES GLSL ES 1.00";
    case GL_EXTENSIONS:
      return (const GLubyte*)"GL_OES_EGL_image GL_OES_EGL_image_external "
                             "GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_packed_depth_stencil "
                             "GL_OES_vertex_half_float GL_OES_texture_npot "
                             "GL_EXT_texture_format_BGRA8888 GL_EXT_discard_framebuffer "
                             "GL_EXT_sRGB GL_EXT_protected_textures";
    default: return (const GLubyte*)"";
  }
}

EXPORT const GLubyte* glGetStringi(GLenum name, GLuint index) {
  (void)index;
  return glGetString(name);
}

EXPORT void glGetIntegerv(GLenum pname, GLint* params) {
  if (!params) return;
  switch (pname) {
    case GL_MAX_TEXTURE_SIZE: *params = 4096; break;
    case GL_MAX_CUBE_MAP_TEXTURE_SIZE: *params = 4096; break;
    case GL_MAX_RENDERBUFFER_SIZE: *params = 4096; break;
    case GL_MAX_VIEWPORT_DIMS: params[0] = 4096; params[1] = 4096; break;
    case GL_VIEWPORT: case GL_SCISSOR_BOX:
      params[0] = g_vp[0]; params[1] = g_vp[1]; params[2] = g_vp[2]; params[3] = g_vp[3]; break;
    case GL_MAX_VERTEX_ATTRIBS: *params = 16; break;
    case GL_MAX_VERTEX_UNIFORM_VECTORS: *params = 256; break;
    case GL_MAX_VARYING_VECTORS: *params = 16; break;
    case GL_MAX_FRAGMENT_UNIFORM_VECTORS: *params = 256; break;
    case GL_MAX_TEXTURE_IMAGE_UNITS: *params = 16; break;
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: *params = 16; break;
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: *params = 32; break;
    case GL_SUBPIXEL_BITS: *params = 4; break;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: *params = 8; break;
    case GL_DEPTH_BITS: *params = 24; break;
    case GL_STENCIL_BITS: *params = 8; break;
    case GL_MAJOR_VERSION: *params = 2; break;
    case GL_MINOR_VERSION: *params = 0; break;
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: case GL_NUM_SHADER_BINARY_FORMATS: case GL_NUM_EXTENSIONS:
      *params = 0; break;
    case GL_IMPLEMENTATION_COLOR_READ_TYPE: *params = GL_UNSIGNED_BYTE; break;
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT: *params = GL_RGBA; break;
    default: *params = 0; break;
  }
}

EXPORT void glGetFloatv(GLenum pname, GLfloat* params) {
  if (!params) return;
  GLint v[4] = {0, 0, 0, 0};
  glGetIntegerv(pname, v);
  params[0] = (GLfloat)v[0];
}
EXPORT void glGetBooleanv(GLenum pname, GLboolean* params) { (void)pname; if (params) *params = GL_TRUE; }
EXPORT GLboolean glIsEnabled(GLenum cap) { (void)cap; return GL_FALSE; }
EXPORT void glEnable(GLenum cap) { (void)cap; }
EXPORT void glDisable(GLenum cap) { (void)cap; }
EXPORT void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
  g_vp[0] = x; g_vp[1] = y; g_vp[2] = w; g_vp[3] = h;
}
EXPORT void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { (void)x; (void)y; (void)w; (void)h; }
EXPORT void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
  g_clear_rgba = pack_rgba(r, g, b, a);
}
EXPORT void glClearDepthf(GLclampf d) { (void)d; }
EXPORT void glClearStencil(GLint s) { (void)s; }
EXPORT void glClear(GLbitfield mask) {
  if ((mask & GL_COLOR_BUFFER_BIT) && g_cur_draw && g_cur_draw->in_use && g_cur_draw->pixels) {
    u64 n = (u64)g_cur_draw->width * (u64)g_cur_draw->height;
    for (u64 i = 0; i < n; ++i) g_cur_draw->pixels[i] = g_clear_rgba;
  }
}
EXPORT void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { (void)r; (void)g; (void)b; (void)a; }
EXPORT void glDepthMask(GLboolean flag) { (void)flag; }
EXPORT void glDepthFunc(GLenum func) { (void)func; }
EXPORT void glDepthRangef(GLclampf n, GLclampf f) { (void)n; (void)f; }
EXPORT void glBlendFunc(GLenum s, GLenum d) { (void)s; (void)d; }
EXPORT void glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) { (void)sr; (void)dr; (void)sa; (void)da; }
EXPORT void glBlendEquation(GLenum m) { (void)m; }
EXPORT void glBlendEquationSeparate(GLenum mr, GLenum ma) { (void)mr; (void)ma; }
EXPORT void glBlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { (void)r; (void)g; (void)b; (void)a; }
EXPORT void glCullFace(GLenum m) { (void)m; }
EXPORT void glFrontFace(GLenum m) { (void)m; }
EXPORT void glLineWidth(GLfloat w) { (void)w; }
EXPORT void glPixelStorei(GLenum p, GLint v) { (void)p; (void)v; }
EXPORT void glPolygonOffset(GLfloat f, GLfloat u) { (void)f; (void)u; }
EXPORT void glHint(GLenum t, GLenum m) { (void)t; (void)m; }
EXPORT void glStencilFunc(GLenum f, GLint r, GLuint m) { (void)f; (void)r; (void)m; }
EXPORT void glStencilFuncSeparate(GLenum face, GLenum f, GLint r, GLuint m) { (void)face; (void)f; (void)r; (void)m; }
EXPORT void glStencilMask(GLuint m) { (void)m; }
EXPORT void glStencilMaskSeparate(GLenum face, GLuint m) { (void)face; (void)m; }
EXPORT void glStencilOp(GLenum f, GLenum zf, GLenum zp) { (void)f; (void)zf; (void)zp; }
EXPORT void glStencilOpSeparate(GLenum face, GLenum f, GLenum zf, GLenum zp) { (void)face; (void)f; (void)zf; (void)zp; }
EXPORT void glFlush(void) {}
EXPORT void glFinish(void) {}

// Shaders & Programs
EXPORT GLuint glCreateShader(GLenum type) { (void)type; return __sync_fetch_and_add(&g_next_obj, 1); }
EXPORT void glDeleteShader(GLuint s) { (void)s; }
EXPORT void glShaderSource(GLuint s, GLsizei c, const GLchar* const* str, const GLint* len) { (void)s; (void)c; (void)str; (void)len; }
EXPORT void glCompileShader(GLuint s) { (void)s; }
EXPORT void glGetShaderiv(GLuint s, GLenum pname, GLint* params) {
  (void)s;
  if (!params) return;
  if (pname == GL_COMPILE_STATUS) *params = GL_TRUE;
  else if (pname == GL_INFO_LOG_LENGTH) *params = 0;
  else *params = 0;
}
EXPORT void glGetShaderInfoLog(GLuint s, GLsizei bufsize, GLsizei* length, GLchar* log) {
  (void)s;
  if (length) *length = 0;
  if (log && bufsize > 0) log[0] = 0;
}
EXPORT void glReleaseShaderCompiler(void) {}
EXPORT GLuint glCreateProgram(void) { return __sync_fetch_and_add(&g_next_obj, 1); }
EXPORT void glDeleteProgram(GLuint p) { (void)p; }
EXPORT void glAttachShader(GLuint p, GLuint s) { (void)p; (void)s; }
EXPORT void glDetachShader(GLuint p, GLuint s) { (void)p; (void)s; }
EXPORT void glLinkProgram(GLuint p) { (void)p; }
EXPORT void glValidateProgram(GLuint p) { (void)p; }
EXPORT void glUseProgram(GLuint p) { (void)p; }
EXPORT void glGetProgramiv(GLuint p, GLenum pname, GLint* params) {
  (void)p;
  if (!params) return;
  if (pname == GL_LINK_STATUS || pname == GL_VALIDATE_STATUS) *params = GL_TRUE;
  else if (pname == GL_INFO_LOG_LENGTH) *params = 0;
  else *params = 0;
}
EXPORT void glGetProgramInfoLog(GLuint p, GLsizei bufsize, GLsizei* length, GLchar* log) {
  (void)p;
  if (length) *length = 0;
  if (log && bufsize > 0) log[0] = 0;
}
EXPORT void glBindAttribLocation(GLuint p, GLuint idx, const GLchar* name) { (void)p; (void)idx; (void)name; }
EXPORT GLint glGetAttribLocation(GLuint p, const GLchar* name) { (void)p; (void)name; return 0; }
EXPORT GLint glGetUniformLocation(GLuint p, const GLchar* name) { (void)p; (void)name; return 0; }
EXPORT void glUniform1i(GLint l, GLint v) { (void)l; (void)v; }
EXPORT void glUniform1iv(GLint l, GLsizei c, const GLint* v) { (void)l; (void)c; (void)v; }
EXPORT void glUniform2i(GLint l, GLint x, GLint y) { (void)l; (void)x; (void)y; }
EXPORT void glUniform3i(GLint l, GLint x, GLint y, GLint z) { (void)l; (void)x; (void)y; (void)z; }
EXPORT void glUniform4i(GLint l, GLint x, GLint y, GLint z, GLint w) { (void)l; (void)x; (void)y; (void)z; (void)w; }
EXPORT void glUniform1f(GLint l, GLfloat v) { (void)l; (void)v; }
EXPORT void glUniform1fv(GLint l, GLsizei c, const GLfloat* v) { (void)l; (void)c; (void)v; }
EXPORT void glUniform2f(GLint l, GLfloat x, GLfloat y) { (void)l; (void)x; (void)y; }
EXPORT void glUniform2fv(GLint l, GLsizei c, const GLfloat* v) { (void)l; (void)c; (void)v; }
EXPORT void glUniform3f(GLint l, GLfloat x, GLfloat y, GLfloat z) { (void)l; (void)x; (void)y; (void)z; }
EXPORT void glUniform3fv(GLint l, GLsizei c, const GLfloat* v) { (void)l; (void)c; (void)v; }
EXPORT void glUniform4f(GLint l, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { (void)l; (void)x; (void)y; (void)z; (void)w; }
EXPORT void glUniform4fv(GLint l, GLsizei c, const GLfloat* v) { (void)l; (void)c; (void)v; }
EXPORT void glUniformMatrix2fv(GLint l, GLsizei c, GLboolean t, const GLfloat* v) { (void)l; (void)c; (void)t; (void)v; }
EXPORT void glUniformMatrix3fv(GLint l, GLsizei c, GLboolean t, const GLfloat* v) { (void)l; (void)c; (void)t; (void)v; }
EXPORT void glUniformMatrix4fv(GLint l, GLsizei c, GLboolean t, const GLfloat* v) { (void)l; (void)c; (void)t; (void)v; }

// Buffers, Textures, Framebuffers, Renderbuffers
static void gen_ids(GLsizei n, GLuint* ids) {
  if (!ids) return;
  for (GLsizei i = 0; i < n; ++i) ids[i] = __sync_fetch_and_add(&g_next_obj, 1);
}
EXPORT void glGenBuffers(GLsizei n, GLuint* b) { gen_ids(n, b); }
EXPORT void glDeleteBuffers(GLsizei n, const GLuint* b) { (void)n; (void)b; }
EXPORT void glBindBuffer(GLenum t, GLuint b) { (void)t; (void)b; }
EXPORT void glBufferData(GLenum t, GLsizeiptr s, const void* d, GLenum u) { (void)t; (void)s; (void)d; (void)u; }
EXPORT void glBufferSubData(GLenum t, GLintptr o, GLsizeiptr s, const void* d) { (void)t; (void)o; (void)s; (void)d; }

EXPORT void glGenTextures(GLsizei n, GLuint* t) { gen_ids(n, t); }
EXPORT void glDeleteTextures(GLsizei n, const GLuint* t) { (void)n; (void)t; }
EXPORT void glActiveTexture(GLenum u) { (void)u; }
EXPORT void glBindTexture(GLenum t, GLuint id) { (void)t; (void)id; }
EXPORT void glTexParameteri(GLenum t, GLenum p, GLint v) { (void)t; (void)p; (void)v; }
EXPORT void glTexParameterf(GLenum t, GLenum p, GLfloat v) { (void)t; (void)p; (void)v; }
EXPORT void glTexImage2D(GLenum t, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLint b, GLenum fmt, GLenum type, const void* px) {
  (void)t; (void)l; (void)ifmt; (void)w; (void)h; (void)b; (void)fmt; (void)type; (void)px;
}
EXPORT void glTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const void* px) {
  (void)t; (void)l; (void)x; (void)y; (void)w; (void)h; (void)fmt; (void)type; (void)px;
}
EXPORT void glCompressedTexImage2D(GLenum t, GLint l, GLenum ifmt, GLsizei w, GLsizei h, GLint b, GLsizei sz, const void* d) {
  (void)t; (void)l; (void)ifmt; (void)w; (void)h; (void)b; (void)sz; (void)d;
}
EXPORT void glGenerateMipmap(GLenum t) { (void)t; }
EXPORT void glEGLImageTargetTexture2DOES(GLenum t, void* img) { (void)t; (void)img; }
EXPORT void glEGLImageTargetRenderbufferStorageOES(GLenum t, void* img) { (void)t; (void)img; }

EXPORT void glGenFramebuffers(GLsizei n, GLuint* f) { gen_ids(n, f); }
EXPORT void glDeleteFramebuffers(GLsizei n, const GLuint* f) { (void)n; (void)f; }
EXPORT void glBindFramebuffer(GLenum t, GLuint f) { (void)t; (void)f; }
EXPORT void glFramebufferTexture2D(GLenum t, GLenum a, GLenum tt, GLuint tex, GLint l) { (void)t; (void)a; (void)tt; (void)tex; (void)l; }
EXPORT void glFramebufferRenderbuffer(GLenum t, GLenum a, GLenum rt, GLuint rb) { (void)t; (void)a; (void)rt; (void)rb; }
EXPORT GLenum glCheckFramebufferStatus(GLenum t) { (void)t; return GL_FRAMEBUFFER_COMPLETE; }

EXPORT void glGenRenderbuffers(GLsizei n, GLuint* r) { gen_ids(n, r); }
EXPORT void glDeleteRenderbuffers(GLsizei n, const GLuint* r) { (void)n; (void)r; }
EXPORT void glBindRenderbuffer(GLenum t, GLuint r) { (void)t; (void)r; }
EXPORT void glRenderbufferStorage(GLenum t, GLenum ifmt, GLsizei w, GLsizei h) { (void)t; (void)ifmt; (void)w; (void)h; }

// Vertex attribs & drawing
EXPORT void glEnableVertexAttribArray(GLuint i) { (void)i; }
EXPORT void glDisableVertexAttribArray(GLuint i) { (void)i; }
EXPORT void glVertexAttribPointer(GLuint i, GLint s, GLenum t, GLboolean n, GLsizei st, const void* p) {
  (void)i; (void)s; (void)t; (void)n; (void)st; (void)p;
}
EXPORT void glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { (void)i; (void)x; (void)y; (void)z; (void)w; }
EXPORT void glDrawArrays(GLenum m, GLint f, GLsizei c) { (void)m; (void)f; (void)c; }
EXPORT void glDrawElements(GLenum m, GLsizei c, GLenum t, const void* i) { (void)m; (void)c; (void)t; (void)i; }
EXPORT void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void* data) {
  (void)x; (void)y; (void)fmt; (void)type;
  if (data && w > 0 && h > 0) mset(data, 0, (u64)w * (u64)h * 4);
}
EXPORT void glDiscardFramebufferEXT(GLenum t, GLsizei n, const GLenum* a) { (void)t; (void)n; (void)a; }

// GLES 1.1 legacy stubs (for BootAnimation / legacy apps)
EXPORT void glMatrixMode(GLenum m) { (void)m; }
EXPORT void glLoadIdentity(void) {}
EXPORT void glOrthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) { (void)l; (void)r; (void)b; (void)t; (void)n; (void)f; }
EXPORT void glEnableClientState(GLenum a) { (void)a; }
EXPORT void glDisableClientState(GLenum a) { (void)a; }
EXPORT void glVertexPointer(GLint s, GLenum t, GLsizei st, const void* p) { (void)s; (void)t; (void)st; (void)p; }
EXPORT void glTexCoordPointer(GLint s, GLenum t, GLsizei st, const void* p) { (void)s; (void)t; (void)st; (void)p; }
EXPORT void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { (void)r; (void)g; (void)b; (void)a; }
EXPORT void glTexEnvx(GLenum t, GLenum p, GLfixed v) { (void)t; (void)p; (void)v; }
EXPORT void glTexEnvf(GLenum t, GLenum p, GLfloat v) { (void)t; (void)p; (void)v; }
EXPORT void glShadeModel(GLenum m) { (void)m; }
EXPORT void glDrawTexiOES(GLint x, GLint y, GLint z, GLint w, GLint h) { (void)x; (void)y; (void)z; (void)w; (void)h; }

// ---- eglGetProcAddress lookup table ------------------------------------------

typedef struct { const char* name; void* fn; } ProcEntry;
static const ProcEntry kProcs[] = {
    { "eglCreateImageKHR", (void*)eglCreateImageKHR },
    { "eglDestroyImageKHR", (void*)eglDestroyImageKHR },
    { "eglCreateSyncKHR", (void*)eglCreateSyncKHR },
    { "eglDestroySyncKHR", (void*)eglDestroySyncKHR },
    { "eglClientWaitSyncKHR", (void*)eglClientWaitSyncKHR },
    { "eglWaitSyncKHR", (void*)eglWaitSyncKHR },
    { "eglGetSyncAttribKHR", (void*)eglGetSyncAttribKHR },
    { "eglDupNativeFenceFDANDROID", (void*)eglDupNativeFenceFDANDROID },
    { "eglPresentationTimeANDROID", (void*)eglPresentationTimeANDROID },
    { "glEGLImageTargetTexture2DOES", (void*)glEGLImageTargetTexture2DOES },
    { "glEGLImageTargetRenderbufferStorageOES", (void*)glEGLImageTargetRenderbufferStorageOES },
    { "glDiscardFramebufferEXT", (void*)glDiscardFramebufferEXT },
    { "glDrawTexiOES", (void*)glDrawTexiOES },
    { NULL, NULL },
};

EXPORT __eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* procname) {
  if (!procname) return NULL;
  for (int i = 0; kProcs[i].name; ++i) {
    if (seq(procname, kProcs[i].name)) {
      return (__eglMustCastToProperFunctionPointerType)kProcs[i].fn;
    }
  }
  return NULL;
}
