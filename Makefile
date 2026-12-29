# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 theofficialgman
#
# VK_LAYER_SWITCHROOT_aliasfix
#
#   make             build the layer
#   make install     install it
#   make tests       build the tests, see README.md
#
#   CROSS_COMPILE    toolchain prefix, e.g. aarch64-linux-gnu-
#   VULKAN_HEADERS   include directory of Vulkan headers, if not the system's
#   LAYERLIBDIR      where the library goes
#   LAYERJSONDIR     where the manifest goes
#   DESTDIR          staging root for installation

CROSS_COMPILE  ?=
VULKAN_HEADERS ?=
PREFIX         ?= /usr
LAYERLIBDIR    ?= $(PREFIX)/lib/aarch64-linux-gnu
LAYERJSONDIR   ?= /etc/vulkan/implicit_layer.d
INSTALL        ?= install

ifeq ($(origin CC),default)
CC := $(CROSS_COMPILE)gcc
endif
ifeq ($(origin CXX),default)
CXX := $(CROSS_COMPILE)g++
endif

TARGET := libVkLayer_aliasfix.so
JSON   := VkLayer_aliasfix.json
TESTS  := $(addprefix tests/,alias4 alias4s fdprops hostmem placed resolve vert.spv frag.spv)
INC    := $(if $(VULKAN_HEADERS),-I$(VULKAN_HEADERS))

CXXFLAGS ?= -O2 -Wall -Wno-unused-parameter -Wno-missing-field-initializers
LAYER_CXXFLAGS := -std=c++17 -fPIC -fvisibility=hidden $(INC)
# The C++ library is linked in and hidden, so it can't clash with the program's own
LAYER_LDFLAGS := -shared -static-libstdc++ -static-libgcc -Wl,-Bsymbolic -Wl,-z,defs -Wl,--exclude-libs,ALL -pthread

.PHONY: all tests clean install uninstall

all: $(TARGET)

$(TARGET): aliasfix.cpp
	$(CXX) $(CXXFLAGS) $(LAYER_CXXFLAGS) $< -o $@ $(LAYER_LDFLAGS) $(LDFLAGS)

tests: $(TESTS)

tests/%: tests/%.c
	$(CC) -O2 -w $(INC) $< -o $@ -l:libvulkan.so.1 -lm -ldl -pthread

# alias4 with D32S8 in place of X8D24
tests/alias4s: tests/alias4.c
	sed 's/{"X8D24",125,1,4}/{"D32S8",130,1,4}/g' $< | $(CC) -O2 -w $(INC) -xc - -o $@ -l:libvulkan.so.1 -lm

tests/%.spv: tests/resolve.%
	glslangValidator -V $< -o $@

# The manifest here names the library next to it, for testing; the installed one gets the full path
install: all
	$(INSTALL) -d $(DESTDIR)$(LAYERLIBDIR) $(DESTDIR)$(LAYERJSONDIR)
	$(INSTALL) -m 0644 $(TARGET) $(DESTDIR)$(LAYERLIBDIR)/$(TARGET)
	sed 's|"\./$(TARGET)"|"$(LAYERLIBDIR)/$(TARGET)"|' $(JSON) > $(DESTDIR)$(LAYERJSONDIR)/$(JSON)
	chmod 0644 $(DESTDIR)$(LAYERJSONDIR)/$(JSON)

uninstall:
	rm -f $(DESTDIR)$(LAYERLIBDIR)/$(TARGET) $(DESTDIR)$(LAYERJSONDIR)/$(JSON)

clean:
	rm -f $(TARGET) $(TESTS)
