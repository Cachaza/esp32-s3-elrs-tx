#include "wave.h"
#include <stdio.h>
#include <inttypes.h>
int main(void) {
    wave_t w;
    uint32_t buf[WORDS];
    wave_init(&w, true);
    wave_packet(&w,(const uint8_t[]){1,0x23,0x45,0x67,0x89,0xab,0xcd,0xef});
    printf("WAVE");
    for (unsigned k = 0; k < BANKS; ++k) {
        wave_bank(&w,k,buf);
        uint32_t h = 2166136261u;
        for (unsigned i = 0; i < WORDS; ++i) h = (h ^ buf[i]) * 16777619u;
        printf(" %08" PRIx32,h);
    }
    puts("");
}
