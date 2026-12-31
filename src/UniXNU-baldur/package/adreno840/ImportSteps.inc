/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The build puts this into its copies of NativeAdrenoPublish.cpp, NativeAdrenoMemory.cpp and NativeAdrenoVm.cpp (scripts/build-baldur-adreno840.py): the clock between the parts
 * of an import and a map, nothing else. Without baldur-gpu-calls=2 each reading is one load and a branch. The recorder takes no lock and never waits: one part is told under
 * g.lock. Host test: tests/import_steps.cpp. */
#include "ImportSteps.h"
extern "C" {
extern uint32_t baldur_import_steps_on;     /* goes from 0 to 1 once */
void baldur_import_steps_told(ImportStep *step);
uint64_t thread_get_runtime_self(void);
}
struct BaldurSteps {
    ImportStep step;
    explicit BaldurSteps(uint8_t kind) {if(__improbable(__atomic_load_n(&baldur_import_steps_on,__ATOMIC_ACQUIRE))) {step={};step.kind=kind;} else step.kind=0;}
    bool on() const {return __improbable(step.kind!=0);}
    void at(unsigned place) {if(on()) {step.t[place]=mach_absolute_time();step.ran[place]=thread_get_runtime_self();}}
    void how(uint8_t what) {if(on())step.how|=what;}
    void ask() {if(on())++step.asks;}
    /* the call is over; books: the clock and the thread's time before and after the client's own books, 0 where it did not come to them */
    void leave(uint64_t waited,uint32_t status,const uint64_t *books)
    {
        if(!on())return;
        at(1);step.t[2]=waited;step.status=status;
        for(unsigned i=0;i<2;++i) {step.t[3+i]=books[i];step.ran[3+i]=books[2+i];}
        baldur_import_steps_told(&step);
    }
    void tell(uint64_t bytes,size_t runs)
    {
        if(!on())return;
        step.pages=uint32_t(bytes>>12);step.runs=uint32_t(runs);
        baldur_import_steps_told(&step);
    }
};
static inline void baldurStepsBooks(uint64_t *books,unsigned place)
{
    if(__improbable(books && __atomic_load_n(&baldur_import_steps_on,__ATOMIC_ACQUIRE))) {books[place]=mach_absolute_time();books[2+place]=thread_get_runtime_self();}
}
