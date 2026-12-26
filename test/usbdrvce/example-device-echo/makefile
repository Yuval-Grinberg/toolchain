# ----------------------------
# usbdrvce runtime test: device echo example
# ----------------------------

NAME = UEXDEV
DESCRIPTION = "usbdrvce test: device echo example"
COMPRESSED = NO
ARCHIVED = NO

# The library headers of this checkout, not the installed CEdev ones, so a
# branch that changes a prototype is tested with it.
LIBHEADERS = -I../../../src/usbdrvce -I../../../src/srldrvce -I../../../src/msddrvce

CFLAGS = -Wall -Wextra -Oz -I../common $(LIBHEADERS) $(USBTEST_FLAGS)
CXXFLAGS = -Wall -Wextra -Oz -I../common $(LIBHEADERS)

# ----------------------------

include $(shell cedev-config --makefile)
