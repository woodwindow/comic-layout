# 通信协议样本

`protocol.schema.json` 描述消息信封和探针覆盖的方法返回类型。
`contract-samples.json` 保存原生路由器对这些方法的请求与响应样本。

从仓库根目录构建 Release 后，运行 `python tools/generate_schemas.py --check`
检查样本是否与当前实现一致。需要更新时，运行 `python tools/generate_schemas.py`。

探针只采集可独立调用的方法。需要真实后台任务的成功响应由集成测试覆盖。
