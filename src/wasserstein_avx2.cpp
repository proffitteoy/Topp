#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <immintrin.h>
#include <limits>

namespace bottleneck::detail {

void fill_w1_savings_avx2(double first_u, double first_v, const double* second_u,
                          const double* second_v, std::size_t size,
                          double* output) noexcept {
  const __m256d u = _mm256_set1_pd(first_u);
  const __m256d v = _mm256_set1_pd(first_v);
  const __m256d two = _mm256_set1_pd(2.0);
  const __m256d sign = _mm256_set1_pd(-0.0);
  std::size_t index = 0;
  for (; index + 4 <= size; index += 4) {
    const __m256d other_u = _mm256_loadu_pd(second_u + index);
    const __m256d other_v = _mm256_loadu_pd(second_v + index);
    const __m256d delta = _mm256_andnot_pd(sign, _mm256_sub_pd(u, other_u));
    const __m256d minimum = _mm256_min_pd(v, other_v);
    _mm256_storeu_pd(output + index,
                     _mm256_sub_pd(_mm256_mul_pd(two, minimum), delta));
  }
  for (; index < size; ++index) {
    output[index] = 2.0 * (std::min)(first_v, second_v[index]) -
                    std::fabs(first_u - second_u[index]);
  }
}

void fill_w2_savings_avx2(double first_u, double first_v, const double* second_u,
                          const double* second_v, std::size_t size,
                          double* output) noexcept {
  const __m256d u = _mm256_set1_pd(first_u);
  const __m256d four_v = _mm256_set1_pd(4.0 * first_v);
  const __m256d two = _mm256_set1_pd(2.0);
  std::size_t index = 0;
  for (; index + 4 <= size; index += 4) {
    const __m256d other_u = _mm256_loadu_pd(second_u + index);
    const __m256d other_v = _mm256_loadu_pd(second_v + index);
    const __m256d delta = _mm256_sub_pd(u, other_u);
    const __m256d persistence = _mm256_mul_pd(four_v, other_v);
    const __m256d squared = _mm256_mul_pd(two, _mm256_mul_pd(delta, delta));
    _mm256_storeu_pd(output + index, _mm256_sub_pd(persistence, squared));
  }
  for (; index < size; ++index) {
    const double delta = first_u - second_u[index];
    output[index] = 4.0 * first_v * second_v[index] - 2.0 * delta * delta;
  }
}

// Relax complete groups of four columns. Savings use zero-based indices,
// while the SAP buffers reserve column zero for the root.
std::size_t relax_sap_avx2(const double* savings, const std::size_t* offsets,
                           std::size_t count, std::size_t column,
                           long double row_potential, long double previous_delta,
                           const long double* potentials, const std::uint8_t* used,
                           long double* minimum, std::size_t* predecessor) noexcept {
  // This translation unit is built for MSVC x64, where long double is binary64.
  static_assert(sizeof(long double) == sizeof(double));
  static_assert(sizeof(std::size_t) == sizeof(std::int64_t));
  const __m256d infinity =
      _mm256_set1_pd(std::numeric_limits<double>::infinity());
  const __m256d row = _mm256_set1_pd(static_cast<double>(row_potential));
  const __m256d shift = _mm256_set1_pd(static_cast<double>(previous_delta));
  const __m256i parent = _mm256_set1_epi64x(column);
  __m256i indices = _mm256_setr_epi64x(1, 2, 3, 4);
  __m256i best_indices = _mm256_setzero_si256();
  __m256d best = infinity;
  for (std::size_t i = 1; i <= count; i += 4) {
    __m256d saving;
    if (offsets == nullptr) {
      saving = _mm256_loadu_pd(savings + (i - 1));
    } else {
      const __m256i positions = _mm256_loadu_si256(
          reinterpret_cast<const __m256i*>(offsets + (i - 1)));
      saving = _mm256_i64gather_pd(savings, positions, 8);
    }
    __m256d potential, slack;
    std::memcpy(&potential, potentials + i, sizeof(potential));
    std::memcpy(&slack, minimum + i, sizeof(slack));
    const __m256d cost = _mm256_xor_pd(saving, _mm256_set1_pd(-0.0));
    const __m256d reduced = _mm256_sub_pd(_mm256_sub_pd(cost, row), potential);
    const __m256d old = _mm256_sub_pd(slack, shift);
    const __m256i visited = _mm256_cvtepu8_epi64(_mm_loadu_si32(used + i));
    const __m256d available = _mm256_castsi256_pd(
        _mm256_cmpeq_epi64(visited, _mm256_setzero_si256()));
    // Visited columns must neither win nor lose their predecessor.
    const __m256d value =
        _mm256_blendv_pd(infinity, _mm256_min_pd(reduced, old), available);
    std::memcpy(minimum + i, &value, sizeof(value));
    const __m256d improved = _mm256_cmp_pd(value, old, _CMP_LT_OQ);
    _mm256_maskstore_epi64(reinterpret_cast<long long*>(predecessor + i),
                           _mm256_castpd_si256(improved), parent);
    const __m256d better = _mm256_cmp_pd(value, best, _CMP_LT_OQ);
    best_indices =
        _mm256_blendv_epi8(best_indices, indices, _mm256_castpd_si256(better));
    best = _mm256_min_pd(value, best);
    indices = _mm256_add_epi64(indices, _mm256_set1_epi64x(4));
  }

  // Recover the first minimum in column order, including ties across lanes.
  std::size_t winners[4];
  std::memcpy(winners, &best_indices, sizeof(winners));
  std::size_t next = 0;
  for (std::size_t index : winners) {
    if (index != 0 && (next == 0 || minimum[index] < minimum[next] ||
                       (minimum[index] == minimum[next] && index < next))) {
      next = index;
    }
  }
  return next;
}

}  // namespace bottleneck::detail
