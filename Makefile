C_CODE = main.c
ASM_CODE = 
CLEAN = floppy.bin

all: floppy.bin

USER_BIN_FILE = floppy
INSTALL_BINS = floppy.bin

include $(BUILD_HELPERS)/Makefile.common
include $(BUILD_HELPERS)/Makefile.user
