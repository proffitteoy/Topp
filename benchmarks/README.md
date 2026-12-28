# 基准测试约定

本目录保留覆盖 1.0 默认路由、批量接口和关键负对照的 C++ exact 内核 benchmark。一次性实验程序与原始结果不属于发布树。

## 三层证据

1. **内核基准**：直接测量 C++ Bottleneck 算法，定位数据结构和算法开销。
2. **Python API 基准**：测量 `gudhi.bottleneck_distance`，包含数组转换和扩展模块调用。
3. **批量 API 基准**：测量 one-to-many、many-to-many 的吞吐、延迟、内存与并行扩展性。

三层结果分别报告，不能用第一层的倍数代替第三层结论。

## 公平比较最低要求

- 固定 GUDHI `e=0` oracle 版本；性能对照使用相同编译器、构建类型、依赖版本和编译选项
- 相同输入顺序和调用参数；exact 与未来的 approximate 接口分开报告
- 固定输入清单和随机种子，覆盖空图、单点、小图、阈值附近图和较大图
- 预热后重复测量，报告样本数、中位数及尾部延迟
- 先完成基线/优化版结果差分，再汇总性能
- 保存机器、CPU、线程设置和 wheel/二进制摘要

## 当前命令

```powershell
cmd.exe /d /c scripts\build-kernel.cmd
build\manual\bottleneck_core_bench.exe --repetitions 100
build\manual\bottleneck_grid_bench.exe --repetitions 20 --rounds 5
build\manual\bottleneck_batch_bench.exe --repetitions 3 --rounds 7
build\manual\bottleneck_large_bench.exe --repetitions 3
build\manual\bottleneck_multiplicity_bench.exe --repetitions 3 --rounds 7
build\manual\bottleneck_mandatory_bench.exe --repetitions 3 --rounds 5
build\manual\bottleneck_component_bench.exe --repetitions 3 --rounds 7
build\manual\bottleneck_geometry_bench.exe --repetitions 3 --rounds 7
build\manual\bottleneck_search_bench.exe --repetitions 3 --rounds 7
build\manual\bottleneck_router_bench.exe --repetitions 3 --rounds 7 --max-points 512
build\manual\wasserstein_core_bench.exe --repetitions 5 --rounds 7 --max-size 128
build\manual\wasserstein_batch_bench.exe --repetitions 5 --rounds 21
```

`bottleneck_grid_bench` 覆盖 uniform、near-diagonal、clustered、repeated、separated，以及对称/非对称 `8–256` 点输入，并输出 exact cross-edge density。多轮模式会打乱配置执行顺序并报告 median/p95；单轮输出只用于探索，不作为稳定回归阈值。

`bottleneck_large_bench` 覆盖 `32–4096` 点、稠密/稀疏/重复/分离分布和非对称输入，对比 geometric refinement、全候选 geometric matcher、默认 dispatcher 与旧 adaptive 路径。`--max-points N` 可限制交叉区实验；当前输出是固定种子多输入的均值，仍属于内核探索数据。

`bottleneck_multiplicity_bench` 固定 raw N 并扫描 exact duplicate ratio，对比 geometric default、显式 multiplicity capacity flow、当前 adaptive router 和旧 quickselect。配置逐轮随机顺序，输出 median/p95、unique group 数、移除点数和 capacity edge 数；可用 `--min-duplicate-ratio` 与 `--max-points` 缩小 crossover 扫描。

`bottleneck_mandatory_bench` 扫描 `128–2048` 点、`1:1–1:16` cardinality ratio、near-diagonal optional ratio，以及 uniform、clustered、separated 负对照。它独立消融 x-window candidate generation、dense mandatory flow、sparse mandatory flow 和二者组合，逐轮随机顺序并输出 median/p95、实际 `rho_delta`、候选/窗口/mandatory vertex/optional pair/flow edge/decision 统计。可用 `--min-points`、`--max-points`、`--ratio`、`--optional-ratio` 和 `--pattern` 缩小扫描。

