// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Dedicated, supervised fixture. A joint hop/nonce period is 3840 slots.
// 16 periods fit a 16-bit slot index and finish before the RX's 300 s
// calibration backstop even with boot, prime, setup and shutdown.
enum { JOINT = SLOTS*4, SOAK_MAX = 16*JOINT, PAGE = 256 };
_Static_assert(SOAK_MAX < 65536 && JOINT%PAGE==0, "soak slot encoding");
_Static_assert(configTICK_RATE_HZ == 1000, "need a 1 ms tick before telemetry");
#if !CONFIG_ESP_TASK_WDT_PANIC || !CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1 || CONFIG_ESP_TASK_WDT_TIMEOUT_S != 5
#error "Soak needs a 5 s idle watchdog with panic enabled. Recreate build-soak/sdkconfig"
#endif
static uint32_t tx_digest[SOAK_MAX/PAGE];
static uint8_t tx_confirm[SOAK_MAX/8];
static int max_temp;
static unsigned renewals, lease, observed;
static void soak_init(int temp) {
    max_temp = temp;
    renewals = observed = 0;
    lease = 2*SLOTS; // a heartbeat per sequence plus one sequence of grace
    memset(tx_confirm,0,sizeof tx_confirm);
}
static int supervise(unsigned slot) {
    int c = getchar();
    if (c=='+') {
        ++renewals;
        lease=slot+2*SLOTS;
    } else if (c!=EOF) return -ECANCELED;
    clearerr(stdin);
    if (slot>=lease) return -ETIMEDOUT;
    if (slot%SLOTS==0) {
        int temp=10*phy_get_tsens_value()-temperature_sensor_ll_load_calib_param();
        if (temp>max_temp) max_temp=temp;
        if (temp>=600) return -EOVERFLOW;
    }
    return 0;
}
static void observe_packet(unsigned slot,const uint8_t d[8]) {
    const unsigned i=(slot-1)/PAGE;
    uint32_t h=(slot-1)%PAGE ? tx_digest[i] : 2166136261u;
    for (unsigned j=0;j<8;++j) h=(h^d[j])*16777619u;
    tx_digest[i]=h;
    observed=slot;
    if ((d[0]&3)==0 && (d[6]&64)) tx_confirm[(slot-1)/8] |= 1u<<((slot-1)%8);
}
static void soak_report(unsigned slots, int result) {
    printf("WATCH renewals=%u max10=%d\n",renewals,max_temp);
    // Keep the last partial page even on cancellation. These are inputs
    // to the waveform generator. RESULT separately counts completed frames.
    if (result) printf("PARTIAL observed=%u\n",observed);
    unsigned end=result?observed:slots;
    for (unsigned i=0;i<(end+PAGE-1)/PAGE;++i) {
        printf("PROOF %u %08lx ",i,tx_digest[i]);
        for (unsigned j=0;j<PAGE/8;++j) printf("%02x",tx_confirm[i*PAGE/8+j]);
        puts("");
    }
}
