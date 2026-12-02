# Iguana Manifest 迁移验证

目标是用结构体映射减少维护成本，不以吞吐量作为换库理由。实验独立于正式构建，不新增正式依赖、不自动下载。

使用 Iguana 提交 `8079084ca28e392816c63bf6e346ef255bea33dd` 的头文件，从工作区根目录显式配置：

```sh
cmake -S tools/spikes -B build/spikes-iguana -G Ninja \
  -DTONEFERRY_SPIKE_IGUANA=ON -DTONEFERRY_IGUANA_INCLUDE_DIR=/path/to/iguana-checkout
cmake --build build/spikes-iguana
build/spikes-iguana/toneferry_iguana_spike
```

| 验证项 | 结果 |
|---|---|
| JSON 对象直接映射为含嵌套结构体的 C++ DTO | 通过 |
| 直接映射拒绝重复键 | 未通过 |
| 默认直接映射入口拒绝尾随 JSON | 未通过 |
| 默认 DOM 区分整数 `1` 和小数写法 `1.0` | 未通过 |

反例均从同一份完整 DTO 样例派生，每次只改变一个条件。当前针对这一提交，探针预期返回非零。以上验证未涵盖完整 schema 或 JCS 等价性，不构成可替换结论。普通 DTO 可以单独采用 Iguana；签名 Manifest 继续使用当前严格解析。正式替换需验证重复键、未知键、缺失字段、完整消费输入、UTF-8、数值类型和范围，并对原始 JSON 的 JCS 输出做逐字节对照。不要把普通 DTO 的序列化输出当作签名输入。
