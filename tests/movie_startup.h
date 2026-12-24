/* SPDX-License-Identifier: GPL-2.0-only
 * In-process test format exchanged by two offline ARM replay programs.
 * Each program uses a private guest. These are copied descriptors only. */
#ifndef TESTS_MOVIE_STARTUP_H
#define TESTS_MOVIE_STARTUP_H
#include "open_gate_plan.h"
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
typedef ProGateDelivery MovieStartup;
/* Optional link to trace_cinema.py. Keep the standalone geometry derivation
 * as a separate oracle for the firmware-generated records. */
static inline const ProGatePlan *linked_plan(unsigned pool, unsigned field, unsigned mode) {
    static ProGatePlan plans[24];
    static int loaded;
    const char *name = getenv("GFX_OPEN_GATE_PLANS");
    if (!name) return NULL;
    if (!loaded) {
        FILE *fp = fopen(name,"rb");
        assert(fp && fread(plans,sizeof plans,1,fp)==1 && fgetc(fp)==EOF && !fclose(fp));
        loaded=1;
    }
    assert(pool>=3 && pool<=8 && field<=1 && mode>=1 && mode<=2);
    const ProGatePlan *p=plans+4*(pool-3)+2*field+mode-1;
    assert(p->version==1 && p->request==161 && p->pool==pool &&
           p->active_field==field && p->selection==mode);
    return p;
}
_Static_assert(sizeof(MovieStartup) == 1028, "Unexpected movie startup fixture size");
#endif
