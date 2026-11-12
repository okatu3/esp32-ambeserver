/* Software AMBE on mbelib-neo 2.6.8 (components/mbelib_neo/vendor/mbelib-neo), called the way
 * jcmerg/tcd-mbelib-neo-plugin calls it: one encoder with its prediction history, one decoder with its own, both
 * started afresh for each transmission. VERSION DX adds a few encoder settings (ambe_codec_tune; in the encoder,
 * ambe3600x2400_enc.c) and the pause frame of a real AMBE-3000 (ambe_encode_pause). */
#include "ambe_codec.h"

#include <string.h>
#include <mbelib-neo/mbelib.h>
#include "dv3000_log.h"

static mbe_ambe2400_encoder *s_enc2400;
static mbe_ambe2450_encoder *s_enc2450;       /* allocated when the 2450 rate is first selected */
static mbe_parms s_enc_cur, s_enc_prev, s_enc_enh;
static mbe_parms s_dec_cur, s_dec_prev, s_dec_enh;
static bool s_initialized;
static bool s_2450;

/* VERSION DX encoder settings (mbelib-neo ambe3600x2400_enc.c) */
extern int mbe_dx_b0_cap;
extern float mbe_dx_voicing_scale;
extern int mbe_dx_voiced_bits;
extern float mbe_dx_smooth;

/* The pause frame a real D-STAR AMBE-3000 (ID-31) sends between words instead of a silence frame: b0 120,
 * unvoiced, gain index 3 (its commonest one, recorded 2026-11-10). */
static const char PAUSE_D[49] = { 1, 1, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
                                  1, 0, 0, 1, 1, 1, 0, 1, 1, 1, 1, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 1, 0 };

bool ambe_codec_init(void)
{
    if (s_initialized) {
        return true;
    }
    s_enc2400 = mbe_ambe2400EncoderAlloc();
    if (s_enc2400 == NULL) {
        DV_LOGE("mbe_ambe2400EncoderAlloc failed (out of memory?)");
        return false;
    }
    mbe_initMbeParms(&s_enc_cur, &s_enc_prev, &s_enc_enh);
    mbe_initMbeParms(&s_dec_cur, &s_dec_prev, &s_dec_enh);
    s_initialized = true;
    DV_LOGI("mbelib-neo %s", mbe_versionString());
    return true;
}

void ambe_codec_reset(void)
{
    if (!s_initialized) {
        return;
    }
    mbe_ambe2400EncoderReset(s_enc2400);
    if (s_enc2450) {
        mbe_ambe2450EncoderReset(s_enc2450);
    }
    mbe_initMbeParms(&s_enc_cur, &s_enc_prev, &s_enc_enh);
    mbe_initMbeParms(&s_dec_cur, &s_dec_prev, &s_dec_enh);
}

