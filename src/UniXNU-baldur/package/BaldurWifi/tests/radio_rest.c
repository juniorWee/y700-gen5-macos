// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test (run.sh takes the lines out of the patched nw_wifi.c): the radio is told that the tablet sleeps, and that it is back (core/0007). Linux's order
// (ath12k/wow.c) is kept, whatever goes wrong is undone, and at rest not one line of the core runs. Or it is off (core/0008), as in Linux's suspend.
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32, __le32;
typedef uint8_t u8;
#define HZ 1000
enum { MHI_STATE_M0, MHI_STATE_M3 = 3 };
enum { ATH12K_FLAG_HTC_SUSPEND_COMPLETE, ATH12K_FLAG_QMI_FW_READY_COMPLETE, ATH12K_FLAG_RECOVERY };
enum { ATH12K_HW_STATE_OFF, ATH12K_HW_STATE_ON };
enum wmi_sta_keepalive_method { WMI_STA_KEEPALIVE_METHOD_NULL_FRAME = 1 };
enum { WMI_STA_KEEPALIVE_INTERVAL_DEFAULT = 30, WMI_STA_KEEPALIVE_INTERVAL_DISABLE = 0 };
struct mhi_controller { int dev_state; };
struct completion { int done; };
struct ath12k_base {
  unsigned long dev_flags;
  struct completion htc_suspend, restart_completed;
  struct {
#include "wow_members.inc"                     // ath12k's own, from core.h with our patch
  } wow;
};
struct ath12k_link_vif { bool is_up; struct ath12k_link_vif *next; };
struct ath12k_hw { int state; };
struct ath12k { struct ath12k_base *ab; struct ath12k_hw *ah; struct ath12k_link_vif *arvifs; };
struct ath12k_pci { struct mhi_controller *mhi_ctrl; };
struct ieee80211_hw { struct ath12k *priv; };
#define list_for_each_entry(at, head, member) for ((at) = *(head); (at); (at) = (at)->next)
#define clear_bit(n, at) (*(at) &= ~(1ul << (n)))
#define test_bit(n, at) (*(at) >> (n) & 1)
#define set_bit(n, at) (*(at) |= 1ul << (n))
#define GENMASK(high, low) ((~0u >> (31 - (high))) & (~0u << (low)))
#define le32_get_bits(word, mask) (((word) & (mask)) / ((mask) & -(mask)))
#define ath12k_dbg(...) ((void)0)
static void complete(struct completion *c) { c->done = 1; }
static char said[4096];
__attribute__((format(printf, 2, 3))) static void lx_log(int level, const char *format, ...) {
  va_list list;
  (void)level;
  va_start(list, format);
  vsnprintf(said + strlen(said), sizeof said - strlen(said), format, list);
  va_end(list);
  strcat(said, "\n");
}
// ath12k's htc.c and htc.h with our patches: what the firmware sends, as the driver takes it
#include "htc_names.inc"
#include "htc_complete.inc"
struct ath12k_htc_msg { __le32 msg_svc_id; };
static void from_firmware(struct ath12k_base *ab, u32 word) {
  const struct ath12k_htc_msg one_message = {word}, *msg = &one_message;
  switch (le32_get_bits(msg->msg_svc_id, HTC_MSG_MESSAGEID)) {
#include "htc_cases.inc"
  }
}

static char did[512];
static void note(const char *what) { strcat(did, what); strcat(did, " "); }
static int power_error;
static bool firmware_silent;
static int refusals, tell_error;               // the firmware is busy so many times; or never answers
static u32 reason;                             // and says why
static bool link_stays, silent, wake_lost;
static struct mhi_controller mhi;
static struct ath12k_pci pci = {&mhi};
static struct ath12k_base base;
static struct ath12k_hw hw = {ATH12K_HW_STATE_ON};
static struct ath12k_link_vif down = {false, NULL}, up = {true, &down};
static struct ath12k radio = {&base, &hw, &up};
static struct ieee80211_hw one = {&radio}, *g_hw;

