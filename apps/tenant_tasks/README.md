# 多租户文本任务服务

这是基于 Zeta 的独立业务应用。提交一份文本后，后台返回字节数、行数和词数；任务支持查询、取消和结果清理。适合在此基础上接入文档预处理、日志分析或批量导入业务。

## 构建与运行

```bash
cmake -S . -B build/apps -DCMAKE_BUILD_TYPE=Release \
  -DZETA_BUILD_APPS=ON -DZETA_BUILD_TESTS=OFF
cmake --build build/apps -j 8
./build/apps/apps/tenant_tasks/zeta_task_service --demo
./build/apps/apps/tenant_tasks/zeta_task_service
```

默认创建 `acme`、`beta` 两个租户，使用两个工作线程。可通过 `--tenant ID` 多次指定租户，或通过 `--workers N` 设置线程数：

```bash
./build/apps/apps/tenant_tasks/zeta_task_service \
  --tenant shop-a --tenant shop-b --workers 4
```

启动后输入以下命令，也可通过标准输入执行脚本：

```text
submit acme report-1 1000 hello zeta hello tenant
submit beta report-1 1000 independent tenant workload
wait 5000
get acme report-1
get beta report-1
stats acme
cancel acme report-1
forget acme report-1
quit drain
```

`submit` 参数依次是租户、任务编号、超时毫秒数、原始文本。任务编号后的超时取值为 `1..3600000` 毫秒，并受租户的任务超时上限约束；超时从提交时开始，包含排队时间。文本可为空，CLI 每行提交一份文本；C++ 接口支持多行和含零字节的输入。命令之间的第一个空格或制表符是分隔符，其后的文本空白保留。

`get` 返回状态、处理次数、实际 CPU 时间和统计结果。`stats` 返回等待数、执行数、保留记录数、输入缓冲区占用、累计成功/失败/取消/拒绝数、CPU 时间和熔断状态。`wait` 等待当前所有任务完成；`quit drain` 拒绝新任务并完成已接收任务，`quit cancel` 同时移除等待任务并通知执行中的任务取消。标准输入结束时默认执行 drain。

C++ 接口允许多个线程同时调用 `Shutdown`：一个调用正在 drain 时，另一个调用可以通过 `Shutdown(ShutdownMode::kCancel)` 升级为取消，无需等排空完成；所有调用都会等待工作线程退出。

## 已实现的业务规则

| 规则 | 行为 |
| --- | --- |
| 租户范围 | 提交、查询、取消、清理均要求租户编号；不同租户可使用相同任务编号 |
| 去重 | 保留记录期间，相同租户的重复任务编号返回 `ALREADY_EXISTS`，不会再次执行 |
| 公平调度 | 各租户内部先进先出，在有可用执行名额的租户之间轮流取任务 |
| 并发隔离 | 每租户独立限制执行数；达到上限的租户留在等待队列，不占用额外工作线程 |
| 入队保护 | 提交前申请等待名额，成功复制输入后才接受；分配失败回滚名额 |
| 内存保护 | 输入使用租户预算约束的 `ByteBuffer`，统计实际分配容量；完成、失败、取消均释放输入 |
| 记录保护 | 保留记录数量有上限；满额时拒绝新任务，调用 `forget` 清理终态记录后可再提交 |
| 请求传播 | 保留调用方更短的 deadline、父级取消和追踪元数据，任务编号与租户元数据由服务设置 |
| CPU 预算 | 任务和租户同时累计实际线程 CPU 时间，等待和重试休眠不计入；超过限额返回 `RESOURCE_EXHAUSTED` |
| 重试与熔断 | 只重试处理器返回的 `UNAVAILABLE`；按发布时的最终状态记录熔断结果，只有 `UNAVAILABLE`、`INTERNAL` 计入失败，取消、超时及本地拒绝保留已有计数；半开探测的中性结果释放探测名额并保持半开，只有实际成功才能恢复 |
| 状态收敛 | 已接受的取消覆盖晚到的成功结果；已过期任务不会发布成功结果；处理器异常转为失败，工作线程继续执行 |

默认租户配置如下，可在 `TenantConfig` 中分别设置：

| 配置 | 默认值 |
| --- | --- |
| 等待任务数 | 32 |
| 同时执行任务数 | 1 |
| 保留记录数（含等待和执行中的任务） | 128 |
| 输入缓冲区总内存 | 4 MiB |
| 单任务输入大小 | 1 MiB |
| 单任务超时上限 | 5 秒 |
| 单任务 CPU 时间 | 100 毫秒 |
| 租户 CPU 时间 | 不限；设置有限值时按本服务实例整个生命周期累计，不自动重置 |
| 额外重试次数 | 2（最多执行 3 次） |
| 重试间隔 | 1 毫秒 |
| 熔断 | 连续 5 个最终基础设施错误后开启 1 秒，之后允许半开探测 |

CPU 限制和取消都是协作式的。默认文本处理器每 4096 字节检查一次任务预算和请求状态；租户总 CPU 在任务执行边界结算。并行任务可能在观察到耗尽前继续消耗 CPU。自定义处理器必须主动检查上下文，并为阻塞调用设置 deadline。服务不会强制终止线程，公平调度也不会抢占正在执行的任务。

内存预算覆盖业务输入缓冲区，记录数量限制用于约束记录增长；任务元数据、容器节点、CLI 的有界输入和自定义处理器额外分配不计入该输入预算。调用方传入的借用预算不会被异步保存，服务使用自己拥有的任务与租户预算。

## 接入自己的处理逻辑

```cpp
#include "apps/tenant_tasks/task_service.h"

namespace tasks = zeta::apps::tenant_tasks;

tasks::TenantConfig tenant;
tenant.id = "shop-a";
tenant.resources.memory_bytes = 8 * 1024 * 1024;
tenant.resources.queue_items = 64;
tenant.max_running = 2;

tasks::TaskService service({tenant}, 4,
    [](const zeta::RequestContext& context, zeta::ByteBufferView input)
        -> zeta::StatusOr<tasks::TextSummary> {
        return tasks::AnalyzeText(context, input);
    });
```

链接应用目标 `zeta_tenant_tasks` 即可复用流程。处理器由多个工作线程共享，必须线程安全；发生 `UNAVAILABLE` 时可能重试，因此需要无副作用或通过业务编号保证幂等。处理器及其取消回调不能调用本服务的 `WaitIdle` 或 `Shutdown`。

文本统计按字节和 ASCII 空白分词，不做中文分词或 Unicode 归一化。空输入为零行，末尾换行不额外增加空行。

当前使用内存保存任务与结果，进程退出后不保留。租户参数提供数据范围，网络接入时仍需由认证层确定租户身份。下一阶段可以在现有接口上增加 HTTP/RPC 入口、持久化任务存储和租户配置管理。

## 验证

CI 预设自动启用应用构建与测试：

```bash
cmake --preset ci-release
cmake --build --preset ci-release -j 8
ctest --test-dir build/ci-release -R '^tenant_task_' --output-on-failure
```

场景测试覆盖租户间轮转与并发隔离、预算拒绝和回滚、结果保留上限、任务取消与超时、请求传播、实际 CPU 计量、重试、半开探测的中性结果与后续恢复、异常恢复、并发去重、两种关闭方式及并发关闭升级。CLI 测试覆盖完整命令流程、自定义租户、参数错误和超长输入后的恢复。
