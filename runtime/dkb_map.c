// Bananza 3D map screen state (recomp/patches-dkb100.txt and patches-dkb458752.txt, set mapstate). The game's map state
// has an enter handler and an exit handler, each run once per map open or close and at no other time; a BL after the
// kept `str x19, [sp, #0x10]` in each calls map_enter / map_exit through patch page +0x290 / +0x2a0. The flag they keep
// picks the bind_map_ bindings (input_map.c).
#include <stdint.h>
#include <string.h>
#include "input_map.h"
#include "host.h"
#include "dispatch.h"

static void map_enter(Cpu *c) {
    (void)c;
    if (!input_map_screen_set(1)) rt_log("input: map opened");
}

static void map_exit(Cpu *c) {
    (void)c;
    if (input_map_screen_set(0)) rt_log("input: map closed");
}

// Every file open passes here (input.c input_file_opened). A stage loading opens StageData/<name>.alsarc.zs: the map is
// not open then, so a missed exit cannot leave the map bindings on. Teleporting from the map's Places list runs the
// exit handler itself (3.2.0, #411's save: "map closed" at the A that confirms), so this is only a safety net.
void dkb_map_file_opened(const char *path) {
    if (!path || !strstr(path, "StageData/") || !strstr(path, ".alsarc")) return;
    if (input_map_screen_set(0)) rt_log("input: map closed (stage load)");
}

void dkb_map_init(void) {
    if (rt_patch_set("mapstate") < 0) return;   // another game or generated code predating the patch
    uint64_t page = (uint64_t)(uintptr_t)rt_patch_page();
    rt_register_host(page + 0x290, map_enter);
    rt_register_host(page + 0x2a0, map_exit);
}
