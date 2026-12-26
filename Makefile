CC      = gcc
WINDRES = windres

CFLAGS  = -std=c11 -O2 -Wall -Wextra -Wshadow -municode -DUNICODE -D_UNICODE
LDFLAGS = -mwindows -municode
LIBS    = -lgdiplus -ldwmapi -lmsimg32 -lcomdlg32 -lcomctl32 -lshell32 -lshlwapi -lole32 -luuid -lgdi32 -luser32 -ladvapi32

SRCS = \
	src/main.c \
	src/capture.c \
	src/image_io.c \
	src/annotate.c \
	src/ocr.c \
	src/ocr_ui.c \
	src/snip_ui.c \
	src/pin_ui.c \
	src/settings_ui.c

OBJS = $(SRCS:src/%.c=build/%.o) build/app_res.o
TARGET = EZscreenshot.exe

.PHONY: all clean test

all: $(TARGET)

build:
	@if not exist build mkdir build

build/%.o: src/%.c src/app.h src/capture.h src/image_io.h src/annotate.h src/ocr.h src/onnxruntime_c_api.h src/snip_ui.h src/pin_ui.h src/settings_ui.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/app_res.o: res/app.rc res/app.manifest res/EZscreenshot.ico | build
	$(WINDRES) -I res $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS) $(LIBS)

test: build
	$(CC) $(CFLAGS) -DEZP_TEST tests/test_core.c src/capture.c src/annotate.c src/image_io.c src/snip_ui.c -o build/test_core.exe -lgdiplus -ldwmapi -lcomdlg32 -lshell32 -lshlwapi -lole32 -luuid -lgdi32 -luser32
	build\test_core.exe
	$(CC) $(CFLAGS) -DEZP_TEST tests/test_ocr.c src/ocr.c src/image_io.c -o build/test_ocr.exe -lgdiplus -lcomdlg32 -lshell32 -lshlwapi -lole32 -luuid -lgdi32 -luser32
	build\test_ocr.exe

clean:
	@if exist build rmdir /s /q build
	@if exist $(TARGET) del /q $(TARGET)
