"""Per-slot diagnostics on the disposable 4.x soak receiver."""


def apply(insert, replace):
    cmd, worker = 'clean_cmd.h', 'elrs_cmd.h'
    # Capture core writes only for a job it abandons. Decoder writes only
    # for submitted jobs. Read out after TXOFF and TRACE STOP.
    insert(cmd, 'static void soak_dump(unsigned page)', '''
enum { RC_NONE, RC_LATE, RC_TUNE, RC_NO_WHOLE, RC_NO_HALF, RC_HALF, RC_WHOLE };
typedef struct {
    int late, tfix, level, usual;
    unsigned stage;
} rc_sample_t;
static EXT_RAM_BSS_ATTR rc_sample_t rc_samples[SOAK_LIMIT];
static inline void rc_skip(int slot, unsigned reason) {
    if (tracing && slot>0 && slot<=SOAK_LIMIT)
        rc_samples[slot-1].stage=reason;
}
''')
    insert(cmd,'        bool start = !strcmp(l,"TRACE START");',r'''
        if (!strcmp(l,"TRACE START")) {
            if (tune.on || tracing) { ELRS_REPLY("TXERR busy\n"); return; }
            memset(rc_samples,0,sizeof rc_samples);
        }
''')
    replace(cmd, 'probe=%u early=%u', 'probe=%u loss=1 early=%u')
    insert(cmd, '        if (sscanf(l,"TRACE PAGE %u",&pos)==1)', r'''
        if (sscanf(l,"TRACE DROP %u",&pos)==1 && pos && pos<=SOAK_LIMIT) {
            const rc_sample_t *r=&rc_samples[pos-1];
            ELRS_REPLY("TXS slot=%u stage=%u late=%d tfix=%d level=%d usual=%d\n",
                       pos,r->stage,r->late,r->tfix,r->level,r->usual);
            return;
        }
''')
    insert(cmd,'    soak_page++;','''
    unsigned whole=0, half=0;
    for (unsigned j=0;j<PAGE_BITS;++j) {
        unsigned i=page*PAGE_BITS+j;
        if ((i+1)%16 && i%320) {
            whole+=rc_samples[i].stage==RC_WHOLE;
            half+=rc_samples[i].stage==RC_HALF;
        }
    }
''')
    replace(cmd,r'error=%u full=%u alt=%u\n',r'error=%u full=%u alt=%u whole=%u half=%u\n')
    replace(cmd,'max_error,full,listed);','max_error,full,listed,whole,half);')
    replace(worker,'clean_skipped++; lost_why = s3_full != tuned_fully',
            'rc_skip(n,s3_full!=tuned_fully?RC_TUNE:RC_LATE); clean_skipped++; lost_why = s3_full != tuned_fully')
    replace(worker,'lost_why = LOST_WHOLE; continue;',
            'rc_skip(j.n_slot,RC_NO_WHOLE); lost_why = LOST_WHOLE; continue;')
    insert(worker,'            if (!taken) continue;',
           '            if (!taken && j.locked && !j.held) rc_skip(j.n_slot,RC_NO_HALF);\n')
    insert(worker,'        if (j.locked) clean_time(7,', '''
        if (tracing && j.locked && !j.held && j.n_slot>0 && j.n_slot<=SOAK_LIMIT)
            rc_samples[j.n_slot-1]=(rc_sample_t){
                j.late,diagnostic_tfix,lost_level,lost_usual,j.whole?RC_WHOLE:RC_HALF};
''')
    # Keep missed-frame captures separate from the mismatch buffer. Bound
    # diagnostic copying to a small sample of failures per run.
    insert(cmd,'static EXT_RAM_BSS_ATTR rc_sample_t rc_samples[SOAK_LIMIT];','''
enum { LOSS_IQ_MAX=8 }; // 8 x 32 KiB = 256 KiB (1/32 of 8 MiB PSRAM)
static EXT_RAM_BSS_ATTR int16_t loss_iq[LOSS_IQ_MAX][2*IQ_LIMIT];
static struct { int slot, n, cfo, dt; } loss_info[LOSS_IQ_MAX];
static atomic_uint loss_count;
static bool loss_enabled;
''')
    insert(cmd,'            memset(rc_samples,0,sizeof rc_samples);','''
            atomic_store(&loss_count,0);
            loss_enabled=false;
''')
    insert(cmd,'    if (!strcmp(l,"TRACE PROBE")',r'''
    if (!strcmp(l,"TRACE LOSSIQ") && tracing && !tune.on && recover_end) {
        loss_enabled=true;
        ELRS_REPLY("TXOK lossiq\n"); return;
    }
''')
    insert(cmd,'        if (sscanf(l,"TRACE DROP %u",&pos)',r'''
        unsigned entry;
        if (sscanf(l,"TRACE SAMPLES %u %u",&entry,&pos)==2 && entry<atomic_load(&loss_count)
            && pos<(unsigned)loss_info[entry].n) {
            char hex[193]; unsigned n=0;
            for (unsigned i=pos;i<(unsigned)loss_info[entry].n && i<pos+24;++i)
                n+=snprintf(hex+n,sizeof(hex)-n,"%04x%04x",
                   (uint16_t)loss_iq[entry][2*i],(uint16_t)loss_iq[entry][2*i+1]);
            ELRS_REPLY("TXS iq=%u data=%s\n",pos,hex); return;
        }
        if (sscanf(l,"TRACE MISS %u",&entry)==1 && entry<atomic_load(&loss_count)) {
            ELRS_REPLY("TXS slot=%d n=%d cfo=%d dt=%d\n",loss_info[entry].slot,
                loss_info[entry].n,loss_info[entry].cfo,loss_info[entry].dt); return;
        }
''')
    replace(cmd,'loss=1 early=%u','loss=1 saved=%u early=%u')
    replace(cmd,'(unsigned)incident_probe,soak_early,',
            '(unsigned)incident_probe,atomic_load(&loss_count),soak_early,')
    insert(worker,'                if (j.late > 20) lost.begun++;','''
                if (tracing && loss_enabled && j.n_slot>0 && (unsigned)j.n_slot<=recover_end
                    && j.n_slot%16 && j.n_slot%320!=1 && diagnostic_count>0) {
                    unsigned k=atomic_load(&loss_count);
                    if (k<LOSS_IQ_MAX) {
                        memcpy(loss_iq[k],diagnostic_iq,4*diagnostic_count);
                        loss_info[k].slot=j.n_slot;
                        loss_info[k].n=diagnostic_count;
                        loss_info[k].cfo=(int)lrintf(diagnostic_cfo*1000);
                        loss_info[k].dt=(int)lrintf(diagnostic_dt*1000);
                        atomic_store(&loss_count,k+1);
                    }
                }
''')
