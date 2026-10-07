# Zeta 项目质量评审报告

评审日期：2026-10-07　评审对象：`/Users/aiziqi/Desktop/Project/zeta`（v0.13.0）
评审方式：全仓阅读 + 分模块深度审计 + **在本机实际编译/运行验证**
标注约定：**【实测】** = 本次评审实际运行复现；**【静态】** = 阅读代码与标准规则推导，未运行复现。

---

## 一、结论速览

Zeta 是一个**成熟度明显高于同类平均水平**的 header-only C++20 库。基础设施（CI 矩阵、4 类 sanitizer 预设、21 个 fuzz 目标、7 个 benchmark、安装导出、4 篇设计文档）基本齐全，代码卫生很好：**0 个 TODO/FIXME、114 个头文件全部自包含且 `-Werror` 干净、无匿名命名空间、无头文件内非 inline 的命名空间作用域定义**。

问题不在"没有工程"，而在三处：

1. **少数已实测复现的内存安全 / UB / 崩溃 / 性能退化缺陷**——其中 `hash_combine` 浮点越界读是真正的内存安全 bug，`flat_hash_map` 在"擦除后重填"这一常见负载下性能退化 2 个数量级。
2. **配置存在但从未生效**：`.clang-tidy`（自带 `WarningsAsErrors`）、`.clang-format`、fuzz 语料、性能基线都"有文件没执行"，CI 里没有对应作业。
3. **文档与实现不一致**，最突出的是 README 的性能表格既不来自仓库内任何 benchmark，又与仓库自带的 churn benchmark 结论相反。

### 1.1 本次实际运行的验证（全部通过，可作为基线）

| 验证项 | 结果 |
|---|---|
| `build/ci-release` 构建 + `ctest` | **68/68 通过**（1.12 s） |
| `build/ci-asan`（AddressSanitizer） | **68/68 通过**（9.88 s） |
| `build/ci-ubsan`（UndefinedBehaviorSanitizer） | **68/68 通过**（6.55 s） |
| `build/ci-tsan`（ThreadSanitizer，本机 arm64 额外验证） | **68/68 通过**（15.49 s） |
| `ctest -j8` 连续两次 | **68/68**，0.15 s，并行安全 |
| **114 个头文件逐一独立编译**（自写脚本，`-Wall -Wextra -Wpedantic -Werror -fsyntax-only`） | **114/114 零失败**——头文件自包含性与警告洁净度优秀 |
| `cmake --install` + `find_package(zeta)` 消费端冒烟 | 通过；117 个文件，25 个导出 target |
| 导出包是否污染消费端编译选项 | 无 `INTERFACE_COMPILE_OPTIONS`，`cxx_std_20` 与 `find_dependency(Threads)` 正确 |
| 自写 `LockFreeQueue` MPMC 压测（4 生产者 × 4 消费者 × 50k）under TSan | 零数据竞争、零丢失、零重复、校验和精确匹配 |
| 自写 `Channel` 有界阻塞压测（3 生产者 × 3 消费者 × 20k，容量 64）under TSan | 60,000/60,000 全部收到，零竞争，校验和精确匹配 |

> 说明：我第一次写的 Channel 压测（先 `join` 消费者再 `Close`）确实挂住了——但那是**我的测试用例缺陷**（消费者阻塞在 `Receive()` 里等不到后续元素），不是库的问题。改成"生产者 join → `Close()` → 消费者 join"后立即通过。记录在此以免误导。

**工程层面没有 CRITICAL 缺陷**：包能装、能导、能用，测试全绿。但**代码层面有 5 个已复现的内存安全/崩溃缺陷**，且现有 68 个测试与 4 套 sanitizer 全部漏掉——详见第二节。

### 1.2 本次评审额外做的针对性实验（问题定位用）

为验证问题，我在临时目录写了若干独立复现程序（**未修改仓库任何文件**），结果见第二、三节：

- ASan/UBSan 下调用 `hash_combine(0, 1.0f)`、`Format("{9999999999}",1)`、`StrSplit(2e5 个逗号, SkipEmpty)`（-O0）、moved-from `btree_map::insert`、`MemoryPool` 双重释放。
- 受控性能实验：`flat_hash_map` 擦除-重填 vs 重哈希后重填；`btree_map` vs `std::map` 升序插入；探测步数插桩统计。
- 带看门狗的并发/挂起测试：`whenAll`/`collectAll`/`collectN`/`collectAny` 传入无效 Future（5 个变体全部正常返回，见第二节末"已证伪"）。
- TSan 压测：自写 `LockFreeQueue` 4×4×50k MPMC、`Channel` 有界阻塞 3×3×20k。

### 1.3 两个"审计结论"经复核被**证伪**，特此列出

1. **"`whenAll`/`collectAll`/`collectN`/`collectAny` 遇到无效或已消费的 Future 会永久挂起"——证伪。** 我构造了 5 个变体（`whenAll` 含无效 Future、`collectAll` 含无效 SemiFuture、`collectN` 含无效 Future、`collectAny` 含无效 Future、`whenAll` 含已消费 Future），全部在 10 秒看门狗内正常返回：前四类返回错误状态（`ok=0`），`collectAny` 返回成功者（`ok=1`）。这是期望行为，不是缺陷。
2. **"CI 从不调用 `ci-tsan` 预设"——证伪。** `.github/workflows/ci.yml:66-83` 有独立的 `linux-clang-tsan` 作业，执行 `cmake --preset ci-tsan`、`cmake --build --preset ci-tsan`、`ctest --preset ci-tsan`。TSan 确实在 CI 里跑（Linux clang-18）；此外我本机 arm64 也跑通了 68/68。

保留这两条是因为：它们说明**报告里其余"未实测"的条目必须被当作待验证假设对待**，也说明交叉复核是必要的。

---

## 二、P0：已实测复现的缺陷（建议立即修）

### P0-1　`hash_combine` 浮点哈希越界读（内存安全，CRITICAL）【实测】

```cpp
// zeta/hash/hash.h:219-224
} else if constexpr (std::is_floating_point_v<T>) {
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));   // ← sizeof(bits) 恒为 8
    Feed(static_cast<const void*>(&bits), sizeof(bits));
}
```

`sizeof(bits)` 是 8，但 `float` 只有 4 字节，于是从栈上多读 4 字节。`long double`（16 字节）则被截断。

**实测**：`zeta::hash_combine(0, 1.0f)` 在 ASan 下直接报
`AddressSanitizer: stack-buffer-overflow ... READ of size 8`，
栈帧 `[32, 36) 'ref.tmp'` 越界。附带后果：哈希值依赖相邻栈内存 → 同一次运行内不稳定。

**为什么 CI 没抓到**：ASan 作业是存在的，但 `tests/hash/` 从未用浮点调用 `hash_combine`；`fuzz/hash_hash_fuzz` 只喂随机字节，不会构造浮点调用。

**修复**：`uint64_t bits = 0; std::memcpy(&bits, &value, sizeof(T));`，并对 `sizeof(T) > 8`（`long double`）单独走字节路径；或直接特化 `float`/`double`/`long double`。工作量 **S**。

---

### P0-2　`flat_hash_map` 墓碑不回收 → "擦除后重填"退化到 O(n^1.5)【实测】

