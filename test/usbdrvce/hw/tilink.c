/*
 * tilink: send files to and receive AppVars from a TI-84 Plus CE over USB,
 * with libticalcs2 (tilp's library), so the hardware runs need no TI Connect.
 *
 *   tilink probe               is the calculator there and ready? (OS, hw)
 *   tilink send FILE...        send programs, AppVars or groups (.8xg)
 *   tilink recv NAME OUT.8xv   receive the AppVar NAME (e.g. UTLOG)
 *   tilink ls                  list variables: name, type, size, RAM or archive
 *   tilink del TYPE NAME...    delete variables; TYPE is prgm, protprgm or appvar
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
#define PRGM 0x05     /* TI84p_PRGM */
#define PROTPRGM 0x06 /* TI84p_PPGM */

static void list_node(GNode *node, gpointer data) {
    (void)data;
    VarEntry *ve = node->data;
    if (ve && ve->name[0]) {
        char *name = ticonv_varname_to_utf8(CALC_TI84PCE_USB, ve->name, ve->type);
        printf("%-9s %-8s %6u %s\n", name ? name : ve->name,
               tifiles_vartype2string(CALC_TI84PCE_USB, ve->type), (unsigned)ve->size,
               ve->attr == ATTRB_ARCHIVED ? "archive" : "RAM");
        ticonv_utf8_free(name);
    }
    g_node_children_foreach(node, G_TRAVERSE_ALL, list_node, NULL);
}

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
        fprintf(stderr, "usage: tilink probe | send FILE... | recv NAME OUT | ls | del TYPE NAME...\n");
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
    } else if (!strcmp(argv[1], "ls")) {
        GNode *vars = NULL, *apps = NULL;
        if ((err = ticalcs_calc_get_dirlist(calc, &vars, &apps))) {
            status = fail("list", err);
        } else {
            g_node_children_foreach(vars, G_TRAVERSE_ALL, list_node, NULL);
            ticalcs_dirlist_destroy(&vars);
            ticalcs_dirlist_destroy(&apps);
        }
    } else if (!strcmp(argv[1], "del") && argc >= 4) {
        uint8_t type = !strcmp(argv[2], "prgm") ? PRGM : !strcmp(argv[2], "protprgm") ? PROTPRGM
                     : !strcmp(argv[2], "appvar") ? APPVAR : 0;
        if (!type) {
            fprintf(stderr, "tilink: TYPE is prgm, protprgm or appvar\n");
            status = 2;
        }
        for (int i = 3; i < argc && !status; i++) {
            VarRequest var;
            memset(&var, 0, sizeof var);
            snprintf(var.name, sizeof var.name, "%s", argv[i]);
            var.type = type;
            if ((err = ticalcs_calc_del_var(calc, &var))) {
                status = fail(argv[i], err);
            } else {
                printf("deleted %s\n", argv[i]);
            }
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
