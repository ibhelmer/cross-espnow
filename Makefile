# Copyright 2026 Ib Helmer Nielsen
# SPDX-License-Identifier: Apache-2.0
CXX ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic
CPPFLAGS += -Iinclude
CXXFLAGS += -std=c++17
LDLIBS += -pthread
SOURCES = src/frame.cpp src/raw.cpp src/serial.cpp
HEADERS = $(wildcard include/cross_espnow/*)
.PHONY: all test clean
all: build-make/espnow-cli
build-make/espnow-cli: $(SOURCES) $(HEADERS) examples/espnow_cli.cpp
	mkdir -p build-make
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SOURCES) examples/espnow_cli.cpp $(LDFLAGS) $(LDLIBS) -o $@
build-make/test_codec: $(SOURCES) $(HEADERS) tests/test_codec.cpp
	mkdir -p build-make
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SOURCES) tests/test_codec.cpp $(LDFLAGS) $(LDLIBS) -o $@
build-make/test_serial: $(SOURCES) $(HEADERS) tests/test_serial.cpp
	mkdir -p build-make
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SOURCES) tests/test_serial.cpp $(LDFLAGS) $(LDLIBS) -o $@
test: build-make/test_codec build-make/test_serial
	./build-make/test_codec
	./build-make/test_serial
clean:
	rm -rf build-make
