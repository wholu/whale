#pragma once

// What a counter the GPU wrote is allowed to mean.
//
// A readback counter is data, not a size the reader controls: the shader
// increments it from many lanes at once, and an append that ran past the record
// buffer leaves the counter above the number of records that were actually
// stored. Reading one back therefore has to answer three questions, each of
// which the reference engine learned the hard way: GPUMessaging.cpp's readback
// loop used to clamp the GPU-written range end and each record's payload size,
// then report the clamped values as though they were the whole message.
//
//   * widen before comparing. The counter and the capacity are compared as u64,
//     so the decision is made on the values as written rather than on a narrowed
//     copy, and the byte count a caller computes afterwards
//     (records * sizeof(record)) cannot wrap on the way there;
//   * bound against the capacity the reader actually has - the span the caller
//     handed over, or the record buffer the pass allocated - rather than against
//     a constant the shader happens to share;
//   * when the counter sits above that capacity, say so. A clamped counter is
//     indistinguishable from a complete one, so every caller that walks
//     records[0..count) walks a truncated list believing it is whole.
//
// What to do with an overflow is deliberately left to the caller, because the two
// answers are both right somewhere: a reader whose consumer re-reads the cut next
// frame logs the truncation and uses the prefix, while a reader whose return value
// is treated as a complete answer refuses instead. Whichever it picks, the
// decision is made here, once, rather than re-derived per call site.

#include "whale/core/Config.h"

namespace whale::renderer::readback {

// What the reader must conclude about a GPU-written record counter.
enum class CountBound : u32 {
    // The counter is inside the record capacity. It bounds exactly the records
    // that were written, so the list is whole.
    Inside,
    // The append ran past the record capacity. The records that were stored are
    // the first `capacity` of them, so `records` holds everything the buffer has
    // and the list is a truncated cut, never a whole one.
    Overflowed,
};

// Decides what a counter read back from the GPU means, and returns how many
// records it is safe to walk. On overflow `records` is the capacity itself: the
// prefix that was stored.
//
// A counter of zero is always whole, even against a zero capacity: an empty list
// is a complete empty list, and refusing it would turn "nothing survived the cut"
// into an error. A *non-zero* counter against a zero capacity is a caller bug and
// reports overflow, because the buffer cannot have stored any record at all.
[[nodiscard]] inline CountBound bound_readback_count(u64 raw_count, u64 record_capacity,
                                                     u64& records) noexcept {
    if (raw_count <= record_capacity) {
        records = raw_count;
        return CountBound::Inside;
    }
    records = record_capacity;
    return CountBound::Overflowed;
}

} // namespace whale::renderer::readback