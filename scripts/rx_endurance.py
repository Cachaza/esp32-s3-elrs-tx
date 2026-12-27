"""Generate a separate N16R8 fixture with a public, compile-time test UID."""
import re


def apply(insert, replace, uid):
    if not re.fullmatch('[0-9a-f]{8}',uid) or not int(uid,16):
        raise SystemExit('Expected nonzero public UID suffix in eight lowercase hex digits')
    octets=','.join(f'0x{x:02x}' for x in bytes.fromhex(uid))
    replace('command.h','0x12,0x34,0x56,0x79',octets)
    # The upstream PSRAM switch also changes the RF decoder to ring mode.
    # Retain the normal split capture implementation. Only traces use PSRAM.
    replace('../../../sdkconfig.defaults.esp32s3','# CONFIG_SPIRAM is not set',
            '''CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_USE_CAPS_ALLOC=y
CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y''')
    replace('../../CMakeLists.txt','if(IDF_TARGET STREQUAL "esp32s3" AND CONFIG_SPIRAM)',
            'if(FALSE)')
    replace('../esp32s3/receiver.c','#if CONFIG_SPIRAM','#if 0 // keep burst buffers in SRAM')
    # CONFIG_SPIRAM normally selects the incompatible ring decoder. Test
    # actual buffer placement in this trace-only PSRAM configuration.
    replace('turnaround.h','#if CONFIG_SPIRAM || CONFIG_FREERTOS_NUMBER_OF_CORES != 2 || !defined(ELRS_STAGE1_SIMD)',
            """#if !CONFIG_SPIRAM_MODE_OCT || !CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY || !CONFIG_SPIRAM_USE_CAPS_ALLOC
#error "Use the N16R8 endurance configuration for the trace"
#endif
#if defined(ELRS_RING) || defined(ELRS_PSRAM_BUFS) || ELRS_WORKBUF != 0x3fcb0000u || ELRS_WORKBUF2 != 0x3fcc4000u || CONFIG_FREERTOS_NUMBER_OF_CORES != 2 || !defined(ELRS_STAGE1_SIMD)""")
    replace('turnaround.h','SIMD burst mode without PSRAM','SIMD burst mode with internal RF buffers')
    replace('clean_cmd.h','static bench_record_t trace[240*4];',
            'EXT_RAM_BSS_ATTR static bench_record_t trace[240*4*4];')
    replace('turnaround.h','static char trace_codes[60*2+1]; // 960 slots, one reply per 16',
            'static char trace_codes[240*2+1]; // 3840 slots, one reply per 16')
    replace('combo.h','if (i<60) {','if (i<240) {')
    # Four chunks fit even when every turnaround has a status code.
    replace('clean_cmd.h','''        ELRS_REPLY("TXS cal=%u n=%u codes=%s\\n",
            trace_cal_count,trace_reply_n,trace_codes);''',r'''        ELRS_REPLY("TXS cal=%u n=%u chunks=4\n",trace_cal_count,trace_reply_n);''')
    insert('clean_cmd.h','    if (!strcmp(l,"TRACE REPLIES")',r'''
    if (!strcmp(l,"TRACE FIXTURE")) {
        ELRS_REPLY("TXS uid=UIDHEX slots=3840 bytes=%u\n",(unsigned)sizeof(trace));
        return;
    }
    unsigned chunk;
    if (sscanf(l,"TRACE CODES %u",&chunk)==1 && chunk<4 && !tracing && !tune.on) {
        const unsigned offset=chunk*60;
        ELRS_REPLY("TXS chunk=%u codes=%.120s\n",chunk,
                   offset<trace_reply_n ? trace_codes+2*offset : "");
        return;
    }
'''.replace('UIDHEX',uid))
    # 15.36 s + setup, 1 s preparation allowance and 0.51 s for cutoff.
    replace('elrs_cmd.h','age>=RECAL_US-6000000LL','age>=RECAL_US-18000000LL')
    # Keep tracing the raw decoder output. A failed invariant is a failed
    # run even if the out_values call was suppressed.
    from pathlib import Path
    insert('clean_cmd.h','static unsigned trace_used;',
           Path(__file__).with_name('fixture_guard.h').read_text() +
           '\nstatic unsigned fixture_blocked;\n')
    insert('clean_cmd.h','        if (start) trace_used = 0;',
           '        if (start) fixture_blocked = 0;\n')
    replace('clean_cmd.h','slots=3840 bytes=%u','slots=3840 guard=1 bytes=%u')
    replace('clean_cmd.h','n=%u chunks=4\\n",trace_cal_count,trace_reply_n',
            'n=%u chunks=4 blocked=%u\\n",trace_cal_count,trace_reply_n,fixture_blocked')
    insert('elrs_cmd.h','                    dual.valid++; if (dual.valid%8==0)',
           '                    const bool permitted = fixture_permits(d[0].payload);\n')
    replace('elrs_cmd.h','                        combo_record(d[0].payload,n_abs,t_sfd,expected_index,',
            '''                        if (!permitted) fixture_blocked++;
                        else combo_record(d[0].payload,n_abs,t_sfd,expected_index,''')
    replace('elrs_cmd.h','                    if ((d[0].payload[0] & 3) == 0) {',
            '                    if (permitted && (d[0].payload[0] & 3) == 0) {')
    # Use the two padding bytes already present in each 20-byte record.
    replace('clean_cmd.h','uint8_t nonce, hop, payload[8];',
            'uint8_t nonce, hop, payload[8], path, candidate;')
    insert('elrs_cmd.h','        bool got = false, sfd_only_hit = false;',
           '        uint8_t trace_path=0, trace_candidate=0;\n')
    replace('elrs_cmd.h','if (fine) { fine_look[look]++;',
            'if (fine) { trace_path=look+1; trace_candidate=m; fine_look[look]++;')
    insert('elrs_cmd.h','                                memcpy(trace[i].payload,',
           '                                trace[i].path=trace_path; trace[i].candidate=trace_candidate;\n')
    replace('clean_cmd.h','char line[160];','char line[168];')
    replace('clean_cmd.h','"%02x",p->payload[j]);',
            '''"%02x",p->payload[j]);
            n+=snprintf(line+n,sizeof(line)-n,"%02x%02x",p->path,p->candidate);''')
