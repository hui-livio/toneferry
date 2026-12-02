# Iguana Manifest 迁移验证

目标是用结构体映射减少维护成本，不以吞吐量作为换库理由。此探针用于复现上游默认解析入口的行为，可独立于正式构建运行。

使用 Iguana 提交 `8079084ca28e392816c63bf6e346ef255bea33dd` 的头文件，从工作区根目录显式配置：

```sh
cmake -S tools/spikes -B build/spikes-iguana -G Ninja \
  -DTONEFERRY_SPIKE_IGUANA=ON -DTONEFERRY_IGUANA_INCLUDE_DIR="$PWD/third_party/iguana"
cmake --build build/spikes-iguana
build/spikes-iguana/toneferry_iguana_spike
```

| 验证项 | 结果 |
|---|---|
| JSON 对象直接映射为含嵌套结构体的 C++ DTO | 通过 |
| 直接映射拒绝重复键 | 未通过 |
| 默认直接映射入口拒绝尾随 JSON | 未通过 |
| 默认 DOM 区分整数 `1` 和小数写法 `1.0` | 未通过 |

反例均从同一份完整 DTO 样例派生，每次只改变一个条件。针对锁定提交，探针预期返回非零。

正式 Manifest 解析与签名规范化共用一个读取入口。它先校验原始整数与字符串的词法形式、UTF-8 和 UTF-16 转义，再用 Iguana 解码键和值、构建 DOM，并检查是否完整消费输入。读取器在重复成员所属的对象内标记冲突；整份 JSON 语法通过后，schema 校验返回该对象对应的诊断。签名遍历通过 schema 校验的 DOM，保留原始字段的存在性和数组顺序。运行 `build/debug/toneferry_tests '[plugin][manifest]'` 可验证这些约束及规范化输出字节。
