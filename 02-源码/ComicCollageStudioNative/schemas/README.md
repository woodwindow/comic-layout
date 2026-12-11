# schemas

本目录由 `tools/generate_schemas.py` **生成**，不要手工编辑。

| 文件 | 内容 |
| --- | --- |
| `protocol.schema.json` | 信封与各方法返回结果的 JSON Schema（draft 2020-12） |
| `contract-samples.json` | 每个方法的**真实**请求/响应样本 |

## 为什么是生成的

03-数据模型与通信协议.md 开头要求「实现前生成可执行 schema/类型与契约样本」。手写的
schema 只是第二份文档，会和实现一起漂移；这里的字段名与类型**从运行中的路由实际返回的
JSON 推断**，因此不可能与实现矛盾。

## 怎么保持不过期

打包流程 (`tools/package.ps1`) 会以 `--check` 运行生成器：把 schema 重新算一遍并与
已提交的文件逐字节比较，不一致即打包失败。所以一份过期的 schema 无法随包发布。

## 类型推断的规则

* 数值观察为整数记 `integer`，观察为小数记 `number`；
* 同一字段在不同样本中类型不同，记为 `["integer","string"]` 之类的联合，**不**取其中之一；
* 只在部分样本出现的字段列入 `x-optional`，不列入 `required`；
* 成功响应带 `not: {required: ["error"]}`，失败响应带 `not: {required: ["result"]}`，
  把 03 §2「两者不同时出现」变成可执行的约束。

## 覆盖范围

只包含探针能安全调用的方法。`jobs.start`/`jobs.get` 的**成功**形状需要真的启动任务，
而非交互式探针不能这么做（会阻塞退出），因此它们的成功结果不在 schema 中——这一限制
在 `docs/PROTOCOL_CONTRACT.md` 中同样标注。
