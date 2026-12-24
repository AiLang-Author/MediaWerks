CXX = g++
CC = gcc
KASEN_HOST ?= /users/admin/Projects/Kanso-Ports/src/kanso/apps/kasen/src/host
X11INC ?= /users/admin/Projects/Kanso-Ports/src/kanso/libs/kanso_x11/include
PREFIX ?= /data/sandboxes/ardour/prefix
SRCROOT ?= /data/sandboxes/ardour/work/src/ardour-9.11
KANSO_FLAT ?= /users/admin/Projects/Kanso-Operating-System/src/kanso/libs/include/flat
CXXFLAGS = -std=c++17 -O2 -Wall -Wno-unused-parameter -Wno-multichar \
	-I$(KANSO_FLAT) \
	-I$(KASEN_HOST) -I$(X11INC) -I$(PREFIX)/include -I$(PREFIX)/include/lilv-0 \
	-I$(SRCROOT)/libs/ardour
SRCS = App.cpp MainWindow.cpp Song.cpp Ui.cpp ArrangeView.cpp \
	TrackListView.cpp MixerView.cpp InspectorView.cpp TransportView.cpp \
	Dialogs.cpp SetupWindows.cpp Peaks.cpp WaveDraw.cpp VstHost.cpp PluginHost.cpp
OUT ?= $(PREFIX)/bin/ardour-ui
PREVIEW ?= $(PREFIX)/bin/ardour-preview

BUILD ?= /data/sandboxes/ardour/tmp/ardour-ui-build
PKG_CONFIG_LIBDIR = $(PREFIX)/lib/pkgconfig
ENGINE_CFLAGS = -DWAF_BUILD \
	-I$(SRCROOT)/libs/ardour \
	-I$(SRCROOT)/build/libs/ardour \
	-I$(SRCROOT)/libs/pbd \
	-I$(SRCROOT)/build/libs/pbd \
	-I$(SRCROOT)/libs/temporal \
	-I$(SRCROOT)/libs/evoral \
	-I$(SRCROOT)/libs \
	-I$(SRCROOT)/libs/lua \
	-I$(SRCROOT)/libs/libltc/ltc \
	-I$(SRCROOT)/libs/midi++2 \
	-I$(SRCROOT)/libs/vst3 \
	-I$(SRCROOT)/libs/ctrl-interface/control_protocol \
	-I$(SRCROOT)/libs/zita-resampler \
	$(shell PKG_CONFIG_LIBDIR=$(PKG_CONFIG_LIBDIR) pkg-config --cflags glibmm-2.4 giomm-2.4 sigc++-2.0 libxml-2.0)
ENGINE_LIBS = -L$(PREFIX)/lib/ardour9 -L$(PREFIX)/lib \
	-Wl,-rpath,$(PREFIX)/lib/ardour9:$(PREFIX)/lib \
	-lardour -ltemporal -lpbd -levoral -lmidipp -lrubberband \
	-lglibmm-2.4 -lgiomm-2.4 -lgio-2.0 -lgobject-2.0 -lglib-2.0 \
	-lsigc-2.0 -lxml2

.PHONY: all
all: $(BUILD)/Engine.o $(BUILD)/Vst3Bridge.o $(PREVIEW) $(PREFIX)/lib/libGL.so.1 \
	$(PREFIX)/lib/libXcursor.so.1 $(PREFIX)/lib/libXrandr.so.2
	$(CXX) $(CXXFLAGS) -o $(OUT) $(SRCS) $(BUILD)/Engine.o $(BUILD)/Vst3Bridge.o \
		$(ENGINE_LIBS) -Wl,--export-dynamic \
		-lsndfile -lbe -ltracker -lkanso -lGL -lX11 -llilv-0 -lpthread

# DISTRHO plug-ins call glX. Kanso's libGL.so renders, and it has no GLX.
# libGL.so.1 forwards gl* there and copies the pbuffer onto the editor window.
$(PREFIX)/lib/libGL.so.1: glx_host.c glfwd_gen.py x11_host.c
	mkdir -p $(BUILD)
	nm -D /usr/lib/libGL.so | awk '$$2=="T" && $$3 ~ /^gl/ && $$3 !~ /^glX/ {print $$3}' | sort -u > $(BUILD)/glsyms.txt
	python3 glfwd_gen.py $(BUILD)/glsyms.txt $(BUILD)/glfwd.S $(BUILD)/glfwd_tab.c
	$(CC) -fPIC -c $(BUILD)/glfwd.S -o $(BUILD)/glfwd.o
	$(CC) -fPIC -c $(BUILD)/glfwd_tab.c -o $(BUILD)/glfwd_tab.o
	$(CC) -fPIC -c glx_host.c -o $(BUILD)/glx_host.o -I$(X11INC) -I/usr/include
	$(CC) -fPIC -c x11_host.c -o $(BUILD)/x11_host.o
	$(CC) -shared -o $@ $(BUILD)/glx_host.o $(BUILD)/x11_host.o $(BUILD)/glfwd.o $(BUILD)/glfwd_tab.o \
		-L$(PREFIX)/lib -Wl,-rpath,$(PREFIX)/lib -lX11 -lEGL -ldl -Wl,-soname,libGL.so.1
	ln -sfn libGL.so.1 $(PREFIX)/lib/libGL.so

# DPF plug-ins need the old Xrandr soname. The prefix stub is libXrandr.so.6
# and its query function already returns false.
$(PREFIX)/lib/libXrandr.so.2: $(PREFIX)/lib/libXrandr.so.6
	ln -sfn libXrandr.so.6 $@

$(PREFIX)/lib/libXcursor.so.1: xcursor_stub.c
	$(CC) -shared -fPIC -o $@ xcursor_stub.c -Wl,-soname,libXcursor.so.1

$(PREVIEW): preview.c
	$(CXX) -O2 -o $@ preview.c -lasound

# The flat dirent.h puts d_name at a different offset than glibc, so a
# bridge built with CXXFLAGS walks the VST3 directory and finds nothing.
$(BUILD)/Vst3Bridge.o: Vst3Bridge.cpp Vst3Bridge.h
	mkdir -p $(BUILD)
	$(CXX) -std=c++17 -O2 -Wall -Wno-unused-parameter $(ENGINE_CFLAGS) \
		-c Vst3Bridge.cpp -o $@

$(BUILD)/Engine.o: Engine.cpp Engine.h
	mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(ENGINE_CFLAGS) -c Engine.cpp -o $(BUILD)/Engine.o
