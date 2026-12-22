/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Why the driver ends them: BaldurBluetooth.cpp, "the daemons". That it can is the idea of mzakamin-hub's UniXNU-iceland (icebt_kick). */
#include "BtDaemons.h"
#include <string.h>
#include <sys/param.h>
#include <sys/proc_internal.h>
#include <sys/signalvar.h>

struct bt_search {
    const char *name;
    int *pids;
    unsigned max, count;
};
static bool bt_has_name(proc_t p, const char *name)
{
    return !strncmp(proc_best_name(p), name, sizeof(proc_name_t));
}
/* Runs under the lock of the process list, for every process: it takes no reference and must not wait or log. */
static int bt_look(proc_t p, void *arg)
{
    struct bt_search *s = arg;
    if (s->count < s->max && bt_has_name(p, s->name)) s->pids[s->count++] = proc_pid(p);
    return 0;   /* the pid is all: nothing left for the callout, which could wait for an exec */
}
static int bt_nothing(proc_t p __unused, void *arg __unused)
{
    return PROC_RETURNED;
}
unsigned baldur_bluetooth_find(const char *name, int *pids, unsigned max)
{
    struct bt_search s = {name, pids, max, 0};
    proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, bt_nothing, NULL, bt_look, &s);
    return s.count;
}
bool baldur_bluetooth_end(const char *name, int pid)
{
    proc_t p = pid > 1 ? proc_find(pid) : PROC_NULL;   /* never launchd: its end is a panic */
    if (p == PROC_NULL) return false;
    const bool same = bt_has_name(p, name);
    if (same) psignal(p, SIGKILL);
    proc_rele(p);
    return same;
}
