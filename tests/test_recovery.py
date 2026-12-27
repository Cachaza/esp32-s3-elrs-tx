"""Offline tests for opt-in post-reply RC timing recovery (scripts/rx_recovery.py)."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'scripts'))
import rx_recovery

fw = root / 'upstream/esp32-s3-elrs-receiver/firmware'

HARNESS_C = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "recovery_helper.h"

/* Exact SF6 250 Hz constants from rates.h / elrs_cmd.h / clean_tune.h / elrs_fine.h */
enum {
    RP_TFIX = -64,
    CLEAN_EARLY = 45,
    HALF_EARLY = 0,
    SF = 6,
    N_SYM = 2 << SF,           /* 128 samples @ 1.625 MS/s */
    HALF_NY = 1651,            /* elrs_lora_stage1_auto + stage23_auto for ncap=16380 */
    WHOLE_NY = 3120,           /* clean_capture_whole output @ 1.625 MS/s */
};

static int calc_tfix(int early_us, int late_us) {
    const float SPS = 1.625f;
    return RP_TFIX + (int)(early_us * SPS) - (int)(late_us * SPS);
}

static bool has_ref_chirp(int tfix, int ny) {
    /* fine_tone / timed_search check two fixed up-chirps at tfix and tfix + N_SYM */
    const bool have0 = tfix >= 0 && tfix + N_SYM <= ny;
    const bool have1 = (tfix + N_SYM) >= 0 && (tfix + 2 * N_SYM) <= ny;
    return have0 || have1;
}

static bool fine_lost_mode(int tfix) {
    return tfix < -N_SYM;
}

static bool half_fits_all_11_data_syms(int tfix, int ny) {
    /* 11th data symbol (j=10) spans [tfix + 12*N_SYM, tfix + 13*N_SYM]; fine_quick allows N_SYM/4 tail */
    const int a = tfix + 12 * N_SYM;
    return a >= 0 && (a + N_SYM - ny) <= (N_SYM / 4);
}

int main(void) {
    /* 1. Opt-in default: disabled -> never alters planning */
    assert(!rx_recovery_plan(false, true, 1, 27, true, true, 1, true, 0, 1));

    /* 2. Enabled on eligible post-reply slot (both Mode W and Mode H with half_on=1) */
    assert(rx_recovery_plan(true, true, 1, 27, true, true, 1, true, 0, 1));
    assert(rx_recovery_plan(true, true, 1, 27, true, true, 1, true, 0, 0));

    /* 3. Respects every safety/eligibility gate */
    assert(!rx_recovery_plan(true, false, 1, 27, true, true, 1, true, 0, 1)); /* not post_reply */
    assert(!rx_recovery_plan(true, true, 0, 27, true, true, 1, true, 0, 1));  /* clean_whole=0 */
    assert(!rx_recovery_plan(true, true, 1, 29, true, true, 1, true, 0, 1));  /* 500 Hz */
    assert(!rx_recovery_plan(true, true, 1, 27, false, true, 1, true, 0, 1)); /* !combo.active */
    assert(!rx_recovery_plan(true, true, 1, 27, true, false, 1, true, 0, 1)); /* !split_mode */
    assert(!rx_recovery_plan(true, true, 1, 27, true, true, 0, true, 0, 1));  /* !clean_fs4_now */
    assert(!rx_recovery_plan(true, true, 1, 27, true, true, 1, false, 0, 1)); /* !dual.hop */
    assert(!rx_recovery_plan(true, true, 1, 27, true, true, 1, true, -1, 1)); /* elrs_vec_s1_diff<0 */
    assert(!rx_recovery_plan(true, true, 1, 27, true, true, 1, true, 0, 2));  /* half_on==2 forced half */

    /* Restore the old skip deadline for every setup overrun. */
    for (int e = -100; e <= 100; ++e) {
        int start = -CLEAN_EARLY;
        if (rx_recovery_demote(e,start,0))
            start += rx_recovery_fallback_shift(CLEAN_EARLY,HALF_EARLY);
        assert((e > start+30) == (e > 30));
    }
    /* 4. Margin assuming fixed capture delay relative to each aim. */
    /* Baseline (early=0): late=40..55 us loses BOTH reference chirps (tfix < -128 -> fine lost=true / timed_search returns 0) */
    for (int late = 40; late <= 55; late++) {
        int tf_base = calc_tfix(HALF_EARLY, late);
        assert(fine_lost_mode(tf_base));
        assert(!has_ref_chirp(tf_base, WHOLE_NY));

        /* With recovery (early=45): retains reference chirp with >= 29 us headroom */
        int tf_rec = calc_tfix(CLEAN_EARLY, late);
        assert(!fine_lost_mode(tf_rec));
        assert(has_ref_chirp(tf_rec, WHOLE_NY));
    }
    /* Maximum j.late before tfix < -128 increases from 39 us to 84 us (+45 us) */
    assert(!fine_lost_mode(calc_tfix(HALF_EARLY, 39)));
    assert(fine_lost_mode(calc_tfix(HALF_EARLY, 40)));
    assert(!fine_lost_mode(calc_tfix(CLEAN_EARLY, 84)));
    assert(fine_lost_mode(calc_tfix(CLEAN_EARLY, 85)));

    /* 5. Safe fallback when worker is still busy (e.g. early slots 17/33):
     * shifting aim forward by clean_early - half_early restores exact half_early geometry
     * so all 11 data symbols fit inside HALF_NY without touching WHOLE_B1. */
    int shift = rx_recovery_fallback_shift(CLEAN_EARLY, HALF_EARLY);
    assert(shift == 45);
    assert(rx_recovery_fallback_shift(0, 0) == 0);
    assert(rx_recovery_fallback_shift(20, 45) == 0);
    int clean_aim = 216 - CLEAN_EARLY;
    int planned_early = CLEAN_EARLY;
    /* Worker busy -> apply fallback shift */
    planned_early = HALF_EARLY;
    clean_aim += shift;
    assert(clean_aim == 216);
    assert(half_fits_all_11_data_syms(calc_tfix(planned_early, 0), HALF_NY));

    puts("OK recovery C checks passed");
    return 0;
}
"""