bool ambe_encode_dstar(const int16_t pcm[160], uint8_t out9[9])
{
    if (!s_initialized) {
        return false;
    }
    char bits[49];
    char fr[4][24];

    if (s_2450) {
        if (mbe_encodeAmbe2450ParmsShort(s_enc2450, pcm, bits, &s_enc_cur, &s_enc_prev) < 0) {
            return false;
        }
        mbe_moveMbeParms(&s_enc_cur, &s_enc_prev);
        memset(out9, 0, 9);
        for (int i = 0; i < 49; ++i) {
            if (bits[i] & 1) {
                out9[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
            }
        }
        return true;
    }

    if (mbe_encodeAmbe2400ParmsShort(s_enc2400, pcm, bits, &s_enc_cur, &s_enc_prev) < 0) {
        return false;
    }
    mbe_moveMbeParms(&s_enc_cur, &s_enc_prev);
    return mbe_encodeAmbe3600x2400Frame(bits, fr) >= 0 && mbe_encodeDStarDVData(fr, out9) >= 0;
}

bool ambe_encode_pause(const int16_t pcm[160], uint8_t out9[9])
{
    if (!s_initialized || s_2450) {
        return false;
    }
    /* The encoder still analyses the frame (its history stays continuous), then the pause frame goes out and the
     * prediction history becomes what a decoder holds after it. */
    char bits[49];
    char fr[4][24];
    if (mbe_encodeAmbe2400ParmsShort(s_enc2400, pcm, bits, &s_enc_cur, &s_enc_prev) < 0) {
        return false;
    }
    memcpy(bits, PAUSE_D, sizeof(bits));
    mbe_parms c = s_enc_cur, p = s_enc_prev, e = s_enc_prev;
    short scratch[160];
    mbe_process_result result;
    mbe_initProcessResult(&result);
    if (mbe_processAmbe2400Data(scratch, &result, bits, &c, &p, &e) < 0) {
        return false;
    }
    s_enc_cur = c;
    mbe_moveMbeParms(&s_enc_cur, &s_enc_prev);
    return mbe_encodeAmbe3600x2400Frame(bits, fr) >= 0 && mbe_encodeDStarDVData(fr, out9) >= 0;
}

bool ambe_codec_tune(int id, int v)
{
    switch (id) {
    case 31: mbe_dx_b0_cap = v < 0 ? 0 : (v > 2 ? 2 : v); break;
    case 40: mbe_dx_voicing_scale = (float)(v < 10 ? 10 : v) / 100.0f; break;
    case 41: mbe_dx_voiced_bits = v < 0 ? 0 : (v > 4 ? 4 : v); break;
    case 42: mbe_dx_smooth = (float)(v < 0 ? 0 : (v > 95 ? 95 : v)) / 100.0f; break;
    default: return false;
    }
    return true;
}

bool ambe_decode_dstar(const uint8_t in9[9], int16_t pcm[160])
{
    if (!s_initialized) {
        return false;
    }
    char fr[4][24];
    char bits[49];
    mbe_process_result result;
    mbe_initProcessResult(&result);
    return mbe_decodeDStarDVData(in9, fr) >= 0 &&
           mbe_processAmbe3600x2400Frame(pcm, &result, fr, bits, &s_dec_cur, &s_dec_prev, &s_dec_enh) >= 0;
}

bool ambe_codec_set_2450(bool on)
{
    if (on && s_enc2450 == NULL) {
        s_enc2450 = mbe_ambe2450EncoderAlloc();
        if (s_enc2450 == NULL) {
            DV_LOGE("mbe_ambe2450EncoderAlloc failed (out of memory?)");
            return false;
        }
    }
    s_2450 = on;
    ambe_codec_reset();
    return true;
}

bool ambe_codec_is_2450(void)
{
    return s_2450;
}

const uint8_t *ambe_codec_silence(void)
{
    /* b0 = 124: the silence frame of real DMR / YSF equipment */
    static const uint8_t SIL[9] = { 0xF8, 0x01, 0xA9, 0x9F, 0x8C, 0xE0, 0x80, 0x00, 0x00 };
    return SIL;
}

bool ambe_decode_2450(const uint8_t in7[7], int16_t pcm[160])
{
    if (!s_initialized) {
        return false;
    }
    char bits[49];
    for (int i = 0; i < 49; ++i) {
        bits[i] = (char)((in7[i >> 3] >> (7 - (i & 7))) & 1);
    }
    mbe_process_result result;
    mbe_initProcessResult(&result);
    return mbe_processAmbe2450Data(pcm, &result, bits, &s_dec_cur, &s_dec_prev, &s_dec_enh) >= 0;
}

bool ambe_decode_imbe(const char imbe_fr[8][23], int16_t pcm[160], int *errors)
{
    if (!s_initialized) {
        return false;
    }
    char bits[88];
    mbe_process_result result;
    mbe_initProcessResult(&result);
    if (mbe_processImbe7200x4400Frame(pcm, &result, imbe_fr, bits, &s_dec_cur, &s_dec_prev, &s_dec_enh) < 0) {
        return false;
    }
    if (errors) {
        *errors = result.total_errors;
    }
    return true;
}
