// CUDA implementations of the compute contract. The environment update uses
// float32 arithmetic and is compared to the CPU reference within 1e-4 per
// field. Agent scoring uses integer arithmetic and tie-breaking identical to
// the CPU reference, so choices and utilities are bit-exact.
#include "cuda_kernels.hpp"

#include <climits>
#include <cstdint>
#include <cuda_runtime.h>

namespace civitas::compute::cuda_detail {

namespace {

__device__ __forceinline__ float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

__global__ void environmentUpdateKernel(int cols, int rows, float dt, const float* __restrict__ t0,
                                        const float* __restrict__ p0, const float* __restrict__ n0,
                                        const float* __restrict__ f0, const float* __restrict__ built,
                                        const float* __restrict__ green, const float* __restrict__ pSource,
                                        const float* __restrict__ nTarget, const float* __restrict__ fSource,
                                        float* __restrict__ tOut, float* __restrict__ pOut,
                                        float* __restrict__ nOut, float* __restrict__ fOut) {
  const int idx = blockIdx.x * blockDim.x + threadIdx.x;
  const int n = cols * rows;
  if (idx >= n) return;
  const int r = idx / cols;
  const int c = idx - r * cols;
  const int up = r > 0 ? r - 1 : r;
  const int down = r + 1 < rows ? r + 1 : r;
  const int left = c > 0 ? c - 1 : c;
  const int right = c + 1 < cols ? c + 1 : c;
  const int iu = up * cols + c;
  const int id = down * cols + c;
  const int il = r * cols + left;
  const int ir = r * cols + right;

  const float tv = t0[idx];
  const float pv = p0[idx];
  const float nv = n0[idx];
  const float fv = f0[idx];
  const float lapT = t0[iu] + t0[id] + t0[il] + t0[ir] - 4.0f * tv;
  const float lapP = p0[iu] + p0[id] + p0[il] + p0[ir] - 4.0f * pv;
  const float lapN = n0[iu] + n0[id] + n0[il] + n0[ir] - 4.0f * nv;
  const float lapF = f0[iu] + f0[id] + f0[il] + f0[ir] - 4.0f * fv;

  const float nt = tv + dt * (0.0015f * lapT - 0.012f * tv + 0.010f * built[idx] * (1.0f - green[idx]) -
                              0.018f * green[idx]);
  const float np = pv + dt * (0.0015f * lapP - 0.012f * pv + pSource[idx]);
  const float nn = nv + dt * (0.0015f * lapN - 0.030f * (nv - nTarget[idx]));
  const float nf = fv + dt * (0.0012f * lapF - 0.010f * fv + fSource[idx]);
  tOut[idx] = clampf(nt, -60.0f, 65.0f);
  pOut[idx] = clampf(np, 0.0f, 1000.0f);
  nOut[idx] = clampf(nn, 25.0f, 120.0f);
  fOut[idx] = clampf(nf, 0.0f, 1.0f);
}

__global__ void scoreAgentsKernel(const std::int32_t* __restrict__ timeD, const std::int32_t* __restrict__ cost,
                                  const std::int32_t* __restrict__ pref, const std::uint8_t* __restrict__ flags,
                                  std::int32_t* __restrict__ choice, std::int32_t* __restrict__ utility,
                                  std::uint32_t requests, std::uint32_t modes) {
  const std::uint32_t q = blockIdx.x * blockDim.x + threadIdx.x;
  if (q >= requests) return;
  long long best = static_cast<long long>(INT_MIN);
  std::int32_t bestMode = -1;
  for (std::uint32_t m = 0; m < modes; ++m) {
    const std::size_t i = static_cast<std::size_t>(q) * modes + m;
    const std::int32_t t = timeD[i];
    const std::int32_t c = cost[i];
    if (t == INT_MIN || t < 0 || c < 0) continue;
    long long u = static_cast<long long>(kScoreBase) - static_cast<long long>(t) * kScoreTimeWeight -
                  static_cast<long long>(c) * kScoreCostWeight + static_cast<long long>(pref[i]);
    if (flags[i] & 1u) u += kScoreTransitBonus;
    if (flags[i] & 2u) u += kScoreCarPenalty;
    const long long lo = static_cast<long long>(INT_MIN) + 1;
    const long long hi = static_cast<long long>(INT_MAX);
    if (u < lo) u = lo;
    if (u > hi) u = hi;
    if (u > best) {
      best = u;
      bestMode = static_cast<std::int32_t>(m);
    }
  }
  choice[q] = bestMode;
  utility[q] = bestMode >= 0 ? static_cast<std::int32_t>(best) : INT_MIN;
}

thread_local cudaError_t gLastError = cudaSuccess;

} // namespace

void launchEnvironmentUpdate(const EnvironmentBatch& in, EnvironmentBatch& out, cudaStream_t stream) {
  const int cols = in.cols;
  const int rows = in.rows;
  const std::size_t n = static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows);
  const std::size_t bytes = n * sizeof(float);
  float *dT0 = nullptr, *dP0 = nullptr, *dN0 = nullptr, *dF0 = nullptr;
  float *dBuilt = nullptr, *dGreen = nullptr, *dPS = nullptr, *dNT = nullptr, *dFS = nullptr;
  float *dTOut = nullptr, *dPOut = nullptr, *dNOut = nullptr, *dFOut = nullptr;
  auto allocCopy = [&](const std::vector<float>& src, float*& dst) {
    cudaMalloc(&dst, bytes);
    cudaMemcpy(dst, src.data(), bytes, cudaMemcpyHostToDevice);
  };
  allocCopy(in.temperature_c, dT0);
  allocCopy(in.pollution, dP0);
  allocCopy(in.noise_db, dN0);
  allocCopy(in.flood_risk, dF0);
  allocCopy(in.built_density, dBuilt);
  allocCopy(in.green_cover, dGreen);
  allocCopy(in.pollution_source, dPS);
  allocCopy(in.noise_target_db, dNT);
  allocCopy(in.flood_source, dFS);
  cudaMalloc(&dTOut, bytes);
  cudaMalloc(&dPOut, bytes);
  cudaMalloc(&dNOut, bytes);
  cudaMalloc(&dFOut, bytes);
  const int threads = 256;
  const int blocks = static_cast<int>((n + threads - 1) / threads);
  environmentUpdateKernel<<<blocks, threads, 0, stream>>>(cols, rows, in.dt_minutes, dT0, dP0, dN0, dF0, dBuilt,
                                                          dGreen, dPS, dNT, dFS, dTOut, dPOut, dNOut, dFOut);
  gLastError = cudaGetLastError();
  cudaMemcpy(out.temperature_c.data(), dTOut, bytes, cudaMemcpyDeviceToHost);
  cudaMemcpy(out.pollution.data(), dPOut, bytes, cudaMemcpyDeviceToHost);
  cudaMemcpy(out.noise_db.data(), dNOut, bytes, cudaMemcpyDeviceToHost);
  cudaMemcpy(out.flood_risk.data(), dFOut, bytes, cudaMemcpyDeviceToHost);
  cudaFree(dT0); cudaFree(dP0); cudaFree(dN0); cudaFree(dF0);
  cudaFree(dBuilt); cudaFree(dGreen); cudaFree(dPS); cudaFree(dNT); cudaFree(dFS);
  cudaFree(dTOut); cudaFree(dPOut); cudaFree(dNOut); cudaFree(dFOut);
}

