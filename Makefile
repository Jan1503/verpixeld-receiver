# The official library: https://github.com/hzeller/rpi-rgb-led-matrix (make -C <folder>/lib first)
RGB_LIB ?= ../rpi-rgb-led-matrix
PREFIX  ?= /usr/local
CXXFLAGS ?= -O3 -Wall -Wextra

verpixeld-receiver: src/main.cpp $(wildcard src/*.h) $(RGB_LIB)/lib/librgbmatrix.a
	$(CXX) -std=c++17 $(CXXFLAGS) -I$(RGB_LIB)/include -o $@ src/main.cpp $(RGB_LIB)/lib/librgbmatrix.a -lasound -lpthread -lrt -lm

test: tests/stream_test.cpp src/stream.h src/config.h src/pcm.h src/pads.h src/hdmi.h src/bluetooth.h
	$(CXX) -std=c++17 $(CXXFLAGS) -o stream_test tests/stream_test.cpp && ./stream_test

install: verpixeld-receiver
	install -D -m 755 verpixeld-receiver $(PREFIX)/bin/verpixeld-receiver
	install -D -m 644 $(RGB_LIB)/fonts/7x13.bdf $(PREFIX)/share/verpixeld-receiver/font.bdf
	install -D -m 644 verpixeld-receiver.service /etc/systemd/system/verpixeld-receiver.service
	install -D -m 644 bluetooth.conf /etc/dbus-1/system.d/verpixeld-receiver.conf
	systemctl daemon-reload

clean:
	rm -f verpixeld-receiver stream_test

.PHONY: test install clean
