// SPDX-License-Identifier: GPL-3.0-or-later
// Alternative entry point. No command parser or USB heartbeat in live operation.
#if MODULE_CHECK
static bool start_loopback(void) {
    // One fixed run per boot. No stream until a complete explicit request.
#if BENCH_RF
    const char request[]="SHIELDED MODULE CHECK\n";
#else
    const char request[]="MODULE CHECK\n";
#endif
    for (unsigned i=0; i<sizeof(request)-1;) {
        int c=getchar();
        if (c==EOF) { clearerr(stdin); vTaskDelay(1); continue; }
        if (c!=request[i++]) return false;
    }
    return true;
}
#endif

static void console(void *arg) {
    const uint8_t uid[]={MODULE_UID>>24, (MODULE_UID>>16)&255, (MODULE_UID>>8)&255, MODULE_UID&255};
    const uint8_t *hash=esp_app_get_description()->app_elf_sha256;
    printf("MODULE rf=%d check=%d return=%d elf=",BENCH_RF,MODULE_CHECK,MODULE_RETURN);
    for (int i=0;i<32;++i) printf("%02x",hash[i]);
    puts("");
#if BENCH_RF
    _Static_assert((int)TLM_DENOM==(int)MODULE_REPLY_SLOT,"telemetry schedule");
    rx_gain=32;
    if (esp_reset_reason()!=ESP_RST_POWERON) {
        puts("LOCKED hardware reset required");
        vTaskDelete(NULL);
    }
#endif
#if MODULE_CHECK
    if (!start_loopback()) {
        puts("LOCKED invalid request");
        vTaskDelete(NULL);
    }
    unsigned attempt=0;
#endif
    for (;;) {
        puts("WAIT input");
#if MODULE_CHECK
        // One 15.36 s source cycle fits the guarded endurance RX trace.
        // Dry exercises two phase wraps, then a second stream with bad CRC.
        fixture_start(attempt ? FIX_BAD_CRC : FIX_CYCLE,
                      BENCH_RF ? MODULE_PERIOD : 2*MODULE_PERIOD+320);
        int64_t limit=esp_timer_get_time()+2*STALE_US;
#endif
        input_t in;
        while (!handset_fresh(&in) || !module_ready(&in)) {
            if (cancelled()
#if MODULE_CHECK
                || esp_timer_get_time()>limit
#endif
            ) goto locked;
            vTaskDelay(1);
        }
        session_since=in.since;
        last_age=periods=windows=max_age=low=high=0;
        min_yield=UINT32_MAX;
        restarted=false;
        memset(witness,0,sizeof witness);
        link_init(&link_state,uid,4);
        link_state.telemetry=true;
#if BENCH_RF
        telemetry_begin(&link_state);
#endif
        printf("STREAM start_us=%lld\n",in.at-session_since);
        int r=run(BENCH_RF,true,false,FIX_NORMAL,0);
        handset_return(false);
#if MODULE_CHECK
        fixture_stop();
#if BENCH_RF
        for (unsigned i=0;i<MODULE_PERIOD/16;i+=8) {
            printf("MAP %u ",i);
            for (unsigned j=i;j<i+8;++j) printf("%04x%04x",axis[j],confirms[j]);
            puts("");
        }
        printf("DIGEST %08lx\n",tx_digest);
#endif
#endif
#if BENCH_RF
        telemetry_report(); // waits for the last decoder before resetting link state
        printf("TURN min_lead=%ld min_spare_cycles=%ld\n",min_lead,min_rx_spare);
#endif
        printf("SESSION restarted=%u temp10=%d min_yield_us=%u\n",restarted,temp10,
               min_yield==UINT32_MAX ? 0 : min_yield/CPU);
        printf("STOP rc=%d frames=%lu windows=%u periods=%u misses=%lu age_us=%lld max_us=%u low=%u high=%u slot2908=",
               r,completed,windows,periods,misses,last_age,max_age,low,high);
        for (int i=0;i<8;++i) printf("%02x",witness[i]);
        puts("");
        if (r!=-ENODATA) {
            puts("LOCKED");
            vTaskDelete(NULL);
        }
#if MODULE_CHECK
        if (BENCH_RF || ++attempt==2) break;
#endif
    }
    puts("DONE");
    vTaskDelete(NULL);
locked:
#if MODULE_CHECK
    fixture_stop();
#endif
    puts("LOCKED");
    vTaskDelete(NULL);
}
