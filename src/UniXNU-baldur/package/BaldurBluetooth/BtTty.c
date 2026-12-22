/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Origin: UniXNU-sheng drivers/QcaBluetooth src/qbt_tty.c, by way of UniXNU-xiaomipad8pro commit 3365412ecd7b and onepluspad-2pro-macos
 * v0.14.1, drivers/soc/bluetooth/QbtTty.c (UPSTREAM). Changed here: names, log lines, the queues are allocated at the start, waits of a minute
 * (the slow way to load the firmware takes half of one), the sysctls are kern.qbt_* again (QcaBluetooth's own BlueTool asks for them), and a
 * flush of the input ends with a whole packet.
 * macOS front end of the transport: the serial device /dev/cu.BLTH.
 *
 * macOS bluetoothd reaches an H4 controller through a BSD serial device (its "POSIX" transport: open, TIOCEXCL, tcgetattr,
 * cfmakeraw, tcsetattr, IOSSIOSPEED, then select + read on one thread and write on another). The UART, its speed and the controller's
 * bring-up stay with the driver's worker (BaldurBluetooth.cpp), so the line settings a client sets here are recorded and answered, not
 * applied. */
#include "BtTransport.h"
#include "BtTtyState.h"
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>
#include <IOKit/IOLib.h>
extern kern_return_t thread_terminate(thread_t);
#define BT_TTY_FIFO BALDUR_BT_TTY_FIFO_BYTES
#define BT_TTY_NAME "cu.BLTH"
/* A daemon that restarts every few seconds must not fill the log: 200 lines, then every 50th. */
static uint32_t bt_tty_lines;
static bool bt_tty_may_log(void)
{
    const uint32_t n=__atomic_add_fetch(&bt_tty_lines,1u,__ATOMIC_RELAXED);
    return n<=200 || n%50==0;
}
#define BT_LOG(fmt, ...) do { if(bt_tty_may_log()) IOLog("BALDUR Bluetooth: tty: " fmt "\n", ##__VA_ARGS__); } while(0)
/* The longest bring-up (every route tried, the slow one last) fits in this. */
#define BT_TTY_BOOT_SECONDS 90
/* The ioctls of a 64-bit client (sys/ttycom.h, sys/filio.h, IOKit/serial/ioss.h). */
#define BT_TIOCGETA   0x40487413u
#define BT_TIOCSETA   0x80487414u
#define BT_TIOCSETAW  0x80487415u
#define BT_TIOCSETAF  0x80487416u
#define BT_TIOCEXCL   0x2000740du
#define BT_TIOCNXCL   0x2000740eu
#define BT_TIOCFLUSH  0x80047410u
#define BT_TIOCDRAIN  0x2000745eu
#define BT_TIOCOUTQ   0x40047473u
#define BT_TIOCMGET   0x4004746au
#define BT_TIOCMSET   0x8004746du
#define BT_TIOCMBIS   0x8004746cu
#define BT_TIOCMBIC   0x8004746bu
#define BT_TIOCSDTR   0x20007479u
#define BT_TIOCCDTR   0x20007478u
#define BT_FIONREAD   0x4004667fu
#define BT_FIONBIO    0x8004667eu
#define BT_FIOASYNC   0x8004667du
#define BT_IOSSIOSPEED 0x80085402u
struct bt_termios64 {
    uint64_t iflag,oflag,cflag,lflag;
    uint8_t cc[20];
    uint32_t pad;
    uint64_t ispeed,ospeed;
};
_Static_assert(sizeof(struct bt_termios64) == 72, "27.3 termios64 ABI");
static struct baldur_bluetooth_tty_ops bt_ops;
/* Nothing here runs before baldur_bluetooth_tty_init: the lock exists before a sysctl or the device can show the transport, and stays. */
static lck_grp_t *bt_tty_grp;
static lck_mtx_t bt_tty_lock;
static unsigned bt_tty_init_claimed;
static struct {
    int major;
    void *node;
    bool open,closing,node_thread;
    bool rsel_used,wsel_used,rx_flushed;
    struct selinfo rsel,wsel;
    struct bt_termios64 termios;
    uint32_t speed;
    bool tx_dirty;
    uint64_t tx_session;
    uint32_t rx_head,rx_len,tx_head,tx_len;
    uint8_t *rx,*tx;    /* BT_TTY_FIFO bytes each */
    int boot;           /* -1 pending, 0 ready, else errno */
    bool power_pending;
    int power_result;
    char firmware[64];
    uint64_t rx_dropped;
} bt_tty={.major=-1,.boot=-1,.speed=115200};

/* Native stack activity: power requests, boot-state reads, opens, speed requests. */
volatile uint32_t baldur_bluetooth_tty_activity[4];
volatile uint32_t baldur_bluetooth_tty_drain_waiters;
static inline void bt_tty_count(unsigned index)
{
    (void)__atomic_add_fetch(&baldur_bluetooth_tty_activity[index],1u,__ATOMIC_RELAXED);
}
static void bt_kick(void)
{
    if(bt_ops.wake)bt_ops.wake(bt_ops.context);
}
static void bt_tty_cancel_drain(void)
{
    ++bt_tty.tx_session;
    bt_tty.tx_dirty=false;
    wakeup(&bt_tty.tx_dirty);
}
bool baldur_bluetooth_tty_wire_idle(void)
{
    lck_mtx_lock(&bt_tty_lock);
    bool empty=bt_tty.tx_len==0;
    if(empty && bt_tty.tx_dirty) {
        bt_tty.tx_dirty=false;
        wakeup(&bt_tty.tx_dirty);
    }
    lck_mtx_unlock(&bt_tty_lock);
    return empty;
}
void baldur_bluetooth_tty_finish_close(void)
{
    lck_mtx_lock(&bt_tty_lock);
    if(bt_tty.closing) {
        bt_tty.closing=false;
        wakeup(&bt_tty.closing);
    }
    lck_mtx_unlock(&bt_tty_lock);
}
void baldur_bluetooth_tty_boot_pending(void)
{
    lck_mtx_lock(&bt_tty_lock);
    bt_tty.boot=-1;
    lck_mtx_unlock(&bt_tty_lock);
}
static void bt_tty_termios_default(void)
{
    memset(&bt_tty.termios,0,sizeof(bt_tty.termios));
    /* The hardware line: 8N1, CREAD, RTS/CTS. */
    bt_tty.termios.cflag=0x300|0x800|0x8000|0x10000|0x20000;
    bt_tty.termios.ispeed=bt_tty.termios.ospeed=bt_tty.speed;
}
static void bt_tty_fifo_put(uint8_t *fifo,uint32_t head,uint32_t *len,const uint8_t *data,uint32_t n)
{
    uint32_t at=(head+*len)%BT_TTY_FIFO,first=MIN(n,BT_TTY_FIFO-at);
    memcpy(fifo+at,data,first);memcpy(fifo,data+first,n-first);
    *len+=n;
}
static void bt_tty_fifo_get(const uint8_t *fifo,uint32_t *head,uint32_t *len,uint8_t *data,uint32_t n)
{
    uint32_t first=MIN(n,BT_TTY_FIFO-*head);
    memcpy(data,fifo+*head,first);memcpy(data+first,fifo,n-first);
    *head=(*head+n)%BT_TTY_FIFO;*len-=n;
}
/* Called with the lock held: readers, then select and kqueue. */
static void bt_tty_wake_readers(void)
{
    wakeup(&bt_tty.rx_len);
    if(bt_tty.rsel_used){bt_tty.rsel_used=false;selwakeup(&bt_tty.rsel);}
}
static void bt_tty_wake_writers(void)
{
    wakeup(&bt_tty.tx_len);
    if(bt_tty.wsel_used){bt_tty.wsel_used=false;selwakeup(&bt_tty.wsel);}
}

/* UART owner side. receive returns the bytes taken: all of them while nobody has the device open (discarded), else what
 * fits in the FIFO; the owner keeps the rest and offers it again. */
uint32_t baldur_bluetooth_tty_receive(const uint8_t *data,uint32_t n,bool *flushed)
{
    if(!n) return 0;
    lck_mtx_lock(&bt_tty_lock);
    if(!bt_tty.open || bt_tty.closing || bt_tty.boot) {
        bt_tty.rx_dropped+=n;lck_mtx_unlock(&bt_tty_lock);return n;
    }
    if(bt_tty.rx_flushed) {
        bt_tty.rx_flushed=false;lck_mtx_unlock(&bt_tty_lock);
        *flushed=true;return 0;
    }
    if(n>BT_TTY_FIFO-bt_tty.rx_len) n=BT_TTY_FIFO-bt_tty.rx_len;
    if(n) {
        bt_tty_fifo_put(bt_tty.rx,bt_tty.rx_head,&bt_tty.rx_len,data,n);
        bt_tty_wake_readers();
    }
    lck_mtx_unlock(&bt_tty_lock);
    return n;
}
uint32_t baldur_bluetooth_tty_tx_pending(void)
{
    lck_mtx_lock(&bt_tty_lock);
    uint32_t n=bt_tty.tx_len;
    lck_mtx_unlock(&bt_tty_lock);
    return n;
}
uint32_t baldur_bluetooth_tty_tx_take(uint8_t *data,uint32_t max)
{
    lck_mtx_lock(&bt_tty_lock);
    uint32_t n=bt_tty.tx_len<max?bt_tty.tx_len:max;
    bt_tty_fifo_get(bt_tty.tx,&bt_tty.tx_head,&bt_tty.tx_len,data,n);
    if(n) bt_tty_wake_writers();
    lck_mtx_unlock(&bt_tty_lock);
    return n;
}
bool baldur_bluetooth_tty_active(void)
{
    lck_mtx_lock(&bt_tty_lock);
    bool active=bt_tty.open && !bt_tty.closing && !bt_tty.boot;
    lck_mtx_unlock(&bt_tty_lock);return active;
}

/* Asks the worker to start the controller and waits for its result (the worker keeps a running controller as it is).
 * Called without the lock; returns 0 or an errno. */
static int bt_tty_power_on(void)
{
    int error=0,result;
    struct timespec timeout={BT_TTY_BOOT_SECONDS,0};
    lck_mtx_lock(&bt_tty_lock);
    /* A bring-up under way is waited for first. */
    while(bt_tty.boot<0 && !error)error=msleep(&bt_tty.boot,&bt_tty_lock,PZERO|PCATCH,"btopen",&timeout);
    if(error || bt_tty.power_pending || !bt_ops.power){lck_mtx_unlock(&bt_tty_lock);return error?error:EBUSY;}
    bt_tty.power_pending=true;bt_tty.power_result=EINPROGRESS;
    lck_mtx_unlock(&bt_tty_lock);
    error=bt_ops.power(bt_ops.context,true);
    lck_mtx_lock(&bt_tty_lock);
    if(error){
        bt_tty.power_pending=false;bt_tty.power_result=error;
    }else if(!bt_tty.power_pending && bt_tty.boot<0){
        /* If an earlier H4 TX failure raced before transportPower took fLock and queued a fresh bring-up, wait for it. */
        bt_tty.power_pending=true;bt_tty.power_result=EINPROGRESS;
    }
    while(bt_tty.power_pending && !error)error=msleep(&bt_tty.power_pending,&bt_tty_lock,PZERO|PCATCH,"btpower",&timeout);
    if(error && bt_tty.power_pending)bt_tty.power_pending=false;
    result=bt_tty.power_result;lck_mtx_unlock(&bt_tty_lock);
    return error?error:result;
}

/* The serial device. One client at a time, as the daemon asks with TIOCEXCL. */
static int bt_tty_open(dev_t dev __unused,int flags __unused,int devtype __unused,struct proc *p __unused)
{
    lck_mtx_lock(&bt_tty_lock);
    /* The worker may still be draining the client before this one. */
    struct timespec handoff={BT_TTY_BOOT_SECONDS,0};
    while(bt_tty.closing) {
        int werr=msleep(&bt_tty.closing,&bt_tty_lock,PZERO|PCATCH,"bthandoff",&handoff);
        if(werr) {
            lck_mtx_unlock(&bt_tty_lock);
            return werr==EWOULDBLOCK?EBUSY:werr;
        }
    }
    if(bt_tty.open){
        lck_mtx_unlock(&bt_tty_lock);
        return EBUSY;
    }
    bt_tty.open=true;
    bt_tty.tx_dirty=bt_tty.rx_flushed=false;
    bt_tty.rx_head=bt_tty.rx_len=bt_tty.tx_head=bt_tty.tx_len=0;
    bt_tty_termios_default();
    int boot=bt_tty.boot;
    /* The worker's first bring-up may still be running: wait for its result before deciding. */
    struct timespec timeout={BT_TTY_BOOT_SECONDS,0};
    int error=0;
    while(bt_tty.boot<0 && !error)error=msleep(&bt_tty.boot,&bt_tty_lock,PZERO|PCATCH,"btopen",&timeout);
    boot=bt_tty.boot;
    lck_mtx_unlock(&bt_tty_lock);
    bt_tty_count(2);
    /* A client on a stopped controller restarts it. */
    if(!error && boot>0)error=bt_tty_power_on();
    BT_LOG("open by %s (pid %d): controller %d, result %d",proc_best_name(p),proc_pid(p),boot,error);
    if(error) {
        lck_mtx_lock(&bt_tty_lock);bt_tty.open=false;lck_mtx_unlock(&bt_tty_lock);
        if(error==EWOULDBLOCK)error=EIO;
    }
    else bt_kick();
    return error;
}
static int bt_tty_close(dev_t dev __unused,int flags __unused,int devtype __unused,struct proc *p __unused)
{
    lck_mtx_lock(&bt_tty_lock);
    bt_tty.closing=(bt_tty.boot==0);
    bt_tty.open=false;
    bt_tty_cancel_drain();
    bt_tty_wake_readers();bt_tty_wake_writers();
    BT_LOG("closed; %llu bytes dropped while nobody listened",bt_tty.rx_dropped);
    bt_tty.rx_head=bt_tty.rx_len=bt_tty.tx_head=bt_tty.tx_len=0;
    lck_mtx_unlock(&bt_tty_lock);
    bt_kick();
    return 0;
}
/* Called with the lock held. 0 while I/O may go on, EAGAIN while the controller starts. */
static int bt_tty_io_status(void)
{
    return baldur_bt_tty_io_status(bt_tty.open,bt_tty.closing,bt_tty.boot);
}
static int bt_tty_read(dev_t dev __unused,struct uio *uio,int ioflag)
{
    uint8_t chunk[512];
    int error=0;
    lck_mtx_lock(&bt_tty_lock);
    while(baldur_bt_tty_read_step(bt_tty.open,bt_tty.closing,bt_tty.boot,(ioflag&IO_NDELAY)!=0,bt_tty.rx_len,&error)==BALDUR_BT_TTY_BLOCK) {
        error=msleep(&bt_tty.rx_len,&bt_tty_lock,PZERO|PCATCH,"btread",NULL);
        if(error) break;
    }
    if(error){lck_mtx_unlock(&bt_tty_lock);return error;}
    bool taken=false;
    while(bt_tty.rx_len && uio_resid(uio)>0) {
        uint32_t n=(uint32_t)MIN((user_ssize_t)MIN(bt_tty.rx_len,sizeof(chunk)),uio_resid(uio));
        bt_tty_fifo_get(bt_tty.rx,&bt_tty.rx_head,&bt_tty.rx_len,chunk,n);
        taken=true;
        lck_mtx_unlock(&bt_tty_lock);
        error=uiomove((const char *)chunk,(int)n,uio);
        lck_mtx_lock(&bt_tty_lock);
        if(error) break;
    }
    lck_mtx_unlock(&bt_tty_lock);
    /* Room in the FIFO: the owner offers what it held back. */
    if(taken) bt_kick();
    return error;
}
static int bt_tty_write(dev_t dev __unused,struct uio *uio,int ioflag)
{
    uint8_t chunk[512];
    int error=0;
    while(uio_resid(uio)>0 && !error) {
        uint32_t n=(uint32_t)MIN((user_ssize_t)sizeof(chunk),uio_resid(uio));
        lck_mtx_lock(&bt_tty_lock);
        /* Whole chunks only, so a failed wait leaves the client's data untouched. */
        while(baldur_bt_tty_write_step(bt_tty.open,bt_tty.closing,bt_tty.boot,(ioflag&IO_NDELAY)!=0,
                                       n,bt_tty.tx_len,BT_TTY_FIFO,&error)==BALDUR_BT_TTY_BLOCK) {
            error=msleep(&bt_tty.tx_len,&bt_tty_lock,PZERO|PCATCH,"btwrite",NULL);
            if(error) break;
        }
        lck_mtx_unlock(&bt_tty_lock);
        if(error) break;
        error=uiomove((char *)chunk,(int)n,uio);
        if(error) break;
        lck_mtx_lock(&bt_tty_lock);
        while(bt_tty_io_status()==EAGAIN && !(ioflag&IO_NDELAY)) {
            error=msleep(&bt_tty.tx_len,&bt_tty_lock,PZERO|PCATCH,"btwrite",NULL);
            if(error) break;
        }
        if(!error) error=bt_tty_io_status();
        /* This device has one writer (the daemon's HCI thread); another writer that took the room is reported, not interleaved. */
        if(!error && n>BT_TTY_FIFO-bt_tty.tx_len) error=EIO;
        if(!error) {
            bt_tty_fifo_put(bt_tty.tx,bt_tty.tx_head,&bt_tty.tx_len,chunk,n);
            bt_tty.tx_dirty=true;
        }
        lck_mtx_unlock(&bt_tty_lock);
        if(!error) bt_kick();
    }
    return error;
}
static int bt_tty_select(dev_t dev __unused,int which,void *wql,struct proc *p)
{
    int ready=0;
    lck_mtx_lock(&bt_tty_lock);
    if(which==FREAD || which==FWRITE) {
        const bool is_write=(which==FWRITE);
        if(baldur_bt_tty_select_ready(bt_tty.open,bt_tty.closing,bt_tty.boot,is_write,bt_tty.rx_len,bt_tty.tx_len,BT_TTY_FIFO)) {
            ready=1;
        } else if(is_write) {
            bt_tty.wsel_used=true;selrecord(p,&bt_tty.wsel,wql);
        } else {
            bt_tty.rsel_used=true;selrecord(p,&bt_tty.rsel,wql);
        }
    }
    lck_mtx_unlock(&bt_tty_lock);
    return ready;
}
/* Up to 1 s (the deadline of BtBringup.h's portSend) for the queue and the UART to run empty. */
static int bt_tty_drain_locked(void)
{
    int error=bt_tty_io_status();
    if(error || !bt_tty.tx_dirty) return error;
    uint64_t session=bt_tty.tx_session;
    struct timespec timeout={1,0};
    (void)__atomic_add_fetch(&baldur_bluetooth_tty_drain_waiters,1u,__ATOMIC_RELEASE);
    bt_kick();
    while(bt_tty.tx_dirty && session==bt_tty.tx_session && !error)
        error=msleep(&bt_tty.tx_dirty,&bt_tty_lock,PZERO|PCATCH,"btwire",&timeout);
    (void)__atomic_sub_fetch(&baldur_bluetooth_tty_drain_waiters,1u,__ATOMIC_RELEASE);
    if(session!=bt_tty.tx_session) return bt_tty_io_status();
    return error==EWOULDBLOCK?0:error;
}
static void bt_tty_flush_input_locked(void)
{
    if(bt_tty.rx_len) {
        bt_tty.rx_head=bt_tty.rx_len=0;
        bt_tty.rx_flushed=true;    /* the last packet may be in it by half: its rest is not for the client either */
        bt_kick();
    }
}
static int bt_tty_ioctl(dev_t dev __unused,u_long cmd,caddr_t data,int fflag __unused,struct proc *p __unused)
{
    int error=0;
    lck_mtx_lock(&bt_tty_lock);
    switch((uint32_t)cmd) {
    case BT_TIOCGETA:
        memcpy(data,&bt_tty.termios,sizeof(bt_tty.termios));break;
    case BT_TIOCSETAW: case BT_TIOCSETAF:
        error=bt_tty_drain_locked();
        if(error) break;
        if((uint32_t)cmd==BT_TIOCSETAF) bt_tty_flush_input_locked();
        /* FALLTHROUGH */
    case BT_TIOCSETA:
        /* Recorded for the next TIOCGETA. The line is fixed at 8N1 with RTS/CTS at the speed of the bring-up. */
        memcpy(&bt_tty.termios,data,sizeof(bt_tty.termios));break;
    case BT_IOSSIOSPEED: {
        uint64_t speed;memcpy(&speed,data,sizeof(speed));
        bt_tty.termios.ispeed=bt_tty.termios.ospeed=speed;
        bt_tty_count(3);
        BT_LOG("the client asks for %llu baud; the line stays at %u",speed,bt_tty.speed);
        break;
    }
    case BT_TIOCFLUSH: {
        int what;memcpy(&what,data,sizeof(what));
        if(!what || (what&FREAD)) bt_tty_flush_input_locked();
        break;
    }
    case BT_TIOCOUTQ: {int n=(int)bt_tty.tx_len;memcpy(data,&n,sizeof(n));break;}
    case BT_FIONREAD: {int n=(int)bt_tty.rx_len;memcpy(data,&n,sizeof(n));break;}
    case BT_TIOCMGET: {int lines=0x002|0x004|0x020|0x040|0x100;memcpy(data,&lines,sizeof(lines));break;}  /* DTR RTS CTS CAR DSR */
    case BT_TIOCDRAIN:
        error=bt_tty_drain_locked();
        break;
    case BT_TIOCEXCL: case BT_TIOCNXCL: case BT_TIOCMSET: case BT_TIOCMBIS: case BT_TIOCMBIC: case BT_TIOCSDTR: case BT_TIOCCDTR:
    case BT_FIONBIO: case BT_FIOASYNC:
        break;
    default:
        error=ENOTTY;
    }
    lck_mtx_unlock(&bt_tty_lock);
    return error;
}
static const struct cdevsw bt_tty_cdevsw={
    .d_open=bt_tty_open,.d_close=bt_tty_close,.d_read=bt_tty_read,.d_write=bt_tty_write,.d_ioctl=bt_tty_ioctl,
    .d_stop=eno_stop,.d_reset=eno_reset,.d_ttys=NULL,.d_select=bt_tty_select,.d_mmap=eno_mmap,.d_strategy=eno_strat,
    .d_reserved_1=eno_getc,.d_reserved_2=eno_putc,.d_type=0,
};
/* devfs takes nodes once it is ready; the board's worker can start before that. */
static bool bt_tty_make_node(void)
{
    lck_mtx_lock(&bt_tty_lock);
    if(bt_tty.major<0) {
        bt_tty.major=cdevsw_add(-1,&bt_tty_cdevsw);
        if(bt_tty.major>=0)(void)cdevsw_setkqueueok(bt_tty.major,&bt_tty_cdevsw,0);
    }
    if(bt_tty.major>=0 && !bt_tty.node)
        bt_tty.node=devfs_make_node(makedev(bt_tty.major,0),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0600,BT_TTY_NAME);
    bool made=bt_tty.node!=NULL;
    lck_mtx_unlock(&bt_tty_lock);
    return made;
}
static void bt_tty_node_thread(void *context __unused,wait_result_t result __unused)
{
    unsigned tries=0;
    while(!bt_tty_make_node() && ++tries<600) {
        struct timespec pause={0,100*1000*1000};
        (void)msleep(&bt_tty.node_thread,NULL,PZERO,"btnode",&pause);
    }
    BT_LOG("/dev/" BT_TTY_NAME " %s after %u waits of 0.1 s",bt_tty.node?"made":"NOT made",tries);
    thread_terminate(current_thread());
}

static int bt_tty_boot_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    int error=0,value;
    bt_tty_count(1);
    lck_mtx_lock(&bt_tty_lock);
    struct timespec timeout={BT_TTY_BOOT_SECONDS,0};
    while(bt_tty.boot<0 && !error) error=msleep(&bt_tty.boot,&bt_tty_lock,PZERO|PCATCH,"btboot",&timeout);
    value=bt_tty.boot;
    lck_mtx_unlock(&bt_tty_lock);
    return error?error:SYSCTL_OUT(req,&value,sizeof(value));
}

