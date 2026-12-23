/* libGL.so.1 for plug-in editors.
 * The plug-ins are stock DISTRHO builds. They call desktop GL and GLX.
 * Kanso's libGL.so is the real renderer and has no GLX. This library
 * forwards every gl* call to that renderer, draws into an EGL pbuffer,
 * and copies the pixels onto the plug-in's own window. MW_GL_PARENT is
 * the host frame, used when the plug-in has no drawable of its own.
 * The toy plug-ins are not involved. */

#include <EGL/egl.h>
#include <X11/Xlib.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401

typedef struct __GLXcontextRec* GLXContext;
typedef struct __GLXFBConfigRec* GLXFBConfig;
typedef XID GLXDrawable;
typedef XID GLXFBConfigID;
typedef void (*__GLXextFuncPtr)(void);

extern void glReadPixels(int x, int y, int width, int height,
	unsigned int format, unsigned int type, void* pixels);

struct Slot {
	const char* name;
	void** ptr;
};

extern const struct Slot gGlSlots[];
extern const int gGlSlotCount;

typedef struct Ctx {
	EGLDisplay dpy;
	EGLContext ctx;
	EGLSurface surf;
	EGLConfig cfg;
	int w;
	int h;
	int ready;
	Window drawable;
	Window parent;
} Ctx;

typedef struct {
	Visual* visual;
	unsigned long visualid;
	int screen;
	int depth;
	int class;
	unsigned long red_mask;
	unsigned long green_mask;
	unsigned long blue_mask;
	int colormap_size;
	int bits_per_rgb;
} XVisualInfo;

static void* gReal = NULL;
static Ctx* gCurrent = NULL;
static int gLoggedSwap = 0;
static int gLoggedDraw = 0;
static Display* gX = NULL;

static void (*real_glClear)(unsigned int);
static void (*real_glFlush)(void);
static void (*real_glFinish)(void);
static void (*real_glBegin)(unsigned int);
static void (*real_glEnd)(void);

static void
load_real(void)
{
	if (gReal != NULL)
		return;
	gReal = dlopen("/usr/lib/libGL.so", RTLD_NOW | RTLD_GLOBAL);
	if (gReal == NULL) {
		fprintf(stderr, "glx: libGL.so failed: %s\n", dlerror());
		return;
	}
	for (int i = 0; i < gGlSlotCount; i++) {
		void* sym = dlsym(gReal, gGlSlots[i].name);
		if (sym == NULL)
			fprintf(stderr, "glx: missing %s\n", gGlSlots[i].name);
		*gGlSlots[i].ptr = sym;
	}
	real_glClear = (void (*)(unsigned int))dlsym(gReal, "glClear");
	real_glFlush = (void (*)(void))dlsym(gReal, "glFlush");
	real_glFinish = (void (*)(void))dlsym(gReal, "glFinish");
	real_glBegin = (void (*)(unsigned int))dlsym(gReal, "glBegin");
	real_glEnd = (void (*)(void))dlsym(gReal, "glEnd");
}

static void init_slots(void) __attribute__((constructor));
static void
init_slots(void)
{
	load_real();
}

static int
ensure_egl(Ctx* ctx)
{
	if (ctx->ready)
		return 1;
	ctx->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	EGLint maj = 0;
	EGLint min = 0;
	if (ctx->dpy == EGL_NO_DISPLAY || !eglInitialize(ctx->dpy, &maj, &min)) {
		fprintf(stderr, "glx: eglInitialize failed %x\n", eglGetError());
		return 0;
	}
	if (!eglBindAPI(EGL_OPENGL_API)) {
		fprintf(stderr, "glx: eglBindAPI failed %x\n", eglGetError());
		return 0;
	}
	EGLint attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};
	EGLint n = 0;
	if (!eglChooseConfig(ctx->dpy, attr, &ctx->cfg, 1, &n) || n < 1) {
		fprintf(stderr, "glx: no pbuffer config %x\n", eglGetError());
		return 0;
	}
	ctx->ctx = eglCreateContext(ctx->dpy, ctx->cfg, EGL_NO_CONTEXT, NULL);
	if (ctx->ctx == EGL_NO_CONTEXT) {
		fprintf(stderr, "glx: eglCreateContext failed %x\n", eglGetError());
		return 0;
	}
	ctx->ready = 1;
	return 1;
}