```cpp
// zeta/container/internal/raw_hash_set.h:907-914
void ensure_capacity_for_insert() {
    const size_t load_limit = capacity_ - capacity_ / 8;
    if (capacity_ == 0 || size_ >= load_limit) {
        rehash_impl(checked_next_capacity(capacity_));
    } else if (deleted_ >= load_limit - size_) {   // ← 等价于 size_+deleted_ >= 0.875*capacity
        rehash_impl(capacity_);
    }
}
```

容量为 `2n` 的表被整体擦除后，`size_=0, deleted_=n`，判定为 `n >= 1.75n` 恒假 → **永远不会回收墓碑**。于是 `kDeleted` 形成连续长串，而 Swiss Table 的探测必须穿过连续的墓碑串才能确定"键不存在"，`prepare_insert` 的探测循环又没有上界。

**实测数据**（`reserve(2*n)`，插入 0..n-1 后全部擦除，再重填；默认 `std::hash<int>` 为恒等哈希，顺序整数键是最常见的真实用法）：

| n | 重填耗时 | 同一表 `rehash(capacity)` 后重填 | 倍数 |
|---|---|---|---|
| 65,536 | 71.7 ms | 0.50 ms | **143×** |
| 262,144 | 574.9 ms | 2.05 ms | **280×** |

探测步数随容量增长（`n=1024/4096/16384/65536` → 每组 8.4 / 16.0 / 31.1 / 61.3 步），即每次操作 Θ(√capacity)，整体超线性。

**查找同样受害**（在墓碑化的表上查找必然不存在的键）：

| n | 墓碑态查找 | `rehash` 后查找 | 退化 |
|---|---|---|---|
| 16,384 | 44.2 ns | 2.2 ns | 20× |
| 65,536 | 81.3 ns | 2.1 ns | 38× |
| 262,144 | 152.1 ns | 2.1 ns | **71×** |

**对照组**：同一负载换用混合哈希，重填只要 1.75 ms、查找 3.1 ns——即根因是"连续墓碑串 + 不回收"，而**库默认使用 `std::hash<K>`（整数上是恒等映射）使这个根因极易触发**。注意库里其实已有高质量的 `zeta::Hash`（xxHash64），但 `flat_hash_map`/`node_hash_map`/`flat_hash_set`/`node_hash_set`/`lru_cache`/`lfu_cache` 六个容器**全部**默认 `std::hash`，没人用它。

**已实测的修复方案**：把墓碑计入插入预算——

```cpp
} else if (deleted_ + size_ >= load_limit || deleted_ > capacity_ / 8) {
    rehash_impl(capacity_);   // 回收墓碑
}
```

在临时副本上验证：`n=65,536` 重填 **71.7 ms → 1.04 ms（69×）**，`n=262,144` **574.9 ms → 3.93 ms（146×）**。
残余问题（需一并考虑）：纯读阶段（只擦不插）仍会看到墓碑态查找退化，因此建议同时给 `find_impl` 的探测循环加上界，或在擦除侧抑制墓碑比例。

**顺带修**：默认哈希改为 `zeta::Hash<K>`（或至少为整型提供混合哈希）——这同时是 README 性能声明成立的前提。工作量 **S（策略修复）+ S（默认哈希）+ S（回归基准）**。

> 补充：仓库自带的 `benchmarks/flat_hash_map_bench.cpp:38` `BM_FlatHashMap_EraseInsertChurn` 正好覆盖这个反例，4096 元素时可达 4.9 ms——但 CI 的 `benchmark-smoke` 只跑 `--benchmark_min_time=0.001s` 且不与 std 对比，所以这个信号一直没被读出来。

---

### P0-3　`StrSplit(..., SkipEmpty)` 深递归 → Debug/Sanitizer 构建栈溢出【实测】

```cpp
// zeta/strings/str_split.h:153-158
if constexpr (SkipEmptyV) {
    if (current_.empty() && !done_) { advance(); return; }   // ← 每个空片段一层递归
}
```

**实测**：`zeta::StrSplit(std::string(200000, ','), ',', zeta::SkipEmpty)` 遍历时

- `-O2`：存活（编译器把尾调用优化成循环），得到 0 个片段；
- **`-O0`：SIGSEGV（exit 139）**。

`-O0` 正是本项目**全部 sanitizer 预设使用的构建类型**（`asan`/`ubsan`/`tsan` 都是 `CMAKE_BUILD_TYPE=Debug`），也是 MSVC Debug 的常态。因此这是"能在 CI 的 sanitizer 作业里崩掉"的缺陷——只要 fuzz 语料给出足够长的分隔符串；当前 `portable_fuzz_main.cpp:64` 把随机输入限制在 512 字节以内，正好绕过了它。

**修复**：把递归改成 `while (current_.empty() && !done_) { ... }` 循环。工作量 **S**。

---

### P0-4　`zeta::Format` 索引累加整型溢出（UB）【实测】

```cpp
// zeta/strings/format.h:56-59
int idx = 0;
while (p != end && *p >= '0' && *p <= '9') {
    idx = idx * 10 + static_cast<int>(*p - '0');   // ← 无位数上界
    ++p;
}
```

**实测**：`zeta::Format("{9999999999}", 1)` 在 UBSan 下
`runtime error: signed integer overflow: 999999999 * 10 cannot be represented in type 'int'`（`format.h:57`），进程 abort。

这是**可由 fuzz 目标触达的 UB**：`fuzz/strings_format_fuzz.cpp` 直接把 fuzzer 输入当格式串，但 CI 只做 256 次固定种子的随机冒烟（`portable_fuzz_main.cpp:31-35` 的种子由 `argc` 派生，每次运行完全相同），所以永远走不到。同一函数还有两处静默错误处理【实测】：

- `Format("a{5}b", 1)` → `"a{b"`（越界占位符吞掉了数字和 `}`）；
- `Format("{} {}", 1)` → `"1 "`（缺参数静默消失，代码里 `used[]` 数组是死代码，说明原本想做参数个数校验）。

**修复**：限制累加位数（如最多 3 位）、越界 `{N}` 原样回吐、参数个数不匹配时明确报错或断言。工作量 **S–M**。

---

### P0-5　`btree_map` 对 moved-from 对象插入 → 空指针解引用崩溃（CRITICAL）【实测】

标准容器在被移动后必须处于"有效但未指定"状态、可继续使用。`zeta::btree_map` 不是：移动构造默认化后源对象的 `root_ == nullptr`，而 `insert` 路径不做判空（`find` 做了）。

**实测**：`auto m2 = std::move(m); m.insert({2,2});` → UBSan 报
`member call on null pointer of type '...::Node'`（`btree_impl.h:222`、`:44`），随后 ASan 报 `SEGV on unknown address 0x18`（`Btree::insert`）。

**修复**：移动构造后给源对象重建一个空根，或在 `insert_unchecked` 里判空重建。工作量 **S**。
（顺带：`btree_map` 还缺 `at`/`try_emplace`/`insert_or_assign`/反向迭代器，`btree_set` 没有 `erase(iterator)`，与 `std::map` 的可替换性还有差距。）

---

### P0-6　`btree_map` 升序插入是二次复杂度：比 `std::map` 慢约 1500 倍（CRITICAL）【实测】

`Btree::insert` 在目标叶子满时执行 `Btree staged(*this)`（`btree_impl.h:236`）**整树深拷贝**，然后 `root_ = std::move(staged.root_)`（`:240`）。一个 64 值的叶子分裂后剩约 32 个值，于是**每约 32 次插入就要拷贝整个树**，并且**替换 `root_` 会让此前所有迭代器/引用全部失效**（违反 `btree_impl.h:29` 自己标注的 O(log N) 与 absl 的引用稳定性契约）。

