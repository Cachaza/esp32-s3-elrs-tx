"""Opt-in post-reply RC capture timing recovery for generated S3 trace builds."""

HELPER = r"""
static inline bool rx_recovery_plan(bool enabled, bool post_reply, int whole_on, int rate_code,
                                    bool active, bool split, int fs4, bool hop, int s1_diff,
                                    int half_mode) {
    return enabled && post_reply && whole_on && rate_code == 27 && active &&
           split && fs4 && hop && s1_diff >= 0 && half_mode != 2;
}

static inline bool rx_recovery_demote(int64_t now, int64_t early_start, int latency) {
    // Match the pinned clean_skip test, then let its original check
    // decide whether the normal (later) capture remains feasible.
    return now > early_start - latency + 30;
}

static inline int rx_recovery_fallback_shift(int planned_early, int half_early_us) {
    return planned_early > half_early_us ? planned_early - half_early_us : 0;
}
"""


def apply(insert, replace):
    insert("turnaround.h", "static unsigned trace_reorders;", """
static bool trace_recover;
static unsigned recover_end, recover_plans, recover_skips, recover_demoted;
static unsigned trace_recover_posts, trace_recover_whole, trace_recover_fallback;
static int trace_recover_late_max;
""")
    insert("clean_cmd.h", "            trace_first_record = trace_first_done = trace_sync_time = 0;", """
            recover_plans = recover_skips = recover_demoted = 0;
            trace_recover_posts = trace_recover_whole = trace_recover_fallback = 0;
            trace_recover_late_max = -1000000;
""")
    insert("clean_cmd.h", '    if (!strcmp(l,"TRACE ORDER") && !tracing && !tune.on) {', r"""
    unsigned last_slot;
    if (sscanf(l,"TRACE RECOVER 0 %u",&last_slot)==1 || sscanf(l,"TRACE RECOVER 1 %u",&last_slot)==1) {
        if (!last_slot || last_slot>61440) { ELRS_REPLY("TXERR slots\n"); return; }
        if (tracing || tune.on) { ELRS_REPLY("TXERR busy\n"); return; }
        trace_recover = l[14] == '1';
        recover_end=last_slot;
        ELRS_REPLY("TXOK recover=%u\n", (unsigned)trace_recover);
        return;
    }
    if (!strcmp(l,"TRACE RECOVER?") && !tracing && !tune.on) {
        ELRS_REPLY("TXS recover=%u posts=%u whole=%u fallback=%u late_max=%d planned=%u skipped=%u demoted=%u end=%u\n",
            (unsigned)trace_recover, trace_recover_posts, trace_recover_whole,
            trace_recover_fallback, trace_recover_posts ? trace_recover_late_max : 0,
            recover_plans,recover_skips,recover_demoted,recover_end);
        return;
    }
""")
    insert("elrs_cmd.h",
           "static void elrs_dual_run(unsigned count, unsigned uid, unsigned rate, bool autorun) {",
           HELPER)
    insert("elrs_cmd.h", "                trace_priority=false;", """
                trace_recover=false; recover_end=0;
                trace_recover_posts=trace_recover_whole=trace_recover_fallback=0;
                trace_recover_late_max=-1000000;
""")
    replace("elrs_cmd.h",
            "        int64_t tw0 = esp_timer_get_time(); bool before_reply = false, held = false, half = false;",
            "        int64_t tw0 = esp_timer_get_time(); bool before_reply = false, held = false, half = false, post_reply = false, recover_slot = false;")
    replace("elrs_cmd.h",
            "            j.early = !locked ? 0 : before_reply || after_reply || half ? half_early : clean_early;     // half recordings: the last data symbol must fit",
            """            post_reply = locked && !held && after_reply && !before_reply && (unsigned)n <= recover_end;
            bool baseline_half=half;
            recover_slot = rx_recovery_plan(trace_recover, post_reply, clean_whole, rp->code, combo.active,
                                            split_mode, clean_fs4_now, dual.hop, elrs_vec_s1_diff, half_on);
            if (recover_slot) half = false;
            j.early = !locked ? 0 : before_reply || (after_reply && !recover_slot) || half ? half_early : clean_early;     // half recordings: the last data symbol must fit""")
    insert("elrs_cmd.h","                if (locked && clean_skip && e > t_start-(int)clean_lat+30)", """
                if (tracing && post_reply) {
                    ++recover_plans;
                    if (recover_slot && clean_skip && rx_recovery_demote(e,t_start,(int)clean_lat)) {
                        t_start+=rx_recovery_fallback_shift(j.early,half_early);
                        half=baseline_half;
                        j.early=half_early;
                        recover_slot=false;
                        ++recover_demoted;
                    }
                    if (clean_skip && e > t_start-(int)clean_lat+30) ++recover_skips;
                }
""")
    replace("elrs_cmd.h", """            if (!clean_capture_whole()) { lost_why = LOST_WHOLE; continue; }
            j.whole = true;
        } else {""", """            if (!clean_capture_whole()) { lost_why = LOST_WHOLE; continue; }
            j.whole = true;
            if (tracing && recover_slot) trace_recover_whole++;
        } else {
            if (recover_slot) {
                const int shift = rx_recovery_fallback_shift(j.early, half_early);
                j.early = half_early;
                if (shift > 0 && clean_aim) {
                    clean_aim += shift;
                    elrs_wait_until(clean_aim - (clean_exact ? (int)clean_lat : 0));
                    t0 = esp_timer_get_time();
                }
                if (tracing) trace_recover_fallback++;
            }""")
    replace("elrs_cmd.h",
            "            j.late = clean_aim ? (int)(combo_adc_time-clean_aim)-(clean_exact ? 0 : 178) : 0;",
            """            j.late = clean_aim ? (int)(combo_adc_time-clean_aim)-(clean_exact ? 0 : 178) : 0;
            if (tracing && post_reply) {
                if (!trace_recover_posts || j.late > trace_recover_late_max) trace_recover_late_max = j.late;
                trace_recover_posts++;
            }""")
