include $(PSL1GHT)/ppu_rules
ROOT   := $(abspath ..)
TITLE  := Sonic 2
APPID  := SONIC2PS3
CONTENTID := UP0001-$(APPID)_00-0000000000000000
SRC    := $(ROOT)/src
MBED   := $(ROOT)/mbedtls
CPPS   := $(filter-out %/All.cpp,$(wildcard $(SRC)/RSDKv4/*.cpp $(SRC)/RSDKv4/NativeObjects/*.cpp)) $(SRC)/dependencies/all/tinyxml2/tinyxml2.cpp
CS     := $(SRC)/RSDKv4/fcaseopen.c $(filter-out %/net_sockets.c %/timing.c,$(wildcard $(MBED)/library/*.c))
OBJS   := $(CPPS:.cpp=.o) $(CS:.c=.o)
INC    := -Icompat -I$(SRC)/RSDKv4 -I$(SRC)/RSDKv4/NativeObjects -I$(SRC)/dependencies/all/tinyxml2 -I$(SRC)/dependencies/all/stb-image \
          -I$(MBED)/include -I$(PORTLIBS)/include -I$(PORTLIBS)/include/SDL2 $(LIBPSL1GHT_INC)
CFLAGS := -O3 -mcpu=cell -mhard-float -fno-strict-aliasing -D__PS3__ -DRSDK_AUTOBUILD=1 -DRETRO_USE_MOD_LOADER=0 $(INC)
CXXFLAGS := $(CFLAGS) -std=gnu++17
LIBS   := -L$(PORTLIBS)/lib $(LIBPSL1GHT_LIB) -lSDL2 -lvorbisfile -lvorbis -logg -lz -lnet -lsysmodule -lsysutil -lgcm_sys -lrsx -lio -laudio -lrt -llv2 -lm

all: sonic2.self
sonic2.elf: $(OBJS)
	$(CXX) -mcpu=cell $^ $(LIBS) -o $@
%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@
%.o: %.c
	$(CC) $(CFLAGS) -std=gnu99 -c $< -o $@
sonic2.self: sonic2.elf
	cp $< sonic2.stripped.elf && $(STRIP) sonic2.stripped.elf && $(SPRX) sonic2.stripped.elf && $(FSELF) sonic2.stripped.elf $@
# the SDK has no variable for make_self_npdrm; fall back to the fake-signed .self if the tool is missing
pkg: sonic2.self
	rm -rf pkg && mkdir -p pkg/USRDIR
	if command -v make_self_npdrm; then make_self_npdrm sonic2.stripped.elf pkg/USRDIR/EBOOT.BIN $(CONTENTID); else cp sonic2.self pkg/USRDIR/EBOOT.BIN; fi
	cp $(ROOT)/cacert.pem pkg/USRDIR/
	xml=$$(ls $(SFOXML) $(PS3DEV)/bin/sfo.xml $(PSL1GHT)/bin/sfo.xml 2>/dev/null | head -n 1); \
	$(or $(SFO),sfo.py) --title "$(TITLE)" --appid "$(APPID)" -f "$$xml" pkg/PARAM.SFO
	$(or $(PKG),pkg.py) --contentid $(CONTENTID) pkg/ $(ROOT)/sonic2-ps3.pkg