**实测**（Release，升序插入，同一台机器同一进程内对比）：

| N | `std::map` | `zeta::btree_map` | 倍数 |
|---|---|---|---|
| 20,000 | 2.0 ms（102 ns/次） | 678.6 ms（33,928 ns/次） | **332×** |
| 50,000 | 2.7 ms（54 ns/次） | 4,041.1 ms（80,822 ns/次） | **1,497×** |
| 200,000 | — | 67,017 ms（335,084 ns/次） | — |

每次插入成本随 N 线性增长（34 µs → 81 µs → 335 µs），即总复杂度 **O(N²)**。同时 `Btree::erase(iterator)` 删除内部节点元素时也是整树重建（`btree_impl.h:317-334`），同样是 O(N) 且失效全部迭代器。

**修复**：把分裂路径改成原地强异常安全（先分裂、再构造新元素；仅在 `value_type` 的移动/拷贝可能抛异常时才回退到 staging），删除节点的删除按标准 B 树借用/合并实现。工作量 **L**。这是目前**性价比最高的单点性能修复**。

---

### P0-7　`MemoryPool::Deallocate` 双重释放 → 同一地址被分配给两个活对象（CRITICAL）【实测】

`memory_pool.h:70-76` 无条件把块压回 `free_list_`、无条件 `--allocated_blocks_`，不做任何归属或重复释放校验。于是同一块会在空闲链表里出现两次，后续两次 `Allocate()` 返回同一地址 → 两个活对象静默别名（堆破坏）；`allocated_blocks_` 下溢还会让 `Available()` 报告接近 SIZE_MAX，`TryReserve()` 从此不再扩池。

**实测**：`pool.Allocate(); pool.Deallocate(p); pool.Deallocate(p);` 之后两次 `Allocate()` 返回**完全相同**的地址 `0x6210000010c0`。注意 ASan/UBSan **不会**报错，因为这块内存在池自己的 arena 里。

**修复**：至少在 Debug 里校验块归属与重复释放（记录 chunk 区间 / `FreeBlock` 加 magic），`Deallocate` 忽略外来指针。工作量 **S（debug 校验）/ M（完整校验）**。

---

### P0-8　`CallOnce` 在初始化函数抛异常后仍向后续调用者报告"成功"（HIGH）【实测】

`once.h:41-56`：初始化抛异常时 catch 把状态置为 2 后重抛，**后续到达的调用者看到状态 2 就直接返回**，把失败当成成功。`std::call_once` 的语义是重试，这里既不重试也不暴露失败，调用者会带着未初始化状态继续往下走。

**实测**：初始化函数抛 `runtime_error("boom")` 后，第二个调用者**正常返回**（`initializer_ran=1`，`later_caller_saw_success=1`）。

**修复**：在标志里存 `std::exception_ptr` 并对每个调用者重抛（对齐 `std::call_once`），或改名 `TryOnce` 并把失败状态暴露出来。工作量 **S**。

---

## 三、P1：正确性与 API 契约缺陷

### 3.1 已实测复现

| # | 问题 | 实测证据 | 位置 | 修复 |
|---|---|---|---|---|
| 1 | **`ZETA_RETURN_IF_ERROR` 无法用于返回 `StatusOr<T>` 的函数** | 编译失败：`no viable conversion from '::zeta::StatusBuilder' to 'zeta::StatusOr<int>'`（`StatusBuilder→Status` 与 `Status→StatusOr<T>` 两次用户定义转换被标准禁止） | `zeta/status/status_macros.h:16-20`；文件头 `:5` 却写着 "Status / StatusOr propagation" | 宏尾改为 `.Build()`；补一个返回 `StatusOr<int>` 的回归测试。**S** |
| 2 | **`btree_map` 不是 C++20 range**，无法与 `std::ranges` 互操作 | 概念检查：`input_range<btree_map<int,int>> = 0`，而 `flat_hash_map = 1`、`node_hash_map = 1`、`std::map = 1`。原因是 `btree_map::iterator::operator*` 返回自造的 `reference_proxy&`（`btree_map.h:83-87`），`value_type&` 绑定失败；`bidirectional_iterator`/`forward_iterator` 概念同样为 0 | `zeta/container/btree_map.h:63-87` | 让迭代器满足 `indirectly_readable`（proxy 需提供 `common_reference`），或明确降级为 input iterator 并在文档中声明不可用于 ranges。**M** |
| 3 | **`Cord::Append(Cord&&)` 自追加会清空对象** | `c.Append(std::move(c))` 后 `size()==0`、内容为空（正确结果应为 64）；`Append(const Cord&)` 自追加按标准是 UB（`vector::insert` 自区间），libc++ 恰好给出正确结果 | `zeta/strings/cord.h:157-168`（`other.clear()` 清的是自己）、`:147-155` | 入口加 `if (&other == this) return;`（或先做本地副本）。**S** |
| 4 | **`StrCat(3.14f)` 输出 `3.140000104904175`** | `AlphaNum(float)` 转发到 `from_double(double)`，按 double 最短往返打印；`StrCat(3.14)` 正常输出 `3.14`。现有测试只用 `r.find("3.14")==0` 前缀匹配，掩盖了问题 | `zeta/strings/internal/alpha_num.h:50` | 增加 `from_float` 走 float 版 `to_chars`；把测试改为全等断言。**S** |
| 5 | **`Format` 越界占位符/缺参静默丢弃**（见 P0-4） | `Format("a{5}b",1)="a{b"`；`Format("{} {}",1)="1 "` | `zeta/strings/format.h:108-121` | 同上。**M** |
| 6 | **`Flag<T>::CurrentValue()` 线程局部缓冲被同类实例共享** | 两个 `Flag<std::string>` 依次调用 `CurrentValue()` 后，第一个返回值变成第二个的值：`a="beta" b="beta"`，且 `a.data()==b.data()`。生成帮助文本/导出配置时静默取错值 | `zeta/flags/flag.h:97-102, 104-109`（`thread_local std::string scratch` 在函数内，每个 `T` 只有一份） | 改为按值返回 `std::string`，或把缓冲放进调用方传入的出参。**S** |
| 7 | **`ZETA_LOG` 被等级过滤时仍然求值全部 `<<` 操作数** | `SetMinLogSeverity(ERROR)` 后 `ZETA_LOG(INFO) << Expensive()`，`Expensive()` 实际被调用 1 次；`ShouldLog` 只在析构里查 | `zeta/log/log.h:43, 99-104` | 在宏/`operator<<` 入口加 `ShouldLog` 短路。**S** |
| 8 | **`InlinedVector::emplace_back` 缺自别名保护 → 静默写入 moved-from 值** | `InlinedVector<std::string,2> v = {"aaaa…","bbbb…"}; v.emplace_back(v.front());` 后 `v.back()` 是**空串**（应为 `"aaaa…"`）。`size_==capacity_` 时 `grow()` 先移动元素，`v.front()` 引用的原地存储已变成 moved-from；`push_back`/`insert`/`resize` 都有 `aliases_element` 保护，唯独 `emplace_back` 没有【实测】 | `zeta/container/inlined_vector.h:360-366`（对比 `:334-345`、`:391-407`） | 复用 `emplace` 已有的单参数别名检查。**S** |
| 9 | **`flat_hash_map::reserve(n)` 不保证"size ≤ n 期间不重哈希"** | `m.reserve(113)` 后 `capacity()==128`（装载上限 112），插入第 113 个元素时容量涨到 **256**——`reserve` 的核心契约被违反【实测】 | `zeta/container/internal/raw_hash_set.h:344-349` 对比 `:907-914` | 改为 `rehash((n*8+6)/7)` 或循环直到 `capacity_ - capacity_/8 >= n`。**S** |

