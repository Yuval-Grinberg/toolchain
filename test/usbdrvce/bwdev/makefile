# ----------------------------
# usbdrvce runtime test: bwdev (Phase 3c BW-dev, device role)
# ----------------------------

NAME = UBWDEV
DESCRIPTION = "usbdrvce test device bandwidth"
COMPRESSED = NO
ARCHIVED = NO

# The library headers of this checkout, not the installed CEdev ones, so a
# branch that changes a prototype is tested with it.
LIBHEADERS = -I../../../src/usbdrvce -I../../../src/srldrvce -I../../../src/msddrvce

CFLAGS = -Wall -Wextra -Oz -I../common $(LIBHEADERS) $(USBTEST_FLAGS)
CXXFLAGS = -Wall -Wextra -Oz -I../common $(LIBHEADERS)

# ----------------------------

include $(shell cedev-config --makefile)
