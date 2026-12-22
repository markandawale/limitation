# Standalone Makefile for a GoldHEN plugin (repo root = plugin folder)
.RECIPEPREFIX = >

NAME       := playtime_timer
TOOLCHAIN  := $(OO_PS4_TOOLCHAIN)
GH_SDK     := $(GOLDHEN_SDK)
PROJDIR    := source
INTDIR     := build
OUTDIR     := $(CURDIR)/bin/plugins
TARGET     := $(OUTDIR)/prx_final/$(NAME)
TARGET_ELF := $(OUTDIR)/elf_final/$(NAME)

LIBS := -lSceLibcInternal -lGoldHEN_Hook -lkernel -lSceSysmodule -lSceSystemService

CFLAGS := -D__FINAL__=1 -D__USE_PRINTF__ --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -Wall \
          -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include -I$(GH_SDK)/include
LDFLAGS := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x -e _init --eh-frame-hdr \
           -L$(TOOLCHAIN)/lib -L$(GH_SDK) $(LIBS)

CC := clang
LD := ld.lld
CDIR := linux

CFILES := $(wildcard $(PROJDIR)/*.c)
OBJS   := $(patsubst $(PROJDIR)/%.c,$(INTDIR)/%.o,$(CFILES))

_unused := $(shell mkdir -p $(INTDIR) $(OUTDIR)/prx_final $(OUTDIR)/elf_final)

all: $(TARGET)

$(TARGET): $(OBJS)
> $(LD) $(GH_SDK)/build/crtprx.o $(OBJS) -o $(TARGET_ELF).elf $(LDFLAGS)
> $(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(TARGET_ELF).elf -out=$(TARGET_ELF).oelf --lib=$(TARGET).prx --paid 0x3800000000000011

$(INTDIR)/%.o: $(PROJDIR)/%.c
> $(CC) $(CFLAGS) -o $@ $<

clean:
> rm -rf $(INTDIR) $(OUTDIR)

.PHONY: all clean
