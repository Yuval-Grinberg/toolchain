#include <debug.h>
#include <ti/screen.h>
extern void calib_loop(void);
extern char calib_loop_end[];
int main(void) {
    dbg_printf("range %06X %06X\n", (unsigned)calib_loop, (unsigned)calib_loop_end);
    calib_loop();
    dbg_printf("done\n");
    os_PutStrFull("calibrated");
    while (1) {
    }
}
