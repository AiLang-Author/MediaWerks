/* DPF editors call XMapRaised and then wait in XEventsQueued.
 * Both are empty stubs in the installed libX11: the view is never
 * mapped, and the plug-in's loop is told the queue is empty.
 * This file is linked into libGL.so.1. Every one of these plug-ins
 * lists libGL before libX11, so these symbols are the ones they call.
 * The host keeps using libX11 directly and must not see this queue:
 * its pump drops events for windows it does not own.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef unsigned long Window;
typedef struct _XDisplay Display;

#define EVSZ 192
#define QMAX 64
#define WMAX 48

struct Win {
	Window id;
	Window parent;
	unsigned w;
	unsigned h;
	int queued;
	const void* owner;
};

static struct Win gWins[WMAX];
static int gNwins;
static unsigned char gQ[QMAX][EVSZ];
static int gQH;
static int gQT;
static int gQN;
static int gServe;
/* WM_DELETE is posted on the editor window. The plug-in's own X loop
 * runs first and would discard it (the window is not the plug-in's
 * child). Hold those events for the host pump, which closes the window. */
static unsigned char gClose[16][EVSZ];
static int gCH;
static int gCT;
static int gCN;
/* Motion is posted on the editor frame. Pugl only watches the child.
 * Button events for that child must also survive the host pump. */
static unsigned char gPtr[64][EVSZ];
static int gPH;
static int gPT;
static int gPN;
static int gPluginOpens;

static int (*real_map)(Display*, Window);
static int (*real_resize)(Display*, Window, unsigned, unsigned);
static int (*real_pending)(Display*);
static int (*real_next)(Display*, void*);

static void
put32(unsigned char* e, int off, int v)
{
	memcpy(e + off, &v, 4);
}

static void
put64(unsigned char* e, int off, unsigned long v)
{
	memcpy(e + off, &v, 8);
}

static void
q_push(unsigned char* ev)
{
	if (gQN >= QMAX)
		return;
	memcpy(gQ[gQT], ev, EVSZ);
	gQT = (gQT + 1) % QMAX;
	gQN++;
}

static int
q_pop(void* out)
{
	if (gQN == 0)
		return 0;
	memcpy(out, gQ[gQH], EVSZ);
	gQH = (gQH + 1) % QMAX;
	gQN--;
	return 1;
}

static struct Win*
find_win(Window id)
{
	for (int i = 0; i < gNwins; i++) {
		if (gWins[i].id == id)
			return &gWins[i];
	}
	return NULL;
}

static void
remember(Window id, Window parent, unsigned w, unsigned h)
{
	struct Win* win;
	if (id == 0)
		return;
	/* A closed display starts window ids over at 2. Refresh the slot
	 * so the new editor still receives Map, Configure, and Expose. */
	win = find_win(id);
	if (win == NULL) {
		if (gNwins >= WMAX)
			return;
		win = &gWins[gNwins++];
		win->id = id;
	}
	win->parent = parent;
	win->w = w;
	win->h = h;
	win->queued = 0;
	win->owner = NULL;
}

static int
caller_in(const void* caller, const char* name)
{
	Dl_info info;
	if (caller == NULL || name == NULL || dladdr(caller, &info) == 0
		|| info.dli_fname == NULL)
		return 0;
	return strstr(info.dli_fname, name) != NULL;
}

static int
from_host(const void* caller)
{
	return caller_in(caller, "ardour-ui");
}

/* glx_host.c lives in this library and may open the shared display.
 * That open is not a plugin XOpenDisplay, so it must not arm a later
 * plugin XCloseDisplay to drop the singleton. */
static int
from_bridge(const void* caller)
{
	return caller_in(caller, "libGL.so");
}

static int
read_type(const void* ev)
{
	int type = 0;
	memcpy(&type, ev, 4);
	return type;
}

static unsigned long
read_window(const void* ev)
{
	unsigned long id = 0;
	memcpy(&id, (const unsigned char*)ev + 32, 8);
	return id;
}

static int
is_editor_close(const void* ev)
{
	unsigned long id;
	if (read_type(ev) != 33)
		return 0;
	id = read_window(ev);
	if (id <= 1)
		return 0;
	for (int i = 0; i < gNwins; i++) {
		if (gWins[i].parent == id)
			return 1;
	}
	return 0;
}

static void
close_push(const void* ev)
{
	if (gCN >= 16)
		return;
	memcpy(gClose[gCT], ev, EVSZ);
	gCT = (gCT + 1) % 16;
	gCN++;
	fprintf(stderr, "x11: close hold %lu\n", read_window(ev));
}

