// Estimates the effective P-core clock without root: a chain of dependent adds runs at 1 add per cycle,
// so adds per nanosecond = GHz. Runs at user-interactive QoS (P-cores) for ~10 ms, best of 5 bursts.
#include <stdio.h>
#include <stdint.h>
#include <mach/mach_time.h>
#include <pthread.h>
int main(void) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    double best = 0;
    for (int r = 0; r < 20; r++) {
        uint64_t x = r, n = 5000000;
        uint64_t t0 = mach_absolute_time();
        for (uint64_t i = 0; i < n; i++) __asm__ volatile("add %0, %0, #1\n add %0, %0, #1\n add %0, %0, #1\n add %0, %0, #1" : "+r"(x));
        uint64_t t1 = mach_absolute_time();
        double ns = (double)(t1 - t0) * tb.numer / tb.denom;
        double ghz = 4.0 * n / ns;
        if (ghz > best) best = ghz;
    }
    printf("%.2f\n", best);
    return 0;
}
