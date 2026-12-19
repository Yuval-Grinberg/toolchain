/*
 * tilink: send files to and receive AppVars from a TI-84 Plus CE over USB,
 * with libticalcs2 (tilp's library), so the hardware runs need no TI Connect.
 *
 *   tilink probe               is the calculator there and ready? (OS, hw)
 *   tilink send FILE...        send programs, AppVars or groups (.8xg)
 *   tilink recv NAME OUT.8xv   receive the AppVar NAME (e.g. UTLOG)
 *
 * The calculator must be on the home screen (not in Cesium or a program).
 * Nothing here prints the calculator's ID (CalcInfos.main_calc_id and
 * product_id are never read).
 *
 * Build: cc -O2 -o tilink tilink.c $(pkg-config --cflags --libs ticalcs2 ticables2 tifiles2 ticonv)
 */
#include <stdio.h>
#include <string.h>
#include <tilp2/ticables.h>
#include <tilp2/ticalcs.h>
#include <tilp2/ticonv.h>
#include <tilp2/tifiles.h>

#define APPVAR 0x15 /* TI84p_APPV */

static int fail(const char *what, int err) {
    char *msg = NULL;
    ticalcs_error_get(err, &msg);
    if (!msg) {
        ticables_error_get(err, &msg);
    }
    fprintf(stderr, "tilink: %s: error %d%s%s\n", what, err, msg ? ": " : "", msg ? msg : "");
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: tilink probe | send FILE... | recv NAME OUT\n");
        return 2;
    }
    ticables_library_init();
    tifiles_library_init();
    ticalcs_library_init();
    CableHandle *cable = ticables_handle_new(CABLE_USB, PORT_1);
    CalcHandle *calc = ticalcs_handle_new(CALC_TI84PCE_USB);
    if (!cable || !calc) {
        fprintf(stderr, "tilink: no handle\n");
        return 1;
    }
    ticables_options_set_timeout(cable, 50); /* tenths of a second */
    int err = ticalcs_cable_attach(calc, cable);
    if (err) {
        return fail("open the USB link (is the calculator plugged in, and not held?)", err);
    }
    int status = 0;
    if ((err = ticalcs_calc_isready(calc))) {
        status = fail("calculator not ready (is it on the home screen?)", err);
    } else if (!strcmp(argv[1], "probe")) {
        CalcInfos infos;
        memset(&infos, 0, sizeof infos);
        if ((err = ticalcs_calc_get_version(calc, &infos))) {
            status = fail("get version", err);
        } else {
            printf("ready: OS %s, hardware version %u\n", infos.os_version,
                   (unsigned)infos.hw_version);
        }
    } else if (!strcmp(argv[1], "send")) {
        for (int i = 2; i < argc && !status; i++) {
            if ((err = ticalcs_calc_send_var2(calc, MODE_NORMAL, argv[i]))) {
                status = fail(argv[i], err);
            } else {
                printf("sent %s\n", argv[i]);
            }
        }
    } else if (!strcmp(argv[1], "recv") && argc == 4) {
        VarRequest var;
        memset(&var, 0, sizeof var);
        snprintf(var.name, sizeof var.name, "%s", argv[2]);
        var.type = APPVAR;
        var.attr = ATTRB_NONE;
        if ((err = ticalcs_calc_recv_var2(calc, MODE_NORMAL, argv[3], &var))) {
            status = fail(argv[2], err);
        } else {
            printf("received %s -> %s\n", argv[2], argv[3]);
        }
    } else {
        fprintf(stderr, "tilink: unknown command\n");
        status = 2;
    }
    ticalcs_cable_detach(calc);
    ticalcs_handle_del(calc);
    ticables_handle_del(cable);
    return status;
}
