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
