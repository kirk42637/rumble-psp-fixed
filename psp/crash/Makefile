# rumble_crash.prx: módulo de kernel que anota los errores del procesador. Lo compila link_game.py.
TARGET = rumble_crash
OBJS = main.o entry.o
CFLAGS = -O2 -G0 -Wall -Wno-unused-parameter
BUILD_PRX = 1
USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1
PSP_FW_VERSION = 660
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
