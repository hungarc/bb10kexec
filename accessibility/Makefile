# BlackBerry 10 (armle-v7) build. Run inside an NDK shell (source bbndk-env_*.sh).
CXX      ?= qcc -Vgcc_ntoarmv7le -lang-c++
EXTRA   ?=
CXXFLAGS ?= -O2 -s -Wall -fPIE -fno-exceptions -fno-rtti
LDFLAGS ?= -pie
LIBS    ?= -lscreen -laudio_manager -lpps -lm
TARGET  := AccessibilityBubble

all: $(TARGET)

$(TARGET): bubble_overlay.cpp bubble_icon.h
	$(CXX) $(CXXFLAGS) $(EXTRA) bubble_overlay.cpp -o $@ $(LDFLAGS) $(LIBS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
