// SPDX-License-Identifier: GPL-3.0-or-later
// Included only in the isolated 250 Hz Wide soak receiver.
enum { SOAK_LIMIT=61440, PAGE_BITS=256, IQ_LIMIT=8192 };
static EXT_RAM_BSS_ATTR uint16_t soak_slot[SOAK_LIMIT];
static EXT_RAM_BSS_ATTR int16_t incident_iq[IQ_LIMIT*2];
static unsigned incident_slot, incident_n, incident_index;
#include <stdatomic.h>
static atomic_bool snapshot_pending;
static int incident_tfix, incident_cfo_milli, incident_dt_milli;
static bool incident_probe;
static unsigned soak_cursor, soak_page, previous_cursor;

// Test vector envelope, not a filter for arbitrary handset traffic. ACK is
// checked offline against the TX. Never substitute or repair a bad packet.
static bool soak_permits(const uint8_t *p, int slot) {
    if (slot<=0 || slot>SOAK_LIMIT || slot%16==0) return false;
    if (slot%320==1)
        return (p[0]&3)==2 && p[1]==slot/4%240 && p[2]==(uint8_t)slot &&
            p[3]==27 && p[4]==8 && p[5]==UID_HIGH && p[6]==UID_LOW;
    bool high=(slot-1)%960>=480 && (slot-1)%960<800;
    unsigned ix=(slot+((slot/8)&1))&7;
    return fixture_permits(p) && (p[0]&3)==0 && p[1]==(high?255:0) &&
        p[2]==(high?3:0) && p[3]==4 && p[4]==192 && p[5]==191 &&
        (p[6]&0xbf)==(ix==7?0:8*ix+3);
}

// Export a lossless receipt mask plus a digest of actual slot, hop and all
// eight received bytes. Only after shutdown, in ascending page order.
static void soak_dump(unsigned page) {
    // A dropped serial response can be requested again after shutdown.
    if (soak_page && page==soak_page-1) {
        soak_page=page;
        soak_cursor=previous_cursor;
    }
    if (page!=soak_page || page>=SOAK_LIMIT/PAGE_BITS || trace_used>SOAK_LIMIT) {
        ELRS_REPLY("TXERR page\n"); return;
    }
    previous_cursor=soak_cursor;
    uint8_t mask[PAGE_BITS/8]={0};
    uint32_t hash=2166136261u;
    unsigned max_error=0, full=0, listed=0;
    while (soak_cursor<trace_used) {
        unsigned i=soak_cursor, s=soak_slot[i];
        if (s>(page+1)*PAGE_BITS) break;
        if (s<=page*PAGE_BITS || (i && s<=soak_slot[i-1])) {
            ELRS_REPLY("TXERR slot\n"); return;
        }
        const bench_record_t *r=&trace[i];
        unsigned b=(s-1)%PAGE_BITS;
        mask[b/8]|=1u<<(b%8);
        hash=(hash^r->nonce)*16777619u;
        hash=(hash^r->hop)*16777619u;
        for (int k=0;k<8;++k) hash=(hash^r->payload[k])*16777619u;
        full+=r->path==3;
        listed+=r->candidate!=0;
        if (i) {
            unsigned dt=(uint32_t)(r->t-trace[i-1].t), expected=4000u*(s-soak_slot[i-1]);
            unsigned err=dt>expected?dt-expected:expected-dt;
            if (err>max_error) max_error=err;
        }
        soak_cursor++;
    }
    char hex[65];
    for (unsigned i=0;i<sizeof(mask);++i) snprintf(hex+2*i,3,"%02x",mask[i]);
    soak_page++;
    ELRS_REPLY("TXS page=%u mask=%s digest=%08x error=%u full=%u alt=%u\n",
               page,hex,(unsigned)hash,max_error,full,listed);
}
