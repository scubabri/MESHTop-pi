# MESHtop on Linux (Raspberry Pi and desktop). From the repo root: make -C pi
ROOT := ..
CXX ?= g++
BUILD := build
PKG_CFLAGS := $(shell pkg-config --cflags openssl dbus-1 2>/dev/null)
PKG_LIBS := $(shell pkg-config --libs openssl dbus-1 2>/dev/null)
SQL_CFLAGS := $(shell pkg-config --cflags sqlite3 2>/dev/null)
SQL_LIBS := $(shell pkg-config --libs sqlite3 2>/dev/null)
BUILD_ID := $(shell git -C $(ROOT) rev-parse --short HEAD 2>/dev/null || echo dev)
CXXFLAGS := -std=gnu++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
	-DMESHTOP_HAVE_DBUS=1 -DMESHTOP_BUILD=\"$(BUILD_ID)\" -I$(ROOT)/src -Isrc $(PKG_CFLAGS) $(SQL_CFLAGS)
LIBS := $(PKG_LIBS) $(SQL_LIBS) -lz -lutil -pthread
ifneq ($(SQL_LIBS),)
CXXFLAGS += -DMESHTOP_HAVE_SQLITE=1
endif
LDFLAGS := -Wl,--no-as-needed

CORE := $(ROOT)/src/core/model.cpp $(ROOT)/src/core/companion.cpp $(ROOT)/src/app/demo.cpp \
	$(ROOT)/src/app/radio_bridge.cpp $(ROOT)/sim/extmem_host.cpp
PI := src/json.cpp src/store.cpp src/fake_radio.cpp src/pmtiles.cpp src/corescope.cpp \
	src/serial_link.cpp src/ble_link.cpp src/http.cpp src/weather.cpp src/app.cpp

.PHONY: all test clean install
all: $(BUILD)/meshtop-pi

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/meshtop-pi: $(PI) src/main.cpp $(CORE) | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $(PI) src/main.cpp $(CORE) $(LIBS)

$(BUILD)/meshtop-pi-test: $(PI) test/test_main.cpp $(CORE) | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $(PI) test/test_main.cpp $(CORE) $(LIBS)

test: $(BUILD)/meshtop-pi-test $(BUILD)/meshtop-pi
	./$(BUILD)/meshtop-pi-test
	@if command -v google-chrome >/dev/null 2>&1 || command -v google-chrome-stable >/dev/null 2>&1 || command -v chromium >/dev/null 2>&1 || command -v chromium-browser >/dev/null 2>&1; then \
	  python3 test/ui_live.py; \
	else echo "ui_live.py skipped (no Chrome)"; fi

install: $(BUILD)/meshtop-pi
	install -d $(DESTDIR)/usr/bin $(DESTDIR)/usr/share/meshtop/web $(DESTDIR)/lib/systemd/system
	install -m 755 $(BUILD)/meshtop-pi $(DESTDIR)/usr/bin/meshtop-pi
	cp -a web/. $(DESTDIR)/usr/share/meshtop/web/
	install -m 644 meshtop-pi.service $(DESTDIR)/lib/systemd/system/meshtop-pi.service

clean:
	rm -rf $(BUILD)
