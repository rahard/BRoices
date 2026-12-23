#ifndef BROICES_SHARED_H
#define BROICES_SHARED_H

#include <stdint.h>

/* Shared memory ABI between the BRoices app (producer) and the
   BRoicesDriver HAL bundle (consumer).  Plain C, usable from C and C++.
   The segment is created by the app with shm_open(BROICES_SHM_PATH, O_CREAT|O_RDWR)
   and opened read-only by the driver.  All shared fields are accessed with
   GCC/Clang __atomic builtins (release/acquire on writeSeq, relaxed elsewhere). */

#define BROICES_SHM_PATH     "/com.brahard.BRoices.shm"
#define BROICES_SHM_MAGIC    0x4252314Bu   /* 'BRoK' */
#define BROICES_SHM_VERSION  1u
#define BROICES_CHANNELS     2u
#define BROICES_SAMPLE_RATE  48000u
#define BROICES_FRAME_FLOATS BROICES_CHANNELS

/* Ring buffer: 32768 frames (~682 ms at 48 kHz).  Power of two. */
#define BROICES_RING_BITS    15u
#define BROICES_RING_FRAMES  (1u << BROICES_RING_BITS)
#define BROICES_RING_MASK    (BROICES_RING_FRAMES - 1u)
#define BROICES_RING_FLOATS  (BROICES_RING_FRAMES * BROICES_FRAME_FLOATS)

/* Driver keeps this much audio queued (~30 ms) before it starts consuming. */
#define BROICES_TARGET_LATENCY 1440u

/* Header occupies one 4 KiB page; interleaved float32 stereo samples follow. */
#define BROICES_HDR_BYTES    4096u
#define BROICES_DATA_OFFSET  BROICES_HDR_BYTES
#define BROICES_SEGMENT_BYTES (BROICES_HDR_BYTES + BROICES_RING_FLOATS * 4u)

typedef struct {
    uint32_t magic;        /* BROICES_SHM_MAGIC */
    uint32_t version;      /* BROICES_SHM_VERSION */
    uint32_t channels;     /* BROICES_CHANNELS */
    uint32_t sampleRate;   /* BROICES_SAMPLE_RATE */
    uint32_t ringBits;     /* BROICES_RING_BITS */
    uint32_t frameBytes;   /* BROICES_CHANNELS * 4 */
    /* PID of the process currently producing audio (0 = no owner).  A second
       process that opens the segment (e.g. the CLI) does not claim ownership
       and leaves the producer's ring and active flag alone. */
    uint32_t producerPid;
    uint32_t reserved1;

    /* Number of frames the app has produced since the segment was created.
       The ring slot for frame N is (N & BROICES_RING_MASK). */
    uint64_t writeSeq;

    /* 1 while the app is capturing and producing audio; 0 otherwise. */
    uint32_t active;

    /* Diagnostics written by the app (0..1 linear, 0..1 CPU). */
    float cpuLoad;
    float peakL;
    float peakR;
    float rmsL;
    float rmsR;
} BRoicesShmHeader;

#endif /* BROICES_SHARED_H */
