#include <stdio.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdint.h>
#include "../../Sources/CVST3/include/BRoicesShared.h"
int main(void) {
    int fd = shm_open(BROICES_SHM_PATH, O_RDONLY, 0);
    if (fd < 0) { perror("shm_open"); return 1; }
    struct stat st; fstat(fd, &st);
    printf("size=%lld (need %u)\n", (long long)st.st_size, (unsigned)BROICES_SEGMENT_BYTES);
    void* base = mmap(NULL, BROICES_SEGMENT_BYTES, PROT_READ, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) { perror("mmap"); return 1; }
    BRoicesShmHeader* h = (BRoicesShmHeader*)base;
    printf("magic=%08x version=%u ch=%u rate=%u ringBits=%u frameBytes=%u\n", h->magic, h->version, h->channels, h->sampleRate, h->ringBits, h->frameBytes);
    uint64_t s1 = __atomic_load_n(&h->writeSeq, __ATOMIC_ACQUIRE);
    printf("writeSeq=%llu active=%u cpu=%.3f peakL=%.5f peakR=%.5f rmsL=%.5f rmsR=%.5f\n", (unsigned long long)s1, h->active, h->cpuLoad, h->peakL, h->peakR, h->rmsL, h->rmsR);
    usleep(500000);
    uint64_t s2 = __atomic_load_n(&h->writeSeq, __ATOMIC_ACQUIRE);
    printf("writeSeq after 0.5s=%llu (delta %llu frames, ~%.0f fps)\n", (unsigned long long)s2, (unsigned long long)(s2-s1), (double)(s2-s1)/0.5);
    printf("peakL=%.5f peakR=%.5f rmsL=%.5f rmsR=%.5f cpu=%.3f\n", h->peakL, h->peakR, h->rmsL, h->rmsR, h->cpuLoad);
    return 0;
}