### 3.2 静态分析结论（高置信，建议先写复现测试再改）

| 问题 | 位置 | 说明 |
|---|---|---|
| **日志在持锁状态下回调用户代码** | `zeta/log/internal/sink.h:277-282`（`SendToActiveSink` 持 `SinkState` 共享锁调用 `sink->Send`）、`:85-90`（持锁调用 `formatter->Format`）、`:147-155`（`FileLogSink` 持非递归 `mu_` 再调 `FormatLogRecord`） | 已逐行确认锁跨越用户回调。自定义 sink 内再打日志 → 同线程递归 `lock_shared`（对 `shared_mutex` 是 UB）；回调内调用 `SetLogSink`/`SetLogFormatter` → 共享锁未释放又取独占锁 = **必然死锁**；自定义 formatter + `FileLogSink` 组合下重入 `mu_` 也是死锁。建议：锁内只取指针，出锁再调用；或在文档中把"不可重入"写成受检前置条件。**M** |
| **`Any::get<T>()` 类型不匹配在 NDEBUG 下空指针解引用** | `zeta/types/any.h:72-98`（四个重载都只有 `assert`） | `std::any_cast` 会抛 `bad_any_cast`，这里退化为未定义行为。建议抛异常并写明前置条件。**S** |
| **`StatusOr` 的 `noexcept` 声明不实 → `std::terminate`** | `zeta/status/statusor.h:236-241, 243-253`（拷贝仅依据 `T` 判定 `noexcept`，却要拷贝会堆分配的 `Status`）、`:229-232`（`noexcept` 构造函数里构造 28 字符错误消息 → 堆分配） | 内存紧张时 `std::bad_alloc` 变成 `terminate`；`:229` 还把 `OkStatus()` 静默变成 INTERNAL 错误。**S** |
| `StatusChain::CausedBy` 重复记录 cause 且可能自插 | `zeta/status/status_chain.h:55-59` | `cause.ToStatus()` 已展平 causes，随后又 range-insert 一次；`&cause == this` 时向自身 vector 插入。**S** |
| fallback `int128` 负移位 UB、`>> 0` 位移 64 | `zeta/numeric/int128.h:202-212, 433` | 内置路径有 `bits<0` 钳制，fallback 没有——**同一个源文件在 GCC/Clang 合法、在 MSVC（fallback 存在的意义）是 UB**。**S** |
| `hash_combine` 忽略 `zeta::Hash<T>`，字符串字面量按地址哈希 | `zeta/hash/hash.h:226-228` | 文档声称特化 `Hash` 即可接入 `hash_combine`，实际走 `std::hash`；`hash_combine(0,"abc")` 结果受 ASLR 影响、每次运行不同。**M** |
| 默认文本日志不转义 → 日志注入 | `zeta/log/internal/sink.h:40-53`（消息与字段原样写出） | 消息里带 `\n` 可伪造日志行，ANSI 转义可直达终端。库内已有 `zeta::CEscape` 却没被使用。**S** |
| JSON formatter 转义不完整 | `zeta/log/formatters.h:17-30`（只处理 `" \ \n \r \t`） | 其它 C0 控制字符原样输出 → 非法 JSON。**S** |
| `FileLogSink` 静默失败 | `zeta/log/internal/sink.h:160-168`（`fopen` 失败无回退、`fwrite`/`fflush` 返回值未检查）、`:202-204`（`max_files_==1` 直接删日志） | 日志可能"静默消失"；`max_files` 语义是 `+1` 个文件且未测。**M** |
| crash handler 无备用栈、进入标志非原子 | `zeta/debugging/crash_handler.h:27-30, 82-88`（`std::signal`、无 `sigaltstack`/`SA_ONSTACK`） | 最常见的致命信号——栈耗尽型 SIGSEGV——根本进不了 handler；多线程同时崩溃会交错输出。**M** |
| `metrics::Histogram::Observe` 每次加锁且不可移动 | `zeta/metrics/metrics.h:84-92, 126-128` | 请求路径上的直方图会把多线程串行化，且无法放进容器/工厂返回。`Counter`/`Gauge` 已用原子，直方图建议改为构造时定长的原子桶。**M** |
| `SimpleAtoi`（浮点）可接受尾随垃圾、受 locale 影响 | `zeta/strings/numbers.h:54-76` | 输入超过缓冲区长度时被截断后再判定"完全消费"，`255 个 9 + "XYZ"` 返回 true。**M** |
| `ZETA_ASSIGN_OR_RETURN` 是无花括号多语句宏 | `zeta/status/status_macros.h:22-26` | `if (c) ZETA_ASSIGN_OR_RETURN(...); else` 会被拆坏；同一行两次使用会因 `__LINE__` 撞名。**S** |
| 移动构造的 `noexcept` 写成无条件，导致隐式删除 | `zeta/types/optional.h:49,51`、`variant.h:36,38` | 按 `[dcl.fct.def.default]/3`，显式 `noexcept` 与隐式规格不符时该特殊成员被定义为 deleted → 载荷移动可能抛异常的 `Optional<T>` 反而完全不可移动。**S** |
| `clock.h` 文档示例无法编译 | `zeta/time/clock.h:17` | `Clock::Now() - start` 返回 `int64_t`，`Duration` 无该转换构造。**S** |
| 公共 API 藏在 `internal/`，与 `docs/api-stability.md` 自相矛盾 | `zeta/log/internal/severity.h`、`zeta/log/internal/sink.h` | `LogSeverity`/`LogSink`/`LogFormatter`/`SetLogSink`/`ScopedLogSink` 等是 README 的"可插拔 sink"用法所必需，而策略文档说 `internal/` 不得作为集成点。**M** |

### 3.3 futures / 协程 / 执行器：需要重点复核的高风险项（静态分析）

这一层是全库风险最高的区域：它同时涉及线程、生命周期与协程帧，而当前测试**没有**覆盖下面这些路径。以下均**未实测**，建议按"先写失败测试、再改代码"的顺序处理。

