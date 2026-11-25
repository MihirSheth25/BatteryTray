# Cross-compile from Linux or macOS:   make
# Build on Windows with MinGW:         mingw32-make CXX=g++
CXX      = x86_64-w64-mingw32-g++
CXXFLAGS ?= -O2 -s -static -municode -mwindows -std=c++17 -Wall
LDLIBS   := -lsetupapi -lhid -lcfgmgr32 -ldwmapi -lpsapi -lshell32 -lgdi32 -luser32 -ladvapi32 -lole32

BatteryTray.exe: src/BatteryTray.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

clean:
	rm -f BatteryTray.exe

.PHONY: clean
