# rumble_vram.prx: módulo de kernel que abre los 4 MB de memoria de video (PSP-2000 en adelante). Lo compila link_game.py.
TARGET = rumble_vram
OBJS = main.o
CFLAGS = -O2 -G0 -Wall -Wno-unused-parameter
BUILD_PRX = 1
USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1
LIBS = -lpspsystemctrl_kernel
PSP_FW_VERSION = 660
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
