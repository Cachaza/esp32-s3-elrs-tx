// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "link.h"
#include "../scripts/probe_order.h"

int main(void) {
    // All three permutations of the 80 channels give three candidates for
    // a perfect frequency observation. The joint phase repeats every
    // lcm(240*4,256) slots. Exercise all nonce and sequence rollovers.
    unsigned total=0, baseline=0, priority=0, moved=0;
    for (unsigned suffix=0; suffix<256; ++suffix) {
        link_t link;
        link_init(&link,(uint8_t[]){0x12,0x34,0x56,suffix},4);
        for (unsigned n=1; n<=3840; ++n) {
            unsigned ch=channel(&link,n);
            if (n%16==0 || ch<33 || ch>47) continue;
            int k[3], size=0, actual=n/4%HOPS;
            for (int i=0; i<HOPS; ++i) if (link.hop[i]==ch) {
                assert(size<3);
                k[size++]=i;
            }
            assert(size==3);
            int old[3];
            memcpy(old,k,sizeof old);
            ++total;
            baseline+=k[0]==actual;
            if (prefer_reference_hop(k,size,(uint8_t)n)) {
                ++moved;
                assert(k[0]==actual && k[1]==old[0] && k[2]==(old[1]==actual?old[2]:old[1]));
            } else assert(!memcmp(k,old,sizeof k));
            priority+=k[0]==actual;
        }
    }
    int pair[]={45,95};
    assert(prefer_reference_hop(pair,2,124) && pair[0]==95 && pair[1]==45);
    assert(!prefer_reference_hop(pair,2,0));  // neither matches
    int tie[]={1,17,33};
    assert(!prefer_reference_hop(tie,3,4) && tie[0]==1);
    assert(priority==baseline+moved && moved>0);
    printf("Ideal channel observations %u, correct first candidate %u -> %u, moves %u\n",
           total,baseline,priority,moved);
}
