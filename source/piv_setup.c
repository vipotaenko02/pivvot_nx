/* piv_setup.c -- Pivvot's first launch: the runtime's setup driver
 * (runtime/source/dcr_setup.c) unpacks the three libraries and lists the
 * Java classes. Unity 4 reads its assets out of the APK through AssetManager,
 * so there is no stored rewrite of the ZIP and no extra data step. MIT.
 */
#include "dcr_setup.h"
#include "port_config.h"

static const char *const k_libs[] = {"libmain.so", "libunity.so", "libmono.so"};

const RtSetupPlan port_setup_plan = {
    .libs = k_libs,
    .nlibs = sizeof k_libs / sizeof k_libs[0],
    .libs_what = "Unpacking the game's libraries",
    .apk_requirement = "This port needs the 32-bit ARM (armeabi-v7a) build of Pivvot\n"
                       "1.53, package com.whitakr.Pivvot.",
    .libs_p0 = 0,
    .libs_p1 = 900,
    .classes_p0 = 900,
    .classes_p1 = 1000,
    .store_apk_prefix = NULL,
    .finish_in_port = 0,
};
