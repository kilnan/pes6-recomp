# StereoView Mac side: libstereoview.a (sender library + Wi-Fi transport), sv_test (test sender / fake phone) and
# stereoview-display (virtual display / mirroring to the device).
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter -mmacosx-version-min=13.0
FRAMEWORKS = -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox
BUILD ?= build
HDRS = sv_sender.h usbmux.h sv_crypto.h sv_wifi.h ../common/sv_protocol.h
all: $(BUILD)/libstereoview.a $(BUILD)/sv_test $(BUILD)/stereoview-display
$(BUILD)/%.o: %.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/libstereoview.a: $(BUILD)/sv_sender.o $(BUILD)/usbmux.o $(BUILD)/sv_crypto.o $(BUILD)/sv_wifi.o
	libtool -static -o $@ $^
$(BUILD)/sv_test: $(BUILD)/sv_test.o $(BUILD)/libstereoview.a
	$(CC) -o $@ $^ $(FRAMEWORKS) -framework CoreGraphics -framework ImageIO
$(BUILD)/stereoview-display: stereoview_display.m CGVirtualDisplay.h $(HDRS) $(BUILD)/libstereoview.a
	$(CC) $(CFLAGS) -fobjc-arc -o $@ stereoview_display.m $(BUILD)/libstereoview.a $(FRAMEWORKS) \
		-framework AppKit -framework CoreGraphics -framework ScreenCaptureKit
clean:
	rm -rf $(BUILD)
.PHONY: all clean