`bottleneck_component_bench` 构造 `1–2048` 点的独立 cross components，扫描总规模、block size、组件数和 `s_max`，对比 geometric refinement、reusable Kuhn、完整增广图 component decomposition、mandatory sparse flow 与默认 router。结构统计在 exact threshold 上单独采集，计时配置逐轮随机顺序并报告 median/p95；可用 `--min-points`、`--max-points` 和 `--block-size` 缩小扫描。

`bottleneck_geometry_bench` 用 block size 精确控制 threshold cross-edge density（`block_size / N`），比较 KD matcher、geometric refinement、on-demand、x-sweep CSR、dynamic bitset 与默认 router。所有配置共享 x-window candidate generation，逐轮随机执行并报告 median/p95、KD visits、edge checks 和 augment searches；可用 `--min-points`、`--max-points` 和 `--block-size` 缩小扫描。

`bottleneck_search_bench` 比较 binary、GUDHI alpha、galloping、quickselect、严格单调 incremental、blocked incremental、geometric refinement 与默认 router。它在 uniform、clustered、near-diagonal、threshold-shell 上记录候选 raw/clipped/unique 数、重复率、decision/refinement rounds、增量 group additions/rollbacks 和 median/p95；可用 `--min-points`、`--max-points` 与 `--pattern` 缩小扫描。

`bottleneck_batch_bench` 扫描 `B=1,4,16,64,256,1024`，把 query/targets preparation、逐对 raw、只复用 prepared query、逐对全 prepared、batch 自分配输出和 batch 调用方复用输出缓冲区拆开统计。各调用变体逐轮随机顺序并报告 median/p95；可用 `--min-points`、`--max-points`、`--min-batch` 与 `--max-batch` 缩小扫描。

`bottleneck_router_bench` 是 E12 统一消融：在六类分布、对称与 1:8 cardinality ratio 上比较 adaptive、refinement、quickselect、geometric candidates、multiplicity 和 mandatory sparse，输出实际路由、cheap features、median/p95 与相对本轮最佳配置的 regret。配置逐轮随机执行；可用 `--pattern` 和 `--max-points` 缩小矩阵。

`wasserstein_core_bench` 覆盖 uniform、near-diagonal、clustered、separated、duplicate-heavy、imbalanced、adversarial-dense、adversarial-sparse 和 32×32 多分量专用输入的 `8–8192` 规模清单。配置按轮随机执行并报告 median/p95，同时拆分 prepare/candidate/graph/component/solver/pricing 时间，并记录 pricing rounds、priced/violated/materialized edges、各 oracle round 数、KD build/update 数、sparse arena build/scratch reuse/heap growth、dynamic inserted edges/Dijkstra runs/batch groups、max degree、peak arena bytes 与 peak graph bytes。可用 `--min-size`、`--max-size`、`--pattern`、`--metric`、`--repetitions` 和 `--rounds` 缩小实验矩阵；`--experiments sweep_csr_sparse,arena_sparse` 可随机轮序配对 clean sparse SAP 与 contiguous residual arena，`--experiments priced_dynamic_topk8,priced_dynamic_batched_topk8` 可配对逐边与按目标 column 批量化的 reduced-cost Dijkstra，`--experiments priced_topk8,priced_simd_topk8,priced_sweep_topk8,priced_kdtree_topk8,priced_kdtree_persistent_topk8,priced_adaptive_topk8,priced_incremental_topk8,priced_persistent_topk8,adaptive` 可配对 scalar full-scan、exact-guarded AVX2 full-scan、sweep、KD-tree、persistent KD geometry/scratch、E4 oracle router、matching-incremental、persistent-residual cycle-cancel 与默认配置，五档 top-k 名称均为 `2/4/8/16/32`。component 并行对照名为 `parallel_component_dense` / `parallel_component_sparse`；旧的单值 `--experiment` 仍兼容。超过 512 的普通分布只有在显式选择 priced 实验时才会开放，`multi_component` 只开放 component 专用配置，其他 dense baseline 继续跳过。

