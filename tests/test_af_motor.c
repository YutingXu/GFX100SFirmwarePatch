/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_motor.h"
#include <assert.h>

static AfMotor motor;
static AfFocus phase = {0, 1, 1000, 40, 0, 4000, 160, 4, 1, 1, 1, 0};
static AfDecision observation = {.serial=1,.state=AF_LOCKED,.picked=1};
static int32_t goal;

static int issue(uint32_t now, uint32_t sample, int position, int error) {
    observation.ms = phase.ms = sample;
    phase.position = position;
    phase.error = error;
    goal = -1;
    return gfx_af_motor_step(&motor, now, &observation, &phase, 40, &goal);
}

static int adaptive(uint32_t ms, int position, int plane) {
    observation.ms = phase.ms = ms;
    phase.position = position;
    phase.error = plane-position;
    goal = -1;
    return gfx_af_motor_adaptive(&motor, ms, &observation, &phase, 40, &goal);
}

static void check_adaptive(void) {
    /* Full lead on a steady track. Shorten it during gradual braking,
     * suppress it for sudden deceleration and require reverse confirmation. */
    assert(adaptive(0, 1000, 1040) == AF_MOVE && goal == 1040);
    assert(adaptive(40, 1040, 1080) == AF_MOVE && goal == 1080);
    assert(adaptive(80, 1080, 1120) == AF_MOVE && goal == 1160);
    assert(adaptive(120, 1160, 1150) == AF_MOVE && goal == 1165);
    assert(adaptive(160, 1165, 1160) == AF_NO_MOVE && goal == -1);
    assert(adaptive(200, 1165, 1120) == AF_MOVE && goal == 1120);
    phase.ready = 0;
    assert(adaptive(240, 1150, 1180) == AF_STOP && goal == -1);
    assert(adaptive(240, 1150, 1180) == AF_NO_MOVE);
    assert(adaptive(280, 1150, 1220) == AF_NO_MOVE);
    phase.ready = 1;
    assert(adaptive(320, 1150, 1260) == AF_MOVE && goal == 1260);
    assert(adaptive(401, 1260, 1300) == AF_STOP);
    motor = (AfMotor){0};

    /* Maximum travel, long observation interval and speed-product bounds. */
    AfFocus saved = phase;
    phase.lo = -32768;
    phase.hi = 32767;
    phase.max_step = 65535;
    assert(adaptive(0, -32768, -32768) == AF_NO_MOVE);
    assert(adaptive(80, -32768, -1) == AF_MOVE && goal == -1);
    assert(adaptive(160, -1, 32766) == AF_MOVE && goal == 32767);
    phase = saved;
    motor = (AfMotor){0};
}

int main(void) {
    check_adaptive();
    assert(issue(0, 0, 1000, 40) == AF_MOVE && goal == 1040);
    assert(issue(40, 40, 1040, 40) == AF_MOVE && goal == 1080);
    assert(issue(80, 80, 1080, 40) == AF_MOVE && goal == 1160);
    assert(issue(80, 80, 1080, 40) == AF_NO_MOVE && goal == -1);
    phase.ready = 0;
    assert(issue(90, 90, 1100, 50) == AF_NO_MOVE);
    phase.measured = 0;
    assert(issue(100, 100, 1100, 50) == AF_STOP);
    phase.measured = phase.ready = 1;
    assert(issue(105, 95, 1100, 50) == AF_NO_MOVE);
    assert(issue(110, 110, 1100, 60) == AF_MOVE && goal == 1160);
    observation.state = AF_COAST;
    assert(issue(120, 120, 1100, 60) == AF_STOP);
    observation.state = AF_LOCKED;
    assert(issue(130, 130, 1100, 60) == AF_MOVE);
    assert(issue(211, 211, 1100, 60) == AF_STOP);
    assert(issue(220, 220, 1100, 60) == AF_MOVE);
    phase.serial = 2;
    assert(issue(230, 230, 1100, 60) == AF_STOP);
    observation.serial = 2;
    assert(issue(240, 240, 1100, 3000) == AF_NO_MOVE);
    assert(issue(250, 250, 1100, 1000) == AF_MOVE && goal == 1260);
    phase.confirmed = 1;
    phase.ready = 0;
    assert(issue(250, 250, 1100, 1000) == AF_STOP);
    phase.confirmed = 0;
    phase.ready = 1;
    motor = (AfMotor){0};
    assert(issue(UINT32_MAX-39, UINT32_MAX-39, 2000, -80) == AF_MOVE);
    assert(issue(0, 0, 1920, -80) == AF_MOVE);
    assert(issue(60, 40, 1840, -80) == AF_MOVE && goal == 1680);
    assert(issue(100, 19, 1760, -80) == AF_STOP);
    assert(issue(120, 121, 1760, -80) == AF_NO_MOVE);
    motor = (AfMotor){0};
    assert(issue(10, 10, 3800, 100) == AF_MOVE);
    assert(issue(20, 20, 3900, 50) == AF_MOVE);
    assert(issue(30, 30, 3950, 30) == AF_MOVE && goal == 4000);
    assert(issue(40, 40, 4000, -40) == AF_NO_MOVE);
    assert(issue(50, 50, 4000, -60) == AF_MOVE && goal < 4000);
    assert(issue(60, 60, 3960, 0) == AF_NO_MOVE);
}
