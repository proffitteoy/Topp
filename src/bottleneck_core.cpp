#include <bottleneck/core.hpp>

#include "geometric_backend.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(BOTTLENECK_HAVE_AVX2_KERNEL) && defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(BOTTLENECK_HAVE_AVX2_KERNEL)
namespace bottleneck::detail {
void fill_cross_row_avx2(double first_birth, double first_death, const double* second_births,
                         const double* second_deaths, std::size_t size, double* output) noexcept;
}
#endif

namespace bottleneck {
namespace {

constexpr int unmatched = -1;

[[maybe_unused]] bool cpu_has_avx2() noexcept {
#if defined(BOTTLENECK_HAVE_AVX2_KERNEL) && defined(_MSC_VER) && defined(_M_X64)
  static const bool available = [] {
    int registers[4]{};
    __cpuid(registers, 1);
    constexpr int osxsave = 1 << 27;
    constexpr int avx = 1 << 28;
    if ((registers[2] & (osxsave | avx)) != (osxsave | avx) || (_xgetbv(0) & 0x6) != 0x6) {
      return false;
    }
    __cpuidex(registers, 7, 0);
    return (registers[1] & (1 << 5)) != 0;
  }();
  return available;
#else
  return false;
#endif
}

double diagonal_distance(const Point& point) {
  const double midpoint = (point.birth + point.death) / 2.0;
  return (std::max)(std::fabs(point.birth - midpoint), std::fabs(point.death - midpoint));
}

double point_distance(const Point& first, const Point& second) {
  return (std::max)(std::fabs(first.birth - second.birth),
                    std::fabs(first.death - second.death));
}

struct DistanceTable {
  explicit DistanceTable(const PreparedDiagram& first_prepared,
                         const PreparedDiagram& second_prepared, DistanceStrategy strategy)
      : first(first_prepared.finite_points()), second(second_prepared.finite_points()),
        first_births(first_prepared.finite_births()), first_deaths(first_prepared.finite_deaths()),
        second_births(second_prepared.finite_births()), second_deaths(second_prepared.finite_deaths()),
        first_birth_order(first_prepared.finite_birth_order()),
        first_sorted_births(first_prepared.sorted_finite_births()),
        second_sorted_births(second_prepared.sorted_finite_births()),
        second_birth_order(second_prepared.finite_birth_order()),
        strategy(strategy), first_diagonal(first_prepared.finite_diagonal_distances()),
        second_diagonal(second_prepared.finite_diagonal_distances()),
        first_representatives(first_prepared.finite_duplicate_representatives()),
        second_representatives(second_prepared.finite_duplicate_representatives()),
        first_multiplicities(first_prepared.finite_duplicate_multiplicities()),
        second_multiplicities(second_prepared.finite_duplicate_multiplicities()),
        first_max_diagonal(first_prepared.max_finite_diagonal_distance()),
        second_max_diagonal(second_prepared.max_finite_diagonal_distance()) {
    if (strategy == DistanceStrategy::dense_aos || strategy == DistanceStrategy::dense_soa ||
        strategy == DistanceStrategy::dense_soa_avx2) {
      cross.resize(first.size() * second.size());
      for (std::size_t i = 0; i < first.size(); ++i) {
#if defined(BOTTLENECK_HAVE_AVX2_KERNEL)
        if (strategy == DistanceStrategy::dense_soa_avx2 && cpu_has_avx2()) {
          detail::fill_cross_row_avx2(first_births[i], first_deaths[i], second_births.data(),
                                      second_deaths.data(), second.size(),
                                      cross.data() + i * second.size());
          continue;
        }
#endif
        for (std::size_t j = 0; j < second.size(); ++j) {
          cross[i * second.size() + j] = compute_cross(i, j);
        }
      }
    }
  }

  [[nodiscard]] std::size_t side_size() const noexcept {
    return first.size() + second.size();
  }

  [[nodiscard]] double cross_distance(std::size_t first_index, std::size_t second_index) const {
    if (!cross.empty()) {
      return cross[first_index * second.size() + second_index];
    }
    return compute_cross(first_index, second_index);
  }

  [[nodiscard]] bool edge_allowed(std::size_t left, std::size_t right, double threshold) const {
    const std::size_t n = first.size();
    const std::size_t m = second.size();
    if (left < n) {
      if (right < m) {
        return cross_distance(left, right) <= threshold;
      }
      return right == m + left && first_diagonal[left] <= threshold;
    }

    const std::size_t projected_second = left - n;
    if (right < m) {
      return right == projected_second && second_diagonal[projected_second] <= threshold;
    }
    return true;
  }

  [[nodiscard]] double compute_cross(std::size_t first_index, std::size_t second_index) const {
    if (strategy == DistanceStrategy::dense_soa || strategy == DistanceStrategy::dense_soa_avx2 ||
        strategy == DistanceStrategy::recompute_soa) {
      return (std::max)(std::fabs(first_births[first_index] - second_births[second_index]),
                        std::fabs(first_deaths[first_index] - second_deaths[second_index]));
    }
    return point_distance(first[first_index], second[second_index]);
  }

  const Diagram& first;
  const Diagram& second;
  const std::vector<double>& first_births;
  const std::vector<double>& first_deaths;
  const std::vector<double>& second_births;
  const std::vector<double>& second_deaths;
  const std::vector<std::size_t>& first_birth_order;
  const std::vector<double>& first_sorted_births;
  const std::vector<double>& second_sorted_births;
  const std::vector<std::size_t>& second_birth_order;
  DistanceStrategy strategy;
  const std::vector<double>& first_diagonal;
  const std::vector<double>& second_diagonal;
  const std::vector<std::size_t>& first_representatives;
  const std::vector<std::size_t>& second_representatives;
  const std::vector<std::size_t>& first_multiplicities;
  const std::vector<std::size_t>& second_multiplicities;
  double first_max_diagonal;
  double second_max_diagonal;
  std::vector<double> cross;
};

class ThresholdGraph {
 public:
  struct Cursor {
    std::size_t left = 0;
    std::size_t next = 0;
    std::size_t word_index = 0;
    std::size_t end = 0;
    std::uint64_t word = 0;
  };

  ThresholdGraph(const DistanceTable& table, double threshold, AdjacencyStrategy strategy,
                 SolverStats* stats)
      : table_(table), threshold_(threshold), strategy_(strategy), side_size_(table.side_size()) {
    if (strategy_ == AdjacencyStrategy::adaptive) {
      strategy_ = side_size_ >= 128 ? AdjacencyStrategy::x_sweep_csr
                                    : AdjacencyStrategy::bitset_auto;
    }
    if (strategy_ == AdjacencyStrategy::bitset_auto) {
      strategy_ = side_size_ <= 64    ? AdjacencyStrategy::bitset64
                  : side_size_ <= 128 ? AdjacencyStrategy::bitset128
                  : side_size_ <= 256 ? AdjacencyStrategy::bitset256
                                      : AdjacencyStrategy::dynamic_bitset;
    }
    if (strategy_ == AdjacencyStrategy::bitset64 && side_size_ > 64) {
      strategy_ = AdjacencyStrategy::dynamic_bitset;
    } else if (strategy_ == AdjacencyStrategy::bitset128 && side_size_ > 128) {
      strategy_ = AdjacencyStrategy::dynamic_bitset;
    } else if (strategy_ == AdjacencyStrategy::bitset256 && side_size_ > 256) {
      strategy_ = AdjacencyStrategy::dynamic_bitset;
    }
    if (strategy_ == AdjacencyStrategy::dense_byte) {
      dense_.resize(side_size_ * side_size_);
      for (std::size_t left = 0; left < side_size_; ++left) {
        for_each_neighbor(left, stats, [&](std::size_t right) {
          dense_[left * side_size_ + right] = 1;
        });
      }
    } else if (strategy_ == AdjacencyStrategy::sparse_csr ||
               strategy_ == AdjacencyStrategy::x_sweep_csr) {
      offsets_.reserve(side_size_ + 1);
      offsets_.push_back(0);
      for (std::size_t left = 0; left < side_size_; ++left) {
        const auto append = [&](std::size_t right) {
          sparse_neighbors_.push_back(static_cast<int>(right));
        };
        if (strategy_ == AdjacencyStrategy::x_sweep_csr) {
          for_each_x_sweep_neighbor(left, stats, append);
        } else {
          for_each_neighbor(left, stats, append);
        }
        offsets_.push_back(sparse_neighbors_.size());
      }
      // All projected rows share the suffix [m, m+n). Keep one copy after
      // the explicit CSR rows so the hot traversal still reads consecutive IDs.
      if (!table_.second.empty()) {
        for (std::size_t right = table_.second.size(); right < side_size_; ++right) {
          sparse_neighbors_.push_back(static_cast<int>(right));
        }
      }
    } else if (strategy_ == AdjacencyStrategy::bitset64) {
      bits64_.assign(side_size_, 0);
      for (std::size_t left = 0; left < side_size_; ++left) {
        for_each_neighbor(left, stats, [&](std::size_t right) {
          bits64_[left] |= std::uint64_t{1} << right;
        });
      }
    } else if (strategy_ == AdjacencyStrategy::bitset128) {
      bits128_.resize(side_size_);
      for (std::size_t left = 0; left < side_size_; ++left) {
        for_each_neighbor(left, stats, [&](std::size_t right) {
          bits128_[left][right / 64U] |= std::uint64_t{1} << (right % 64U);
        });
      }
    } else if (strategy_ == AdjacencyStrategy::bitset256) {
      bits256_.resize(side_size_);
      for (std::size_t left = 0; left < side_size_; ++left) {
        for_each_neighbor(left, stats, [&](std::size_t right) {
          bits256_[left][right / 64U] |= std::uint64_t{1} << (right % 64U);
        });
      }
    } else if (strategy_ == AdjacencyStrategy::dynamic_bitset) {
      words_per_row_ = (side_size_ + 63U) / 64U;
      bits_.assign(side_size_ * words_per_row_, 0);
      for (std::size_t left = 0; left < side_size_; ++left) {
        for_each_neighbor(left, stats, [&](std::size_t right) {
          bits_[left * words_per_row_ + right / 64U] |= std::uint64_t{1} << (right % 64U);
        });
      }
    }
  }

  [[nodiscard]] std::size_t size() const noexcept { return side_size_; }

  [[nodiscard]] Cursor cursor(std::size_t left) const {
    Cursor result;
    result.left = left;
    if (strategy_ == AdjacencyStrategy::sparse_csr ||
        strategy_ == AdjacencyStrategy::x_sweep_csr) {
      result.next = offsets_[left];
      result.end = offsets_[left + 1];
    } else if (strategy_ == AdjacencyStrategy::bitset64) {
      result.word = bits64_[left];
    } else if (strategy_ == AdjacencyStrategy::bitset128) {
      result.word = bits128_[left][0];
      result.end = 2;
    } else if (strategy_ == AdjacencyStrategy::bitset256) {
      result.word = bits256_[left][0];
      result.end = 4;
    } else if (strategy_ == AdjacencyStrategy::dynamic_bitset && words_per_row_ != 0) {
      result.word = bits_[left * words_per_row_];
    }
    return result;
  }