| 问题 | 位置 | 触发场景 |
|---|---|---|
| `co_await` 在 `await_suspend` 内恢复协程，可能 use-after-free | `coroutine.h:259-269`（注册的 `ThenTry` 回调直接 `handle.resume()`）+ `future.h:716-725`（就绪时内联执行延续）；`final_suspend` 返回 `suspend_never`（`coroutine.h:161,197`） | 线程 B 在 `await_ready()` 返回 false 之后、`ThenTry` 检查就绪状态之前兑现 promise → `Run()` 在 `await_suspend` 栈帧内执行，协程跑到结束、帧被销毁，而 `await_suspend` 仍在栈上。建议 `await_suspend` 内持状态锁复检并就绪则返回 `false`，或经 trampoline 延迟恢复 |
| `InlinedVector::emplace` / `erase` 在原地搬移路径上不满足异常安全 | `inlined_vector.h:439-448`、`:453-462` | `size_ < capacity_` 时先析构 `data_[idx]` 再搬移；若移动构造或新元素构造抛异常，则 `size_` 未自增/未自减，析构时**重复析构**（UB）或**泄漏**尾部元素。注意 `tests/container/inlined_vector_test.cpp:493-501` 用的是 `size_ == capacity_` 的扩容分支（该分支有 try/catch），**给出的是虚假信心**——需要补 `size_ < capacity_` 的用例并断言 `live_count` 归零 |
| `Future::GetFor` / `SemiFuture::GetFor` 丢失取消唤醒 | `future.h:541-548`（回调里 `notify_all` 未持 `state->mutex`）、`:826-833` | 取消信号落在"谓词求值"与"进入 `wait_until`"之间 → 通知丢失 → 线程睡满整个超时（例如 30 s）后才返回 Cancelled。`cancellation.h:219-225` 与 `notification.h:56-61` 是正确写法（状态变更与通知在同一把锁下） |
| `Bulkhead::Acquire` 丢失取消唤醒，可能无限阻塞 | `bulkhead.h:74-97`（`:75-77` 未持 `mutex_` 就通知；`:89` 在无限 deadline 下无保护等待） | 所有许可被长任务占用 + 无限 deadline + 取消信号落在 `:82` 与 `:89` 之间 → 线程永远阻塞。修法：把 `Register` 移到取锁之前（对已取消的 token，`Register` 会同步回调，否则会在非递归锁上自死锁），并让回调持 `mutex_` 再通知 |
| 并发 `Shutdown()` 时析构可能释放仍在使用的状态 | `executor.h:79-93`（`:82` 的 `if (stopping_) return;` 跳过 `:86-88` 的 join）、`:194-202` | 线程 A 正在 `Shutdown()` join 工作线程，线程 B 看到 `stopping_` 已置位就直接返回并析构对象 → `mutex_`/`tasks_` 被释放在工作线程仍在运行时。需要把 "stopping" 与 "joined" 分开，让每个调用者都等到 join 完成 |
| `SemiFuture` 保存裸 `Executor*`，跨线程延后解引用 | `future.h:127-138`、`:867`、`:1048` | `auto sf = std::move(f).Via(pool);` 之后 pool 先销毁，随后源 promise 兑现 → `DispatchContinuation` 调用已销毁对象的 `Add`。文档（`:729-731`）已声明该前置条件，但无法强制、无法检测，而"future 比 executor 活得久"是很自然的写法。建议改持生命周期令牌（`weak_ptr`）或提供显式 `Detach()` |
| `~Promise` / 协程 `unhandled_exception()` 在 noexcept 上下文中 `SetError` | `future.h:381-392`（`SetResult` 里 `result.emplace`）、`coroutine.h:163-165,199-201` | `T` 的移动构造可能抛异常时，析构里的失败路径会 `terminate` |
| `TaskGroup::Finish` 可能让 `active_tasks` 下溢 | `task_group.h:49-62`、`:127-133`（`--active_tasks` 无下限） | 第三方 `Executor::Add` 先入队再抛异常 → 双重完成 → 计数回绕到 SIZE_MAX → `Wait()` 永不返回 |
| `IntrusiveList` 析构不解链，钩子残留 | `intrusive_list.h:126`（默认析构）、`:166-171`、`:197-199` | 列表析构后元素仍带 `list_` 标记 → 该元素**永远无法**再被链接（`InsertBefore` 返回 false）；若新列表正好复用同一栈地址，`Unlink()` 会遍历已释放节点 |
| `LockFreeQueue` 一旦绑定 `ResourceBudget` 就不再无锁 | `lock_free_queue.h:84-85, 146` + `resource_budget.h:53-65`（每次记账都过一把 `std::mutex`） | 带预算的队列每次 push/pop 都要抢同一把全局锁，文档宣称的无锁性质与精心 padding 的计数器（`:174-176`）同时失效。建议给队列记账加原子快路径，或明确文档化"带预算即阻塞" |
| `Synchronized::WithRLock/WithWLock` 可以返回越过锁生命周期的引用/指针 | `synchronized.h:123-133`（`decltype(auto)` 透传回调返回值） | `const V& v = sync.WithRLock([](const V& x) -> const V& { return x; });` 返回后锁已释放，`v` 无保护。建议 `static_assert` 禁止返回引用/指针，另开显式逃逸口 |
| `node_hash_map::merge` / `node_hash_set::merge` 仍可能丢元素 | `node_hash_map.h:283-292`、`node_hash_set.h:228-237` | 先 `extract` 再从源删除；若插入抛异常，catch 里的 `if (node) source.insert(...)` 可能在节点已被移走时执行或自身再抛，元素静默丢失。`if (node)` 这个守卫读起来像保护，实际不是 |
| LFU 缓存热路径有分配与 O(k) 扫描 | `lfu_cache.h:115`（每次命中 `buckets_.try_emplace` 可能分配）、`:142/:152/:155-165`（每次淘汰扫描全部频率桶） | 命中频率 +1，目标桶通常不存在 → **每次读一次 malloc**；淘汰成本 O(频率桶数)。建议用按频率定长的小数组/侵入式桶链表 |
| 默认 H2 指纹在恒等哈希下退化，SIMD 过滤失效 | `raw_hash_set.h:59-63`（H2 取高 7 位）、`:782-797`（索引用低位） | `std::hash<int>` 为恒等映射时顺序键的 `h2` 全为 0 → 每个探测组的命中掩码几乎全 1，退化为逐槽比较。这与 P0-2 是同一根因的两个侧面，**改默认哈希即可同时缓解** |
| "异质查找无需构造临时 string"的注释不成立 | `flat_hash_map.h:16`、`flat_hash_set.h:14` 对比 `:30-31`（默认 `std::hash`/`std::equal_to` 都非 transparent） | `flat_hash_map<std::string,int> m; m.find("hello")` 会为哈希和相等比较各构造临时 `std::string`。`is_lookup_key_v` 只要求"能被调用"，所以能编译但不符合注释承诺 |
| SIMD 三个后端无法互验 | `raw_hash_set.h:35-43`（纯预处理期选择，无覆盖开关）、`:920-922`（头文件末尾 `#undef`） | x86 只编 SSE2、Apple Silicon 只编 NEON，**scalar 回退在两个 CI 平台上都不会被编译或运行**。建议把三个 bitmask 实现拆成可用宏覆盖的独立函数，再加一个与 scalar 参考实现逐一对比的单测（可穷举控制字节模式） |

### 3.4 测试侧的假安全

- **200 次并发竞态测试丢弃返回值**，只断言 `ok() || kCancelled`：**双次完成**这类真实 bug 也能通过（`tests/futures/futures_future_test.cpp:147-166`）。
- **完成顺序测试依赖 `sleep_for(30/20/5ms)` 抢时序**（`tests/futures/futures_future_test.cpp:339-366, 382-403`），在 TSan/负载高的 runner 上会 flaky。
- **`tests/random/smoke_test.cpp` 伪装成 Catch2 测试**：它自带 `main()`，却通过 `zeta_test()` 注册（链接 `Catch2::Catch2WithMain`）。【实测】构建产物里 Catch2 符号数为 **0**，字符串里是它自己的 `OK: All random tests passed`。所以"68 个 Catch2 目标"实际是 67 个。
- **无参数校验的破坏性测试**：`tests/log/log_log_test.cpp:85-90`、`tests/debugging/debugging_test.cpp:33-37`、`tests/base/base_test.cpp:26-39` 以 `SUCCEED()` 结尾，`tests/status/statusor_test.cpp:101-106` 把 `SUCCEED()` 放进 `if (ok)`（`operator bool` 反转也照样通过）。