void launchScoreAgents(const AgentScoreBatch& in, AgentScoreResult& out, cudaStream_t stream) {
  if (in.request_count == 0) return;
  const std::size_t rows = static_cast<std::size_t>(in.request_count) * in.modes_per_request;
  const std::size_t ib = rows * sizeof(std::int32_t);
  const std::size_t fb = rows * sizeof(std::uint8_t);
  const std::size_t ob = static_cast<std::size_t>(in.request_count) * sizeof(std::int32_t);
  std::int32_t *dT = nullptr, *dC = nullptr, *dP = nullptr, *dChoice = nullptr, *dUtility = nullptr;
  std::uint8_t* dF = nullptr;
  cudaMalloc(&dT, ib); cudaMalloc(&dC, ib); cudaMalloc(&dP, ib); cudaMalloc(&dF, fb);
  cudaMalloc(&dChoice, ob); cudaMalloc(&dUtility, ob);
  cudaMemcpy(dT, in.time_decimin.data(), ib, cudaMemcpyHostToDevice);
  cudaMemcpy(dC, in.cost_cents.data(), ib, cudaMemcpyHostToDevice);
  cudaMemcpy(dP, in.preference_bp.data(), ib, cudaMemcpyHostToDevice);
  cudaMemcpy(dF, in.flags.data(), fb, cudaMemcpyHostToDevice);
  const int threads = 128;
  const int blocks = static_cast<int>((in.request_count + threads - 1) / threads);
  scoreAgentsKernel<<<blocks, threads, 0, stream>>>(dT, dC, dP, dF, dChoice, dUtility, in.request_count,
                                                    in.modes_per_request);
  gLastError = cudaGetLastError();
  cudaMemcpy(out.choice.data(), dChoice, ob, cudaMemcpyDeviceToHost);
  cudaMemcpy(out.utility.data(), dUtility, ob, cudaMemcpyDeviceToHost);
  cudaFree(dT); cudaFree(dC); cudaFree(dP); cudaFree(dF); cudaFree(dChoice); cudaFree(dUtility);
}

const char* lastKernelError() { return cudaGetErrorString(gLastError); }

} // namespace civitas::compute::cuda_detail
