"""Generate the long-run build on top of the pinned, guarded receiver."""
from pathlib import Path


def apply(insert, replace, uid):
    cmd, worker = 'clean_cmd.h','elrs_cmd.h'
    replace(cmd,'trace[240*4*4];','trace[61440];')
    replace('turnaround.h','static char trace_codes[240*2+1];',
            'static EXT_RAM_BSS_ATTR char trace_codes[3840*2+1];')
    replace('combo.h','if (i<240) {','if (i<3840) {')
    replace(cmd,'chunk<4 && !tracing','chunk<64 && !tracing')
    replace(cmd,'chunks=4 blocked=', 'chunks=64 blocked=')
    replace(cmd,'slots=3840 guard=1','slots=61440 guard=2')
    replace(worker,'age>=RECAL_US-18000000LL','age>=RECAL_US-250000000LL')
    code=Path(__file__).with_name('soak_rx.h').read_text()
    # Dump code uses ELRS_REPLY, available in the generated command header.
    insert(cmd,'static void rate_store(void)',code.replace('UID_HIGH','0x'+uid[4:6]).replace('UID_LOW','0x'+uid[6:]))
    insert(cmd,'        if (start) fixture_blocked = 0;', '''
        if (start) {
            soak_cursor=soak_page=incident_slot=incident_index=incident_n=0;
            incident_probe=false;
        }
''')
    insert(cmd,'    if (!strcmp(l,"TRACE FIXTURE"))', r'''
    if (!strcmp(l,"TRACE MON")) {
        ELRS_REPLY("TXS temp=%d on=%d blocked=%u updates=%u lost=%d trips=%u\n",
            chip_temp(),(int)tune.on,fixture_blocked,ser_packets,(int)out_lost,out_failsafes);
        return;
    }
    if (!strcmp(l,"TRACE PROBE") && tracing && !tune.on) {
        incident_probe=true; ELRS_REPLY("TXOK probe\n"); return;
    }
    if (!tracing && !tune.on) {
        unsigned pos;
        if (!strcmp(l,"TRACE EVENT")) {
            if (atomic_load(&snapshot_pending)) { ELRS_REPLY("TXERR busy\n"); return; }
            ELRS_REPLY("TXS event=%u index=%u iq=%u probe=%u tfix=%d cfo_milli=%d dt_milli=%d\n",
                incident_slot,incident_index,incident_n,(unsigned)incident_probe,
                incident_tfix,incident_cfo_milli,incident_dt_milli);
            return;
        }
        if (sscanf(l,"TRACE PAGE %u",&pos)==1) { soak_dump(pos); return; }
        if (sscanf(l,"TRACE IQ %u",&pos)==1 && pos<incident_n) {
            char hex[193]; unsigned n=0;
            for (unsigned i=pos;i<incident_n && i<pos+24;++i)
                n+=snprintf(hex+n,sizeof(hex)-n,"%04x%04x",
                   (uint16_t)incident_iq[2*i],(uint16_t)incident_iq[2*i+1]);
            ELRS_REPLY("TXS iq=%u data=%s\n",pos,hex); return;
        }
    }
''')
    insert(worker,'        uint8_t trace_path=0, trace_candidate=0;', '''
        const int16_t *diagnostic_iq=NULL;
        int diagnostic_count=0, diagnostic_tfix=0;
        float diagnostic_cfo=0, diagnostic_dt=0;
        bool snapshot=false;
''')
    insert(worker,'                clean_ny = nyc;', '''
                if (j.split && nyc>0 && nyc<=IQ_LIMIT) {
                    diagnostic_iq=qch;
                    diagnostic_count=nyc;
                }
''')
    insert(worker,'                if (j.split && fine_on && combo.active) {', '''
                diagnostic_tfix=tfix;
                diagnostic_cfo=fine_track.cfo;
                diagnostic_dt=fine_track.dt;
''')
    replace(worker,'const bool permitted = fixture_permits(d[0].payload);',
            'const bool permitted = soak_permits(d[0].payload,n_abs);')
    insert(worker,'                                trace[i].t=t_sfd;', '''
                                soak_slot[i]=(uint16_t)n_abs;
                                // Snapshot the first contradiction. A probe
                                // tests capture with a real, unmodified frame.
                                if ((!permitted && (!incident_slot || incident_probe)) ||
                                    (incident_probe && !incident_slot && n_abs==2908)) {
                                    if (!permitted) incident_probe=false;
                                    incident_slot=n_abs;
                                    incident_index=i;
                                    incident_n=diagnostic_count;
                                    incident_tfix=diagnostic_tfix;
                                    snapshot=true;
                                    atomic_store(&snapshot_pending,true);
                                }
''')

    insert(worker,'            if (combo.active && good && j.locked) ser_packet(j.rssi, j.snr_q4);', '''
            // The decoder still owns qch. Do the PSRAM copy outside dual.mux.
            if (snapshot) {
                if (incident_n) memcpy(incident_iq,diagnostic_iq,4*incident_n);
                incident_cfo_milli=(int)lrintf(diagnostic_cfo*1000);
                incident_dt_milli=(int)lrintf(diagnostic_dt*1000);
                atomic_store(&snapshot_pending,false);
            }
''')

    # Each 80-hop block visits every RX frequency once. At most two
    # telemetry tunes of the same LO fall between those visits (one in
    # each block). Reserve two uses without extending the 256-use limit.
    # Assumes one RX tune per hop. The four TX-only frequencies cannot
    # wrap within 16 periods from a cold start (at most 192 visits).
    # Preserve the upstream PLL lock check and full-tune fallback.
    insert(cmd,'static unsigned soak_cursor, soak_page, previous_cursor;', '''
static unsigned soak_early;
''')
    replace(cmd,'incident_probe=false;', 'incident_probe=false; soak_early=0;')
    replace(cmd,'probe=%u tfix=', 'probe=%u early=%u tfix=')
    replace(cmd,'(unsigned)incident_probe,','(unsigned)incident_probe,soak_early,')
    replace(worker,'if (clean_fs4_now) s3_quick_tune(tune, 400);', '''
                    if (clean_fs4_now) {
                        unsigned k=tune-2390u;
                        if (tracing && k<sizeof(s3_cap_uses) && s3_cap[k] &&
                            s3_cap_uses[k]>=UINT8_MAX-2 && s3_cap_uses[k]<UINT8_MAX) {
                            s3_cap_uses[k]=UINT8_MAX;
                            ++soak_early;
                        }
                        s3_quick_tune(tune,400);
                    }''')
