/* 8 kHz mono s16 on stdin -> D-STAR AMBE (mbelib-neo) and back -> stdout, 160 samples late. For prepare.py and evaluate.py.
 * gcc -O2 -DMBE_STATIC -o ambe_roundtrip ambe_roundtrip.c -I<mbelib-neo>/include -I<build>/include <build>/libmbe-neo*.a -lm */
#include <stdio.h>
#include <mbelib-neo/mbelib.h>

int main(void)
{
    mbe_parms ec, ep, ee, dc, dp, de;
    mbe_initMbeParms(&ec, &ep, &ee);
    mbe_initMbeParms(&dc, &dp, &de);
    mbe_ambe2400_encoder *enc = mbe_ambe2400EncoderAlloc();
    short s[160];
    while (fread(s, 2, 160, stdin) == 160) {
        char bits[49], fr[4][24];
        mbe_process_result r;
        mbe_initProcessResult(&r);
        mbe_encodeAmbe2400ParmsShort(enc, s, bits, &ec, &ep);
        mbe_moveMbeParms(&ec, &ep);
        mbe_encodeAmbe3600x2400Frame(bits, fr);
        mbe_processAmbe3600x2400Frame(s, &r, fr, bits, &dc, &dp, &de);
        fwrite(s, 2, 160, stdout);
    }
    return 0;
}
