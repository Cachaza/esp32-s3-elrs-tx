"""Instrument only the disposable, pinned 4.x receiver build copy."""
from pathlib import Path
import sys


def insert(name, marker, code):
    file = Path("main/targets/esp32") / name
    original = file.read_text()
    if original.count(marker) != 1:
        raise SystemExit(f"Unexpected {name} revision. Check sources.lock")
    file.write_text(original.replace(marker, code + marker))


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
static bool tracing;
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
insert("clean_cmd.h", "static bool tracing;", """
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