  bool next(Cursor& cursor, int& right, SolverStats* stats) const {
    if (strategy_ == AdjacencyStrategy::sparse_csr ||
        strategy_ == AdjacencyStrategy::x_sweep_csr) {
      if (cursor.next == cursor.end) {
        if (cursor.left < table_.first.size() || table_.first.empty() ||
            cursor.end == sparse_neighbors_.size()) {
          return false;
        }
        cursor.next = offsets_.back();
        cursor.end = sparse_neighbors_.size();
      }
      right = sparse_neighbors_[cursor.next++];
      emit(stats);
      return true;
    }
    if (strategy_ == AdjacencyStrategy::bitset64) {
      if (cursor.word == 0) {
        return false;
      }
      const auto bit = static_cast<std::size_t>(std::countr_zero(cursor.word));
      cursor.word &= cursor.word - 1;
      right = static_cast<int>(bit);
      emit(stats);
      return true;
    }
    if (strategy_ == AdjacencyStrategy::bitset128 ||
        strategy_ == AdjacencyStrategy::bitset256) {
      while (cursor.word_index < cursor.end) {
        if (cursor.word != 0) {
          const auto bit = static_cast<std::size_t>(std::countr_zero(cursor.word));
          cursor.word &= cursor.word - 1;
          right = static_cast<int>(cursor.word_index * 64U + bit);
          emit(stats);
          return true;
        }
        ++cursor.word_index;
        if (cursor.word_index < cursor.end) {
          cursor.word = strategy_ == AdjacencyStrategy::bitset128
                            ? bits128_[cursor.left][cursor.word_index]
                            : bits256_[cursor.left][cursor.word_index];
        }
      }
      return false;
    }
    if (strategy_ == AdjacencyStrategy::dynamic_bitset) {
      while (cursor.word_index < words_per_row_) {
        if (cursor.word != 0) {
          const auto bit = static_cast<std::size_t>(std::countr_zero(cursor.word));
          cursor.word &= cursor.word - 1;
          const std::size_t index = cursor.word_index * 64U + bit;
          if (index < side_size_) {
            right = static_cast<int>(index);
            emit(stats);
            return true;
          }
        } else {
          ++cursor.word_index;
          if (cursor.word_index < words_per_row_) {
            cursor.word = bits_[cursor.left * words_per_row_ + cursor.word_index];
          }
        }
      }
      return false;
    }

    while (cursor.next < side_size_) {
      const std::size_t candidate = cursor.next++;
      bool allowed = false;
      if (strategy_ == AdjacencyStrategy::dense_byte) {
        allowed = dense_[cursor.left * side_size_ + candidate] != 0;
      } else {
        allowed = check(cursor.left, candidate, stats);
      }
      if (allowed) {
        right = static_cast<int>(candidate);
        emit(stats);
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] std::size_t degree(std::size_t left, SolverStats* stats) const {
    if (strategy_ == AdjacencyStrategy::sparse_csr ||
        strategy_ == AdjacencyStrategy::x_sweep_csr) {
      const std::size_t n = table_.first.size();
      return offsets_[left + 1] - offsets_[left] + (left >= n ? n : 0);
    }
    if (strategy_ == AdjacencyStrategy::bitset64) {
      return std::popcount(bits64_[left]);
    }
    if (strategy_ == AdjacencyStrategy::bitset128) {
      return std::popcount(bits128_[left][0]) + std::popcount(bits128_[left][1]);
    }
    if (strategy_ == AdjacencyStrategy::bitset256) {
      std::size_t result = 0;
      for (std::uint64_t word : bits256_[left]) {
        result += std::popcount(word);
      }
      return result;
    }
    if (strategy_ == AdjacencyStrategy::dynamic_bitset) {
      std::size_t result = 0;
      for (std::size_t word = 0; word < words_per_row_; ++word) {
        result += std::popcount(bits_[left * words_per_row_ + word]);
      }
      return result;
    }
    if (strategy_ == AdjacencyStrategy::dense_byte) {
      return static_cast<std::size_t>(std::count(
          dense_.begin() + static_cast<std::ptrdiff_t>(left * side_size_),
          dense_.begin() + static_cast<std::ptrdiff_t>((left + 1) * side_size_),
          std::uint8_t{1}));
    }

    std::size_t result = 0;
    for (std::size_t right = 0; right < side_size_; ++right) {
      result += static_cast<std::size_t>(check(left, right, stats));
    }
    return result;
  }

 private:
  template <class Function>
  void for_each_neighbor(std::size_t left, SolverStats* stats, Function&& function) const {
    const std::size_t n = table_.first.size();
    const std::size_t m = table_.second.size();
    if (left < n) {
      for (std::size_t right = 0; right < m; ++right) {
        if (check(left, right, stats)) {
          function(right);
        }
      }
      const std::size_t diagonal_right = m + left;
      if (check(left, diagonal_right, stats)) {
        function(diagonal_right);
      }
      return;
    }

    const std::size_t projected_second = left - n;
    if (check(left, projected_second, stats)) {
      function(projected_second);
    }
    if (strategy_ == AdjacencyStrategy::sparse_csr ||
        strategy_ == AdjacencyStrategy::x_sweep_csr) {
      return;  // The CSR cursor supplies the shared diagonal block.
    }
    for (std::size_t projected_first = 0; projected_first < n; ++projected_first) {
      function(m + projected_first);
    }
  }

  template <class Function>
  void for_each_x_sweep_neighbor(std::size_t left, SolverStats* stats,
                                 Function&& function) const {
    const std::size_t n = table_.first.size();
    const std::size_t m = table_.second.size();
    if (left < n) {
      const double birth = table_.first_births[left];
      const double window = detail::enclosing_radius(threshold_);
      const double lower = birth - window;
      const double upper = birth + window;
      auto begin = std::lower_bound(table_.second_sorted_births.begin(),
                                    table_.second_sorted_births.end(), lower);
      const auto end = std::upper_bound(begin, table_.second_sorted_births.end(), upper);
      for (; begin != end; ++begin) {
        const std::size_t position =
            static_cast<std::size_t>(begin - table_.second_sorted_births.begin());
        const std::size_t right = table_.second_birth_order[position];
        if (stats != nullptr) {
          ++stats->adjacency_checks;
        }
        if (std::fabs(table_.first_births[left] - table_.second_births[right]) <= threshold_ &&
            std::fabs(table_.first_deaths[left] - table_.second_deaths[right]) <= threshold_) {
          function(right);
        }
      }
      const std::size_t diagonal_right = m + left;
      if (check(left, diagonal_right, stats)) {
        function(diagonal_right);
      }
      return;
    }

    for_each_neighbor(left, stats, function);
  }

  bool check(std::size_t left, std::size_t right, SolverStats* stats) const {
    if (stats != nullptr) {
      ++stats->adjacency_checks;
    }
    return table_.edge_allowed(left, right, threshold_);
  }

  static void emit(SolverStats* stats) {
    if (stats != nullptr) {
      ++stats->emitted_edges;
    }
  }

  const DistanceTable& table_;
  double threshold_;
  AdjacencyStrategy strategy_;
  std::size_t side_size_;
  std::size_t words_per_row_ = 0;
  std::vector<std::uint8_t> dense_;
  std::vector<std::size_t> offsets_;
  std::vector<int> sparse_neighbors_;
  std::vector<std::uint64_t> bits64_;
  std::vector<std::array<std::uint64_t, 2>> bits128_;
  std::vector<std::array<std::uint64_t, 4>> bits256_;
  std::vector<std::uint64_t> bits_;
};

void fill_vertex_order(const ThresholdGraph& graph, VertexOrder order, SolverStats* stats,
                       std::vector<int>& vertices, std::vector<std::size_t>& degrees) {
  vertices.resize(graph.size());
  std::iota(vertices.begin(), vertices.end(), 0);
  if (order == VertexOrder::degree_ascending) {
    degrees.resize(graph.size());
    for (std::size_t vertex = 0; vertex < graph.size(); ++vertex) {
      degrees[vertex] = graph.degree(vertex, stats);
    }
    std::stable_sort(vertices.begin(), vertices.end(), [&](int first, int second) {
      return degrees[static_cast<std::size_t>(first)] < degrees[static_cast<std::size_t>(second)];
    });
  }
}

std::vector<int> vertex_order(const ThresholdGraph& graph, VertexOrder order, SolverStats* stats) {
  std::vector<int> vertices;
  std::vector<std::size_t> degrees;
  fill_vertex_order(graph, order, stats, vertices, degrees);
  return vertices;
}

bool kuhn_dfs(int left, const ThresholdGraph& graph, std::vector<int>& match_left,
              std::vector<int>& match_right, std::vector<std::uint32_t>& seen,
              std::uint32_t generation, SolverStats* stats) {
  auto cursor = graph.cursor(static_cast<std::size_t>(left));
  int right = 0;
  while (graph.next(cursor, right, stats)) {
    if (seen[static_cast<std::size_t>(right)] == generation) {
      continue;
    }
    seen[static_cast<std::size_t>(right)] = generation;
    const int previous = match_right[static_cast<std::size_t>(right)];
    if (previous == unmatched ||
        kuhn_dfs(previous, graph, match_left, match_right, seen, generation, stats)) {
      match_left[static_cast<std::size_t>(left)] = right;
      match_right[static_cast<std::size_t>(right)] = left;
      return true;
    }
  }
  return false;
}

void greedy_initialize(const ThresholdGraph& graph, const std::vector<int>& vertices,
                       std::vector<int>& match_left, std::vector<int>& match_right,
                       SolverStats* stats) {
  for (int left : vertices) {
    auto cursor = graph.cursor(static_cast<std::size_t>(left));
    int right = 0;
    while (graph.next(cursor, right, stats)) {
      if (match_right[static_cast<std::size_t>(right)] == unmatched) {
        match_left[static_cast<std::size_t>(left)] = right;
        match_right[static_cast<std::size_t>(right)] = left;
        break;
      }
    }
  }
}

struct KuhnWorkspace {
  std::vector<int> vertices;
  std::vector<std::size_t> degrees;
  std::vector<int> match_left;
  std::vector<int> match_right;
  std::vector<std::uint32_t> seen;
};

bool perfect_matching_kuhn(const ThresholdGraph& graph, VertexOrder order, bool greedy, bool reuse,
                           SolverStats* stats) {
  KuhnWorkspace local_workspace;
  static thread_local KuhnWorkspace reusable_workspace;
  KuhnWorkspace& workspace = reuse ? reusable_workspace : local_workspace;
  fill_vertex_order(graph, order, stats, workspace.vertices, workspace.degrees);
  workspace.match_left.assign(graph.size(), unmatched);
  workspace.match_right.assign(graph.size(), unmatched);
  if (greedy) {
    greedy_initialize(graph, workspace.vertices, workspace.match_left, workspace.match_right, stats);
  }
  workspace.seen.assign(graph.size(), 0);
  std::uint32_t generation = 0;
  for (int left : workspace.vertices) {
    if (workspace.match_left[static_cast<std::size_t>(left)] != unmatched) {
      continue;
    }
    if (stats != nullptr) {
      ++stats->augment_searches;
    }
    ++generation;
    if (generation == 0) {
      std::fill(workspace.seen.begin(), workspace.seen.end(), 0);
      generation = 1;
    }
    if (!kuhn_dfs(left, graph, workspace.match_left, workspace.match_right, workspace.seen,
                  generation, stats)) {
      return false;
    }
  }
  return true;
}

bool fixed_kuhn_dfs(int left, const ThresholdGraph& graph, std::array<int, 256>& match_left,
                    std::array<int, 256>& match_right,
                    std::array<std::uint32_t, 256>& seen, std::uint32_t generation,
                    SolverStats* stats) {
  auto cursor = graph.cursor(static_cast<std::size_t>(left));
  int right = 0;
  while (graph.next(cursor, right, stats)) {
    const auto right_index = static_cast<std::size_t>(right);
    if (seen[right_index] == generation) {
      continue;
    }
    seen[right_index] = generation;
    const int previous = match_right[right_index];
    if (previous == unmatched ||
        fixed_kuhn_dfs(previous, graph, match_left, match_right, seen, generation, stats)) {
      match_left[static_cast<std::size_t>(left)] = right;
      match_right[right_index] = left;
      return true;
    }
  }
  return false;
}

bool perfect_matching_fixed_greedy_kuhn(const ThresholdGraph& graph, VertexOrder order,
                                        SolverStats* stats) {
  if (graph.size() > 256) {
    return perfect_matching_kuhn(graph, order, true, true, stats);
  }
  std::array<int, 256> vertices{};
  std::array<std::size_t, 256> degrees{};
  std::array<int, 256> match_left{};
  std::array<int, 256> match_right{};
  std::array<std::uint32_t, 256> seen{};
  std::fill_n(match_left.begin(), graph.size(), unmatched);
  std::fill_n(match_right.begin(), graph.size(), unmatched);
  for (std::size_t index = 0; index < graph.size(); ++index) {
    vertices[index] = static_cast<int>(index);
    if (order == VertexOrder::degree_ascending) {
      degrees[index] = graph.degree(index, stats);
    }
  }
  if (order == VertexOrder::degree_ascending) {
    std::stable_sort(vertices.begin(), vertices.begin() + static_cast<std::ptrdiff_t>(graph.size()),
                     [&](int first, int second) {
      return degrees[static_cast<std::size_t>(first)] <
             degrees[static_cast<std::size_t>(second)];
    });
  }
  for (std::size_t index = 0; index < graph.size(); ++index) {
    const int left = vertices[index];
    auto cursor = graph.cursor(static_cast<std::size_t>(left));
    int right = 0;
    while (graph.next(cursor, right, stats)) {
      if (match_right[static_cast<std::size_t>(right)] == unmatched) {
        match_left[static_cast<std::size_t>(left)] = right;
        match_right[static_cast<std::size_t>(right)] = left;
        break;
      }
    }
  }
  std::uint32_t generation = 0;
  for (std::size_t index = 0; index < graph.size(); ++index) {
    const int left = vertices[index];
    if (match_left[static_cast<std::size_t>(left)] != unmatched) {
      continue;
    }
    if (stats != nullptr) {
      ++stats->augment_searches;
    }
    ++generation;
    if (!fixed_kuhn_dfs(left, graph, match_left, match_right, seen, generation, stats)) {
      return false;
    }
  }
  return true;
}

struct MaterializedBitGraph {
  explicit MaterializedBitGraph(const ThresholdGraph& graph, SolverStats* stats)
      : size(graph.size()), words((size + 63U) / 64U), forward(size * words, 0),
        reverse(size * words, 0), degree_left(size, 0), degree_right(size, 0) {
    for (std::size_t left = 0; left < size; ++left) {
      auto cursor = graph.cursor(left);
      int right_value = 0;
      while (graph.next(cursor, right_value, stats)) {
        const auto right = static_cast<std::size_t>(right_value);
        forward[left * words + right / 64U] |= std::uint64_t{1} << (right % 64U);
        reverse[right * words + left / 64U] |= std::uint64_t{1} << (left % 64U);
        ++degree_left[left];
        ++degree_right[right];
      }
    }
  }

  template <class Function>
  void for_each(const std::vector<std::uint64_t>& rows, std::size_t row,
                const std::vector<std::uint64_t>& active, Function&& function) const {
    for (std::size_t word_index = 0; word_index < words; ++word_index) {
      std::uint64_t word = rows[row * words + word_index] & active[word_index];
      while (word != 0) {
        const std::size_t bit = static_cast<std::size_t>(std::countr_zero(word));
        function(word_index * 64U + bit);
        word &= word - 1;
      }
    }
  }

  [[nodiscard]] int first(const std::vector<std::uint64_t>& rows, std::size_t row,
                          const std::vector<std::uint64_t>& active) const {
    for (std::size_t word_index = 0; word_index < words; ++word_index) {
      const std::uint64_t word = rows[row * words + word_index] & active[word_index];
      if (word != 0) {
        return static_cast<int>(word_index * 64U +
                                static_cast<std::size_t>(std::countr_zero(word)));
      }
    }
    return unmatched;
  }

  std::size_t size;
  std::size_t words;
  std::vector<std::uint64_t> forward;
  std::vector<std::uint64_t> reverse;
  std::vector<std::size_t> degree_left;
  std::vector<std::size_t> degree_right;
};

std::vector<std::uint64_t> full_mask(std::size_t size) {
  std::vector<std::uint64_t> result((size + 63U) / 64U, ~std::uint64_t{0});
  if (!result.empty() && size % 64U != 0) {
    result.back() = (std::uint64_t{1} << (size % 64U)) - 1;
  }
  return result;
}

bool mask_contains(const std::vector<std::uint64_t>& mask, std::size_t index) {
  return (mask[index / 64U] & (std::uint64_t{1} << (index % 64U))) != 0;
}

void mask_remove(std::vector<std::uint64_t>& mask, std::size_t index) {
  mask[index / 64U] &= ~(std::uint64_t{1} << (index % 64U));
}

bool reduced_bit_kuhn_dfs(int left, const MaterializedBitGraph& graph,
                          const std::vector<std::uint64_t>& active_left,
                          const std::vector<std::uint64_t>& active_right,
                          std::vector<int>& match_right, std::vector<std::uint32_t>& seen,
                          std::uint32_t generation, SolverStats* stats) {
  const std::size_t left_index = static_cast<std::size_t>(left);
  for (std::size_t word_index = 0; word_index < graph.words; ++word_index) {
    std::uint64_t word = graph.forward[left_index * graph.words + word_index] &
                         active_right[word_index];
    while (word != 0) {
      const std::size_t bit = static_cast<std::size_t>(std::countr_zero(word));
      const std::size_t right = word_index * 64U + bit;
      word &= word - 1;
      if (stats != nullptr) {
        ++stats->emitted_edges;
      }
      if (seen[right] == generation) {
        continue;
      }
      seen[right] = generation;
      const int previous = match_right[right];
      if (previous == unmatched ||
          (mask_contains(active_left, static_cast<std::size_t>(previous)) &&
           reduced_bit_kuhn_dfs(previous, graph, active_left, active_right, match_right, seen,
                                generation, stats))) {
        match_right[right] = left;
        return true;
      }
    }
  }
  return false;
}

bool perfect_matching_constraint_kuhn(const ThresholdGraph& threshold_graph, VertexOrder order,
                                      SolverStats* stats) {
  MaterializedBitGraph graph(threshold_graph, stats);
  std::vector<std::uint64_t> active_left = full_mask(graph.size);
  std::vector<std::uint64_t> active_right = full_mask(graph.size);
  std::vector<std::size_t> queue;
  queue.reserve(graph.size * 2);
  for (std::size_t index = 0; index < graph.size; ++index) {
    if (graph.degree_left[index] == 0 || graph.degree_right[index] == 0) {
      return false;
    }
    if (graph.degree_left[index] == 1) {
      queue.push_back(index);
    }
    if (graph.degree_right[index] == 1) {
      queue.push_back(graph.size + index);
    }
  }

  std::size_t active_count = graph.size;
  for (std::size_t head = 0; head < queue.size(); ++head) {
    if (stats != nullptr) {
      ++stats->constraint_rounds;
    }
    const bool is_right = queue[head] >= graph.size;
    const std::size_t vertex = is_right ? queue[head] - graph.size : queue[head];
    if (is_right) {
      if (!mask_contains(active_right, vertex) || graph.degree_right[vertex] != 1) {
        continue;
      }
    } else if (!mask_contains(active_left, vertex) || graph.degree_left[vertex] != 1) {
      continue;
    }

    const int left_value = is_right ? graph.first(graph.reverse, vertex, active_left)
                                    : static_cast<int>(vertex);
    const int right_value = is_right ? static_cast<int>(vertex)
                                     : graph.first(graph.forward, vertex, active_right);
    if (left_value == unmatched || right_value == unmatched) {
      return false;
    }
    const auto left = static_cast<std::size_t>(left_value);
    const auto right = static_cast<std::size_t>(right_value);
    mask_remove(active_left, left);
    mask_remove(active_right, right);
    graph.degree_left[left] = 0;
    graph.degree_right[right] = 0;
    --active_count;
    if (stats != nullptr) {
      ++stats->forced_matches;
    }

    graph.for_each(graph.forward, left, active_right, [&](std::size_t neighbor_right) {
      if (--graph.degree_right[neighbor_right] <= 1) {
        queue.push_back(graph.size + neighbor_right);
      }
    });
    graph.for_each(graph.reverse, right, active_left, [&](std::size_t neighbor_left) {
      if (--graph.degree_left[neighbor_left] <= 1) {
        queue.push_back(neighbor_left);
      }
    });
  }

  if (active_count == 0) {
    return true;
  }
  for (std::size_t index = 0; index < graph.size; ++index) {
    if ((mask_contains(active_left, index) && graph.degree_left[index] == 0) ||
        (mask_contains(active_right, index) && graph.degree_right[index] == 0)) {
      return false;
    }
  }

  std::vector<int> vertices;
  vertices.reserve(active_count);
  for (std::size_t left = 0; left < graph.size; ++left) {
    if (mask_contains(active_left, left)) {
      vertices.push_back(static_cast<int>(left));
    }
  }
  if (order == VertexOrder::degree_ascending) {
    std::stable_sort(vertices.begin(), vertices.end(), [&](int first, int second) {
      return graph.degree_left[static_cast<std::size_t>(first)] <
             graph.degree_left[static_cast<std::size_t>(second)];
    });
  }

  std::vector<int> match_right(graph.size, unmatched);
  std::vector<std::uint32_t> seen(graph.size, 0);
  std::uint32_t generation = 0;
  for (int left : vertices) {
    if (stats != nullptr) {
      ++stats->augment_searches;
    }
    ++generation;
    if (!reduced_bit_kuhn_dfs(left, graph, active_left, active_right, match_right, seen,
                              generation, stats)) {
      return false;
    }
  }
  return true;
}

bool perfect_matching_component_kuhn(const ThresholdGraph& threshold_graph, VertexOrder order,
                                     SolverStats* stats) {
  MaterializedBitGraph graph(threshold_graph, stats);
  const auto all_vertices = full_mask(graph.size);
  std::vector<int> left_component(graph.size, unmatched);
  std::vector<int> right_component(graph.size, unmatched);
  std::vector<std::vector<int>> component_left_vertices;
  std::vector<std::size_t> queue;
  queue.reserve(graph.size * 2);

  for (std::size_t index = 0; index < graph.size; ++index) {
    if (graph.degree_left[index] == 0 || graph.degree_right[index] == 0) {
      if (stats != nullptr) {
        ++stats->component_rejects;
      }
      return false;
    }
  }

  for (std::size_t seed = 0; seed < graph.size; ++seed) {
    if (left_component[seed] != unmatched) {
      continue;
    }
    const int component = static_cast<int>(component_left_vertices.size());
    component_left_vertices.emplace_back();
    queue.clear();
    queue.push_back(seed);
    left_component[seed] = component;
    std::size_t left_count = 0;
    std::size_t right_count = 0;
    for (std::size_t head = 0; head < queue.size(); ++head) {
      const std::size_t encoded = queue[head];
      if (encoded < graph.size) {
        const std::size_t left = encoded;
        ++left_count;
        component_left_vertices.back().push_back(static_cast<int>(left));
        graph.for_each(graph.forward, left, all_vertices, [&](std::size_t right) {
          if (right_component[right] == unmatched) {
            right_component[right] = component;
            queue.push_back(graph.size + right);
          }
        });
      } else {
        const std::size_t right = encoded - graph.size;
        ++right_count;
        graph.for_each(graph.reverse, right, all_vertices, [&](std::size_t left) {
          if (left_component[left] == unmatched) {
            left_component[left] = component;
            queue.push_back(left);
          }
        });
      }
    }
    if (stats != nullptr) {
      ++stats->component_count;
      stats->largest_component_vertices =
          (std::max)(stats->largest_component_vertices,
                     static_cast<std::uint64_t>(left_count + right_count));
    }
    if (left_count != right_count) {
      if (stats != nullptr) {
        ++stats->component_rejects;
      }
      return false;
    }
  }

  std::vector<int> match_right(graph.size, unmatched);
  std::vector<std::uint32_t> seen(graph.size, 0);
  std::uint32_t generation = 0;
  for (auto& vertices : component_left_vertices) {
    if (order == VertexOrder::degree_ascending) {
      std::stable_sort(vertices.begin(), vertices.end(), [&](int first, int second) {
        return graph.degree_left[static_cast<std::size_t>(first)] <
               graph.degree_left[static_cast<std::size_t>(second)];
      });
    }
    for (int left : vertices) {
      if (stats != nullptr) {
        ++stats->augment_searches;
      }
      ++generation;
      if (!reduced_bit_kuhn_dfs(left, graph, all_vertices, all_vertices, match_right, seen,
                                generation, stats)) {
        return false;
      }
    }
  }
  return true;
}

bool hk_bfs(const ThresholdGraph& graph, const std::vector<int>& match_left,
            const std::vector<int>& match_right, std::vector<int>& distance,
            const std::vector<int>& order, SolverStats* stats) {
  std::vector<int> queue;
  queue.reserve(graph.size());
  for (int left : order) {
    if (match_left[static_cast<std::size_t>(left)] == unmatched) {
      distance[static_cast<std::size_t>(left)] = 0;
      queue.push_back(left);
    } else {
      distance[static_cast<std::size_t>(left)] = unmatched;
    }
  }

  bool found_free_right = false;
  for (std::size_t head = 0; head < queue.size(); ++head) {
    const int left = queue[head];
    auto cursor = graph.cursor(static_cast<std::size_t>(left));
    int right = 0;
    while (graph.next(cursor, right, stats)) {
      const int next_left = match_right[static_cast<std::size_t>(right)];
      if (next_left == unmatched) {
        found_free_right = true;
      } else if (distance[static_cast<std::size_t>(next_left)] == unmatched) {
        distance[static_cast<std::size_t>(next_left)] =
            distance[static_cast<std::size_t>(left)] + 1;
        queue.push_back(next_left);
      }
    }
  }
  return found_free_right;
}

bool hk_dfs(int left, const ThresholdGraph& graph, std::vector<int>& match_left,
            std::vector<int>& match_right, std::vector<int>& distance, SolverStats* stats) {
  auto cursor = graph.cursor(static_cast<std::size_t>(left));
  int right = 0;
  while (graph.next(cursor, right, stats)) {
    const int next_left = match_right[static_cast<std::size_t>(right)];
    if (next_left == unmatched ||
        (distance[static_cast<std::size_t>(next_left)] == distance[static_cast<std::size_t>(left)] + 1 &&
         hk_dfs(next_left, graph, match_left, match_right, distance, stats))) {
      match_left[static_cast<std::size_t>(left)] = right;
      match_right[static_cast<std::size_t>(right)] = left;
      return true;
    }
  }
  distance[static_cast<std::size_t>(left)] = unmatched;
  return false;
}

bool perfect_matching_hopcroft_karp(const ThresholdGraph& graph, VertexOrder order, bool greedy,
                                    SolverStats* stats) {
  const auto vertices = vertex_order(graph, order, stats);
  std::vector<int> match_left(graph.size(), unmatched);
  std::vector<int> match_right(graph.size(), unmatched);
  std::vector<int> distance(graph.size(), unmatched);
  if (greedy) {
    greedy_initialize(graph, vertices, match_left, match_right, stats);
  }
  std::size_t matching_size = static_cast<std::size_t>(
      std::count_if(match_left.begin(), match_left.end(), [](int value) { return value != unmatched; }));

  while (hk_bfs(graph, match_left, match_right, distance, vertices, stats)) {
    if (stats != nullptr) {
      ++stats->bfs_phases;
    }
    bool augmented = false;
    for (int left : vertices) {
      if (match_left[static_cast<std::size_t>(left)] == unmatched) {
        if (stats != nullptr) {
          ++stats->augment_searches;
        }
        if (hk_dfs(left, graph, match_left, match_right, distance, stats)) {
          ++matching_size;
          augmented = true;
        }
      }
    }
    if (!augmented) {
      break;
    }
  }
  return matching_size == graph.size();
}

struct FlowEdge {
  int target;
  int reverse;
  int capacity;
};

class Dinic {
 public:
  explicit Dinic(std::size_t size) : edges_(size), level_(size), cursor_(size) {}

  void add_edge(int source, int target, int capacity) {
    const int source_reverse = static_cast<int>(edges_[static_cast<std::size_t>(target)].size());
    const int target_reverse = static_cast<int>(edges_[static_cast<std::size_t>(source)].size());
    edges_[static_cast<std::size_t>(source)].push_back({target, source_reverse, capacity});
    edges_[static_cast<std::size_t>(target)].push_back({source, target_reverse, 0});
  }

  int max_flow(int source, int sink, SolverStats* stats) {
    int result = 0;
    while (build_levels(source, sink, stats)) {
      std::fill(cursor_.begin(), cursor_.end(), 0);
      while (const int pushed = push(source, sink, std::numeric_limits<int>::max(), stats)) {
        result += pushed;
      }
    }
    return result;
  }

 private:
  bool build_levels(int source, int sink, SolverStats* stats) {
    std::fill(level_.begin(), level_.end(), unmatched);
    std::vector<int> queue;
    queue.reserve(edges_.size());
    level_[static_cast<std::size_t>(source)] = 0;
    queue.push_back(source);
    for (std::size_t head = 0; head < queue.size(); ++head) {
      const int vertex = queue[head];
      for (const FlowEdge& edge : edges_[static_cast<std::size_t>(vertex)]) {
        if (edge.capacity > 0 && level_[static_cast<std::size_t>(edge.target)] == unmatched) {
          level_[static_cast<std::size_t>(edge.target)] =
              level_[static_cast<std::size_t>(vertex)] + 1;
          queue.push_back(edge.target);
        }
      }
    }
    if (stats != nullptr) {
      ++stats->bfs_phases;
    }
    return level_[static_cast<std::size_t>(sink)] != unmatched;
  }

  int push(int vertex, int sink, int flow, SolverStats* stats) {
    if (vertex == sink) {
      return flow;
    }
    auto& adjacency = edges_[static_cast<std::size_t>(vertex)];
    for (std::size_t& index = cursor_[static_cast<std::size_t>(vertex)]; index < adjacency.size();
         ++index) {
      FlowEdge& edge = adjacency[index];
      if (edge.capacity == 0 ||
          level_[static_cast<std::size_t>(edge.target)] !=
              level_[static_cast<std::size_t>(vertex)] + 1) {
        continue;
      }
      if (stats != nullptr) {
        ++stats->emitted_edges;
      }
      const int pushed = push(edge.target, sink, (std::min)(flow, edge.capacity), stats);
      if (pushed != 0) {
        edge.capacity -= pushed;
        edges_[static_cast<std::size_t>(edge.target)][static_cast<std::size_t>(edge.reverse)]
            .capacity += pushed;
        return pushed;
      }
    }
    return 0;
  }

  std::vector<std::vector<FlowEdge>> edges_;
  std::vector<int> level_;
  std::vector<std::size_t> cursor_;
};

int flow_capacity(std::size_t value);

bool mandatory_flow_within(const DistanceTable& table, double threshold, SolverStats* stats) {
  const std::size_t n = table.first.size();
  const std::size_t m = table.second.size();
  const int source = static_cast<int>(n + m);
  const int sink = source + 1;
  const int super_source = sink + 1;
  const int super_sink = super_source + 1;
  Dinic flow(static_cast<std::size_t>(super_sink + 1));
  std::vector<int> demand(static_cast<std::size_t>(super_sink + 1), 0);

  const auto add_bounded_edge = [&](int from, int to, int lower, int upper) {
    flow.add_edge(from, to, upper - lower);
    demand[static_cast<std::size_t>(from)] -= lower;
    demand[static_cast<std::size_t>(to)] += lower;
  };

  for (std::size_t left = 0; left < n; ++left) {
    const int mandatory = table.first_diagonal[left] > threshold ? 1 : 0;
    add_bounded_edge(source, static_cast<int>(left), mandatory, 1);
  }
  for (std::size_t right = 0; right < m; ++right) {
    const int mandatory = table.second_diagonal[right] > threshold ? 1 : 0;
    add_bounded_edge(static_cast<int>(n + right), sink, mandatory, 1);
  }
  for (std::size_t left = 0; left < n; ++left) {
    for (std::size_t right = 0; right < m; ++right) {
      if (stats != nullptr) {
        ++stats->adjacency_checks;
      }
      if (table.cross_distance(left, right) <= threshold) {
        flow.add_edge(static_cast<int>(left), static_cast<int>(n + right), 1);
      }
    }
  }
  flow.add_edge(sink, source, static_cast<int>(n + m));

  int required = 0;
  for (int vertex = 0; vertex <= sink; ++vertex) {
    if (demand[static_cast<std::size_t>(vertex)] > 0) {
      flow.add_edge(super_source, vertex, demand[static_cast<std::size_t>(vertex)]);
      required += demand[static_cast<std::size_t>(vertex)];
    } else if (demand[static_cast<std::size_t>(vertex)] < 0) {
      flow.add_edge(vertex, super_sink, -demand[static_cast<std::size_t>(vertex)]);
    }
  }
  return flow.max_flow(super_source, super_sink, stats) == required;
}

// A matching covering the mandatory left vertices and another covering the
// mandatory right vertices are sufficient. Their union consists of alternating
// paths and cycles. On each path choose the color covering the required ends:
// opposite colors at the ends imply both ends are on the same side, so at
// most one of them can be mandatory. Either color works on a cycle.
bool mandatory_sparse_flow_within(const DistanceTable& table, double threshold,
                                  std::size_t left, std::size_t right, bool packed,
                                  SolverStats* stats, std::vector<int>& scratch) {
  if (stats != nullptr) {
    stats->mandatory_vertices += left + right;
    stats->optional_pairs_pruned +=
        static_cast<std::uint64_t>(table.first.size() - left) * (table.second.size() - right);
  }
  if (left > table.second.size() || right > table.first.size()) {
    return false;
  }

  // Search the unit-capacity residual graph lazily. Only target vertices need
  // a predecessor: each occupied target has exactly one outgoing matched edge.
  const double window = detail::enclosing_radius(threshold);
  std::vector<std::uint64_t> masks;
  const auto cover = [&](bool reverse) {
    const auto& births = reverse ? table.second_births : table.first_births;
    const auto& diagonal = reverse ? table.second_diagonal : table.first_diagonal;
    const auto& sorted = reverse ? table.first_sorted_births : table.second_sorted_births;
    const auto& order = reverse ? table.first_birth_order : table.second_birth_order;
    constexpr int unseen = -2;
    const std::size_t size = order.size();
    const std::size_t words = (size + 63) / 64;
    if (packed) {
      // Only real-to-real edges need storage. The last row tracks targets
      // not yet visited by the current search.
      masks.assign((births.size() + 1) * words, 0);
    }
    scratch.resize(3 * size);
    int* match = scratch.data();
    int* parent = match + size;
    int* queue = parent + size;
    std::fill_n(match, size, unmatched);
    std::fill_n(parent, size, unseen);
    for (std::size_t start = 0; start < births.size(); ++start) {
      if (diagonal[start] <= threshold) {
        continue;
      }
      if (stats != nullptr) {
        ++stats->augment_searches;
      }
      if (packed) {
        // Build each mandatory row once, before it can occur in a path.
        for (std::size_t w = 0; w < words; ++w) {
          std::uint64_t bits = 0;
          const std::size_t end = (std::min)(size, 64 * (w + 1));
          for (std::size_t j = 64 * w; j < end; ++j) {
            const double d = reverse ? table.cross_distance(j, start)
                                     : table.cross_distance(start, j);
            bits |= static_cast<std::uint64_t>(d <= threshold) << (j % 64);
          }
          masks[start * words + w] = bits;
        }
        if (stats != nullptr) {
          stats->adjacency_checks += size;
        }
        std::fill_n(masks.data() + births.size() * words, words, ~std::uint64_t{0});
      }
      std::size_t head = 0;
      std::size_t tail = 0;
      int previous = unmatched;
      int free_target = unmatched;
      for (;;) {
        const std::size_t source =
            previous == unmatched ? start : static_cast<std::size_t>(match[previous]);
        const auto visit = [&](std::size_t target) {
          if (stats != nullptr) {
            ++stats->capacity_edges;
            ++stats->emitted_edges;
          }
          parent[target] = previous;
          queue[tail++] = static_cast<int>(target);
          if (match[target] == unmatched) {
            free_target = static_cast<int>(target);
          }
        };
        if (packed) {
          auto* remaining = masks.data() + births.size() * words;
          for (std::size_t w = 0; w < words && free_target == unmatched; ++w) {
            auto edges = masks[source * words + w] & remaining[w];
            remaining[w] ^= edges;
            while (edges != 0 && free_target == unmatched) {
              visit(w * 64 + std::countr_zero(edges));
              edges &= edges - 1;
            }
          }
        } else {
          const double birth = births[source];
          auto it = std::lower_bound(sorted.begin(), sorted.end(), birth - window);
          for (; it != sorted.end() && *it <= birth + window; ++it) {
            const std::size_t target = order[static_cast<std::size_t>(it - sorted.begin())];
            if (parent[target] != unseen) {
              continue;
            }
            if (stats != nullptr) {
              ++stats->x_window_candidates;
              ++stats->adjacency_checks;
            }
            const double d = reverse ? table.cross_distance(target, source)
                                     : table.cross_distance(source, target);
            if (d <= threshold) {
              visit(target);
              if (free_target != unmatched) {
                break;
              }
            }
          }
        }
        if (free_target != unmatched) {
          break;
        }
        if (head == tail) {
          return false;
        }
        previous = queue[head++];
      }
      for (int target = free_target; target != unmatched; target = parent[target]) {
        const int from = parent[target];
        match[target] = from == unmatched ? static_cast<int>(start) : match[from];
      }
      for (std::size_t i = 0; i < tail; ++i) {
        parent[queue[i]] = unseen;
      }
    }
    return true;
  };
  // A cover using every target already satisfies the other direction.
  if (left == table.second.size()) {
    return left == 0 || cover(false);
  }
  if (right == table.first.size()) {
    return right == 0 || cover(true);
  }
  return (left == 0 || cover(false)) && (right == 0 || cover(true));
}

int flow_capacity(std::size_t value) {
  if (value > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
    throw std::overflow_error("diagram multiplicity exceeds flow capacity");
  }
  return static_cast<int>(value);
}

bool multiplicity_flow_within(const DistanceTable& table, double threshold,
                              SolverStats* stats) {
  const std::size_t n = table.first_representatives.size();
  const std::size_t m = table.second_representatives.size();
  const int source = static_cast<int>(n + m);
  const int sink = source + 1;
  const int super_source = sink + 1;
  const int super_sink = super_source + 1;
  Dinic flow(static_cast<std::size_t>(super_sink + 1));
  std::vector<int> demand(static_cast<std::size_t>(super_sink + 1), 0);

  const auto add_bounded_edge = [&](int from, int to, int lower, int upper) {
    flow.add_edge(from, to, upper - lower);
    demand[static_cast<std::size_t>(from)] -= lower;
    demand[static_cast<std::size_t>(to)] += lower;
  };

  if (stats != nullptr) {
    stats->multiplicity_groups += n + m;
    stats->multiplicity_points_removed +=
        table.first.size() + table.second.size() - n - m;
  }
  for (std::size_t group = 0; group < n; ++group) {
    const std::size_t point = table.first_representatives[group];
    const int capacity = flow_capacity(table.first_multiplicities[group]);
    const int mandatory = table.first_diagonal[point] > threshold ? capacity : 0;
    add_bounded_edge(source, static_cast<int>(group), mandatory, capacity);
  }
  for (std::size_t group = 0; group < m; ++group) {
    const std::size_t point = table.second_representatives[group];
    const int capacity = flow_capacity(table.second_multiplicities[group]);
    const int mandatory = table.second_diagonal[point] > threshold ? capacity : 0;
    add_bounded_edge(static_cast<int>(n + group), sink, mandatory, capacity);
  }
  for (std::size_t left_group = 0; left_group < n; ++left_group) {
    const std::size_t left = table.first_representatives[left_group];
    for (std::size_t right_group = 0; right_group < m; ++right_group) {
      const std::size_t right = table.second_representatives[right_group];
      if (stats != nullptr) {
        ++stats->adjacency_checks;
      }
      if (table.cross_distance(left, right) <= threshold) {
        const int capacity = flow_capacity((std::min)(table.first_multiplicities[left_group],
                                                      table.second_multiplicities[right_group]));
        flow.add_edge(static_cast<int>(left_group), static_cast<int>(n + right_group), capacity);
        if (stats != nullptr) {
          ++stats->capacity_edges;
        }
      }
    }
  }
  flow.add_edge(sink, source, flow_capacity(table.first.size() + table.second.size()));

  int required = 0;
  for (int vertex = 0; vertex <= sink; ++vertex) {
    if (demand[static_cast<std::size_t>(vertex)] > 0) {
      flow.add_edge(super_source, vertex, demand[static_cast<std::size_t>(vertex)]);
      required += demand[static_cast<std::size_t>(vertex)];
    } else if (demand[static_cast<std::size_t>(vertex)] < 0) {
      flow.add_edge(vertex, super_sink, -demand[static_cast<std::size_t>(vertex)]);
    }
  }
  return flow.max_flow(super_source, super_sink, stats) == required;
}

double sampled_cross_density(const DistanceTable& table, double threshold, SolverStats* stats) {
  const std::size_t total = table.first.size() * table.second.size();
  if (total == 0) {
    return 0.0;
  }
  const std::size_t sample_count = (std::min)(std::size_t{256}, total);
  std::size_t allowed = 0;
  for (std::size_t sample = 0; sample < sample_count; ++sample) {
    const std::size_t flat = sample * total / sample_count;
    const std::size_t left = flat / table.second.size();
    // A linear stride alone probes only column zero for common square sizes.
    // An odd stride permutes the 256 column samples.
    const auto offset = (sample * 37 % sample_count) * table.second.size() / sample_count;
    const std::size_t right = (flat + offset) % table.second.size();
    if (stats != nullptr) {
      ++stats->adjacency_checks;
    }
    allowed += static_cast<std::size_t>(table.cross_distance(left, right) <= threshold);
  }
  return static_cast<double>(allowed) / static_cast<double>(sample_count);
}

bool finite_within(const DistanceTable& table, double threshold, const SolverConfig& config,
                    SolverStats* stats, std::vector<int>& scratch) {
  if (table.side_size() == 0) {
    return true;
  }
  if (std::fabs(table.first_max_diagonal - table.second_max_diagonal) > threshold) {
    if (stats != nullptr) {
      ++stats->lower_bound_rejects;
    }
    return false;
  }
  MatcherStrategy matcher = config.matcher;
  if (matcher == MatcherStrategy::mandatory_sparse_flow ||
      (matcher == MatcherStrategy::adaptive && table.side_size() >= 384)) {
    const auto required = [threshold](const std::vector<double>& diagonal) {
      return static_cast<std::size_t>(std::count_if(
          diagonal.begin(), diagonal.end(), [threshold](double d) { return d > threshold; }));
    };
    const std::size_t left = required(table.first_diagonal);
    const std::size_t right = required(table.second_diagonal);
    const double optional_pairs = static_cast<double>(table.first.size() - left) *
                                  static_cast<double>(table.second.size() - right);
    const double pairs = static_cast<double>(table.first.size()) *
                         static_cast<double>(table.second.size());
    const bool sparse = matcher == MatcherStrategy::mandatory_sparse_flow ||
                        optional_pairs >= 0.75 * pairs ||
                        sampled_cross_density(table, threshold, stats) <= 0.03;
    if (sparse || config.adjacency == AdjacencyStrategy::adaptive) {
      return mandatory_sparse_flow_within(table, threshold, left, right, !sparse,
                                          stats, scratch);
    }
  }
  if (matcher == MatcherStrategy::adaptive) {
    matcher = MatcherStrategy::reusable_greedy_kuhn;
  }
  if (matcher == MatcherStrategy::mandatory_flow) {
    return mandatory_flow_within(table, threshold, stats);
  }
  if (matcher == MatcherStrategy::multiplicity_flow) {
    return multiplicity_flow_within(table, threshold, stats);
  }
  ThresholdGraph graph(table, threshold, config.adjacency, stats);
  if (matcher == MatcherStrategy::hopcroft_karp ||
      matcher == MatcherStrategy::greedy_hopcroft_karp) {
    return perfect_matching_hopcroft_karp(
        graph, config.vertex_order, matcher == MatcherStrategy::greedy_hopcroft_karp, stats);
  }
  if (matcher == MatcherStrategy::constraint_kuhn) {
    return perfect_matching_constraint_kuhn(graph, config.vertex_order, stats);
  }
  if (matcher == MatcherStrategy::component_kuhn) {
    return perfect_matching_component_kuhn(graph, config.vertex_order, stats);
  }
  if (matcher == MatcherStrategy::fixed_greedy_kuhn) {
    return perfect_matching_fixed_greedy_kuhn(graph, config.vertex_order, stats);
  }
  return perfect_matching_kuhn(
      graph, config.vertex_order,
      matcher == MatcherStrategy::greedy_kuhn || matcher == MatcherStrategy::reusable_greedy_kuhn,
      matcher == MatcherStrategy::reusable_greedy_kuhn, stats);
}

std::vector<double> candidates(const DistanceTable& table, CandidateStrategy strategy,
                               bool ordered, bool multiplicity_compressed,
                               SolverStats* stats) {
  std::vector<double> result;
  const auto& first_indices = multiplicity_compressed ? table.first_representatives
                                                       : table.first_birth_order;
  const auto& second_indices = multiplicity_compressed ? table.second_representatives
                                                        : table.second_birth_order;
  const bool sweep = strategy == CandidateStrategy::x_sweep_clipped &&
                     !multiplicity_compressed;
  result.reserve(1 + first_indices.size() + second_indices.size() +
                 (sweep ? 0 : first_indices.size() * second_indices.size()));
  result.push_back(0.0);
  for (std::size_t index : first_indices) {
    result.push_back(table.first_diagonal[index]);
  }
  for (std::size_t index : second_indices) {
    result.push_back(table.second_diagonal[index]);
  }
  std::uint64_t clipped = 0;
  if (sweep) {
    const double upper_bound =
        (std::max)(table.first_max_diagonal, table.second_max_diagonal);
    const double window = detail::enclosing_radius(upper_bound);
    std::uint64_t retained_cross = 0;
    for (std::size_t first : first_indices) {
      const double birth = table.first_births[first];
      const double lower = birth - window;
      const double upper = birth + window;
      auto begin = std::lower_bound(table.second_sorted_births.begin(),
                                    table.second_sorted_births.end(), lower);
      const auto end = std::upper_bound(begin, table.second_sorted_births.end(), upper);
      for (; begin != end; ++begin) {
        const std::size_t position = static_cast<std::size_t>(
            begin - table.second_sorted_births.begin());
        const std::size_t second = table.second_birth_order[position];
        if (stats != nullptr) {
          ++stats->x_window_candidates;
        }
        const double value = table.cross_distance(first, second);
        // At this distance both endpoints can already use their projections
        // unless at least one diagonal cost is strictly greater.
        if (value < (std::max)(table.first_diagonal[first], table.second_diagonal[second])) {
          result.push_back(value);
          ++retained_cross;
        }
      }
    }
    clipped = static_cast<std::uint64_t>(
        first_indices.size() * second_indices.size()) - retained_cross;
  } else if (strategy == CandidateStrategy::sort_unique_clipped ||
      strategy == CandidateStrategy::sort_unique_greedy_clipped) {
    double upper_bound = (std::max)(table.first_max_diagonal, table.second_max_diagonal);
    if (strategy == CandidateStrategy::sort_unique_greedy_clipped) {
      struct CrossCandidate {
        double distance;
        std::size_t first;
        std::size_t second;
      };
      std::vector<CrossCandidate> cross;
      cross.reserve(first_indices.size() * second_indices.size());
      for (std::size_t i : first_indices) {
        for (std::size_t j : second_indices) {
          cross.push_back({table.cross_distance(i, j), i, j});
        }
      }
      std::sort(cross.begin(), cross.end(), [](const CrossCandidate& first,
                                               const CrossCandidate& second) {
        return first.distance < second.distance;
      });
      std::vector<std::uint8_t> matched_first(table.first.size(), 0);
      std::vector<std::uint8_t> matched_second(table.second.size(), 0);
      double matched_max = 0.0;
      for (const CrossCandidate& candidate : cross) {
        if (candidate.distance > upper_bound) {
          break;
        }
        if (matched_first[candidate.first] == 0 && matched_second[candidate.second] == 0) {
          matched_first[candidate.first] = 1;
          matched_second[candidate.second] = 1;
          matched_max = (std::max)(matched_max, candidate.distance);
        }
      }
      double greedy_upper_bound = matched_max;
      for (std::size_t i = 0; i < table.first.size(); ++i) {
        if (matched_first[i] == 0) {
          greedy_upper_bound = (std::max)(greedy_upper_bound, table.first_diagonal[i]);
        }
      }
      for (std::size_t j = 0; j < table.second.size(); ++j) {
        if (matched_second[j] == 0) {
          greedy_upper_bound = (std::max)(greedy_upper_bound, table.second_diagonal[j]);
        }
      }
      upper_bound = (std::min)(upper_bound, greedy_upper_bound);
      const auto retained_end = std::remove_if(result.begin(), result.end(),
                                               [&](double value) {
        return value > upper_bound;
      });
      clipped += static_cast<std::uint64_t>(result.end() - retained_end);
      result.erase(retained_end, result.end());
      for (const CrossCandidate& candidate : cross) {
        if (candidate.distance <= upper_bound) {
          result.push_back(candidate.distance);
        } else {
          ++clipped;
        }
      }
    } else {
      for (std::size_t i : first_indices) {
        for (std::size_t j : second_indices) {
          const double value = table.cross_distance(i, j);
          if (value <= upper_bound) {
            result.push_back(value);
          } else {
            ++clipped;
          }
        }
      }
    }
  } else {
    for (std::size_t i : first_indices) {
      for (std::size_t j : second_indices) {
        result.push_back(table.cross_distance(i, j));
      }
    }
  }
  if (stats != nullptr) {
    stats->raw_candidates += result.size() + clipped;
    stats->clipped_candidates += clipped;
  }
  if (ordered) {
    std::sort(result.begin(), result.end());
    if (strategy != CandidateStrategy::sort_all) {
      result.erase(std::unique(result.begin(), result.end()), result.end());
    }
  }
  if (stats != nullptr) {
    stats->retained_candidates += result.size();
  }
  return result;
}

struct WeightedEdge {
  double weight;
  int left;
  int right;
};

bool incremental_dfs(int left, const std::vector<std::vector<int>>& adjacency,
                     std::vector<int>& match_left, std::vector<int>& match_right,
                     std::vector<std::uint32_t>& seen, std::uint32_t generation,
                     SolverStats* stats) {
  for (int right : adjacency[static_cast<std::size_t>(left)]) {
    if (stats != nullptr) {
      ++stats->emitted_edges;
    }
    if (seen[static_cast<std::size_t>(right)] == generation) {
      continue;
    }
    seen[static_cast<std::size_t>(right)] = generation;
    const int previous = match_right[static_cast<std::size_t>(right)];
    if (previous == unmatched ||
        incremental_dfs(previous, adjacency, match_left, match_right, seen, generation, stats)) {
      match_left[static_cast<std::size_t>(left)] = right;
      match_right[static_cast<std::size_t>(right)] = left;
      return true;
    }
  }
  return false;
}

double finite_distance_incremental(const DistanceTable& table, const SolverConfig& config,
                                   bool blocked, SolverStats* stats) {
  const std::size_t n = table.first.size();
  const std::size_t m = table.second.size();
  const std::size_t side_size = table.side_size();
  if (side_size == 0) {
    return 0.0;
  }

  const double upper_bound = (std::max)(table.first_max_diagonal, table.second_max_diagonal);

  std::vector<WeightedEdge> edges;
  edges.reserve(2 * n * m + n + m);
  for (std::size_t i = 0; i < n; ++i) {
    edges.push_back({table.first_diagonal[i], static_cast<int>(i), static_cast<int>(m + i)});
  }
  for (std::size_t j = 0; j < m; ++j) {
    edges.push_back({table.second_diagonal[j], static_cast<int>(n + j), static_cast<int>(j)});
  }
  for (std::size_t j = 0; j < m; ++j) {
    for (std::size_t i = 0; i < n; ++i) {
      edges.push_back({0.0, static_cast<int>(n + j), static_cast<int>(m + i)});
    }
  }

  std::uint64_t clipped = 0;
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < m; ++j) {
      const double weight = table.cross_distance(i, j);
      if (weight <= upper_bound) {
        edges.push_back({weight, static_cast<int>(i), static_cast<int>(j)});
      } else {
        ++clipped;
      }
    }
  }