`wasserstein_batch_bench` 比较 one-shot、手写 prepared loop、native caller-buffer、显式 reusable workspace 和 native allocated-vector。五种模式先预热，再逐轮随机执行并报告 median/p95；固定顺序的单次数字不能用于判断 batch/workspace 收益。

## 两轮匹配内核优化的复测

第一轮将 Wasserstein 矩形 SAP 中未访问列的松弛量更新与下一次扫描合并，只逐项更新增广树上的势。MSVC x64 在运行时支持 AVX2 且长侧至少有 32 个活跃顶点时，每次处理四列，代价相同仍取最小列号。

Bottleneck 的默认单阈值窗口搜索按需计算点对距离，省去整张距离表。两种 CSR 邻接表都按原序枚举投影点之间的边。两图非空时，`m` 个投影行共享同一段连续的 `n` 个索引，原先共存储 `m*n` 个。这项优化只压缩投影边的存储，稠密输入仍可能有 `m*n` 条真实点之间的边。

第二轮针对三处耗时做了调整。

- 在默认 W2 匹配中，当两图各自无重复点、正收益边占比至少为一半、活跃行列数相等时，用列的对角线代价初始化列势，并以该列最大收益为限。方阵的完整指派恰好使用每列一次，调整列势对所有指派的总代价影响相同。矩形指派可能跳过某些列，因此保留零初值。
- 稀疏 Wasserstein 用连续存储的反向邻接表发现连通分量。行列表兼作搜索队列，直接构造每个分量的局部图。
- Bottleneck 几何匹配在每次 BFS 中只从 KD 树取出每个目标点一次，投影行的公共邻居只扫描一次。DFS 在同层投影行之间共用游标，每轮增广前重置。

下表比较基线 `2d88eab`、第一轮 `f3da585` 和第二轮 `2aaf716`。测试机为 Core Ultra 7 155H，Windows 11，MSVC 19.44 Release，AVX2 开启，Python 3.12.14，NumPy 2.5.2。单个 Python 调用线程，保留默认候选生成策略（最多 8 个原生线程）。每版独立进程，预热一轮后逐轮随机排列三版顺序，共 21 轮。均使用 prepared 输入且不计准备时间。耗时为毫秒，单元格给出中位数 / p95。累计加速比为基线中位数除以第二轮中位数。

| Python 调用 | 每图点数 | 分布 | 基线 | 第一轮 | 第二轮 | 累计加速比 |
|---|---:|---|---:|---:|---:|---:|
| W1 批量，4 个目标 | 512 | uniform | 183.382 / 276.492 | 55.868 / 81.558 | 57.694 / 105.444 | 3.18× |
| W2 批量，4 个目标 | 512 | uniform | 398.076 / 615.740 | 84.584 / 120.233 | 105.463 / 136.084 | 3.77× |
| W1 批量，4 个目标 | 512 | clustered | 219.142 / 326.119 | 57.312 / 86.088 | 69.498 / 102.593 | 3.15× |
| W2 批量，4 个目标 | 512 | clustered | 1817.380 / 2258.997 | 375.608 / 626.029 | 52.891 / 92.904 | 34.36× |
| W1 批量，16 个目标 | 512 | near_diagonal | 16.498 / 27.387 | 16.016 / 26.100 | 13.149 / 18.350 | 1.25× |
| W2 批量，16 个目标 | 512 | near_diagonal | 12.827 / 20.109 | 11.923 / 22.913 | 8.224 / 11.311 | 1.56× |
| `bottleneck_within` | 512 | uniform | 9.561 / 12.704 | 5.993 / 7.388 | 7.199 / 10.121 | 1.33× |
| `bottleneck_within` | 512 | clustered | 5.435 / 9.298 | 2.693 / 5.211 | 1.844 / 3.246 | 2.95× |
| `bottleneck_within` | 512 | near_diagonal | 1.719 / 2.689 | 0.148 / 0.244 | 0.126 / 0.216 | 13.61× |
| `bottleneck_within` | 1024 | near_diagonal | 5.698 / 7.198 | 0.398 / 0.887 | 0.373 / 0.524 | 15.27× |
| `bottleneck_distance` | 512 | uniform | 28.410 / 37.528 | 25.261 / 35.670 | 10.821 / 13.940 | 2.63× |
| `bottleneck_distance` | 512 | clustered | 41.341 / 53.720 | 43.289 / 48.662 | 21.304 / 30.007 | 1.94× |
| `bottleneck_distance` | 512 | near_diagonal | 2.009 / 3.832 | 2.322 / 3.684 | 2.314 / 4.047 | 0.87× |

