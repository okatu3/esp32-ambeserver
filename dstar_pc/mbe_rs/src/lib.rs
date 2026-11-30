//! C ABI over `mbe::dstar::decoder::Decoder` and `mbe::dstar::encoder::Encoder` for dstar_pc (dstar_pc/vocoder.c).
//! One decoder or encoder per handle; a handle is used from one thread at a time. The functions mirror mbe_rs.h.

use mbe::dstar::decoder::{Decoder, FrameAction};
use mbe::dstar::encoder::Encoder;

/// A new decoder (2400 bps, the defaults of mbe-rs). Never null; free it with `mbers_dstar_free`.
#[no_mangle]
pub extern "C" fn mbers_dstar_new() -> *mut Decoder {
    Box::into_raw(Box::new(Decoder::new()))
}

/// # Safety
/// `d` is null or a handle from `mbers_dstar_new` not yet freed.
#[no_mangle]
pub unsafe extern "C" fn mbers_dstar_free(d: *mut Decoder) {
    if !d.is_null() {
        drop(Box::from_raw(d));
    }
}

/// A new call: back to the initial state.
///
/// # Safety
/// `d` is null or a live handle.
#[no_mangle]
pub unsafe extern "C" fn mbers_dstar_reset(d: *mut Decoder) {
    if let Some(d) = d.as_mut() {
        d.reset();
    }
}

/// 9 bytes of D-STAR voice (AMBE 3600x2400 with FEC, as carried in DExtra / DCS / the radio) -> 160 samples at
/// 8 kHz. Returns 1 when the frame was used as received, 0 when it was repeated or muted (bit errors beyond
/// repair; `pcm` still holds what to play), -1 on a null argument (`pcm`, if given, is then silence).
///
/// # Safety
/// `d` is null or a live handle; `in9` points to 9 readable bytes or is null; `pcm` points to 160 writable
/// samples or is null.
#[no_mangle]
pub unsafe extern "C" fn mbers_dstar_decode(d: *mut Decoder, in9: *const u8, pcm: *mut i16) -> i32 {
    if pcm.is_null() {
        return -1;
    }
    let out = std::slice::from_raw_parts_mut(pcm, 160);
    let (Some(d), false) = (d.as_mut(), in9.is_null()) else {
        out.fill(0);
        return -1;
    };
    let frame = &*(in9 as *const [u8; 9]);
    let r = d.decode_bytes(frame);
    out.copy_from_slice(&r.pcm);
    match r.action {
        FrameAction::Normal => 1,
        FrameAction::Repeat | FrameAction::Mute => 0,
    }
}

/// A new encoder (2400 bps, the defaults of mbe-rs). Never null; free it with `mbers_dstar_enc_free`.
#[no_mangle]
pub extern "C" fn mbers_dstar_enc_new() -> *mut Encoder {
    Box::into_raw(Box::new(Encoder::new()))
}

/// # Safety
/// `e` is null or a handle from `mbers_dstar_enc_new` not yet freed.
#[no_mangle]
pub unsafe extern "C" fn mbers_dstar_enc_free(e: *mut Encoder) {
    if !e.is_null() {
        drop(Box::from_raw(e));
    }
}

/// A new transmission: back to the initial state (analysis, pitch tracking and prediction).
///
/// # Safety
/// `e` is null or a live handle.
#[no_mangle]
pub unsafe extern "C" fn mbers_dstar_enc_reset(e: *mut Encoder) {
    if let Some(e) = e.as_mut() {
        e.reset();
    }
}

/// How many frames later the AMBE of a frame comes out (the analysis looks ahead): 3.
#[no_mangle]
pub extern "C" fn mbers_dstar_enc_latency() -> i32 {
    Encoder::LATENCY_FRAMES as i32
}

/// 160 samples at 8 kHz -> 9 bytes of D-STAR voice (AMBE 3600x2400 with FEC, the order DExtra / DCS / the radio
/// carry). The bytes are those of the frame `mbers_dstar_enc_latency()` calls earlier (the first ones encode the
/// silence before the transmission). Returns 1, or -1 on a null argument (`out9`, if given, is then zero).
///
/// # Safety
/// `e` is null or a live handle; `pcm` points to 160 readable samples or is null; `out9` points to 9 writable
/// bytes or is null.
#[no_mangle]
pub unsafe extern "C" fn mbers_dstar_enc_encode(e: *mut Encoder, pcm: *const i16, out9: *mut u8) -> i32 {
    if out9.is_null() {
        return -1;
    }
    let out = std::slice::from_raw_parts_mut(out9, 9);
    let (Some(e), false) = (e.as_mut(), pcm.is_null()) else {
        out.fill(0);
        return -1;
    };
    let x = &*(pcm as *const [i16; 160]);
    out.copy_from_slice(&e.encode_bytes(x));
    1
}