  std::sort(edges.begin(), edges.end(), [](const WeightedEdge& first, const WeightedEdge& second) {
    if (first.weight != second.weight) {
      return first.weight < second.weight;
    }
    if (first.left != second.left) {
      return first.left < second.left;
    }
    return first.right < second.right;
  });

  std::vector<std::size_t> group_starts;
  group_starts.reserve(edges.size() + 1);
  for (std::size_t index = 0; index < edges.size(); ++index) {
    if (index == 0 || edges[index].weight != edges[index - 1].weight) {
      group_starts.push_back(index);
    }
  }
  group_starts.push_back(edges.size());

  if (stats != nullptr) {
    stats->raw_candidates += 1 + n + m + n * m;
    stats->clipped_candidates += clipped;
    stats->retained_candidates += group_starts.size() - 1;
  }

  std::vector<std::vector<int>> adjacency(side_size);
  std::vector<int> match_left(side_size, unmatched);
  std::vector<int> match_right(side_size, unmatched);
  std::vector<std::uint32_t> seen(side_size, 0);
  std::uint32_t generation = 0;
  std::size_t matching_size = 0;

  const auto add_groups = [&](std::size_t first_group, std::size_t end_group) {
    if (stats != nullptr) {
      stats->incremental_groups_added += end_group - first_group;
    }
    for (std::size_t index = group_starts[first_group]; index < group_starts[end_group]; ++index) {
      adjacency[static_cast<std::size_t>(edges[index].left)].push_back(edges[index].right);
    }
  };

