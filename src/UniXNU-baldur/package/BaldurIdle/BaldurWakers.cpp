// SPDX-License-Identifier: BSD-2-Clause-Patent
// sysctl debug.baldur_wakers: who keeps the cores awake, by name (Wakers.h). The first look starts the counting, which goes on until the next start of macOS; before it the
// kernel's patch 0140 finds a NULL pointer and does nothing. debug.baldur_woke says the same by interrupt line. Read with tools/live/rest.sh of the notes' repository.
//   t  a thread that an interrupt made run: program/thread. A nameless one of the kernel: +the function it goes on with, or @the places it was called from when it was seen first,
//      the innermost first
//   c  a function that a timer's thread was called for      d  the function of a driver's timer (IOTimerEventSource)
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <ptrauth.h>
#include <sys/proc.h>
#include "BaldurSwitch.h"
#include "BaldurWakers.h"
#include "Wakers.h"

extern "C" {
extern void (*baldur_waker)(uint32_t kind, thread_t thread, void *function);            // patch 0140; else BaldurIdleDefaults.c
uint64_t thread_tid(thread_t thread);
void thread_get_thread_name(thread_t thread, char *name);
task_t get_threadtask(thread_t thread);
void *get_bsdtask_info(task_t task);
const char *proc_best_name(proc_t p);
void vm_kernel_unslide_or_perm_external(vm_offset_t addr, vm_offset_t *up_addr);
bool baldur_waiting_stack(thread_t thread, uintptr_t *low, uintptr_t *high, uintptr_t *frame);      // patch 0140; else BaldurIdleDefaults.c
}

namespace {

using namespace baldur_idle;

constexpr unsigned kRows = 384;
constexpr unsigned kPlaces = 6;                                                         // two or three of them are the scheduler's
constexpr size_t kText = 64 * 1024;
constexpr uint64_t kAddress = (uint64_t(1) << 48) - 1;                                  // a key has no room for the bits that every kernel address has set
Wakers<kRows> *gWakers;
struct sysctl_oid gOid;

uint64_t plain(void *function) { return uint64_t(uintptr_t(ptrauth_strip(function, ptrauth_key_function_pointer))) & kAddress; }

// In the scheduler, perhaps with the thread's lock held: only what waits for nothing.
void seen(uint32_t kind, thread_t thread, void *function)
{
    Wakers<kRows> *const wakers = __atomic_load_n(&gWakers, __ATOMIC_ACQUIRE);
    if (!wakers) return;
    if (kind != kThread) {
        wakers->add(kind, plain(function), [](char *name, size_t size) { (void)strlcpy(name, "function", size); });
        return;
    }
    char own[64] = {};                                                                  // MAXTHREADNAMESIZE
    wakers->add(kThread, thread_tid(thread), [&](char *name, size_t size) {
        const task_t task = get_threadtask(thread);
        proc_t const proc = task ? static_cast<proc_t>(get_bsdtask_info(task)) : nullptr;
        thread_get_thread_name(thread, own);
        const char *const program = proc ? proc_best_name(proc) : "?";
        uintptr_t low = 0, high = 0, frame = 0, pc[kPlaces];
        if (own[0] || proc != kernproc) (void)scnprintf(name, size, "%s/%s", program, own);
        else if (!function) {
            size_t n = scnprintf(name, size, "%s/", program);
            const unsigned many = baldur_waiting_stack(thread, &low, &high, &frame) ? places(low, high, frame, pc, kPlaces) : 0;
            for (unsigned i = 0; i < many; ++i) {
                vm_offset_t at = 0;
                vm_kernel_unslide_or_perm_external(vm_offset_t(uintptr_t(ptrauth_strip(reinterpret_cast<void *>(pc[i]), ptrauth_key_return_address))), &at);
                n += scnprintf(name + n, size - n, "@%llx", (unsigned long long)at);
            }
        } else {
            vm_offset_t at = 0;
            vm_kernel_unslide_or_perm_external(vm_offset_t(plain(function) | ~kAddress), &at);
            (void)scnprintf(name, size, "%s/+%llx", program, (unsigned long long)at);
        }
    });
}

int wakersSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    if (!__atomic_load_n(&gWakers, __ATOMIC_ACQUIRE)) {
        auto *const made = static_cast<Wakers<kRows> *>(IOMallocZero(sizeof(Wakers<kRows>)));
        Wakers<kRows> *none = nullptr;
        if (!made) return ENOMEM;
        if (!__atomic_compare_exchange_n(&gWakers, &none, made, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) IOFree(made, sizeof *made);
        __atomic_store_n(&baldur_waker, seen, __ATOMIC_RELEASE);
    }
    char *const text = static_cast<char *>(IOMallocZero(kText));
    if (!text) return ENOMEM;
    const size_t n = gWakers->text(text, kText, [](uint32_t kind, uint64_t key) -> uint64_t {
        if (kind == kThread) return 0;
        vm_offset_t at = 0;
        vm_kernel_unslide_or_perm_external(vm_offset_t(key | ~kAddress), &at);
        return at;
    }, scnprintf);
    // Who asks for the size first is told some more: the list may grow until the second question.
    const int error = request->oldptr ? SYSCTL_OUT(request, text, n + 1) : SYSCTL_OUT(request, nullptr, n + 4096 < kText ? n + 4096 : kText);
    IOFree(text, kText);
    return error;
}

}  // namespace

namespace baldur_wakers {

void publish() { baldur_switch::publishText(gOid, "baldur_wakers", wakersSysctl, "which threads and timer functions keep the cores awake; the first look starts the counting"); }

}  // namespace baldur_wakers