/* A sandboxed client cannot write sysctls, so reading this value requests startup and waits for the worker's result. */
static int bt_tty_power_on_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    int result=0;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,&result,sizeof(result));
    bt_tty_count(0);
    result=bt_tty_power_on();
    return SYSCTL_OUT(req,&result,sizeof(result));
}
/* XNU's node macros make OIDs that exist from the start of the kernel. These come and go at run time. */
SYSCTL_DECL(_kern);
static struct sysctl_oid bt_boot_oid,bt_firmware_oid,bt_power_on_oid;
static bool bt_sysctls_registered;
static void bt_tty_register_oid(struct sysctl_oid *oid,const char *name,int type,
                               sysctl_handler_t handler,const char *format,const char *description)
{
    bzero(oid,sizeof(*oid));
    oid->oid_parent=&sysctl__kern_children;
    oid->oid_number=OID_AUTO;
    oid->oid_kind=type|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_OID2;
    oid->oid_name=name;
    oid->oid_handler=handler;
    oid->oid_fmt=format;
    oid->oid_descr=description;
    oid->oid_version=SYSCTL_OID_VERSION;
    if(type==CTLTYPE_STRING) {
        oid->oid_arg1=bt_tty.firmware;
        oid->oid_arg2=sizeof(bt_tty.firmware);
    }
    sysctl_register_oid(oid);
}
void baldur_bluetooth_tty_unregister_sysctls(void)
{
    if(!bt_sysctls_registered)return;
    /* Unregistration waits for active handlers; do not hold bt_tty_lock. */
    sysctl_unregister_oid(&bt_power_on_oid);
    sysctl_unregister_oid(&bt_firmware_oid);
    sysctl_unregister_oid(&bt_boot_oid);
    bt_sysctls_registered=false;
}

