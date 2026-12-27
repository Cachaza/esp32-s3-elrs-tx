"""Instrument only the disposable, pinned 4.x receiver build copy."""
from pathlib import Path
import sys


def replace(name, marker, code):
    file = Path("main/targets/esp32") / name
    original = file.read_text()
    if original.count(marker) != 1:
        raise SystemExit(f"Unexpected {name} revision. Check sources.lock")
    file.write_text(original.replace(marker, code))


def insert(name, marker, code):
    replace(name, marker, code + marker)


# Fixed UID and rate. Never load a persisted output or binding configuration.
replace("command.h", "out_load(); ser_start(); bind_run=bind_wanted();",
        "(void)out_load; (void)ser_start; (void)bind_wanted; bind_run=false;")
replace("command.h", "else if (!elrs_uid_load(u)) return;",
        "else memcpy(u, (uint8_t[]){0,0,0x12,0x34,0x56,0x79}, 6);")
replace("command.h", "model_load(); if (bind_run) rate_force=21;",
        "(void)model_load; rate_force=27;")

# Keep TXSERCH? (read-only channel snapshots), but disable the configuration
# and test commands even with no saved settings. Never enable pin outputs.
insert("clean_cmd.h", '    if (!strncmp(l,"TXOUT",5) && out_command(l)) return;', """
    if (!strncmp(l,"TXOUT",5) || (!strncmp(l,"TXSER",5) && strcmp(l,"TXSERCH?"))) {
        ELRS_REPLY("TXERR outputs disabled\\n");
        return;
    }
""")
if sys.argv[1:] == ["--guard-only"]:
    sys.exit(0)

insert("clean_cmd.h", "static void rate_store(void)", """
#include "esp_app_desc.h"
// One record per possible uplink slot, including sync. Read after TXOFF.
// t is the receiver's SFD estimate, done is when the decoder accepted it.
typedef struct {
    uint32_t t, done;
    uint8_t nonce, hop, payload[8];
} bench_record_t;
static bench_record_t trace[240*4];
static unsigned trace_used;
""")

insert("clean_cmd.h", '    if (!strcmp(l,"TXN?"))', """
    if (!strcmp(l,"TRACE BUILD")) {
        const uint8_t *hash=esp_app_get_description()->app_elf_sha256;
        char id[65];
        for (int i=0;i<32;++i) snprintf(id+2*i,3,"%02x",hash[i]);
        ELRS_REPLY("TXS elf=%s\\n",id);
        return;
    }
    if (!strcmp(l,"TRACE START") || !strcmp(l,"TRACE STOP")) {
        bool start = !strcmp(l,"TRACE START");
        portENTER_CRITICAL(&dual.mux);
        if (!start && tracing) trace_cal_count=atomic_load(&bench_calibrations)-trace_cal_base;
        tracing = start;
        if (start) trace_used = 0;
        unsigned n = trace_used;
        portEXIT_CRITICAL(&dual.mux);
        ELRS_REPLY("TXS records=%u\\n",n);
        return;
    }
    unsigned offset;
    if (!tracing && sscanf(l,"TRACE %u",&offset)==1 && offset<trace_used &&
        trace_used<=sizeof(trace)/sizeof(trace[0])) {
        // Four 36-character rows fit in the 256 byte reply and the command stack.
        char line[160];
        int n=0;
        for (unsigned i=offset; i<trace_used && i<offset+4; ++i) {
            const bench_record_t *p=&trace[i];
            n+=snprintf(line+n,sizeof(line)-n," %08x%08x%02x%02x",
                        (unsigned)p->t,(unsigned)p->done,p->nonce,p->hop);
            for (int j=0; j<8; ++j)
                n+=snprintf(line+n,sizeof(line)-n,"%02x",p->payload[j]);
        }
        ELRS_REPLY("TXS%s\\n",line);
        return;
    }
""")
insert("elrs_cmd.h", "                        combo_record(d[0].payload,n_abs,t_sfd,expected_index,", """
                        if (tracing) {
                            unsigned i=trace_used++;
                            if (i<sizeof(trace)/sizeof(trace[0])) {
                                trace[i].t=t_sfd;
                                trace[i].done=esp_timer_get_time();
                                trace[i].nonce=n_abs;
                                trace[i].hop=expected_index;
                                memcpy(trace[i].payload,d[0].payload,8);
                            }
                        }
""")