static int
bind_size(Ctx* ctx, int w, int h)
{
	if (!ensure_egl(ctx))
		return 0;
	if (w < 1)
		w = 1;
	if (h < 1)
		h = 1;
	if (ctx->surf != EGL_NO_SURFACE && ctx->w == w && ctx->h == h)
		return eglMakeCurrent(ctx->dpy, ctx->surf, ctx->surf, ctx->ctx);
	if (ctx->surf != EGL_NO_SURFACE) {
		eglMakeCurrent(ctx->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		eglDestroySurface(ctx->dpy, ctx->surf);
		ctx->surf = EGL_NO_SURFACE;
	}
	EGLint pb[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
	ctx->surf = eglCreatePbufferSurface(ctx->dpy, ctx->cfg, pb);
	if (ctx->surf == EGL_NO_SURFACE) {
		fprintf(stderr, "glx: pbuffer %dx%d failed %x\n", w, h, eglGetError());
		return 0;
	}
	ctx->w = w;
	ctx->h = h;
	if (!eglMakeCurrent(ctx->dpy, ctx->surf, ctx->surf, ctx->ctx)) {
		fprintf(stderr, "glx: eglMakeCurrent failed %x\n", eglGetError());
		return 0;
	}
	return 1;
}

static Display*
xdisplay(Display* dpy)
{
	if (dpy != NULL)
		return dpy;
	if (gX == NULL)
		gX = XOpenDisplay(NULL);
	return gX;
}

static void
blit(Ctx* ctx, Display* dpy, Window window, const unsigned char* bgra)
{
	if (window == 0 || bgra == NULL)
		return;
	XImage* image = XCreateImage(dpy, DefaultVisual(dpy, DefaultScreen(dpy)),
		24, ZPixmap, 0, NULL, (unsigned)ctx->w, (unsigned)ctx->h,
		32, ctx->w * 4);
	if (image == NULL)
		return;
	/* XDestroyImage frees image->data. The pixels stay with the caller. */
	image->data = (char*)bgra;
	XPutImage(dpy, window, NULL, image, 0, 0, 0, 0,
		(unsigned)ctx->w, (unsigned)ctx->h);
	image->data = NULL;
	XDestroyImage(image);
}

static void
paint(Ctx* ctx, Display* dpy)
{
	if (ctx == NULL || ctx->w < 1 || ctx->h < 1)
		return;
	if (ctx->drawable == 0 && ctx->parent == 0)
		return;
	dpy = xdisplay(dpy);
	if (dpy == NULL)
		return;
	int w = ctx->w;
	int h = ctx->h;
	unsigned char* rgba = (unsigned char*)malloc((size_t)w * (size_t)h * 4);
	unsigned char* bgra = (unsigned char*)malloc((size_t)w * (size_t)h * 4);
	if (rgba == NULL || bgra == NULL) {
		free(rgba);
		free(bgra);
		return;
	}
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	for (int y = 0; y < h; y++) {
		unsigned char* src = rgba + (size_t)(h - 1 - y) * (size_t)w * 4;
		unsigned char* dst = bgra + (size_t)y * (size_t)w * 4;
		for (int x = 0; x < w; x++) {
			dst[0] = src[2];
			dst[1] = src[1];
			dst[2] = src[0];
			dst[3] = 255;
			src += 4;
			dst += 4;
		}
	}
	free(rgba);
	blit(ctx, dpy, ctx->drawable, bgra);
	if (ctx->parent != 0 && ctx->parent != ctx->drawable)
		blit(ctx, dpy, ctx->parent, bgra);
	XFlush(dpy);
	free(bgra);
	if (!gLoggedSwap) {
		gLoggedSwap = 1;
		fprintf(stderr, "glx: swap %dx%d drawable %lu parent %lu\n",
			w, h, (unsigned long)ctx->drawable, (unsigned long)ctx->parent);
	}
}

static int
fb_value(int attribute, int* value)
{
	switch (attribute) {
		case 2: *value = 32; return 1;          /* BUFFER_SIZE */
		case 5: *value = 1; return 1;           /* DOUBLEBUFFER */
		case 8: *value = 8; return 1;           /* RED */
		case 9: *value = 8; return 1;           /* GREEN */
		case 10: *value = 8; return 1;          /* BLUE */
		case 11: *value = 8; return 1;          /* ALPHA */
		case 12: *value = 24; return 1;         /* DEPTH */
		case 13: *value = 8; return 1;          /* STENCIL */
		case 0x22: *value = 0x8002; return 1;   /* TRUE_COLOR */
		case 0x8010: *value = 0x1; return 1;    /* WINDOW_BIT */
		case 0x8011: *value = 0x1; return 1;    /* RGBA_BIT */
		case 0x8012: *value = 1; return 1;      /* X_RENDERABLE */
		case 0x800B: *value = 1; return 1;      /* VISUAL_ID */
		default: *value = 0; return 1;
	}
}

GLXFBConfig*
glXChooseFBConfig(Display* dpy, int screen, const int* attrib, int* nelements)
{
	(void)dpy;
	(void)screen;
	(void)attrib;
	static GLXFBConfig cfg = (GLXFBConfig)1;
	GLXFBConfig* list = (GLXFBConfig*)malloc(sizeof(GLXFBConfig));
	if (list == NULL) {
		if (nelements != NULL)
			*nelements = 0;
		return NULL;
	}
	list[0] = cfg;
	if (nelements != NULL)
		*nelements = 1;
	return list;
}

int
glXGetFBConfigAttrib(Display* dpy, GLXFBConfig config, int attribute, int* value)
{
	(void)dpy;
	(void)config;
	if (value == NULL)
		return 2;
	return fb_value(attribute, value) ? 0 : 2;
}

int
glXGetConfig(Display* dpy, XVisualInfo* vis, int attribute, int* value)
{
	(void)vis;
	return glXGetFBConfigAttrib(dpy, NULL, attribute, value);
}

XVisualInfo*
glXGetVisualFromFBConfig(Display* dpy, GLXFBConfig config)
{
	(void)config;
	/* Callers XFree this. A static visual is an invalid free. */
	XVisualInfo* info = (XVisualInfo*)calloc(1, sizeof(XVisualInfo));
	if (info == NULL)
		return NULL;
	dpy = xdisplay(dpy);
	if (dpy != NULL)
		info->visual = DefaultVisual(dpy, DefaultScreen(dpy));
	info->depth = 24;
	info->screen = 0;
	info->class = 4;
	info->red_mask = 0x00ff0000;
	info->green_mask = 0x0000ff00;
	info->blue_mask = 0x000000ff;
	info->bits_per_rgb = 8;
	return info;
}

GLXContext
glXCreateNewContext(Display* dpy, GLXFBConfig config, int render_type,
	GLXContext share, int direct)
{
	(void)dpy;
	(void)config;
	(void)render_type;
	(void)share;
	(void)direct;
	load_real();
	Ctx* ctx = (Ctx*)calloc(1, sizeof(Ctx));
	if (ctx == NULL)
		return NULL;
	if (!ensure_egl(ctx)) {
		free(ctx);
		return NULL;
	}
	fprintf(stderr, "glx: context\n");
	return (GLXContext)ctx;
}

GLXContext
glXCreateContext(Display* dpy, XVisualInfo* vis, GLXContext share, int direct)
{
	(void)vis;
	return glXCreateNewContext(dpy, NULL, 0, share, direct);
}

GLXContext
glXCreateContextAttribsARB(Display* dpy, GLXFBConfig config, GLXContext share,
	int direct, const int* attribs)
{
	(void)attribs;
	return glXCreateNewContext(dpy, config, 0, share, direct);
}

void
glXDestroyContext(Display* dpy, GLXContext ctx)
{
	(void)dpy;
	Ctx* c = (Ctx*)ctx;
	if (c == NULL)
		return;
	if (gCurrent == c)
		gCurrent = NULL;
	if (c->ready) {
		eglMakeCurrent(c->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (c->surf != EGL_NO_SURFACE)
			eglDestroySurface(c->dpy, c->surf);
		eglDestroyContext(c->dpy, c->ctx);
	}
	free(c);
}

int
glXMakeCurrent(Display* dpy, GLXDrawable drawable, GLXContext ctx)
{
	if (ctx == NULL) {
		gCurrent = NULL;
		return 1;
	}
	Ctx* c = (Ctx*)ctx;
	unsigned width = 0;
	unsigned height = 0;
	fprintf(stderr, "glx: make current drawable %lu\n", (unsigned long)drawable);
	Display* xd = xdisplay(dpy);
	if (xd != NULL && drawable != 0)
		XGetGeometry(xd, drawable, NULL, NULL, NULL, &width, &height, NULL, NULL);
	fprintf(stderr, "glx: geometry %ux%u\n", width, height);
	c->drawable = (Window)drawable;
	const char* parent = getenv("MW_GL_PARENT");
	if (parent != NULL && parent[0] != '\0')
		c->parent = (Window)strtoul(parent, NULL, 10);
	else
		c->parent = c->drawable;
	if (width < 2 || height < 2) {
		width = 0;
		height = 0;
		if (xd != NULL && c->parent != 0)
			XGetGeometry(xd, c->parent, NULL, NULL, NULL,
				&width, &height, NULL, NULL);
	}
	if (width < 2)
		width = 480;
	if (height < 2)
		height = 360;
	if (!bind_size(c, (int)width, (int)height))
		return 0;
	gCurrent = c;
	return 1;
}

int
glXMakeContextCurrent(Display* dpy, GLXDrawable draw, GLXDrawable read, GLXContext ctx)
{
	(void)read;
	return glXMakeCurrent(dpy, draw, ctx);
}

static void
note_draw(const char* what)
{
	if (gLoggedDraw)
		return;
	gLoggedDraw = 1;
	fprintf(stderr, "glx: draw via %s\n", what);
}

void
glClear(unsigned int mask)
{
	note_draw("clear");
	if (real_glClear != NULL)
		real_glClear(mask);
}

void
glBegin(unsigned int mode)
{
	note_draw("begin");
	if (real_glBegin != NULL)
		real_glBegin(mode);
}

void
glEnd(void)
{
	if (real_glEnd != NULL)
		real_glEnd();
}

void
glFlush(void)
{
	note_draw("flush");
	if (real_glFlush != NULL)
		real_glFlush();
	if (gCurrent != NULL)
		paint(gCurrent, NULL);
}

void
glFinish(void)
{
	note_draw("finish");
	if (real_glFinish != NULL)
		real_glFinish();
	if (gCurrent != NULL)
		paint(gCurrent, NULL);
}

void
glXSwapBuffers(Display* dpy, GLXDrawable drawable)
{
	fprintf(stderr, "glx: swap enter drawable %lu\n", (unsigned long)drawable);
	if (gCurrent == NULL)
		return;
	paint(gCurrent, dpy);
}

void
glXSwapIntervalEXT(Display* dpy, GLXDrawable drawable, int interval)
{
	(void)dpy;
	(void)drawable;
	(void)interval;
}

const char*
glXQueryExtensionsString(Display* dpy, int screen)
{
	(void)dpy;
	(void)screen;
	return "GLX_EXT_swap_control";
}

int
glXQueryDrawable(Display* dpy, GLXDrawable draw, int attribute, unsigned int* value)
{
	(void)dpy;
	(void)attribute;
	if (value == NULL)
		return 0;
	*value = 0;
	if (gCurrent != NULL && attribute == 0x8019) /* WIDTH? not relied on */
		*value = (unsigned int)gCurrent->w;
	(void)draw;
	return 1;
}

__GLXextFuncPtr
glXGetProcAddress(const unsigned char* name)
{
	if (name == NULL)
		return NULL;
	if (strcmp((const char*)name, "glXSwapBuffers") == 0)
		return (__GLXextFuncPtr)glXSwapBuffers;
	if (strcmp((const char*)name, "glXMakeCurrent") == 0)
		return (__GLXextFuncPtr)glXMakeCurrent;
	if (strcmp((const char*)name, "glXMakeContextCurrent") == 0)
		return (__GLXextFuncPtr)glXMakeContextCurrent;
	if (strcmp((const char*)name, "glXCreateNewContext") == 0)
		return (__GLXextFuncPtr)glXCreateNewContext;
	if (strcmp((const char*)name, "glXCreateContext") == 0)
		return (__GLXextFuncPtr)glXCreateContext;
	if (strcmp((const char*)name, "glXCreateContextAttribsARB") == 0)
		return (__GLXextFuncPtr)glXCreateContextAttribsARB;
	if (strcmp((const char*)name, "glXDestroyContext") == 0)
		return (__GLXextFuncPtr)glXDestroyContext;
	if (strcmp((const char*)name, "glXGetProcAddress") == 0)
		return (__GLXextFuncPtr)glXGetProcAddress;
	if (strcmp((const char*)name, "glXGetProcAddressARB") == 0)
		return (__GLXextFuncPtr)glXGetProcAddress;
	if (strcmp((const char*)name, "glXSwapIntervalEXT") == 0)
		return (__GLXextFuncPtr)glXSwapIntervalEXT;
	load_real();
	if (gReal == NULL)
		return NULL;
	return (__GLXextFuncPtr)dlsym(gReal, (const char*)name);
}

__GLXextFuncPtr
glXGetProcAddressARB(const unsigned char* name)
{
	return glXGetProcAddress(name);
}