---

## 四、P1：工程、CI、构建、打包、文档

### 4.1 30 分钟内的高收益项

| # | 项目 | 证据 | 动作 |
|---|---|---|---|
| 1 | **没有任何测试超时** | `cmake/ZetaTest.cmake:10-12` 只有 `add_executable`+`add_test`；全仓无 `TIMEOUT`；CI 无 `timeout-minutes` | 加 `set_tests_properties(${name} PROPERTIES TIMEOUT 60)`，每个 job 加 `timeout-minutes: 30`，`ctest` 加 `--timeout`。否则一个卡在 `Channel::Receive`/`Bulkhead::Acquire` 的回归会白烧 GitHub 6 小时额度 |
| 2 | **`.gitignore` 忽略了 `.github/`** | `.gitignore:9-10`（注释还写着"managed outside the repo"）；只有 `ci.yml` 被强加进索引 | 删除这两行。否则新增 `dependabot.yml`、issue/PR 模板会被 `git add .` 静默丢弃 |
| 3 | **工作流缺 least-privilege** | `ci.yml` 无 `permissions:`；`actions/checkout@v4` 用可变 tag（9 处） | 顶部加 `permissions: contents: read`；action 固定到 SHA（之后交给 Dependabot 升级） |
| 4 | **MSVC 作业从不启用 `/WX`** | `ci-base` 设了 `ZETA_ENABLE_WARNINGS_AS_ERRORS=ON`，但 `CMakePresets.json` 的 `windows-msvc` 未继承它；examples/fuzz/benchmark 三个作业也没加 | 让 `windows-msvc` 继承 `ci-base`；三个作业加 `-DZETA_ENABLE_WARNINGS_AS_ERRORS=ON` |
| 5 | **OSS-Fuzz 脚本已漂移** | `fuzz/oss_fuzz_build.sh:27-44` 只列 16 个，`fuzz/CMakeLists.txt` 有 21 个（缺 `trace_context_fuzz`、`container_flat_hash_map_fuzz`、`container_flat_hash_set_fuzz`、`memory_byte_buffer_fuzz`、`futures_async_queue_fuzz`）；`fuzz/project.yaml:1,4` 还是 `your-org` / `maintainer@example.com` | 从单一来源生成目标列表；填好或删掉 `project.yaml` |
| 6 | **`CMakePresets.json` 的 schema 版本与声明的 CMake 下限矛盾** | `CMakePresets.json:2` 为 `"version": 6`，而文件自身 `cmakeMinimumRequired` 是 3.20、`CMakeLists.txt:1` 与 `README.md:84` 都写 3.20+。`cmake --help-manual cmake-presets` 明确 v6 → **3.25** | 降到 `version: 2`，或把全仓下限统一到 3.25 |
| 7 | **安装包漏了 LICENSE** | `install_manifest.txt` = 114 头文件 + 3 个 cmake 文件，无 LICENSE | `install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/zeta)` |
| 8 | **版本兼容性与 SemVer 声明矛盾** | `CMakeLists.txt:113-116` 用 `AnyNewerVersion`，而 `docs/api-stability.md:14-19` 声明遵循 SemVer（2.0.0 会被判定为兼容 `find_package(zeta 0.13.0)`） | 改 `SameMajorVersion` |
| 9 | **重复且对多配置生成器无效的 Release 标志** | `CMakeLists.txt:21-23` 再补一遍 `-O3 -DNDEBUG`（CMake 的 Release 本就有），且 `STREQUAL "Release"` 对 VS 多配置恒假 | 直接删掉这三行 |
| 10 | **死文件与死变量** | `cmake/zetaConfigVersion.cmake.in` 无人引用（版本文件由 `write_basic_package_version_file` 生成）；`cmake/zetaConfig.cmake.in:1` 的 `ZETA_INCLUDE_DIR` 无人读取，且其 `../../../include` 在 multiarch `libdir` 下算错 | 删除；未来若要暴露头文件目录请用 `configure_package_config_file` |
| 11 | **CI 只编 4/7 个 benchmark** | `ci.yml:215-218` vs `benchmarks/CMakeLists.txt:6-12`；`futures_bench`（README 专门宣传）、`node_hash_map_bench`、`time_retry_bench` 从不编译 | 补齐目标，并用 `--benchmark_format=json` 上传产物 |
| 12 | **文档小错** | `README.md:154` 结构树根写成 `cpp-/`；`docs/release.md:8` 示例仍写 `v0.2.0`；`docs/module-map.md:13-14` 把 `synchronization` 放在 Foundation 层，而 `zeta/CMakeLists.txt:17` 把它注册在 Core values 层；`README.md:211-1055` 的章节编号重复错乱（出现 2 个 `### 2.`、2 个 `### 5.`、`### 8.` 排在 `### 10.` 之后） | 逐一订正 |

### 4.2 需要半天到一天的项

- **`.clang-tidy` 与 `.clang-format` 形同虚设**：CI 里没有任何 tidy/format 作业（`grep` 为空），而 `.clang-tidy:16-18` 明确写了 `WarningsAsErrors: clang-diagnostic-*, clang-analyzer-*`。【实测】按 `.clang-format` 的 `ColumnLimit: 100` 统计，`zeta/` 下有 **345 行超限**（`tests/`+`examples/` 另有 256 行）。→ 加 `clang-tidy` 作业（`CMAKE_EXPORT_COMPILE_COMMANDS=ON`）+ `clang-format --dry-run --Werror` 作业，或至少加 pre-commit 钩子。注意本机 `clang-tidy`/`clang-format` 都未安装，这也解释了为什么没人跑。
- **完全没有覆盖率度量**：无 `--coverage`/`llvm-cov`/`gcov`/Codecov。对一个"114 个头文件、68 个测试"的库，没有覆盖数据就无法回答"哪些头文件其实没被测到"。
- **依赖只有联网 `FetchContent`**：`CMakeLists.txt:48-54, 67-73` 拉 Catch2 `v3.5.4` / google-benchmark `v1.8.5`，无 `find_package` 回退、无 `GIT_SHALLOW`、无 `FETCHCONTENT_FULLY_DISCONNECTED`、CI 无 `actions/cache`。结果：README 的第一条构建命令在离线环境直接失败，且 ~18 个 CI 矩阵腿每次重克隆。→ 先 `find_package(... QUIET)` 再回退；加离线 preset。
- **`add_subdirectory` / CPM 集成对消费者不友好**：`CMakeLists.txt` 无 `PROJECT_IS_TOP_LEVEL`/`BUILD_TESTING` 保护，测试默认 `ON`（`:45`），`enable_testing()` 与 `install()` 无条件执行。消费者 `add_subdirectory(zeta)` 后会莫名其妙多出联网下载、68 个可执行文件和安装规则。→ 用 `if(PROJECT_IS_TOP_LEVEL)` 包裹，改用 `include(CTest)`/`BUILD_TESTING`，并在 README 补三种集成方式。
- **fuzz 只在 CI 里"冒烟"**：`portable_fuzz_main.cpp` 每次运行固定 4 组内置输入 + 256 组**固定种子**随机输入（种子由 `argc` 派生），21 个目标各跑一次即退出，语料总量仅 420 字节。这不是 fuzz——它无法发现 P0-1/P0-4 这类需要特定输入的 UB。→ 加一个限时 `-max_total_time=60` 的 libFuzzer 作业并缓存/上传语料。
- **sanitizer 覆盖有盲区**：NEON 路径与 scalar 回退（`raw_hash_set.h:67-133`）从未在 sanitizer 下跑过——macOS 矩阵只有 release/debug，ASan/UBSan 只在 Linux（必然走 SSE2），没有强制 scalar 的构建开关。→ 加 macOS arm64 的 ASan/UBSan 腿，加一个强制 scalar 的宏/leg。

