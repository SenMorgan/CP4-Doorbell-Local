#include "check.h"
#include "events.h"

#define NOW_S 1800000000L

static struct ev_state st;
static struct ev_input in;
static struct ev_output out;

static void start(int wake_source, int first_run, int32_t base) {
    ev_init(&st, wake_source, first_run, base);
    in = (struct ev_input){ .bell_count = base, .screen_ok = 1, .screen = 0, .off_request = 0,
                            .ring_time = 0, .sleeping = 0, .now_s = NOW_S, .now_ms = 100000 };
}

static void tick(void) {
    in.now_ms += 500;
    ev_step(&st, &in, &out);
}

/* Two ticks: the second one is at least 600 ms after the first change. */
static int home_presses_after_confirm(void) {
    int n = 0;
    tick(); n += out.home_presses;
    tick(); n += out.home_presses;
    return n;
}

static void test_bell_counter_increment(void) {
    start(4, 1, 0);
    tick();
    CHECK_INT(0, out.doorbell_presses);
    in.bell_count = 1; tick();
    CHECK_INT(1, out.doorbell_presses);
    CHECK_INT(1, out.bell_base);
    in.bell_count = 3; tick();
    CHECK_INT(2, out.doorbell_presses);
    tick();
    CHECK_INT(0, out.doorbell_presses);
    CHECK_INT(3, out.bell_base);
}

static void test_bell_counter_implausible_resyncs(void) {
    start(4, 1, 2);
    in.bell_count = 1; tick();
    CHECK_INT(0, out.doorbell_presses);
    CHECK_INT(1, out.bell_resync);
    CHECK_INT(1, out.bell_base);
    start(4, 1, 0);
    in.bell_count = 11; tick();
    CHECK_INT(0, out.doorbell_presses);
    CHECK_INT(1, out.bell_resync);
    CHECK_INT(11, out.bell_base);
}

static void test_bell_wake_first_screen_on_is_not_a_home_press(void) {
    start(2, 1, 0);
    in.screen = 0; tick();
    in.screen = 1;
    CHECK_INT(0, home_presses_after_confirm());
}

static void test_home_press_turns_screen_on(void) {
    start(4, 1, 0);
    tick();
    in.screen = 1; tick();
    CHECK_INT(0, out.home_presses);
    tick();                                          /* 500 ms: not yet */
    CHECK_INT(0, out.home_presses);
    tick();
    CHECK_INT(1, out.home_presses);
    tick();
    CHECK_INT(0, out.home_presses);
}

static void test_ring_turning_screen_on_is_not_a_home_press(void) {
    start(4, 1, 0);
    tick();
    in.screen = 1; in.bell_count = 1;
    CHECK_INT(0, home_presses_after_confirm());
    start(4, 1, 0);
    tick();
    in.screen = 1; in.ring_time = NOW_S - 3;
    CHECK_INT(0, home_presses_after_confirm());
}

static void test_home_press_turns_screen_off(void) {
    start(4, 1, 0);
    in.screen = 1; in.ring_time = NOW_S; tick();
    in.screen = 2; in.off_request = 1; tick();
    CHECK_INT(1, out.home_presses);
    tick();
    CHECK_INT(0, out.home_presses);
}

static void test_timeout_off_is_not_a_press(void) {
    start(4, 1, 0);
    in.screen = 1; in.ring_time = NOW_S; tick();
    in.screen = 2;
    CHECK_INT(0, home_presses_after_confirm());
}

static void test_sleeping_suppresses_home_presses(void) {
    start(4, 1, 0);
    tick();
    in.screen = 1; in.sleeping = 1;
    CHECK_INT(0, home_presses_after_confirm());
    start(4, 1, 0);
    tick();
    in.screen = 1; tick();
    tick();
    in.sleeping = 1; tick();                         /* the press falls due here */
    CHECK_INT(0, out.home_presses);
    in.sleeping = 0; tick();
    CHECK_INT(0, out.home_presses);
}

static void test_screen_already_on_at_first_look(void) {
    start(4, 1, 0);
    in.screen = 1;
    tick();
    tick();
    CHECK_INT(0, out.home_presses);
    tick();
    CHECK_INT(1, out.home_presses);
    start(4, 0, 0);                                  /* restart in the same boot */
    in.screen = 1;
    CHECK_INT(0, home_presses_after_confirm() + home_presses_after_confirm());
    start(4, 1, 0);
    in.screen = 1; in.ring_time = NOW_S - 3;         /* a ring turned it on */
    CHECK_INT(0, home_presses_after_confirm() + home_presses_after_confirm());
}

/* 2 = switched off again by its timeout: it was on before telemetry started. */
static void test_screen_on_and_off_before_first_look(void) {
    start(4, 1, 0);
    in.screen = 2;
    CHECK_INT(1, home_presses_after_confirm() + home_presses_after_confirm());
}

static void test_unreadable_counter_changes_nothing(void) {
    start(4, 1, 2);
    in.bell_count = -1; tick();
    CHECK_INT(0, out.doorbell_presses);
    CHECK_INT(0, out.bell_resync);
    CHECK_INT(2, out.bell_base);
}

int main(void) {
    RUN(test_bell_counter_increment);
    RUN(test_bell_counter_implausible_resyncs);
    RUN(test_bell_wake_first_screen_on_is_not_a_home_press);
    RUN(test_home_press_turns_screen_on);
    RUN(test_ring_turning_screen_on_is_not_a_home_press);
    RUN(test_home_press_turns_screen_off);
    RUN(test_timeout_off_is_not_a_press);
    RUN(test_sleeping_suppresses_home_presses);
    RUN(test_screen_already_on_at_first_look);
    RUN(test_screen_on_and_off_before_first_look);
    RUN(test_unreadable_counter_changes_nothing);
    return check_summary();
}