static int
close_pop(void* out)
{
	if (gCN == 0)
		return 0;
	memcpy(out, gClose[gCH], EVSZ);
	gCH = (gCH + 1) % 16;
	gCN--;
	return 1;
}

static Window
child_of(Window parent)
{
	if (parent <= 1)
		return 0;
	for (int i = 0; i < gNwins; i++) {
		if (gWins[i].parent == parent)
			return gWins[i].id;
	}
	return 0;
}

static int
is_plugin_child(Window id)
{
	struct Win* win = find_win(id);
	return win != NULL && win->parent > 1;
}

static int
retarget_pointer(unsigned char* ev)
{
	int type = read_type(ev);
	Window child;
	if (type < 4 || type > 8)
		return 0;
	child = child_of(read_window(ev));
	if (child == 0)
		return 0;
	put64(ev, 32, child);
	return 1;
}

static void
pointer_push(const void* ev)
{
	if (gPN >= 64) {
		gPH = (gPH + 1) % 64;
		gPN--;
	}
	memcpy(gPtr[gPT], ev, EVSZ);
	gPT = (gPT + 1) % 64;
	gPN++;
}

static int
pointer_pop(void* out)
{
	if (gPN == 0)
		return 0;
	memcpy(out, gPtr[gPH], EVSZ);
	gPH = (gPH + 1) % 64;
	gPN--;
	return 1;
}

static int
same_plugin(const void* a, const void* b)
{
	Dl_info ia;
	Dl_info ib;
	if (a == NULL || b == NULL)
		return 0;
	if (dladdr(a, &ia) == 0 || dladdr(b, &ib) == 0)
		return 0;
	return ia.dli_fbase != NULL && ia.dli_fbase == ib.dli_fbase;
}

static void
queue_view(Display* dpy, struct Win* win)
{
	unsigned char ev[EVSZ];
	Window id = win->id;
	int w = (int)win->w;
	int h = (int)win->h;
	win->queued = 1;
	/* Map posts only an Expose, and the host pump takes that.
	 * Pugl sizes itself from ConfigureNotify and draws on Expose. */
	memset(ev, 0, EVSZ);
	put32(ev, 0, 19);
	put64(ev, 24, (unsigned long)dpy);
	put64(ev, 32, id);
	put64(ev, 40, id);
	q_push(ev);
	memset(ev, 0, EVSZ);
	put32(ev, 0, 22);
	put64(ev, 24, (unsigned long)dpy);
	put64(ev, 32, id);
	put64(ev, 40, id);
	put32(ev, 56, w);
	put32(ev, 60, h);
	q_push(ev);
	memset(ev, 0, EVSZ);
	put32(ev, 0, 12);
	put64(ev, 24, (unsigned long)dpy);
	put64(ev, 32, id);
	put32(ev, 48, w);
	put32(ev, 52, h);
	q_push(ev);
	fprintf(stderr, "x11: show %lu %dx%d parent %lu\n",
		id, w, h, win->parent);
	if (real_resize == NULL)
		real_resize = dlsym(RTLD_NEXT, "XResizeWindow");
	if (real_resize != NULL && win->parent > 1)
		real_resize(dpy, win->parent, (unsigned)w, (unsigned)h);
}

static void
queue_new(Display* dpy, const void* caller)
{
	for (int i = 0; i < gNwins; i++) {
		if (gWins[i].parent <= 1 || gWins[i].queued)
			continue;
		/* One editor's poll must not eat another's events. */
		if (!same_plugin(gWins[i].owner, caller))
			continue;
		queue_view(dpy, &gWins[i]);
		gServe = 1;
	}
}

Window
XCreateWindow(Display* dpy, Window parent, int x, int y,
	unsigned width, unsigned height, unsigned border, int depth,
	unsigned klass, void* visual, unsigned long mask, void* attr)
{
	static Window (*real)(Display*, Window, int, int, unsigned, unsigned,
		unsigned, int, unsigned, void*, unsigned long, void*);
	if (real == NULL)
		real = dlsym(RTLD_NEXT, "XCreateWindow");
	Window id = real(dpy, parent, x, y, width, height, border, depth,
		klass, visual, mask, attr);
	remember(id, parent, width, height);
	(void)x;
	(void)y;
	return id;
}

int
XMapRaised(Display* dpy, Window id)
{
	/* The installed stub returns 0 and posts no event. */
	if (real_map == NULL)
		real_map = dlsym(RTLD_NEXT, "XMapWindow");
	struct Win* w = find_win(id);
	if (w != NULL && w->owner == NULL)
		w->owner = __builtin_return_address(0);
	return real_map(dpy, id);
}