static struct ath12k *ath12k_ah_to_ar(struct ath12k *ar, int n) { (void)n; return ar; }
static struct ath12k_pci *ath12k_pci_priv(struct ath12k_base *ab) { (void)ab; return &pci; }
static void reinit_completion(struct completion *c) { c->done = 0; }
static long wait_for_completion_timeout(struct completion *c, long time) { (void)time; return c->done; }
static void lx_delay_ms(unsigned ms) { (void)ms; note("wait"); }
static int ath12k_mac_wait_tx_complete(struct ath12k *ar) { (void)ar; note("frames"); return 0; }
static int ath12k_mac_vif_set_keepalive(struct ath12k_link_vif *vif, enum wmi_sta_keepalive_method how, u32 seconds) {
  (void)how;
  if (!vif->is_up) note("WRONG");
  note(seconds ? "alive" : "alive-off");
  return 0;
}
static int ath12k_wmi_wow_enable(struct ath12k *ar) {
  note("tell");
  if (tell_error) return tell_error;
  if (silent) return 0;
  if (refusals) { --refusals; from_firmware(ar->ab, reason << 16 | ATH12K_HTC_MSG_NACK_SUSPEND); }
  else from_firmware(ar->ab, ATH12K_HTC_MSG_SEND_SUSPEND_COMPLETE);
  return 0;
}
static int ath12k_wmi_wow_host_wakeup_ind(struct ath12k *ar) { note("awake"); ar->ab->wow.wakeup_completed.done = !wake_lost; return 0; }
static void ath12k_hif_irq_disable(struct ath12k_base *ab) { (void)ab; note("irq-off"); }
static void ath12k_hif_ce_irq_disable(struct ath12k_base *ab) { (void)ab; note("ce-off"); }
static void ath12k_hif_irq_enable(struct ath12k_base *ab) { (void)ab; note("irq-on"); }
static void ath12k_hif_ce_irq_enable(struct ath12k_base *ab) { (void)ab; note("ce-on"); }
static int ath12k_hif_suspend(struct ath12k_base *ab) { (void)ab; note("M3"); if (!link_stays) mhi.dev_state = MHI_STATE_M3; return 0; }
static int ath12k_hif_resume(struct ath12k_base *ab) { (void)ab; note("M0"); mhi.dev_state = MHI_STATE_M0; return 0; }
static void ath12k_hif_power_down(struct ath12k_base *ab, bool keeps_devices) { (void)ab; note(keeps_devices ? "WRONG" : "power-down"); }
static int ath12k_hif_power_up(struct ath12k_base *ab) { note("power-up"); ab->restart_completed.done = !firmware_silent; return power_error; }

#include "rest.inc"

static int core_step(void) { note("core"); return 1; }
static int nw_wifi_step(void) {
#include "rest_step.inc"
  return core_step();
}

static int failed;
static void expect(const char *name, int wish, int state, const char *order) {
  did[0] = 0;
  if (wish >= 0) nw_wifi_rest_request(wish);
  (void)nw_wifi_step();
  if (nw_wifi_rest_state() == state && !strcmp(did, order)) { printf("ok   %s\n", name); return; }
  printf("FAILED: %s: state %d (not %d), did \"%s\"\n        not \"%s\"\n", name, nw_wifi_rest_state(), state, did, order);
  failed = 1;
}

