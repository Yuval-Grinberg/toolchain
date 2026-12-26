/* The device_echo example, unchanged, with its main() renamed for the test, and
 * its keypad calls sent to the test (main.c). */
#include <ti/getcsc.h>
#include <ti/screen.h>

uint8_t example_key(void);

#define main example_main
#define os_GetCSC example_key
#include "../../../../examples/library_examples/usbdrvce/device_echo/src/main.c"
