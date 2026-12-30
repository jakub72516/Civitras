#include "cpu_backend.hpp"

namespace civitas::compute {

#if !defined(CIVITAS_WITH_CUDA)
// When Civitas is built without CUDA, requesting CUDA/hybrid transparently
// falls back to the CPU reference backend and records the fallback reason.
std::unique_ptr<IComputeBackend> makeCudaBackend() { return nullptr; }
#endif

} // namespace civitas::compute
