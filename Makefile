# Cross-compile from Linux or macOS:   make
# Build on Windows with MinGW:         mingw32-make CXX=g++ WINDRES=windres
CXX      = x86_64-w64-mingw32-g++
WINDRES  = x86_64-w64-mingw32-windres
CXXFLAGS ?= -O2 -s -static -municode -mwindows -std=c++17 -Wall
LDLIBS   := -lsetupapi -lhid -lcfgmgr32 -ldwmapi -lpsapi -lshell32 -lgdi32 -luser32 -ladvapi32 -lole32 -lcomctl32

BatteryTray.exe: src/BatteryTray.cpp app.res.o
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)

app.res.o: res/app.rc res/app.ico res/app.manifest
	$(WINDRES) -I res $< -O coff -o $@

clean:
	rm -f BatteryTray.exe app.res.o

.PHONY: clean