### 4.3 README 性能声明问题（可信度风险）

`README.md:17` 写 "Swiss Table hash map (2-3x faster than std::unordered_map)"，`:1061-1066` 给出"Insert 1M 48→21 ms、Lookup 22→9 ms、Erase 18→8 ms、内存 48→32 MB、2.3–2.4×"的表格。

**但是**：`benchmarks/flat_hash_map_bench.cpp` 里**完全没有 `std::unordered_map` 基线**（只有 `BM_FlatHashMap_InsertFind` / `ReserveInsertFind` / `EraseInsertChurn`，参数最大 4096，不是 1M）；全仓唯一的 `std::unordered_map` 出现在 `benchmarks/container_memory_bench.cpp:12,64`，那是 `SmallMap` 的内存对比。也就是说**这张表无法从仓库复现**，而按第二节的实测，仓库自带 churn 场景下 `zeta::flat_hash_map` 反而比 `std::unordered_map` 慢 1–2 个数量级（n=262144：541 ms vs 6.7 ms）。

→ 要么补上 `std::unordered_map` 基线并把结果入库/上传，要么把表格改成"某次非仓库基准的参考值"。对一个以性能为卖点的库，这是最重要的一处文档诚信问题。

---

## 五、P2：测试套件质量

**优点先说**：断言纪律好（0 个 `[!mayfail]`/`[.]`/`DISABLED`/`#if 0`）；分配失败与配额回滚测试非常扎实（抛异常的 move/copy 类型 + `ResourceBudget` 不变式，`synchronization_bounded_queue_test.cpp:50-99`、`futures_concurrency_test.cpp:255-381`）；真实竞争测试带精确期望值（`synchronization_mutex_test.cpp:8-23`、`metrics_test.cpp:9-29` 4×1000 精确求和）；错误传播覆盖完整（`Then` 透传、broken promise→`kCancelled`、重复设置→`kFailedPrecondition`、`GetFor` 超时）。

**待补**：

1. **无超时**（同 4.1-1），且 CI 从不跑 `ctest -j`（我已实测 `-j8` 是安全的，0.15 s）。
2. **`service` 模块 10 个公共头文件只有 1 个 862 行的测试文件**，多个公共错误分支无覆盖：`CircuitBreaker::Reset()`/打开态 `Acquire()`、`Bulkhead(0)`/`capacity()`、`InjectRequestContext` 长度与校验失败、`ExtractRequestContext` 的全部错误返回。
3. **`TraceContext` 校验逻辑（该头文件的全部价值）只测了 happy path**：`trace_context.h:33-59` 的长度/版本/非十六进制/全零 ID 拒绝分支没有测试。
4. **聚合边界未测**：`collectN(...,0)`、空 vector 的 `whenAll`/`collectAll`/`collectAny`（`future.h:287-341`）。
5. **无编译失败测试**：`StatusOr<Status>`/`StatusOr<T&>` 的 `static_assert` 拦截（`statusor_test.cpp:425-426` 自称"无需运行时测试"）没有任何 `try_compile`/`WILL_FAIL` 机制复验，约束一旦被改坏不会被发现。
6. **重复的测试夹具**：抛异常 move 的 `struct Value` 在 4 个文件里重复定义，临时文件模板在 log/service 测试里重复 5 次，`BackgroundExecutor` 在 `futures_semifuture_test.cpp:17-67` 手写了一遍 → 建议抽 `tests/support/test_helpers.h`。
7. **无性能回归门槛**：`docs/api-stability.md:31-32` 要求热路径改动必须附 benchmark，但 CI 只跑 `--benchmark_min_time=0.001s` 且不比较任何基线。P0-2 就是这种缺口的直接产物。

---

## 六、P2：结构性建议

1. **三套"可选值"范式并存**：`std::optional`、`zeta::Optional`、`StatusOr<T>` 在同一层里混用（`futures` 返回 `std::optional`，`types` 提供 `Optional`，`status` 提供 `StatusOr`），且 `[[nodiscard]]`/`noexcept` 覆盖率因模块而异。建议在 `docs/architecture.md` 里明确"何时用哪一个"，并统一 `[[nodiscard]]` 策略（或加 clang-tidy 检查强制）。
2. **`zeta::Hash` 存在但无人使用**（6 个容器全默认 `std::hash`）——既是 P0-2 的触发器，也说明模块边界设计没落到默认参数上。
3. **`base/` 层大量设施闲置**：`thread_annotations.h` 定义了 20+ 个注解宏，全仓（含测试）只有 **1 处**使用（`tests/base/base_test.cpp:56`）；`ZETA_DEPRECATED`、`ZETA_MUST_USE_RESULT`、`ZETA_NO_UNIQUE_ADDRESS` 等也没有使用点；`config.h` 实际只有 1 个测试包含。要么真正用起来（并让 clang-tidy 的线程安全分析进 CI），要么收窄到实际需要的子集。
4. **`utility` 与 `bits` 作为"兼容/过渡"模块**在 `docs/architecture.md:52-59` 有明确收敛计划，但 `base/config.h` 的 128 位检测宏与 `numeric/int128.h` 的检测宏已经分歧（`ZETA_HAVE_INT128` vs `ZETA_HAS_BUILTIN_INT128`，且后者从不定义为 0，`-Wundef -Werror` 会失败）。建议立刻统一为单一宏并恒定义 0/1。
5. **header 清单手工维护且已漂移**：`zeta_module(... HEADERS ...)` 的列表是文件系统的人工副本，`zeta/futures/CMakeLists.txt` 里 6 个头文件有 4 个用了裸文件名、2 个用了 `${CMAKE_CURRENT_SOURCE_DIR}/...`，风格不一致；`zeta_headers` 目标（`CMakeLists.txt:34`）没有任何 COMMAND，**是惰性的**，不能验证头文件可编译。建议：要么让它真正逐头编译（我已验证当前 114/114 通过，正好可以直接固化成 CI 门禁），要么删除 HEADERS 列表改用 glob。
6. **缺版本宏**：全仓没有 `ZETA_VERSION`，使用者无法在编译期判断版本（Abseil 有 `ABSL_LTS_RELEASE_VERSION`）。建议由 CMake 生成 `zeta/base/version.h`。
7. **缺标准社区文件**：无 `CONTRIBUTING.md`、`SECURITY.md`、`CODE_OF_CONDUCT.md`、`.github/ISSUE_TEMPLATE/`、`PULL_REQUEST_TEMPLATE.md`、`dependabot.yml`、`.pre-commit-config.yaml`，而 README 结尾写着"Contributions welcome"。
8. **模块依赖声明与实际 include 已经不一致**【实测】：扫描每个模块头文件里的 `#include "zeta/<mod>/..."` 与其 `DEPS` 对比，`service` 实际 include 了 `status` 却未声明依赖（当前靠 `futures` 传递进来）；`functional` 声明了 `zeta_memory` 却没有任何 include。`ZetaModule.cmake` 只在配置期校验"被依赖的 target 已注册"，不校验"声明与使用一致"。建议加一个 CI 脚本做这个一致性检查（本次评审的脚本可直接复用）。