# Use the receiver's own timeout and timer period. Never call out_load (NVS,
# pin configuration) or ser_start. out_cfg stays zero throughout the fixture.
insert("outputs.h", "static void out_tick(void *arg)", """
static volatile unsigned trace_lost_ms;
""")
insert("outputs.h", "    if (lost && !out_lost) out_failsafes++;", """
    if (lost && !out_lost) trace_lost_ms = out_clock()-out_ms;
""")
insert("command.h", "    (void)out_load;", """
    const esp_timer_create_args_t trace_timer={.callback=out_tick,.name="trace"};
    ESP_ERROR_CHECK(esp_timer_create(&trace_timer,&out_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(out_timer,5000));
""")
insert("clean_cmd.h", '    if (!strcmp(l,"TRACE BUILD"))', """
    if (!strcmp(l,"TRACE STATE")) {
        portENTER_CRITICAL(&dual.mux);
        unsigned updates=ser_packets, age=out_clock()-out_ms;
        portEXIT_CRITICAL(&dual.mux);
        ELRS_REPLY("TXS updates=%u age_ms=%u lost=%d trips=%u cutoff_ms=%u\\n",
            updates,age,(int)out_lost,out_failsafes,trace_lost_ms);
        return;
    }
""")

# Record the first application update, including a sync that supplied the
# initial lock but did not yet count as a tracked packet. The decoder writes
# the first update under dual.mux. The capture loop owns periodic recalibration
# timestamps and polls commands. Use TRACE INFO after TRACE STOP for this run.
insert("turnaround.h", "static uint8_t plan[NSYM]; static unsigned plan_n;", """
static unsigned trace_recal_start, trace_recal_end;
""")
insert("turnaround.h", "            rx_recalibrate(2440);", """
            trace_recal_start=now_us;
""")
insert("turnaround.h", "            combo_last_recal=esp_timer_get_time();", """
            trace_recal_end=esp_timer_get_time();
""")
insert("clean_cmd.h", "static unsigned trace_used;", """
static unsigned trace_first_record, trace_first_done, trace_sync_time;
""")
insert("clean_cmd.h", "        if (start) trace_used = 0;", """
        if (start) {
            trace_first_record = trace_first_done = trace_sync_time = 0;
            trace_recal_start = trace_recal_end = 0;
        }
""")
insert("clean_cmd.h", '    if (!strcmp(l,"TRACE STATE"))', """
    if (!strcmp(l,"TRACE INFO") && !tracing) {
        ELRS_REPLY("TXS first=%u applied=%u sync=%u recal=%u end=%u\\n",
            trace_first_record,trace_first_done,trace_sync_time,trace_recal_start,trace_recal_end);
        return;
    }
""")
insert("elrs_cmd.h", "                        if (combo.active && combo.rx.matched && model_ok(combo.rx.model) && out_values(", """
                        unsigned before_update=ser_packets;
""")
insert("elrs_cmd.h", "                    }\n                    if (dual.last_t) {", """
                        if (tracing && !trace_first_record && ser_packets!=before_update) {
                            trace_first_record=trace_used;
                            trace_first_done=esp_timer_get_time();
                            trace_sync_time=combo.rx.sync_time;
                        }
""")

# The capture task owns both the periodic backstop and the idle check.
# Count the common entry point too, including stale-DC calls from s3_tune.
replace("../../common/rx_calibration_state.c", "void rx_recalibrate(unsigned mhz) {", """
atomic_uint bench_calibrations;
void rx_recalibrate(unsigned mhz) {
    atomic_fetch_add(&bench_calibrations,1);
""")
replace("turnaround.h", "        static int64_t combo_last_recal;", "")
replace("turnaround.h", "now_us-combo_last_recal > 300000000LL",
        "now_us-combo_last_recal > RECAL_US")
