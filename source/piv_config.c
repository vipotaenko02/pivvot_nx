/* piv_config.c -- Pivvot's config.ini, on the runtime's INI engine
 * (runtime/source/rt_cfg.c). The file is written with the defaults on the
 * first start; later builds append options they add. MIT.
 */
#include <switch.h>

#include "piv_config.h"
#include "rt_cfg.h"
#include "util.h"

static PivConfig g_cfg = {
    .res_w = 1280,
    .res_h = 720,
    .boost = 1,
    .controller_taps = 1,
    .audio = 1,
};

const PivConfig *piv_config(void) { return &g_cfg; }

static const CfgOpt k_opts[] = {
    CFG_ROW_RESOLUTION("auto", CFG_HELP_RESOLUTION),
    CFG_ROW_BOOST(CFG_HELP_BOOST, &g_cfg.boost),
    {"controls", "controller_taps", "true",
     "L and R (ZL/ZR too) tap the left and right side of the screen -- the\n"
     "# game's turn controls -- A taps the middle, B is Android's back key,\n"
     "# and the D-pad's left/right do what L/R do. The touchscreen always\n"
     "# works as it does on a phone.",
     CFG_BOOL, NULL, &g_cfg.controller_taps},
    {"audio", "sound", "true",
     "Play the game's sound.",
     CFG_BOOL, NULL, &g_cfg.audio},
};

static void apply(void) {
  const RtConfig *rt = rt_config();
  g_cfg.res_w = rt->res_w;
  g_cfg.res_h = rt->res_h;
  debugPrintf("[config] %dx%d (%s), CPU boost %s, controller taps %s, sound %s\n", g_cfg.res_w,
              g_cfg.res_h, rt_config_get("display", "resolution"),
              g_cfg.boost ? "on" : "off", g_cfg.controller_taps ? "on" : "off",
              g_cfg.audio ? "on" : "off");
}

static const CfgTable k_table = {
    .opts = k_opts,
    .nopts = CFG_COUNT(k_opts),
    .version = 1,
    .apply = apply,
};

void dcr_config_load(void) { rt_config_load(&k_table); }
