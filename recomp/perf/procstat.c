// Prints cumulative counters of a process (no root): cpu_ns cycles instructions energy_nj pcore_energy_nj
// (proc_pid_rusage RUSAGE_INFO_V6). Differences between two samples give: CPU time, average clock of the
// process's threads (cycles / cpu time), IPC, and power (energy / wall time).
#include <stdio.h>
#include <stdlib.h>
#include <libproc.h>
#include <sys/resource.h>
#include <mach/mach_time.h>
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: procstat <pid>\n"); return 2; }
    struct rusage_info_v6 ri;
    if (proc_pid_rusage(atoi(argv[1]), RUSAGE_INFO_V6, (rusage_info_t *)&ri) != 0) { perror("proc_pid_rusage"); return 1; }
    mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    unsigned long long cpu = (ri.ri_user_time + ri.ri_system_time) * tb.numer / tb.denom;
    printf("%llu %llu %llu %llu %llu\n", cpu, (unsigned long long)ri.ri_cycles, (unsigned long long)ri.ri_instructions,
           (unsigned long long)ri.ri_energy_nj, (unsigned long long)ri.ri_penergy_nj);
    return 0;
}
