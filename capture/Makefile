PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/staging
PROTOS    := ext-image-capture-source-v1 ext-image-copy-capture-v1 ext-foreign-toplevel-list-v1
GEN_H     := $(PROTOS:%=%-client-protocol.h)
GEN_C     := $(PROTOS:%=%-protocol.c)
CFLAGS    ?= -O2 -g -Wall -Wextra -Wno-unused-parameter

all: cs-capture cs-capture-pw

cs-capture: cs-capture.c csfb.h csfb-writer.h $(GEN_H) $(GEN_C)
	$(CC) $(CFLAGS) -I. -o $@ cs-capture.c $(GEN_C) $(shell pkg-config --cflags --libs wayland-client)

# Portal/PipeWire variant for compositors without ext-image-copy-capture (GNOME, KDE, ...).
cs-capture-pw: cs-capture-pw.c csfb.h csfb-writer.h
	$(CC) $(CFLAGS) -I. -o $@ cs-capture-pw.c $(shell pkg-config --cflags --libs libpipewire-0.3 gio-unix-2.0)

%-client-protocol.h:
	wayland-scanner client-header $(PROTO_DIR)/$(word 1,$(subst -v1, ,$*))/$*.xml $@

%-protocol.c:
	wayland-scanner private-code $(PROTO_DIR)/$(word 1,$(subst -v1, ,$*))/$*.xml $@

.PHONY: all clean
clean:
	rm -f cs-capture cs-capture-pw $(GEN_H) $(GEN_C)