  const auto augment = [&]() {
    if (stats != nullptr) {
      ++stats->threshold_decisions;
    }
    std::vector<int> unmatched_left;
    unmatched_left.reserve(side_size - matching_size);
    for (std::size_t left = 0; left < side_size; ++left) {
      if (match_left[left] == unmatched) {
        unmatched_left.push_back(static_cast<int>(left));
      }
    }
    if (config.vertex_order == VertexOrder::degree_ascending) {
      std::stable_sort(unmatched_left.begin(), unmatched_left.end(), [&](int first, int second) {
        return adjacency[static_cast<std::size_t>(first)].size() <
               adjacency[static_cast<std::size_t>(second)].size();
      });
    }

    for (int left : unmatched_left) {
      if (stats != nullptr) {
        ++stats->augment_searches;
      }
      ++generation;
      if (generation == 0) {
        std::fill(seen.begin(), seen.end(), 0);
        generation = 1;
      }
      if (incremental_dfs(left, adjacency, match_left, match_right, seen, generation, stats)) {
        ++matching_size;
      }
    }
    return matching_size == side_size;
  };

  const std::size_t group_count = group_starts.size() - 1;
  if (!blocked) {
    for (std::size_t group = 0; group < group_count; ++group) {
      add_groups(group, group + 1);
      if (augment()) {
        return edges[group_starts[group]].weight;
      }
    }
    return upper_bound;
  }