---

## 七、值得保持的优点

1. **安装/导出质量高**【实测】：25 个 target、`cxx_std_20` 正确导出、`find_dependency(Threads)` 到位、**零编译选项污染**（导出的 `zetaTargets.cmake` 里没有 `INTERFACE_COMPILE_OPTIONS`）。
2. **头文件自包含性与警告洁净度**【实测】：114/114 在 `-Wall -Wextra -Wpedantic -Werror` 下通过，这在 header-only 项目里相当难得。
3. **`Status` 的 16 字节 SMO 设计**：`static_assert` 固定尺寸、指针读写走 `memcpy`（无严格别名/对齐问题）、析构清零、移动清源、自赋值正确处理。
4. **`Duration` 的饱和算术**：`multiply_check` 归一化符号并守住 `INT64_MIN`，`operator-=` 在边界上的技巧正确。
5. **`LockFreeQueue`**【实测】：自写 4×4×50k MPMC 压测在 TSan 下零竞争、零丢失、零重复、校验和精确匹配；构造期对容量/内存预算的校验很完整。Vyukov 协议的内存序（位置计数器 relaxed CAS + 单元格序列 acquire/release）是标准正确写法，`difference` 用 `intptr_t` 计算，不会因回绕误判满/空。
5b. **阻塞原语的等待纪律正确**【实测+阅读】：`Channel`（3×3×20k TSan 压测通过）、`Notification`、`CancellationToken::Wait` 都是"同一把锁下改状态、解锁后再通知"，没有丢失唤醒；`AsyncQueue` 的一次性交接在投递与取消两条路径上都在 `state->mutex` 下翻转 `active`，promise 一律出锁兑现，值不会丢也不会重复投递。全作用域内也未发现锁序死锁。
6. **配额与分配失败的处理深度罕见**：`ResourceBudget` 贯穿队列/缓冲/请求上下文，失败时回滚槽位与内存配额，并有配套测试。
7. **配置期快速失败**：`ZetaModule.cmake:21-27` 校验模块注册顺序，`ZetaTest.cmake:5-8` 校验测试引用，错误信息清晰。
8. **文档整体质量高**：README 的链接、include 路径、示例路径、fuzz 二进制名几乎全部可解析（我逐项核对过），`docs/api-stability.md` 定义了真实的 public/internal 边界，`docs/module-map.md` 给出所有权规则。
9. **CI 骨架合理**：`ci-base` 隐藏预设共享 `-Werror`、矩阵 `fail-fast: false`、`concurrency` 取消旧运行、TSan/ASan/UBSan 三套 sanitizer、package/examples/fuzz/benchmark 冒烟齐全。
10. **无技术债标记**：`zeta/` 下 0 个 TODO/FIXME/HACK，说明代码是"完成态"而非"待办堆积"。

---

## 八、建议落地路线

**第 1 周（止血，全部是上面已实测的问题）**
- 修 `hash.h:223` 浮点越界读，并给 `hash_hash_fuzz` 加浮点哈希语料。
- 修 `btree_impl.h:222`/`:240`：moved-from 对象插入崩溃、插入整树深拷贝（P0-5、P0-6）——这两条影响最大、最容易在真实使用中踩到。
- 修 `memory_pool.h:70-76` 双重释放校验；修 `once.h:41-56` 的 `CallOnce` 语义。
- 修 `raw_hash_set.h:907-914` 墓碑回收策略 + 把容器默认哈希改为 `zeta::Hash` + 修 `reserve(n)` 契约。
- 修 `str_split.h:153-158` 递归；修 `format.h:56-59` 位数上界与占位符回吐。
- 修 `cord.h:157-168` 自追加；修 `alpha_num.h:50` float 路径；修 `inlined_vector.h:360-366` 自别名。
- 修 `status_macros.h:16-20`（改用 `.Build()`）。
- 给 68 个测试加 `TIMEOUT`，给 CI job 加 `timeout-minutes`。

**第 2–4 周（让"已有的配置"真正生效）**
- 上 `clang-tidy` + `clang-format` + coverage 三个 CI 作业；把"114 个头文件独立编译"固化成门禁（脚本已验证可用）。
- 清理 `.gitignore`、`permissions`、action SHA 固定、MSVC 的 `/WX`、补齐 7 个 benchmark、修 `oss_fuzz_build.sh` 与 `project.yaml`。
- 依赖：`find_package` 回退 + 离线 preset + CI 缓存；`PROJECT_IS_TOP_LEVEL` 保护与消费者集成文档。
- 把 README 性能表换成可复现的基准（或删掉数字），并加性能回归门槛。

**第 2–3 个月（结构性）**
- 处理第三节 3.2 的静态发现（日志可重入/注入、`statusor` 的 `noexcept`、`Any::get`、crash handler altstack、metrics 直方图、int128 fallback、config 宏统一）。
- 补 `service`/`TraceContext` 测试、编译失败测试、测试共享夹具；把 flaky 的 sleep 测试改为确定性同步。
- 把 `log` 的公共 API 从 `internal/` 提出来；给 `btree_map` 迭代器做 range 兼容或明确声明不支持；启用 `base/` 的线程注解并由 clang-tidy 强制。

---

## 九、本次评审未能验证的项

- **Windows/MSVC 与 GCC/Clang 12–18 的真实行为**：本机只有 AppleClang 17；CI 的 linux/windows 作业我无法执行。
- **`int128.h` fallback 路径**：本机走 builtin，fallback 的负移位 UB 是静态推导。
- **`HashState` 多 lane 累加与参考 xxHash64 向量的一致性**、big-endian/32-bit 行为、`long double` 16 字节哈希路径。
- **日志重入是否必然死锁**：已逐行确认锁跨越用户回调（`sink.h:277-282`、`:85-90`、`:147-155`），但没有构造死锁复现程序。
- **协程与并发的竞态类问题**（`co_await` 恢复竞态、`GetFor`/`Bulkhead` 丢失唤醒、并发 `Shutdown`、`TaskGroup` 计数下溢、`InlinedVector` 抛异常搬移、`Future` 比 `Executor` 活得久）：均为静态推导，需要 TSan 或定向压测才能观测；我没有构造出稳定复现。
- **`std::to_chars` 浮点重载在项目最低支持的 GCC/Clang 上是否可用**（会影响 `AlphaNum(float)` 的修复方案）。
- **`.clang-format` 的实际漂移量**：本机未安装 clang-format，只能按 `ColumnLimit: 100` 统计行长度超限（`zeta/` 345 行，`tests/`+`examples/` 256 行），无法给出精确差异。
- **`CMakePresets.json` v6 与 CMake 3.20 的不兼容**：结论来自 `cmake --help-manual cmake-presets`（v6 → 3.25），本机只有 CMake 4.2.3，未在旧版本上复现。
- **第三节 3.3 的全部条目**：均为静态分析结论，标注为"待验证"；其中"fan-in 组合子永久挂起"一条已被实测证伪（见 1.3），再次说明这一层必须靠测试而不是靠推理来确认。
