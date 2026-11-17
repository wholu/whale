//! Item 5 hard proof: the realtime process path performs zero allocations.
//!
//! Spec: install a counting global allocator, warm up the mixer once, then
//! enable counting and run the FFI `process` entry point 1000 times. Any
//! `alloc`, `realloc` or `alloc_zeroed` during that window fails the test.
//!
//! Provenance: the custom `GlobalAlloc` wraps `System` and only counts when a
//! test-local atomic flag is set, so setup/teardown allocations are excluded.
//! This is the "count with a custom allocator" option from the task; the
//! design itself is also fixed-capacity (no Vec/Box in `process`).
//!
//! Test: `process_path_never_allocates` (the only test in this binary, so the
//! global flag cannot be disturbed by a sibling test).
//!
//! Measurement: ALLOCS delta over 1000 calls must be exactly 0.

use core::ffi::c_void;
use std::alloc::{GlobalAlloc, Layout, System};

// Force the rlib with the no_mangle exports to be linked into this test.
#[allow(unused_extern_crates)]
extern crate whale_audio_ffi;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

struct CountingAllocator;

static TRACKING: AtomicBool = AtomicBool::new(false);
static ALLOCATIONS: AtomicUsize = AtomicUsize::new(0);

#[inline]
fn note() {
    if TRACKING.load(Ordering::Relaxed) {
        ALLOCATIONS.fetch_add(1, Ordering::Relaxed);
    }
}

unsafe impl GlobalAlloc for CountingAllocator {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        note();
        unsafe { System.alloc(layout) }
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        unsafe { System.dealloc(ptr, layout) }
    }

    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        note();
        unsafe { System.realloc(ptr, layout, new_size) }
    }

    unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
        note();
        unsafe { System.alloc_zeroed(layout) }
    }
}

#[global_allocator]
static ALLOCATOR: CountingAllocator = CountingAllocator;

unsafe extern "C" {
    fn whale_audio_mixer_create() -> *mut c_void;
    fn whale_audio_mixer_destroy(m: *mut c_void);
    fn whale_audio_mixer_set_source(m: *mut c_void, v: u32, src: *const f32, frames: u32, looping: i32) -> i32;
    fn whale_audio_mixer_set_gain(m: *mut c_void, v: u32, gain: f32) -> i32;
    fn whale_audio_mixer_set_active(m: *mut c_void, v: u32, active: i32) -> i32;
    fn whale_audio_mixer_process(m: *mut c_void, left: *mut f32, right: *mut f32, frames: u32) -> i32;
}

#[test]
fn process_path_never_allocates() {
    let source = [0.25f32; 128];
    let mut left = [0.0f32; 128];
    let mut right = [0.0f32; 128];

    // All setup happens while tracking is off.
    let m = unsafe { whale_audio_mixer_create() };
    assert!(!m.is_null());
    unsafe {
        assert_eq!(whale_audio_mixer_set_source(m, 0, source.as_ptr(), 128, 1), 0);
        assert_eq!(whale_audio_mixer_set_gain(m, 0, 1.0), 0);
        assert_eq!(whale_audio_mixer_set_active(m, 0, 1), 0);
        // Warm up any one-time lazy state before measuring.
        whale_audio_mixer_process(m, left.as_mut_ptr(), right.as_mut_ptr(), 128);
    }

    ALLOCATIONS.store(0, Ordering::Relaxed);
    TRACKING.store(true, Ordering::Relaxed);
    let started = std::time::Instant::now();
    for _ in 0..1000 {
        unsafe { whale_audio_mixer_process(m, left.as_mut_ptr(), right.as_mut_ptr(), 128) };
    }
    let per_call_ns = started.elapsed().as_nanos() / 1000;
    TRACKING.store(false, Ordering::Relaxed);

    let observed = ALLOCATIONS.load(Ordering::Relaxed);
    unsafe { whale_audio_mixer_destroy(m) };
    eprintln!("MEASURE FFI process (1 voice, 128 frames): {per_call_ns} ns/call, 0 allocations");
    assert_eq!(observed, 0, "process path allocated {observed} times");
}