insert("turnaround.h", "static unsigned trace_recal_start", """
#include <stdatomic.h>
extern atomic_uint bench_calibrations;
#define RECAL_US 300000000LL
static int64_t combo_last_recal;
static bool tracing, trace_pending, trace_prime, trace_priority_pending, trace_priority;
static unsigned trace_reorders;
static unsigned trace_cal_base, trace_cal_count, trace_reply_n;
static char trace_codes[60*2+1]; // 960 slots, one reply per 16
""")
insert("combo.h", "    int status=combo_turnaround(", """
    unsigned full_before=s3_full;
""")
insert("combo.h", "    clean_last_status=status;", """
    if (tracing) {
        unsigned i=trace_reply_n++;
        if (i<60) {
            trace_codes[2*i]=s3_full!=full_before ? 'F' : 'Q';
            trace_codes[2*i+1]=status<=0 && status>=-12 ? "0123456789abc"[-status] : '?';
            trace_codes[2*i+2]=0;
        }
    }
""")
insert("clean_cmd.h", "            trace_first_record = trace_first_done", """
            trace_cal_base=atomic_load(&bench_calibrations);
            trace_reply_n=0;
            trace_codes[0]=0;
""")
insert("clean_cmd.h", '    if (!strcmp(l,"TRACE STATE"))', r"""
    if (!strcmp(l,"TRACE REPLIES") && !tracing && !tune.on) {
        ELRS_REPLY("TXS cal=%u n=%u codes=%s\n",
            trace_cal_count,trace_reply_n,trace_codes);
        return;
    }
    if (!strcmp(l,"TRACE PREP") || !strcmp(l,"TRACE PRIME") || !strcmp(l,"TRACE PRIORITY")) {
        // Request the same reset as repeating TXRATE 27. Acknowledge only
        // after both buffers have returned and the tracker has reset.
        if (tracing || tune.on || rate_again || rate_force!=27 || rp->code!=27 ||
            !out_lost || (out_seen && out_clock()-out_ms<=out_fs_ms)) {
            ELRS_REPLY("TXERR busy\n");
            return;
        }
        trace_prime=strcmp(l,"TRACE PREP")!=0;
        trace_priority_pending=!strcmp(l,"TRACE PRIORITY");
        trace_pending=true;
        clock_diff=0; clock_seen=-1; rate_again=true;
        return;
    }
""")
insert("elrs_cmd.h", "                for (int q = 0; q < nbuf; q++) xQueueSend(dual_free, &tk[q], 0);\n                last_slot =", r"""
                trace_priority=false;
                if (trace_pending) {
                    trace_pending=false;
                    combo_radio_state_t unused;
                    if (tune.on || tracing || hold.on || hold.busy || !out_lost ||
                        (out_seen && out_clock()-out_ms<=out_fs_ms) || !combo_radio_idle(&unused)) {
                        ELRS_REPLY("TXERR not idle\n");
                    } else {
                        int64_t now=esp_timer_get_time();
                        int64_t age=combo_last_recal ? now-combo_last_recal : -1;
                        // bench4.py waits up to six seconds for a bounded burst.
                        bool stale=rx_recalibration_stale();
                        bool due=stale || age>=RECAL_US-6000000LL;
                        unsigned before=atomic_load(&bench_calibrations);
                        unsigned primed=0;
                        bool ok=true;
                        if (due || trace_prime) rx_wake();
                        if (due) rx_recalibrate(2440);
                        // Fixture only: visit missing reply PLL codes in RX
                        // mode. Use the actual 1:16 schedule, four slots/hop.
                        // Existing entries still follow the PHY's refresh path.
                        if (trace_prime) {
                            for (int slot=16; slot<=960; slot+=16) {
                                unsigned mhz=2400u+combo_channel(slot,0,0);
                                unsigned k=mhz-2390;
                                if (k>=sizeof(s3_cap)/sizeof(*s3_cap)) { ok=false; break; }
                                if (s3_cap[k]) continue;
                                ++primed;
                                if (!s3_quick_tune(mhz,400) || !s3_cap[k]) { ok=false; break; }
                            }
                        }
                        if (due || primed) {
                            rx_ready=false; s3_skip_tune=false; prepare_rx();
                            elrs_tuned_mhz=0;
                        }
                        int64_t end=esp_timer_get_time();
                        if (!ok || !gain_applied || rx_recalibration_stale() ||
                            atomic_load(&bench_calibrations)-before!=(unsigned)due) {
                            ELRS_REPLY("TXERR calibration\n");
                        } else {
                            trace_priority=trace_priority_pending;
                            trace_reorders=0;
                            if (due) combo_last_recal=end;
                            ELRS_REPLY("TXS at=%lld age=%lld did=%u took=%lld count=%u primed=%u stale=%u\n",
                                (long long)now,(long long)age,(unsigned)due,(long long)(end-now),
                                atomic_load(&bench_calibrations),primed,(unsigned)stale);
                        }
                    }
                }
""")

# Worker owns probe_k. Only change mode with both buffer tokens drained.
insert("elrs_cmd.h", "static volatile bool probe;", Path(__file__).with_name("probe_order.h").read_text())
insert("elrs_cmd.h", "                if (nc == 0) { dual.phase = false;", """
                if (fast && tracing && trace_priority && rp->code==27 && rp->hop==2 && nc>1 && nc<=3)
                    trace_reorders+=prefer_reference_hop(probe_k,nc,dual.n_ref);
""")
insert("clean_cmd.h", '    if (!strcmp(l,"TRACE REPLIES")', r"""
    if (!strcmp(l,"TRACE ORDER") && !tracing && !tune.on) {
        ELRS_REPLY("TXS priority=%u reordered=%u\n",(unsigned)trace_priority,trace_reorders);
        return;
    }
""")

endurance=len(sys.argv)==3 and sys.argv[1] in ('--endurance','--soak')
if endurance or sys.argv[1:] == ["--seek"]:
    import rx_acquire
    rx_acquire.apply(insert, replace)

if endurance:
    import rx_endurance
    rx_endurance.apply(insert,replace,sys.argv[2])
    if sys.argv[1]=="--soak":
        import soak_rx
        soak_rx.apply(insert,replace,sys.argv[2])
        import rx_recovery
        rx_recovery.apply(insert,replace)
        import rx_loss
        rx_loss.apply(insert,replace)