同一台机器的 WSL2 Ubuntu 24.04.4 使用 GCC 13.3 Release、Python 3.12.3、NumPy 2.5.2。Linux 构建保留 `long double` 标量计算，关闭 AVX2。以下 21 轮测试使用相同的 Python 输入和计时方法。

| Python 调用 | 每图点数 | 分布 | 基线 | 第一轮 | 第二轮 | 累计加速比 |
|---|---:|---|---:|---:|---:|---:|
| W1 批量，4 个目标 | 512 | uniform | 258.805 / 306.972 | 220.599 / 262.724 | 218.637 / 249.966 | 1.18× |
| W2 批量，4 个目标 | 512 | uniform | 547.009 / 625.607 | 513.363 / 557.116 | 459.780 / 502.417 | 1.19× |
| W1 批量，4 个目标 | 512 | clustered | 332.564 / 378.657 | 309.799 / 406.181 | 280.804 / 326.517 | 1.18× |
| W2 批量，4 个目标 | 512 | clustered | 2691.049 / 2943.332 | 2383.602 / 2500.005 | 258.673 / 316.004 | 10.40× |
| W1 批量，16 个目标 | 512 | near_diagonal | 13.725 / 18.415 | 14.883 / 24.958 | 11.844 / 21.473 | 1.16× |
| W2 批量，16 个目标 | 512 | near_diagonal | 10.122 / 21.123 | 13.975 / 33.651 | 10.078 / 32.284 | 1.00× |
| `bottleneck_within` | 512 | uniform | 14.296 / 22.987 | 10.750 / 15.127 | 10.911 / 18.398 | 1.31× |
| `bottleneck_within` | 512 | clustered | 4.345 / 5.739 | 2.186 / 2.790 | 2.583 / 3.180 | 1.68× |
| `bottleneck_within` | 512 | near_diagonal | 0.364 / 0.611 | 0.132 / 0.190 | 0.141 / 0.208 | 2.59× |
| `bottleneck_within` | 1024 | near_diagonal | 1.778 / 3.756 | 0.335 / 0.535 | 0.234 / 1.138 | 7.59× |
| `bottleneck_distance` | 512 | uniform | 28.901 / 44.223 | 22.428 / 28.738 | 7.738 / 11.829 | 3.73× |
| `bottleneck_distance` | 512 | clustered | 32.725 / 38.275 | 27.874 / 36.436 | 18.359 / 19.871 | 1.78× |
| `bottleneck_distance` | 512 | near_diagonal | 1.873 / 2.524 | 1.832 / 3.205 | 1.575 / 2.545 | 1.19× |

每个场景重置 `np.random.default_rng(seed)`，每图先抽取全部 birth，再独立抽取全部 persistence，两者相加得到 death。uniform 的两个均匀区间为 `[-4,4]` 和 `[0.01,3]`，clustered 为 `[-0.1,0.1]` 和 `[1,3]`，near_diagonal 为 `[-4,4]` 和 `[0.001,0.05]`。