class RecoveryTest(unittest.TestCase):
    def test_generated_variants(self):
        for args in ([], ['--seek'], ['--endurance','12345679'], ['--soak','12345679']):
            with self.subTest(args=args), tempfile.TemporaryDirectory() as tmp:
                target = Path(tmp)/'main'
                shutil.copytree(fw/'main',target)
                if len(args)==2:
                    shutil.copy2(fw/'sdkconfig.defaults.esp32s3',tmp)
                subprocess.run([sys.executable,str(root/'scripts/rx_trace.py'),*args],
                               cwd=tmp,check=True)
                rx = target/'targets/esp32'
                cmd = (rx/'clean_cmd.h').read_text()
                loop = (rx/'elrs_cmd.h').read_text()
                self.assertIn('TXERR outputs disabled',cmd)
                self.assertEqual('TRACE LOSSIQ' in cmd, '--soak' in args)
                self.assertEqual('rc_samples[' in loop, '--soak' in args)
                if '--soak' not in args:
                    self.assertNotIn('TRACE RECOVER',cmd)
                    self.assertNotIn('rx_recovery_plan(',loop)
                    continue
                self.assertIn('TRACE RECOVER 0',cmd)
                self.assertIn('TRACE RECOVER 1',cmd)
                self.assertIn('TRACE RECOVER?',cmd)
                self.assertIn('rx_recovery_plan(',loop)
                self.assertIn('trace_recover_whole++',loop)
                self.assertIn('trace_recover_fallback++',loop)
                self.assertIn('trace_recover=false;',loop)
                self.assertIn('R250_WIN_NARROW 24',loop)
                self.assertLess(loop.index('++recover_demoted'),loop.index('if (locked && clean_skip && e >'))
                self.assertIn('tfix < -(2 << rp->sf)',loop)
                self.assertIn('(!clean_worker_busy && !uxQueueMessagesWaiting(dual_jobs))',loop)
                self.assertIn('soak_permits(',loop)
                self.assertIn('TRACE FIXTURE',cmd)

    def test_c_helper_and_timing_geometry(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'recovery_helper.h').write_text(rx_recovery.HELPER)
            src = Path(tmp) / 'harness.c'
            src.write_text(HARNESS_C)
            exe = Path(tmp) / 'harness'
            subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I' + tmp, str(src), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn('OK recovery C checks passed', out.stdout)


if __name__ == '__main__':
    unittest.main()
