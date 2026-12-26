/* The host_echo example, unchanged, with its main() renamed for the test, and
 * its keypad and screen calls sent to the test (main.c). */
#include <ti/getcsc.h>
#include <ti/screen.h>

uint8_t example_key(void);
void example_print(const char *text);

#define main example_main
#define os_GetCSC example_key
#define os_PutStrFull example_print
#include "../../../../examples/library_examples/usbdrvce/host_echo/src/main.c"