  const std::size_t block_size = (std::max)(
      std::size_t{1}, static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(group_count)))));
  for (std::size_t block_begin = 0; block_begin < group_count; block_begin += block_size) {
    const std::size_t block_end = (std::min)(group_count, block_begin + block_size);
    std::vector<std::size_t> row_sizes(side_size);
    for (std::size_t left = 0; left < side_size; ++left) {
      row_sizes[left] = adjacency[left].size();
    }
    const std::vector<int> saved_match_left = match_left;
    const std::vector<int> saved_match_right = match_right;
    const std::size_t saved_matching_size = matching_size;

    add_groups(block_begin, block_end);
    if (!augment()) {
      continue;
    }

    if (stats != nullptr) {
      ++stats->incremental_rollbacks;
    }

    for (std::size_t left = 0; left < side_size; ++left) {
      adjacency[left].resize(row_sizes[left]);
    }
    match_left = saved_match_left;
    match_right = saved_match_right;
    matching_size = saved_matching_size;
    for (std::size_t group = block_begin; group < block_end; ++group) {
      add_groups(group, group + 1);
      if (augment()) {
        return edges[group_starts[group]].weight;
      }
    }
    return upper_bound;
  }
  return upper_bound;
}

std::uint64_t x_window_pair_count(const PreparedDiagram& first,
                                  const PreparedDiagram& second, double upper) {
  if (first.finite_points().size() > second.finite_points().size()) {
    return x_window_pair_count(second, first, upper);
  }
  const auto& first_births = first.sorted_finite_births();
  const auto& second_births = second.sorted_finite_births();
  std::uint64_t x_window_pairs = 0;
  std::size_t lower_index = 0;
  std::size_t upper_index = 0;
  for (double birth : first_births) {
    while (lower_index < second_births.size() &&
           birth - second_births[lower_index] > upper) {
      ++lower_index;
    }
    upper_index = (std::max)(upper_index, lower_index);
    while (upper_index < second_births.size() &&
           second_births[upper_index] - birth <= upper) {
      ++upper_index;
    }
    x_window_pairs += static_cast<std::uint64_t>(upper_index - lower_index);
  }
  return x_window_pairs;
}

