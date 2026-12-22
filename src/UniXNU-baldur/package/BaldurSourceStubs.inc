/*
 * baldur: weak hidden definitions for symbols the sheng source-storage diagnostics (BootLog, BootDiagExport,
 * BootLatencyTrace, BootWatchdogPolicy, BootUiTraceProbe) import weakly from sheng-only components (display, GPU,
 * touch, LEDs, Wi-Fi, CPU frequency, power policy, the virtual terminal). The kernel link cannot leave them
 * undefined. They report absence: data (counters, rings, hooks) is zero, functions return 0 and write nothing.
 * A real definition elsewhere in the kernel wins over these. Generated list; included at the end of BootReset.c.
 */
#include <stdint.h>

__attribute__((weak, visibility("hidden"))) volatile uint64_t native_adreno_bo_hook[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_adreno_tl[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_adreno_tl_cap[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_bad_requests[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_fairplay_89c_uses[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_fairplay_key_uses[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_key_queries[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_last_refused_query[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_last_unsupported_bits[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_last_unsupported_selector[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_nonce_key_uses[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_refused_queries[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_registered[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aes_unsupported_key[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_calls[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_last_overflow_sel[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_opens[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_overflow_calls[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_ring[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_ring_seq[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_sel_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_sel_rc[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_user_calls[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_user_sel_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_aks_user_sel_rc[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_backlight_bl_en[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_cpufreq_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_cpufreq_ring[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_gop_virtual[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_gop_wait_ring[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_gop_wait_ring_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_gpu_dcvs_extra[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_gpu_ifpc[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_gpu_llcc[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_keyevents_refused_opens[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_keyevents_stage[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_ring[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_ring_cap[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_ring_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_snap[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_snap_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_vsync_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_legacy_vsync_ring[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_error[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_frames[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_report_count[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_report_ring[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_snapshot[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_snapshot_request[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_snapshot_seq[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_stage_done[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_touch_wake_diag[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t native_wifi_aspm[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_charge_limit_pct[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_idle_disallowed[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_idle_enter[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_idle_sigp_cleared[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_idle_sigp_refused[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_kb_backlight_level[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_led_mode[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_pm_settings_mask[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_pmu_fixup[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_power_mode[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_power_policy_stats[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_sb_wait_hook[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_sb_wait_tid[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_unnest_hook[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_user_exit_hook[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_user_fault_hook[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_wifi_sleep_off_enabled[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t sheng_wifi_sleep_stats[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_host_error_stage[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_host_errors[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_host_frames_dropped[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_host_frames_in[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_host_frames_out[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_host_sessions[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_paravirt_messages[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_paravirt_opens[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_paravirt_refused[64];
__attribute__((weak, visibility("hidden"))) volatile uint64_t vt_paravirt_stage[64];

__attribute__((weak, visibility("hidden"))) long native_aks_lock_state(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_aks_per_user_not_found(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_aks_state_enabled(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_dpu_ubwc_ready(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_gpu_role_thread(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_gpu_trace_snapshot(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_legacy_direct_snapshot(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_legacy_phase1_e1_snapshot(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long native_legacy_phase1_latch_snapshot(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long nw_awdl_diag_rxcfg(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long nw_wifi_diag_summary(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_battery_charge_limit_refresh(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_cpufreq_bright_save_control(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_cpufreq_lut_snapshot_copy(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_cpufreq_panel_off_park_control(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_cpufreq_snapshot_text(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_display_standby_control(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_display_standby_diag_row(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_dp_control(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_dp_format_report(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_fp_status_text(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_kb_backlight_apply(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_led_refresh(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_panel_power_control(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_panel_power_stats(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_power_policy_set_mode(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_touch_trace_freeze(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_wait_display_ready(void) { return 0; }
__attribute__((weak, visibility("hidden"))) long sheng_wifi_aspm_control(void) { return 0; }

/* kern_exec.c defines it only with CONFIG_XNU_OWNER_DATA_MOUNT; the macOS mac_vfs.c reads it always. */
__attribute__((weak, visibility("hidden"))) volatile int native_gpu_addon_stage = 0;
