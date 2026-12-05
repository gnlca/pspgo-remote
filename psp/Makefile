TARGET = pspgo_remote
OBJS = main.o session.o ui.o sfx.o NdrtSlideBridge.o
BUILD_PRX = 1
ENCRYPT = 0
PSP_EF_AWARE = 1
PSP_LARGE_MEMORY = 0
PSP_EBOOT_TITLE = NDRT LAB // EXP 01
PSP_EBOOT_ICON = ICON0.PNG
PSP_EBOOT_PIC1 = PIC1.PNG
EXTRA_TARGETS = EBOOT.PBP
CFLAGS = -O2 -Wall -Wextra -std=gnu11
LIBS = -lpspkubridge -lmbedtls -lmbedx509 -lmbedcrypto -lpspsdk -lpspnet_resolver -lpspaudio -lpsppower -lpspwlan -lpspdisplay -lpspge
PSPSDK := $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
