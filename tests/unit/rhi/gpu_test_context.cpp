#include "gpu_test_context.h"

namespace whale_gpu_test {

// One lock per process. Keeping this out of the header guarantees a single static instance even
// if a toolchain does not fold function-local statics across translation units.
bool ensure_gpu_test_lock() {
    static detail::GpuTestLock lock;
    return lock.acquired();
}

} // namespace whale_gpu_test
