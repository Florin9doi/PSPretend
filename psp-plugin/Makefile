TARGET = pc_usb_accessory
OBJS = main.o

PRX_EXPORTS = exports.exp
USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1

INCDIR =
CFLAGS = -Os -G0 -Wall -fno-builtin-printf
LIBDIR =
LIBS = -lpspsystemctrl_kernel
LDFLAGS = -nostartfiles

BUILD_PRX = 1

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