bool prefer_geometric_refinement(const PreparedDiagram& first,
                                 const PreparedDiagram& second,
                                 std::uint64_t x_window_pairs) {
  const std::size_t n = first.finite_points().size();
  const std::size_t m = second.finite_points().size();
  if ((std::min)(n, m) < 32) {
    return false;
  }
  const double fraction = static_cast<double>(x_window_pairs) /
                          (static_cast<double>(n) * static_cast<double>(m));
  return fraction >= 0.01;
}

bool prefer_mandatory_sparse_flow(const PreparedDiagram& first,
                                  const PreparedDiagram& second,
                                  double diagonal_upper) {
  const std::size_t total = first.finite_points().size() + second.finite_points().size();
  if (total < 256 || diagonal_upper <= 0.0) {
    return false;
  }
  const double small_diagonal_cutoff = diagonal_upper * 0.05;
  std::size_t small_diagonal_count = 0;
  for (double diagonal : first.finite_diagonal_distances()) {
    small_diagonal_count += static_cast<std::size_t>(diagonal <= small_diagonal_cutoff);
  }
  for (double diagonal : second.finite_diagonal_distances()) {
    small_diagonal_count += static_cast<std::size_t>(diagonal <= small_diagonal_cutoff);
  }
  if (small_diagonal_count * 2 >= total) {
    return true;
  }

  double minimum_birth = std::numeric_limits<double>::infinity();
  double maximum_birth = -std::numeric_limits<double>::infinity();
  if (!first.sorted_finite_births().empty()) {
    minimum_birth = (std::min)(minimum_birth, first.sorted_finite_births().front());
    maximum_birth = (std::max)(maximum_birth, first.sorted_finite_births().back());
  }
  if (!second.sorted_finite_births().empty()) {
    minimum_birth = (std::min)(minimum_birth, second.sorted_finite_births().front());
    maximum_birth = (std::max)(maximum_birth, second.sorted_finite_births().back());
  }
  const double birth_span = maximum_birth - minimum_birth;
  return birth_span > 0.0 && diagonal_upper <= birth_span * 0.02;
}