/* Pugl asks for the next frame with XSendEvent(Expose). The installed
 * libX11 stub drops that, so a visualizer paints once and then sits.
 * Keep the event for the plug-in's own XNextEvent. The host pump must
 * not take it: it runs after the timer and would discard the expose. */
int
XSendEvent(Display* dpy, Window dest, int propagate, long mask, void* event)
{
	static int (*real)(Display*, Window, int, long, void*);
	static int logged;
	struct Win* win;
	if (real == NULL)
		real = dlsym(RTLD_NEXT, "XSendEvent");
	if (event == NULL)
		return 0;
	win = find_win(dest);
	if (win == NULL)
		win = find_win(read_window(event));
	if (win == NULL || win->parent <= 1) {
		if (real == NULL)
			return 0;
		return real(dpy, dest, propagate, mask, event);
	}
	if (gQN >= QMAX) {
		gQH = (gQH + 1) % QMAX;
		gQN--;
	}
	q_push((unsigned char*)event);
	gServe = 1;
	logged++;
	if (logged == 1 || (logged % 64) == 0) {
		fprintf(stderr, "x11: send type %d window %lu queued %d\n",
			read_type(event), win->id, gQN);
	}
	return 1;
}

int
XNextEvent(Display* dpy, void* event)
{
	const void* caller = __builtin_return_address(0);
	int host = from_host(caller);
	unsigned char* ev = (unsigned char*)event;
	if (real_next == NULL)
		real_next = dlsym(RTLD_NEXT, "XNextEvent");
	if (!host && gServe && q_pop(event))
		return 0;
	if (gQN == 0)
		gServe = 0;
	if (!host && pointer_pop(event))
		return 0;
	if (host && close_pop(event))
		return 0;
	if (real_next(dpy, event) != 0)
		return 0;
	retarget_pointer(ev);
	if (!host && is_editor_close(event)) {
		close_push(event);
		memset(event, 0, EVSZ);
		return 0;
	}
	if (host && is_plugin_child(read_window(ev))
		&& read_type(ev) >= 4 && read_type(ev) <= 8) {
		pointer_push(ev);
		memset(event, 0, EVSZ);
	}
	return 0;
}

int
XPending(Display* dpy)
{
	const void* caller = __builtin_return_address(0);
	int extra;
	if (real_pending == NULL)
		real_pending = dlsym(RTLD_NEXT, "XPending");
	/* gQ is the plug-in's show and redisplay queue. Counting it here
	 * makes the host pump call XNextEvent and block, or steal the expose. */
	if (from_host(caller))
		extra = gCN;
	else
		extra = gPN + gQN;
	return real_pending(dpy) + extra;
}

Display*
XOpenDisplay(const char* name)
{
	static Display* (*real)(const char*) = NULL;
	Display* dpy;
	if (real == NULL)
		real = dlsym(RTLD_NEXT, "XOpenDisplay");
	dpy = real(name);
	if (dpy != NULL && !from_host(__builtin_return_address(0))
		&& !from_bridge(__builtin_return_address(0)))
		gPluginOpens++;
	return dpy;
}

int
XDestroyWindow(Display* dpy, Window id)
{
	static int (*real)(Display*, Window) = NULL;
	int w;
	if (real == NULL)
		real = dlsym(RTLD_NEXT, "XDestroyWindow");
	w = 0;
	for (int i = 0; i < gNwins; i++) {
		if (gWins[i].id == id || gWins[i].parent == id)
			continue;
		gWins[w++] = gWins[i];
	}
	gNwins = w;
	return real(dpy, id);
}

int
XCloseDisplay(Display* dpy)
{
	static int (*real)(Display*) = NULL;
	const void* caller = __builtin_return_address(0);
	Dl_info info;
	const char* who = "?";
	if (real == NULL)
		real = dlsym(RTLD_NEXT, "XCloseDisplay");
	if (dladdr(caller, &info) != 0 && info.dli_fname != NULL)
		who = info.dli_fname;
	/* Pugl closes the Display it was handed. This shim has one Display
	 * for every editor. A plug-in close must not drop it, even when
	 * that plug-in also called XOpenDisplay: the host still holds it,
	 * and the refcount here does not match the shim's. */
	fprintf(stderr, "x11: close display opens %d from %s\n", gPluginOpens, who);
	if (!from_host(caller) && !from_bridge(caller)) {
		fprintf(stderr, "x11: plugin close kept display\n");
		return 0;
	}
	(void)who;
	return real(dpy);
}

int
XEventsQueued(Display* dpy, int mode)
{
	(void)mode;
	queue_new(dpy, __builtin_return_address(0));
	return XPending(dpy);
}