int baldur_bluetooth_tty_init(const struct baldur_bluetooth_tty_ops *ops)
{
    if(!ops || !ops->wake || !ops->power)return EINVAL;
    /* Claimed before the lock exists: a second start must not initialize a live mutex. */
    if(__atomic_exchange_n(&bt_tty_init_claimed,1u,__ATOMIC_ACQUIRE))return EALREADY;
    bt_tty_grp=lck_grp_alloc_init("baldur.bt.tty",LCK_GRP_ATTR_NULL);
    bt_tty.rx=IOMallocData(BT_TTY_FIFO);
    bt_tty.tx=IOMallocData(BT_TTY_FIFO);
    if(!bt_tty_grp || !bt_tty.rx || !bt_tty.tx) {
        if(bt_tty.rx)IOFreeData(bt_tty.rx,BT_TTY_FIFO);
        if(bt_tty.tx)IOFreeData(bt_tty.tx,BT_TTY_FIFO);
        bt_tty.rx=bt_tty.tx=NULL;
        if(bt_tty_grp)lck_grp_free(bt_tty_grp);
        bt_tty_grp=NULL;
        __atomic_store_n(&bt_tty_init_claimed,0u,__ATOMIC_RELEASE);
        return ENOMEM;
    }
    lck_mtx_init(&bt_tty_lock,bt_tty_grp,LCK_ATTR_NULL);
    lck_mtx_lock(&bt_tty_lock);
    bt_ops=*ops;
    bool start=!bt_tty.node_thread;bt_tty.node_thread=true;
    lck_mtx_unlock(&bt_tty_lock);
    bt_tty_register_oid(&bt_boot_oid,"qbt_boot",CTLTYPE_INT,bt_tty_boot_sysctl,"I","Bluetooth controller: result of the start in the kernel");
    bt_tty_register_oid(&bt_firmware_oid,"qbt_firmware",CTLTYPE_STRING,sysctl_handle_string,"A","Bluetooth controller: firmware build");
    bt_tty_register_oid(&bt_power_on_oid,"qbt_power_on",CTLTYPE_INT,bt_tty_power_on_sysctl,"I","Bluetooth controller: reading this starts it");
    bt_sysctls_registered=true;
    if(start && !bt_tty_make_node()) {
        thread_t thread=THREAD_NULL;
        if(kernel_thread_start(bt_tty_node_thread,NULL,&thread)==KERN_SUCCESS)thread_deallocate(thread);
    }
    return 0;
}

