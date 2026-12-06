# StereoView Mac side: libstereoview.a (sender library) and sv_test (test sender / fake phone).
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter
FRAMEWORKS = -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox
BUILD ?= build
all: $(BUILD)/libstereoview.a $(BUILD)/sv_test
$(BUILD)/%.o: %.c sv_sender.h usbmux.h ../common/sv_protocol.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/libstereoview.a: $(BUILD)/sv_sender.o $(BUILD)/usbmux.o
	libtool -static -o $@ $^
$(BUILD)/sv_test: $(BUILD)/sv_test.o $(BUILD)/libstereoview.a
	$(CC) -o $@ $^ $(FRAMEWORKS) -framework CoreGraphics -framework ImageIO
clean:
	rm -rf $(BUILD)
.PHONY: all clean
