/* Private shared readers for the collector and process detail handle. */
#ifndef MTOP_PROCDATA_H
#define MTOP_PROCDATA_H
#include "procinfo.h"
int pd_io(const char *base, procinfo_t *out);
int pd_mem(const char *base, procinfo_t *out);
int pd_cgroup(int pid, char *out, size_t cap, char *container);
int pd_task(int tgid, int tid, proc_t *out, int *processor);
#endif