/* Called by the UART owner after each power transition: 0 after a complete bring-up (with the UART speed it configured),
 * else errno. */
void baldur_bluetooth_tty_power_result(bool enabled,int error,const char *firmware,uint32_t speed)
{
    (void)bt_tty_make_node();
    lck_mtx_lock(&bt_tty_lock);
    if(firmware) strlcpy(bt_tty.firmware,firmware,sizeof(bt_tty.firmware));
    if(enabled && !error){bt_tty.speed=speed;if(!bt_tty.open)bt_tty_termios_default();}
    bt_tty.boot=error?error:enabled?0:ENETDOWN;
    if(!enabled || error) {
        bt_tty.rx_head=bt_tty.rx_len=bt_tty.tx_head=bt_tty.tx_len=0;
        bt_tty_cancel_drain();
        if(!bt_tty.open && bt_tty.closing) {
            bt_tty.closing=false;
            wakeup(&bt_tty.closing);
        }
    }
    bt_tty.power_pending=false;bt_tty.power_result=error;
    BT_LOG("controller %s: error %d, firmware '%s', %u baud",enabled && !error?"up":"down",error,firmware?firmware:"",speed);
    wakeup(&bt_tty.boot);
    wakeup(&bt_tty.power_pending);
    /* Blocked clients observe the new state on their next pass. */
    bt_tty_wake_readers();bt_tty_wake_writers();
    lck_mtx_unlock(&bt_tty_lock);
    bt_kick();
}
void baldur_bluetooth_tty_boot_result(int error,const char *firmware,uint32_t speed)
{
    baldur_bluetooth_tty_power_result(true,error,firmware,speed);
}