- `wasserstein_distances` 使用种子 `20260812`，先生成查询再依次生成目标，复用 `out`，计时为整批。W1 用默认参数，W2 用 `order=2, internal_p=2`。
- Bottleneck 使用种子 `20261228`，依次生成三对图，按每轮单对均值统计。阈值取 GUDHI 3.13.0 的 `e=0` 距离，并在计时前核对等号和相邻浮点数。完整距离搜索另有几何细化等路径，收益不能从单阈值判断外推。
- 第一轮在 WSL 上另用种子 `20261228` 至 `20261234` 复测 512 点 uniform 的 `bottleneck_within`，每组 3 对图、11 轮。按游标逐条生成投影索引曾使 7 组中的 5 组慢于基线。改为共享连续索引后，7 组的中位数加速比均在 1.14× 至 1.37× 之间。
- 为检查 W2 收益随密度的变化，另取种子 `20261229`、192 点、3 个目标、7 轮。persistence 取 `[1,3]`，birth 取 `[-w,w]`，依次取 `w = 0.05, 0.1, 0.25, 0.5, 1, 1.5, 2, 2.5, 3, 4, 5, 6`。前七组平均正收益密度为 0.567 至 1，第二轮相对第一轮在 Windows 上快 1.94× 至 3.40×，在 WSL 上快 2.37× 至 5.23×。其余五组没有稳定收益。0.5 是本轮采用的经验阈值。
- Windows 另以同一组 512 点输入交替执行第一轮、第二轮各 32 次。uniform W2 的中位数从 77.715 ms 增至 83.992 ms，uniform 单阈值从 5.828 ms 增至 6.482 ms，完整距离从 17.837 ms 降至 7.870 ms。负对照的波动较大，以上结果仅覆盖这台机器和这些合成输入。
- C++ 内核可在两个构建目录分别运行 `wasserstein_core_bench --experiment adaptive --min-size 512 --max-size 512 --pattern clustered --repetitions 3 --rounds 11`，再将分布改为 `uniform` 和 `near_diagonal`。该命令包含 Hungarian 参考检查与分阶段统计。Linux 保留 `long double` 标量路径，需单独计时。

### 正确性与外部参考值

第二轮还修复了基线的浮点窗口边界。以 `x = -1`、`y = 2^-54`、`r = 1` 为例，双精度下 `abs(x-y) == r`，但 `nextafter(x+r, +∞)` 小于 `y`，会漏掉这条边。KD 树和横坐标扫描现在先将半径向上扩大一个浮点间隔，再计算候选窗口。最终判断仍使用原阈值。回归测试覆盖两个坐标轴、窗口两端以及前一个浮点阈值。

另用种子 `294613` 检查 576 对图，覆盖 5 至 129 点、矩形、重复点、孤立点和不同的坐标尺度。对照 SciPy 的二分图匹配与线性指派，双向 Bottleneck 距离及临界阈值判断均一致。W2 绝对误差除以参考距离和坐标缩放因子中的较大者，最大值低于 `1.3e-15`。

两端各有 3,220 个 Wasserstein 批量结果与各自基线逐位相同，其中 260 个另用 GUDHI/POT 核对。Bottleneck 的 508 组输入取自 `tests/test_gudhi_differential.py`。用中点投影构造增广二分图，对候选距离二分并用 SciPy 的 `maximum_bipartite_matching` 判断可行性。所得参考值与 Windows GUDHI 3.13.0 完全相同，两个平台各 12,196,065 次内核比较均与这组值一致。

WSL 上用固定的 GUDHI 3.13.0 运行该脚本的 `--geometric-only` 会在 `case=50` 失败。该例所有点配到对角线的最大代价为 `0.8096720912866999`，最小跨图距离为 `1.0784904920856189`，因此前者就是最优值。这组输入未用于计时。

