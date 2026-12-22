CXX_WIN := x86_64-w64-mingw32-g++
WINDRES := x86_64-w64-mingw32-windres
CXX_HOST := g++

CXXFLAGS_COMMON := -std=c++17 -O2 -Wall -Wextra -Isrc
CXXFLAGS_WIN := $(CXXFLAGS_COMMON) -DUNICODE -D_UNICODE -mwindows
LDFLAGS_WIN := -static -static-libgcc -static-libstdc++ -lgdiplus -lcomctl32 -lcomdlg32 -lshell32 -lole32 -luuid -lgdi32 -luser32 -ladvapi32 -lpsapi

OUT_DIR := dist
EXE := $(OUT_DIR)/FotoExif.exe
RES_OBJ := $(OUT_DIR)/app_res.o

WIN_SRCS := src/main.cpp src/exif_jpeg.cpp src/image_ops.cpp src/watermark_dlg.cpp src/settings.cpp src/shell_integration.cpp src/ram_optimizer.cpp
WIN_HDRS := src/exif_jpeg.h src/image_ops.h src/watermark_dlg.h src/settings.h src/shell_integration.h src/ram_optimizer.h src/resource.h

.PHONY: all windows test clean

all: windows

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

$(RES_OBJ): src/app.rc src/app.manifest src/app.ico src/resource.h | $(OUT_DIR)
	$(WINDRES) src/app.rc -O coff -o $(RES_OBJ)

windows: $(RES_OBJ) $(WIN_SRCS) $(WIN_HDRS)
	$(CXX_WIN) $(CXXFLAGS_WIN) $(WIN_SRCS) $(RES_OBJ) -o $(EXE) $(LDFLAGS_WIN)
	x86_64-w64-mingw32-strip $(EXE)
	@ls -lh $(EXE)

test: tests/test_core.cpp src/exif_jpeg.cpp src/image_ops.cpp src/exif_jpeg.h src/image_ops.h | $(OUT_DIR)
	$(CXX_HOST) $(CXXFLAGS_COMMON) tests/test_core.cpp src/exif_jpeg.cpp src/image_ops.cpp -o $(OUT_DIR)/test_core
	./$(OUT_DIR)/test_core

clean:
	rm -rf $(OUT_DIR)
