include $(PS3DEV)/ppu_rules
TARGET := dump3
TITLE := dump3
APPID := DUMP30001
CONTENTID := UP0001-$(APPID)_00-0000000000000000
ICON0 := ICON0.PNG
BUILDDIR := build
CFLAGS = -O2 -Wall $(MACHDEP) $(LIBPSL1GHT_INC)
LDFLAGS = $(MACHDEP)
LIBS := -lrsx -lgcm_sys -lio -lsysutil -lsysmodule -lnet -lsysfs -lrt -llv2
all: $(TARGET).pkg
$(BUILDDIR)/main.o: source/main.c source/font.h
	mkdir -p $(BUILDDIR); $(CC) $(CFLAGS) -c $< -o $@
$(TARGET).elf: $(BUILDDIR)/main.o
	$(CC) $^ $(LDFLAGS) $(LIBPSL1GHT_LIB) $(LIBS) -o $@
