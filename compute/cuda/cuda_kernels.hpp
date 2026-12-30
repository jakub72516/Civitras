// CUDA kernel launchers. Implemented in cuda_kernels.cu and called from
// cuda_backend.cu. Host code must not call these when CIVITAS_WITH_CUDA is off.
#pragma once

#include "../compute_backend.hpp"

#include <cuda_runtime.h>

namespace civitas::compute::cuda_detail {

void launchEnvironmentUpdate(const EnvironmentBatch& in, EnvironmentBatch& out, cudaStream_t stream);
void launchScoreAgents(const AgentScoreBatch& in, AgentScoreResult& out, cudaStream_t stream);
const char* lastKernelError();

} // namespace civitas::compute::cuda_detail
