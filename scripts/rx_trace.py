"""Instrument only the disposable, pinned 4.x receiver build copy."""
from pathlib import Path


def insert(name, marker, code):
    file = Path("main/targets/esp32") / name
    original = file.read_text()
    if original.count(marker) != 1:
        raise SystemExit(f"Unexpected {name} revision. Check sources.lock")
    file.write_text(original.replace(marker, code + marker))


insert("clean_cmd.h", "static void rate_store(void)", """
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