bool prefer_multiplicity_flow(const PreparedDiagram& first,
                              const PreparedDiagram& second) {
  const std::size_t raw = first.finite_points().size() + second.finite_points().size();
  if (raw < 128) {
    return false;
  }
  const std::size_t unique = first.finite_duplicate_representatives().size() +
                             second.finite_duplicate_representatives().size();
  const std::size_t divisor = raw >= 1024 ? 4 : raw >= 512 ? 5 : 6;
  return unique <= (raw + divisor - 1) / divisor;
}

bool identical_finite_multiset(const PreparedDiagram& first,
                               const PreparedDiagram& second) {
  const auto& first_representatives = first.finite_duplicate_representatives();
  const auto& second_representatives = second.finite_duplicate_representatives();
  if (first_representatives.size() != second_representatives.size() ||
      first.finite_duplicate_multiplicities() !=
          second.finite_duplicate_multiplicities()) {
    return false;
  }
  for (std::size_t group = 0; group < first_representatives.size(); ++group) {
    const Point& left = first.finite_points()[first_representatives[group]];
    const Point& right = second.finite_points()[second_representatives[group]];
    if (left.birth != right.birth || left.death != right.death) {
      return false;
    }
  }
  return true;
}

double finite_distance(const PreparedDiagram& first, const PreparedDiagram& second,
                        const SolverConfig& config, SolverStats* stats) {
  if (prefer_multiplicity_flow(first, second) &&
      identical_finite_multiset(first, second)) {
    if (stats != nullptr) {
      ++stats->router_identity_shortcuts;
    }
    return 0.0;
  }
  ThresholdStrategy threshold = config.threshold;
  if (threshold == ThresholdStrategy::adaptive) {
    if (config.matcher == MatcherStrategy::adaptive &&
        prefer_multiplicity_flow(first, second)) {
      if (stats != nullptr) {
        ++stats->router_multiplicity_routes;
      }
      SolverConfig multiplicity = config;
      multiplicity.threshold = ThresholdStrategy::quickselect;
      multiplicity.distance = DistanceStrategy::recompute_soa;
      multiplicity.adjacency = AdjacencyStrategy::on_demand;
      multiplicity.matcher = MatcherStrategy::multiplicity_flow;
      multiplicity.vertex_order = VertexOrder::natural;
      return finite_distance(first, second, multiplicity, stats);
    }
    if (first.finite_points().size() + second.finite_points().size() >= 128) {
      const double diagonal_upper =
          (std::max)(first.max_finite_diagonal_distance(),
                     second.max_finite_diagonal_distance());
      const std::uint64_t x_window_pairs =
          x_window_pair_count(first, second, diagonal_upper);
      if (stats != nullptr) {
        stats->router_x_window_pairs += x_window_pairs;
      }
      if (x_window_pairs == 0) {
        if (stats != nullptr) {
          ++stats->router_no_cross_shortcuts;
        }
        return diagonal_upper;
      }
      if (config.matcher == MatcherStrategy::adaptive &&
          prefer_mandatory_sparse_flow(first, second, diagonal_upper)) {
        if (stats != nullptr) {
          ++stats->router_mandatory_routes;
        }
        SolverConfig mandatory = config;
        mandatory.candidates = CandidateStrategy::x_sweep_clipped;
        mandatory.threshold = ThresholdStrategy::quickselect;
        mandatory.distance = DistanceStrategy::recompute_soa;
        mandatory.adjacency = AdjacencyStrategy::on_demand;
        mandatory.matcher = MatcherStrategy::mandatory_sparse_flow;
        mandatory.vertex_order = VertexOrder::natural;
        return finite_distance(first, second, mandatory, stats);
      }
      threshold = prefer_geometric_refinement(first, second, x_window_pairs)
                      ? ThresholdStrategy::geometric_refinement
                      : ThresholdStrategy::quickselect;
    } else {
      threshold = ThresholdStrategy::quickselect;
    }
    if (stats != nullptr) {
      if (threshold == ThresholdStrategy::geometric_refinement) {
        ++stats->router_refinement_routes;
      } else {
        ++stats->router_quickselect_routes;
      }
    }
  }
  if (threshold == ThresholdStrategy::geometric_refinement) {
    return detail::geometric_refined_bottleneck_distance(first, second, stats);
  }
  const bool geometric_matcher = config.matcher == MatcherStrategy::geometric_hopcroft_karp;
  const bool use_x_sweep = config.adjacency == AdjacencyStrategy::x_sweep_csr ||
                           config.candidates == CandidateStrategy::x_sweep_clipped ||
                           config.matcher == MatcherStrategy::mandatory_sparse_flow ||
                           (config.adjacency == AdjacencyStrategy::adaptive &&
                            first.finite_points().size() + second.finite_points().size() >= 128) ||
                           geometric_matcher;
  if (use_x_sweep &&
      first.finite_points().size() > second.finite_points().size()) {
    return finite_distance(second, first, config, stats);
  }
  const bool windowed = config.threshold == ThresholdStrategy::adaptive &&
                        threshold == ThresholdStrategy::quickselect &&
                        config.matcher == MatcherStrategy::adaptive &&
                        config.candidates == CandidateStrategy::sort_unique_clipped &&
                        config.adjacency == AdjacencyStrategy::adaptive && use_x_sweep;
  const DistanceTable table(first, second, geometric_matcher || windowed
                                               ? DistanceStrategy::recompute_soa
                                               : config.distance);
  if (!geometric_matcher &&
      (threshold == ThresholdStrategy::incremental ||
       threshold == ThresholdStrategy::incremental_blocked)) {
    return finite_distance_incremental(table, config,
                                       threshold == ThresholdStrategy::incremental_blocked,
                                       stats);
  }
  const bool quickselect = threshold == ThresholdStrategy::quickselect;
  const bool multiplicity_compressed =
      config.matcher == MatcherStrategy::multiplicity_flow;
  auto radii = candidates(table, windowed ? CandidateStrategy::x_sweep_clipped
                                         : config.candidates, !quickselect,
                          multiplicity_compressed, stats);
  std::vector<int> scratch;

  double lower_bound =
      std::fabs(table.first_max_diagonal - table.second_max_diagonal);
  if (std::isfinite(config.lower_bound_hint) &&
      config.lower_bound_hint > lower_bound) {
    if (stats != nullptr) {
      ++stats->lower_bound_hints_tested;
      ++stats->threshold_decisions;
    }
    const double probe = std::nextafter(config.lower_bound_hint,
                                        -std::numeric_limits<double>::infinity());
    if (!finite_within(table, probe, config, stats, scratch)) {
      lower_bound = config.lower_bound_hint;
      if (stats != nullptr) {
        ++stats->lower_bound_hints_accepted;
      }
    }
  }

  const auto decision = [&](std::size_t index) {
    if (stats != nullptr) {
      ++stats->threshold_decisions;
    }
    return geometric_matcher
               ? detail::geometric_bottleneck_within(first, second, radii[index], stats)
               : finite_within(table, radii[index], config, stats, scratch);
  };

  if (quickselect) {
    radii.erase(std::remove_if(radii.begin(), radii.end(),
                               [&](double value) { return value < lower_bound; }),
                radii.end());
    double best = (std::max)(table.first_max_diagonal, table.second_max_diagonal);
    auto begin = radii.begin();
    auto end = radii.end();
    while (begin != end) {
      auto middle = begin + (end - begin) / 2;
      std::nth_element(begin, middle, end);
      const double pivot = *middle;
      auto less_end = std::partition(begin, end, [&](double value) { return value < pivot; });
      auto equal_end =
          std::partition(less_end, end, [&](double value) { return value == pivot; });
      bool feasible = pivot >= best;
      if (!feasible) {
        if (stats != nullptr) {
          ++stats->threshold_decisions;
        }
        feasible = geometric_matcher
                       ? detail::geometric_bottleneck_within(first, second, pivot, stats)
                       : finite_within(table, pivot, config, stats, scratch);
      }
      if (feasible) {
        best = (std::min)(best, pivot);
        end = less_end;
      } else {
        begin = equal_end;
      }
    }
    return best;
  }
  std::size_t lower = static_cast<std::size_t>(
      std::lower_bound(radii.begin(), radii.end(), lower_bound) - radii.begin());
  std::size_t upper = radii.size() - 1;
  if (threshold == ThresholdStrategy::exponential && lower < upper) {
    if (decision(lower)) {
      return radii[lower];
    }
    const std::size_t origin = lower;
    std::size_t last_false = lower;
    std::size_t probe = lower + 1;
    while (probe < upper && !decision(probe)) {
      last_false = probe;
      probe = (std::min)(upper, origin + (probe - origin) * 2);
    }
    lower = last_false + 1;
    upper = probe;
  }

  while (lower < upper) {
    std::size_t middle = lower + (upper - lower) / 2;
    if (threshold == ThresholdStrategy::gudhi_alpha && table.side_size() > 1) {
      const double alpha = std::pow(static_cast<double>(table.side_size()), 1.0 / 5.0);
      middle = lower + static_cast<std::size_t>(
                           static_cast<double>(upper - lower - 1) / alpha);
    }
    if (decision(middle)) {
      upper = middle;
    } else {
      lower = middle + 1;
    }
  }
  return radii[lower];
}

double essential_distance(const PreparedDiagram& first, const PreparedDiagram& second) {
  if (first.fully_infinite_count() != second.fully_infinite_count() ||
      first.positive_infinite_births().size() != second.positive_infinite_births().size() ||
      first.negative_infinite_deaths().size() != second.negative_infinite_deaths().size()) {
    return std::numeric_limits<double>::infinity();
  }

  double result = 0.0;
  for (std::size_t i = 0; i < first.positive_infinite_births().size(); ++i) {
    result = (std::max)(result, std::fabs(first.positive_infinite_births()[i] -
                                         second.positive_infinite_births()[i]));
  }
  for (std::size_t i = 0; i < first.negative_infinite_deaths().size(); ++i) {
    result = (std::max)(result, std::fabs(first.negative_infinite_deaths()[i] -
                                         second.negative_infinite_deaths()[i]));
  }
  return result;
}

}  // namespace

