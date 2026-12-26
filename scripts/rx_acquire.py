"""Optional sync-only search in the disposable S3 trace build. Based on Neon's probe."""

DETECT = r"""
static bool probe_detect(const int16_t *q, int ny) {
    if (!slow_init(6)) return false;
    slow_level(q, ny);
    float r[4] = {0};
    int bk[4] = {-1, -1, -1, -1};
    for (int w = 0; w < 4 && w * 64 + 128 <= ny; w++) {
        bk[w] = slow_sym(q, ny, w * 64, 6, true, &r[w]);
        if (r[w] >= 16.0f) return true;
    }
    for (int w = 0; w < 2; w++) {
        if (bk[w] >= 0 && bk[w + 2] >= 0 && r[w] >= 9.0f && r[w + 2] >= 9.0f &&
            (((bk[w] - bk[w + 2] + 1) & 63) <= 2))
            return true;
    }
    return false;
}
"""

SEARCH = r"""
enum {
    RX_SEEK_PROBE_N = 3328,   // 208 us at 16 MS/s, over two SF6 symbols
    RX_SEEK_STREAM_WANT = 6000, // 3.69 ms at 1.625 MS/s, fits one 4 ms slot
};
_Static_assert(RX_SEEK_STREAM_WANT*4 < 0x8c00, "stream reaches FINE_MEM");
""" + DETECT + r"""
static __attribute__((noinline)) bool rx_seek_probe(void) {
    unsigned el;
    if (!ELRS_ACQ(RX_SEEK_PROBE_N, &el)) return false;
    int16_t st[16] __attribute__((aligned(16))) = {0};
    const int m2 = RX_SEEK_PROBE_N / 8;
    fast_first((const uint32_t *)ELRS_SAMPLES, (int16_t *)chbuf[0], m2, st);
    elrs_fast_t ff;
    fast_start(&ff);
    ff.max = 384;
    while (fast_part(&ff, (const int16_t *)chbuf[0], 0, m2, (int16_t *)ELRS_Q16CH_ADDR, 384))
        if (ff.at + 8 > m2) break;
    const int ny = ff.out;
    if (ny < 128) return false;
    int16_t *const q = (int16_t *)ELRS_Q16CH_ADDR;
    if (elrs_mirror) elrs_mirror16(q, ny);
    if (probe_detect(q,ny)) return true;
    slow_quiet_update(q, ny);
    return false;
}

// Only the capture task submits jobs. Wait for both buffers before using
// bank 0 for the probe, including on the transition back to normal tracking.
static __attribute__((noinline)) bool rx_seek_step(int64_t now, elrs_job_t *j, unsigned *caps) {
    if (!seek_until) return false;
    int tk[2];
    for (int q=0;q<2;q++) xQueueReceive(dual_free,&tk[q],portMAX_DELAY);
    // A previous split job can release its buffer before the CRC check.
    while (clean_worker_busy || uxQueueMessagesWaiting(dual_jobs)) vTaskDelay(1);
    const bool done = dual.locked || !tracing || !tune.on || now>=seek_until;
    if (done) {
        seek_lock=dual.locked;
        seek_until=0;
        elrs_tuned_mhz=0;
        fine_sf=0;
    } else {
        // Channel 40 at +fs/4, using the existing S3 quick tune path.
        if (!rx_ready || rx_recalibration_stale()) { prepare_rx(); elrs_tuned_mhz=0; }
        if (elrs_tuned_mhz!=2436 && s3_quick_tune(2436,400)) elrs_tuned_mhz=2436;
        if (elrs_tuned_mhz==2436) {
            seek_probes++;
            if (rx_seek_probe()) {
                seek_triggers++;
                // As in the slow path, the worker returns both tokens
                // for a non-pipelined stream, including capture failure.
                j->slow=true; j->cand=-1; j->search=true; j->ch=40;
                stream_start(RX_SEEK_STREAM_WANT,0,0);
                stream_ctx_t *c=&stream_c[0];
                xQueueSend(dual_jobs,j,portMAX_DELAY);
                bool good=stream_capture();
                c->late=0;
                c->t0=combo_adc_time;
                c->rssi=rssi_now();
                c->snr_q4=c->rssi*4-noise_floor();
                __asm__ volatile("memw" ::: "memory");
                c->end=good ? 1 : -1;
                (*caps)++;
                idle_turn(1000000);
                return true;
            }
        }
    }
    for (int q=0;q<2;q++) xQueueSend(dual_free,&tk[q],0);
    if (!done) idle_turn(1000000);
    return true; // refresh lock and timing snapshot on the next loop
}
"""


def apply(insert, replace):
    # Keep the FFT tables out of WAVES entirely. The linker accounts for
    # these 7168 bytes even if no seek is requested.
    replace("../../elrs/elrs_slow.h", "    int16_t *const mem = (int16_t *)SLOW_MEM;",
            "    static int16_t mem[7 * SLOW_NMAX] __attribute__((aligned(16)));")
    insert("turnaround.h", "static bool tracing,", """
static bool seek_requested, seek_pending, seek_lock;
static unsigned seek_probes, seek_triggers;
static int64_t seek_until;
""")
    replace("clean_cmd.h", '|| !strcmp(l,"TRACE PRIORITY"))',
            '|| !strcmp(l,"TRACE PRIORITY") || !strcmp(l,"TRACE SEEK"))')
    insert("clean_cmd.h", "        trace_pending=true;", '        seek_pending=!strcmp(l,"TRACE SEEK");\n')
    insert("elrs_cmd.h", "                trace_priority=false;", """
                seek_requested=false;
                seek_until=0;
                slow_sf=0;
""")
    insert("elrs_cmd.h", "                            trace_priority=trace_priority_pending;", """
                            seek_requested=seek_pending;
                            seek_lock=false;
                            seek_probes=seek_triggers=0;
""")
    # Start only after TRACE START and the last serial chirp configuration.
    # Two 1.28 s sync periods plus 640 ms for setup (observed below 430 ms).
    insert("clean_cmd.h", '    if (!strcmp(l,"TXON"))', r"""
    if (!strcmp(l,"TRACE SEARCH") && !tracing && !tune.on) {
        ELRS_REPLY("TXS probes=%u triggers=%u locked=%u\n",
                   seek_probes,seek_triggers,(unsigned)seek_lock);
        return;
    }
    if (!strcmp(l,"TXON") && seek_requested) {
        if (!tracing || dual.locked || !dual.r250 || dual.ring || !dual.hop || bind_run || rp->code!=27 || rp->slow) {
            ELRS_REPLY("TXERR seek unavailable\n");
            return;
        }
        seek_requested=false;
        seek_until=esp_timer_get_time()+3200000LL;
    }
""")
    # Full sync only. Suppress both non-sync placement and timing-only hits
    # for the 250 Hz stream. Leave the normal decoder and slow rates intact.
    insert("elrs_cmd.h", "                    if (got && !j.locked && type != 2) {", """
                    if (!rp->slow && type!=2) got=false;
""")
    insert("elrs_cmd.h", "        if (sfd_only_hit) {           /* 250 Hz:", """
        if (j.slow && !rp->slow) sfd_only_hit=false;
""")
    insert("elrs_cmd.h", "static void dual_worker(void *arg) {", SEARCH)
    insert("elrs_cmd.h", "        if (combo.active && locked && !held && combo_slot(",
           "        if (split_mode && rx_seek_step(tw0,&j,&caps)) continue;\n")