该例触发了 [GUDHI #1367](https://github.com/GUDHI/gudhi-devel/pull/1367) 已修复的提前退出条件。3.13.0 发布于 2026-07-02，修复于 2026-08-27 合并。WSL 上对照编译 3.13.0 与修复提交 [`4ec34ac`](https://github.com/GUDHI/gudhi-devel/pull/1367/commits/4ec34ac55e6d2e8cfd7c322e84c1b0a56d516d51)，原版在每侧 7 个顶点、3 个未匹配顶点、增广路径深度 3 时误判不可行。将阈值从 `sqrt(n)` 改为 `sqrt(2n)` 后，该例 144 种点序的正确数从 0 增至 144，全部 508 组双向精确距离均与独立参考值一致。

## 第一阶段单独复测 Wasserstein 稠密矩阵

本轮对比合并基线 `5adcb11` 与 `src/wasserstein.cpp` 的 Git blob `bc823f8a0cd0`。测试机仍为 Core Ultra 7 155H。Windows 11 使用 MSVC 19.44 Release 和 AVX2，WSL2 Ubuntu 24.04 使用 GCC 13.3 Release 和标量内核，候选生成最多使用 8 个线程。

- 稠密图直接把正收益写到最终矩阵，省去逐行候选向量和二次复制。超过 1024 对点时，先用原有窗口采样排除明显稀疏的输入。其余输入逐行统计，累计正收益边达到全部点对的 15% 就停止预扫描。未达到时保留原来的候选和选图流程。预扫描计入候选时间，`candidate_pairs` 仍按逻辑候选计数。
- 矩阵沿长边连续存放。矩形 SAP 每次扫描前确定行地址，移除孤立顶点后若长短边反转，则用预先计算的偏移访问。匹配顺序和最终距离的累加顺序不变。

### WSL 内存与缓存

C++ 单次调用使用两个 `PreparedDiagram`、默认配置和独立的 `WassersteinStats`。每个场景重置 `std::mt19937_64(20261229)`，依次生成两图。每点用 `std::uniform_real_distribution<double>` 依次抽取 birth 和 persistence，分布区间同上，death 为两者之和。表中箭头均从基线指向本轮。

堆峰值是从进入距离函数到返回期间，替换全局 `operator new` 跟踪到的同时存活的请求字节数，不含预处理、分配器自身开销和线程栈。`peak_graph_bytes` 只计算最终图，无法体现候选向量的开销。RSS 另用无分配探针的独立进程测量，每版交替启动 7 次，报告 Linux `getrusage(RUSAGE_SELF).ru_maxrss` 中位数，包含预处理和进程本身。

| 输入 | C++ 堆峰值（字节） | 分配次数 | 峰值 RSS（KiB） |
|---|---:|---:|---:|
| 512×512 聚簇 W2 | 6,353,986 → 2,151,490 | 5,166 → 27 | 9,680 → 5,808 |
| 1024×1024 聚簇 W2 | 25,290,818 → 8,497,218 | 11,312 → 27 | 27,632 → 12,144 |
| 1024×256 聚簇 W1 | 6,391,106 → 2,180,418 | 9,262 → 27 | 9,680 → 5,984 |
| 512×512 均匀 W2 | 3,488,850 → 2,151,490 | 4,189 → 16 | 7,040 → 5,632 |
| 512×256 均匀 W1 | 1,765,790 → 1,094,270 | 3,601 → 16 | 5,280 → 4,576 |
| 512×512 近对角线 W1 | 84,208 → 84,208 | 3,288 → 3,288 | 3,696 → 3,696 |

该 WSL2 环境的 `perf` 不支持硬件缓存事件。下表为 Valgrind 3.22.0 Cachegrind **模拟的读写未命中次数**。使用 `--cache-sim=yes --instr-at-start=no --I1=32768,8,64 --D1=49152,12,64 --LL=8388608,16,64`，只在上述 C++ 调用前后开启和关闭统计。每个输入每版模拟一次，模拟器下的耗时不参与性能比较。

| 输入 | 一级数据缓存未命中 | 末级缓存数据未命中 |
|---|---:|---:|
| 512×512 聚簇 W2 | 1,124,971 → 960,837 | 100,657 → 34,692 |
| 1024×256 聚簇 W1 | 728,790 → 242,236 | 101,392 → 35,210 |
| 512×512 均匀 W2 | 1,865,657 → 1,768,944 | 50,079 → 34,426 |
| 512×256 均匀 W1 | 482,153 → 118,375 | 25,665 → 17,705 |
| 512×512 近对角线 W1 | 4,504 → 4,522 | 2,371 → 2,373 |

### 批量调用耗时

Windows 与 WSL 分开测量。使用上节 Python 的生成方法和种子 `20260812`，预热后随机交替执行两版各 21 轮，报告 `wasserstein_distances` 整批的中位数 / p95（毫秒）。左侧点数为查询大小，右侧为单个目标大小。

| 输入 | Windows | 加速比 | WSL Linux | 加速比 |
|---|---:|---:|---:|---:|
| 512×512 clustered W1，2 个目标 | 24.593 / 31.033 → 17.879 / 21.740 | 1.38× | 131.697 / 149.429 → 117.733 / 128.353 | 1.12× |
| 512×512 clustered W2，2 个目标 | 25.948 / 32.011 → 19.271 / 21.842 | 1.35× | 137.353 / 154.392 → 118.929 / 134.345 | 1.15× |
| 1024×256 clustered W1，4 个目标 | 19.052 / 23.412 → 9.560 / 11.097 | 1.99× | 22.732 / 27.745 → 14.629 / 16.001 | 1.55× |
| 1024×256 clustered W2，4 个目标 | 203.579 / 248.923 → 71.700 / 107.101 | 2.84× | 755.132 / 867.676 → 615.363 / 706.386 | 1.23× |
| 512×256 uniform W1，4 个目标 | 5.226 / 8.605 → 4.281 / 7.883 | 1.22× | 12.633 / 21.938 → 9.864 / 16.638 | 1.28× |
| 512×256 uniform W2，4 个目标 | 16.303 / 20.192 → 10.647 / 15.407 | 1.53× | 83.941 / 106.044 → 69.429 / 91.042 | 1.21× |
| 256×512 uniform W1，4 个目标 | 6.273 / 8.305 → 5.037 / 9.575 | 1.25× | 9.640 / 13.987 → 9.346 / 11.938 | 1.03× |
| 256×512 uniform W2，4 个目标 | 16.271 / 26.695 → 14.490 / 19.681 | 1.12× | 63.083 / 84.777 → 56.340 / 77.561 | 1.12× |
| 512×512 uniform W1，2 个目标 | 19.635 / 24.986 → 17.561 / 22.579 | 1.12× | 97.604 / 119.217 → 86.349 / 106.093 | 1.13× |
| 512×512 uniform W2，2 个目标 | 22.182 / 32.076 → 18.129 / 27.105 | 1.22× | 176.945 / 248.182 → 157.569 / 230.341 | 1.12× |
| 512×512 near_diagonal W1，8 个目标 | 3.786 / 7.584 → 3.697 / 6.734 | 1.02× | 6.302 / 7.097 → 4.493 / 8.169 | 1.40× |
| 512×512 near_diagonal W2，8 个目标 | 4.799 / 5.765 → 4.765 / 9.509 | 1.01× | 3.760 / 4.383 → 3.000 / 5.324 | 1.25× |

两平台各验证 3,340 个批量结果，与各自基线逐位一致，其中各 300 个另用 GUDHI/POT 核对。C++ 测试以 CSR 加 Hungarian 为独立对照，覆盖长短边反转、两种存储方向、稀疏误判和同一工作区的连续复用。

内存收益集中在稠密图。近对角线 W1 的堆峰值和分配次数与基线相同。两平台的近对角线 W2、Windows 的 256×512 均匀 W1 和 WSL 的近对角线 W1 在本次测试中 p95 上升。预扫描也可能重复计算一部分点对，尤其是采样窗口宽而正收益边少的输入。以上计时仅覆盖这台机器和列出的合成分布。

## 结果归档

- 原始逐轮计时、临时诊断数据、探针和本地辅助脚本统一放入 `benchmarks/results/`；该目录默认忽略，不纳入版本控制。
- 可长期复现的正式 benchmark 应整理为 `benchmarks/` 下的源码；面向用户的最终汇总放入正式文档，并只保留理解表格所需的测试口径。
- 不要在仓库根目录或文档目录散放 JSON、NPZ、对象文件、可执行文件及其他实验中间产物。
