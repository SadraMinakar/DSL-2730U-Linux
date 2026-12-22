# Reuse upstream flags and source list (including standalone libretro-common sources).
include Makefile.libretro
nes-lan-core.a: $(OBJECTS)
	$(AR) rcs $@ $(OBJECTS)