int main(void) {
  expect("no radio yet: said, and the core goes on", 1, -ENODEV, "core ");
  g_hw = &one;
  hw.state = ATH12K_HW_STATE_OFF;
  expect("the radio is switched off: nothing is sent", 1, -ENETDOWN, "core ");
  hw.state = ATH12K_HW_STATE_ON;
  expect("nobody asks", -1, -ENETDOWN, "core ");
  expect("to rest, in Linux's order, only the joined station's keep-alive", 1, REST_ASLEEP, "frames alive tell irq-off ce-off M3 ");
  expect("at rest nothing of the core runs", -1, REST_ASLEEP, "");
  expect("asked again at rest", 1, REST_ASLEEP, "");
  expect("back", 0, REST_AWAKE, "M0 ce-on irq-on awake alive-off core ");
  expect("back while awake", 0, REST_AWAKE, "core ");
  refusals = 2;
  reason = 8;
  said[0] = 0;
  expect("a busy firmware is asked again", 1, REST_ASLEEP, "frames alive tell wait tell wait tell irq-off ce-off M3 ");
  if (!strstr(said, "try 1: reason 8, the other side is awake\n") || !strstr(said, "try 2: reason 8, the other side is awake\n") || strstr(said, "try 3")) {
    printf("FAILED: its reason, twice:\n%s", said);
    failed = 1;
  }
  wake_lost = true;
  expect("no answer when back: said, and the core runs", 0, -ETIMEDOUT, "M0 ce-on irq-on awake alive-off core ");
  wake_lost = false;
  silent = true;
  expect("a firmware that never answers: undone, awake", 1, -ETIMEDOUT, "frames alive tell alive-off core ");
  silent = false;
  refusals = 10;
  reason = 0xfe;                               // a number that Qualcomm has not given a name yet; bits 24 to 31 are not part of it
  said[0] = 0;
  expect("a firmware that refuses ten times: undone, awake", 1, -ETIMEDOUT,
         "frames alive tell wait tell wait tell wait tell wait tell wait tell wait tell wait tell wait tell wait tell wait alive-off core ");
  if (!strstr(said, "try 10: reason 254, unknown\n") || !strstr(said, "refuses to rest: ")) { printf("FAILED: the tenth reason:\n%s", said); failed = 1; }
  link_stays = true;
  expect("the link does not get there: undone, awake", 1, -EIO, "frames alive tell irq-off ce-off M3 M0 ce-on irq-on awake alive-off core ");
  link_stays = false;
  expect("and the next time works", 1, REST_ASLEEP, "frames alive tell irq-off ce-off M3 ");
  expect("back once more", 0, REST_AWAKE, "M0 ce-on irq-on awake alive-off core ");

  expect("off while an interface uses it: no", 2, -EBUSY, "core ");
  hw.state = ATH12K_HW_STATE_OFF;
  expect("off before its firmware ever ran: no", 2, -EAGAIN, "core ");
  base.dev_flags |= 1ul << ATH12K_FLAG_QMI_FW_READY_COMPLETE | 1ul << ATH12K_FLAG_RECOVERY;
  expect("off while it recovers from a crash: no", 2, -EAGAIN, "core ");
  base.dev_flags &= ~(1ul << ATH12K_FLAG_RECOVERY);
  expect("off", 2, REST_OFF, "frames irq-off ce-off power-down ");
  expect("off: nothing of the core runs", -1, REST_OFF, "");
  expect("off twice", 2, REST_OFF, "");
  expect("off cannot rest", 1, -ENETDOWN, "");
  base.restart_completed.done = 1;             // of an earlier recovery: does not count
  firmware_silent = true;
  expect("a firmware that does not come back: said, and its registers stay alone", 0, -ETIMEDOUT, "power-up ");
  firmware_silent = false;
  power_error = -EIO;
  expect("a chip that does not start: said", 0, -EIO, "power-up ");
  power_error = 0;
  expect("back from off", 0, REST_AWAKE, "power-up core ");
  expect("back twice", 0, REST_AWAKE, "core ");
  if (nw_wifi_rest_request(3) != -EINVAL || nw_wifi_rest_request(-1) != -EINVAL) { puts("FAILED: a wish that does not exist"); failed = 1; }
  puts(failed ? "FAILED" : "the radio's rest: all as it should be");
  return failed;
}