PreparedDiagram::PreparedDiagram(const Diagram& diagram) {
  const double infinity = std::numeric_limits<double>::infinity();
  const double negative_infinity = -infinity;
  finite_points_.reserve(diagram.size());
  finite_births_.reserve(diagram.size());
  finite_deaths_.reserve(diagram.size());
  finite_diagonal_distances_.reserve(diagram.size());
  finite_midpoints_.reserve(diagram.size());
  finite_half_persistences_.reserve(diagram.size());
  for (const Point& point : diagram) {
    // Match GUDHI e=0 preprocessing semantics for the exact oracle.
    if (point.birth == infinity || point.death == negative_infinity) {
      continue;
    }
    if (point.birth == negative_infinity && point.death == infinity) {
      ++fully_infinite_count_;
    } else if (point.birth == negative_infinity) {
      negative_infinite_deaths_.push_back(point.death);
    } else if (point.death == infinity) {
      positive_infinite_births_.push_back(point.birth);
    } else if (point.death - point.birth > 0.0) {
      finite_points_.push_back(point);
      finite_births_.push_back(point.birth);
      finite_deaths_.push_back(point.death);
      const double distance = diagonal_distance(point);
      finite_diagonal_distances_.push_back(distance);
      max_finite_diagonal_distance_ = (std::max)(max_finite_diagonal_distance_, distance);
      const double midpoint = std::midpoint(point.birth, point.death);
      const double half_persistence = point.death - midpoint;
      finite_midpoints_.push_back(midpoint);
      finite_half_persistences_.push_back(half_persistence);
      max_finite_half_persistence_ =
          (std::max)(max_finite_half_persistence_, half_persistence);
    }
  }
  finite_birth_order_.resize(finite_births_.size());
  std::iota(finite_birth_order_.begin(), finite_birth_order_.end(), std::size_t{0});
  std::stable_sort(finite_birth_order_.begin(), finite_birth_order_.end(),
                   [&](std::size_t first, std::size_t second) {
    return finite_births_[first] < finite_births_[second];
  });
  sorted_finite_births_.reserve(finite_birth_order_.size());
  for (std::size_t index : finite_birth_order_) {
    sorted_finite_births_.push_back(finite_births_[index]);
  }
  std::vector<std::size_t> duplicate_order = finite_birth_order_;
  for (std::size_t begin = 0; begin < duplicate_order.size();) {
    std::size_t end = begin + 1;
    while (end < duplicate_order.size() &&
           finite_births_[duplicate_order[end]] ==
               finite_births_[duplicate_order[begin]]) {
      ++end;
    }
    std::stable_sort(duplicate_order.begin() + static_cast<std::ptrdiff_t>(begin),
                     duplicate_order.begin() + static_cast<std::ptrdiff_t>(end),
                     [&](std::size_t first, std::size_t second) {
                       return finite_deaths_[first] < finite_deaths_[second];
                     });
    begin = end;
  }
  for (std::size_t index : duplicate_order) {
    if (!finite_duplicate_representatives_.empty()) {
      const std::size_t representative =
          finite_duplicate_representatives_.back();
      if (finite_births_[representative] == finite_births_[index] &&
          finite_deaths_[representative] == finite_deaths_[index]) {
        ++finite_duplicate_multiplicities_.back();
        continue;
      }
    }
    finite_duplicate_representatives_.push_back(index);
    finite_duplicate_multiplicities_.push_back(1);
  }
  finite_midpoint_order_.resize(finite_midpoints_.size());
  std::iota(finite_midpoint_order_.begin(), finite_midpoint_order_.end(), std::size_t{0});
  std::stable_sort(finite_midpoint_order_.begin(), finite_midpoint_order_.end(),
                   [&](std::size_t first, std::size_t second) {
                     return finite_midpoints_[first] < finite_midpoints_[second];
                   });
  sorted_finite_midpoints_.reserve(finite_midpoint_order_.size());
  for (std::size_t index : finite_midpoint_order_) {
    sorted_finite_midpoints_.push_back(finite_midpoints_[index]);
  }
  std::sort(positive_infinite_births_.begin(), positive_infinite_births_.end());
  std::sort(negative_infinite_deaths_.begin(), negative_infinite_deaths_.end());
}

const Diagram& PreparedDiagram::finite_points() const noexcept { return finite_points_; }

const std::vector<double>& PreparedDiagram::finite_births() const noexcept { return finite_births_; }

const std::vector<double>& PreparedDiagram::finite_deaths() const noexcept { return finite_deaths_; }

const std::vector<double>& PreparedDiagram::finite_diagonal_distances() const noexcept {
  return finite_diagonal_distances_;
}

const std::vector<double>& PreparedDiagram::finite_midpoints() const noexcept {
  return finite_midpoints_;
}

const std::vector<double>& PreparedDiagram::finite_half_persistences() const noexcept {
  return finite_half_persistences_;
}

const std::vector<double>& PreparedDiagram::sorted_finite_midpoints() const noexcept {
  return sorted_finite_midpoints_;
}

const std::vector<std::size_t>& PreparedDiagram::finite_midpoint_order() const noexcept {
  return finite_midpoint_order_;
}

double PreparedDiagram::max_finite_half_persistence() const noexcept {
  return max_finite_half_persistence_;
}

const std::vector<double>& PreparedDiagram::sorted_finite_births() const noexcept {
  return sorted_finite_births_;
}

const std::vector<std::size_t>& PreparedDiagram::finite_birth_order() const noexcept {
  return finite_birth_order_;
}

const std::vector<std::size_t>&
PreparedDiagram::finite_duplicate_representatives() const noexcept {
  return finite_duplicate_representatives_;
}

const std::vector<std::size_t>&
PreparedDiagram::finite_duplicate_multiplicities() const noexcept {
  return finite_duplicate_multiplicities_;
}

double PreparedDiagram::max_finite_diagonal_distance() const noexcept {
  return max_finite_diagonal_distance_;
}

const std::vector<double>& PreparedDiagram::positive_infinite_births() const noexcept {
  return positive_infinite_births_;
}

const std::vector<double>& PreparedDiagram::negative_infinite_deaths() const noexcept {
  return negative_infinite_deaths_;
}

std::size_t PreparedDiagram::fully_infinite_count() const noexcept { return fully_infinite_count_; }

double bottleneck_distance(const PreparedDiagram& first, const PreparedDiagram& second,
                           const SolverConfig& config, SolverStats* stats) {
  const double alive = essential_distance(first, second);
  if (std::isinf(alive)) {
    return alive;
  }
  const double finite = finite_distance(first, second, config, stats);
  return (std::max)(alive, finite);
}

double bottleneck_distance(const Diagram& first, const Diagram& second, const SolverConfig& config,
                           SolverStats* stats) {
  return bottleneck_distance(PreparedDiagram(first), PreparedDiagram(second), config, stats);
}

bool bottleneck_within(const PreparedDiagram& first, const PreparedDiagram& second, double threshold,
                       const SolverConfig& config, SolverStats* stats) {
  if (threshold < 0.0 || std::isnan(threshold)) {
    return false;
  }
  const double alive = essential_distance(first, second);
  if (alive > threshold) {
    return false;
  }
  if (stats != nullptr) {
    ++stats->threshold_decisions;
  }
  if (prefer_multiplicity_flow(first, second) &&
      identical_finite_multiset(first, second)) {
    return true;
  }
  if (config.matcher == MatcherStrategy::adaptive &&
      prefer_multiplicity_flow(first, second)) {
    SolverConfig multiplicity = config;
    multiplicity.distance = DistanceStrategy::recompute_soa;
    multiplicity.adjacency = AdjacencyStrategy::on_demand;
    multiplicity.matcher = MatcherStrategy::multiplicity_flow;
    multiplicity.vertex_order = VertexOrder::natural;
    return bottleneck_within(first, second, threshold, multiplicity, stats);
  }
  if (config.matcher == MatcherStrategy::geometric_hopcroft_karp) {
    if (first.finite_points().size() > second.finite_points().size()) {
      return detail::geometric_bottleneck_within(second, first, threshold, stats);
    }
    return detail::geometric_bottleneck_within(first, second, threshold, stats);
  }
  const bool use_x_sweep = config.adjacency == AdjacencyStrategy::x_sweep_csr ||
                           config.matcher == MatcherStrategy::mandatory_sparse_flow ||
                           (config.adjacency == AdjacencyStrategy::adaptive &&
                            first.finite_points().size() + second.finite_points().size() >= 128);
  // A single windowed decision only needs sampled and in-window distances.
  auto distance = config.distance;
  if (use_x_sweep && config.matcher == MatcherStrategy::adaptive &&
      distance == DistanceStrategy::dense_aos) {
    distance = DistanceStrategy::recompute_aos;
  }
  std::vector<int> scratch;
  if (use_x_sweep &&
      first.finite_points().size() > second.finite_points().size()) {
    const DistanceTable table(second, first, distance);
    return finite_within(table, threshold, config, stats, scratch);
  }
  const DistanceTable table(first, second, distance);
  return finite_within(table, threshold, config, stats, scratch);
}

void bottleneck_distances(const PreparedDiagram& query,
                          std::span<const PreparedDiagram> diagrams,
                          std::span<double> output, const SolverConfig& config,
                          SolverStats* stats) {
  if (output.size() != diagrams.size()) {
    throw std::invalid_argument("output size must match diagram count");
  }
  for (std::size_t index = 0; index < diagrams.size(); ++index) {
    output[index] = bottleneck_distance(query, diagrams[index], config, stats);
  }
}

std::vector<double> bottleneck_distances(const PreparedDiagram& query,
                                         std::span<const PreparedDiagram> diagrams,
                                         const SolverConfig& config, SolverStats* stats) {
  std::vector<double> result(diagrams.size());
  bottleneck_distances(query, diagrams, result, config, stats);
  return result;
}

const char* to_string(CandidateStrategy strategy) noexcept {
  switch (strategy) {
    case CandidateStrategy::sort_all:
      return "sort_all";
    case CandidateStrategy::sort_unique:
      return "sort_unique";
    case CandidateStrategy::sort_unique_clipped:
      return "sort_unique_clipped";
    case CandidateStrategy::sort_unique_greedy_clipped:
      return "sort_unique_greedy_clipped";
    case CandidateStrategy::x_sweep_clipped:
      return "x_sweep_clipped";
  }
  return "unknown";
}

const char* to_string(ThresholdStrategy strategy) noexcept {
  switch (strategy) {
    case ThresholdStrategy::binary:
      return "binary";
    case ThresholdStrategy::gudhi_alpha:
      return "gudhi_alpha";
    case ThresholdStrategy::exponential:
      return "exponential";
    case ThresholdStrategy::quickselect:
      return "quickselect";
    case ThresholdStrategy::incremental:
      return "incremental";
    case ThresholdStrategy::incremental_blocked:
      return "incremental_blocked";
    case ThresholdStrategy::geometric_refinement:
      return "geometric_refinement";
    case ThresholdStrategy::adaptive:
      return "adaptive";
  }
  return "unknown";
}

const char* to_string(DistanceStrategy strategy) noexcept {
  switch (strategy) {
    case DistanceStrategy::dense_aos:
      return "dense_aos";
    case DistanceStrategy::dense_soa:
      return "dense_soa";
    case DistanceStrategy::dense_soa_avx2:
      return "dense_soa_avx2";
    case DistanceStrategy::recompute_aos:
      return "recompute_aos";
    case DistanceStrategy::recompute_soa:
      return "recompute_soa";
  }
  return "unknown";
}

const char* to_string(AdjacencyStrategy strategy) noexcept {
  switch (strategy) {
    case AdjacencyStrategy::on_demand:
      return "on_demand";
    case AdjacencyStrategy::dense_byte:
      return "dense_byte";
    case AdjacencyStrategy::sparse_csr:
      return "sparse_csr";
    case AdjacencyStrategy::x_sweep_csr:
      return "x_sweep_csr";
    case AdjacencyStrategy::bitset64:
      return "bitset64";
    case AdjacencyStrategy::bitset128:
      return "bitset128";
    case AdjacencyStrategy::bitset256:
      return "bitset256";
    case AdjacencyStrategy::bitset_auto:
      return "bitset_auto";
    case AdjacencyStrategy::adaptive:
      return "adaptive";
    case AdjacencyStrategy::dynamic_bitset:
      return "dynamic_bitset";
  }
  return "unknown";
}

const char* to_string(MatcherStrategy strategy) noexcept {
  switch (strategy) {
    case MatcherStrategy::kuhn:
      return "kuhn";
    case MatcherStrategy::greedy_kuhn:
      return "greedy_kuhn";
    case MatcherStrategy::reusable_greedy_kuhn:
      return "reusable_greedy_kuhn";
    case MatcherStrategy::fixed_greedy_kuhn:
      return "fixed_greedy_kuhn";
    case MatcherStrategy::constraint_kuhn:
      return "constraint_kuhn";
    case MatcherStrategy::component_kuhn:
      return "component_kuhn";
    case MatcherStrategy::mandatory_flow:
      return "mandatory_flow";
    case MatcherStrategy::multiplicity_flow:
      return "multiplicity_flow";
    case MatcherStrategy::adaptive:
      return "adaptive";
    case MatcherStrategy::hopcroft_karp:
      return "hopcroft_karp";
    case MatcherStrategy::greedy_hopcroft_karp:
      return "greedy_hopcroft_karp";
    case MatcherStrategy::geometric_hopcroft_karp:
      return "geometric_hopcroft_karp";
    case MatcherStrategy::mandatory_sparse_flow:
      return "mandatory_sparse_flow";
  }
  return "unknown";
}

const char* to_string(VertexOrder order) noexcept {
  return order == VertexOrder::degree_ascending ? "degree_ascending" : "natural";
}

}  // namespace bottleneck
