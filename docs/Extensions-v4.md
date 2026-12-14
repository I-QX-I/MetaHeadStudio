# MetaHead Studio 扩展接口与头包兼容约定

SDK V4 从框架 3.5.50 起可用。产品 1.01 使用框架 3.5.51，既有接口和事件保持兼容。功能扩展、头包、角色存档分开版本化。安装头包无需安装示例 DLL。可选功能插件单独作为 MO2 模组，使用自己的 DLL、配置目录和标识。不要覆盖框架、共用载体、其他作者的资源或游戏本体文件。

## 功能插件

Windows x64 默认对齐，使用 include/MetaHeadStudio/API.h 的 C 接口。通过 SKSE 的 PostLoad 消息查找已加载的 MetaHeadFramework.dll 和导出 MetaHeadStudio_GetAPI。请求需要的具体版本，检查 version、size、函数指针和 capabilities。未安装、版本不支持或缺少某项能力时，仅停用依赖它的功能。禁止把旧表强制解释成新表。不要保存引擎裸指针，不要从渲染回调直接装配角色。

| 接口 | 能力 | 可用入口 |
|---|---|---|
| V1 | 目录、查询、切换、恢复、换部件 | submit |
| V2 | 在设置页注册按钮 | register_action、unregister_action |
| V3 | 指定原版或其他模组部件、智能贴合、通知皮肤变化 | 检查 capabilities 后通过 submit 提交 |
| V4 | 工作台打开、目标切换、关闭 | 检查 MHS_CAP_STUDIO_EVENTS 后 subscribe、unsubscribe |

请求和返回字符串用 UTF-8，以零结尾。框架复制请求。只有返回 MHS_OK 的请求进入队列，回调结果只在回调期间有效。MHS_NOT_READY 请等待游戏加载，MHS_BUSY 请稍后重试，MHS_SAVE_CHANGED 表示旧档的操作已取消。不要忙等或逐帧重复提交。保存完成前需要考虑结果仍在队列中的情况。一次最多有 64 个未完成请求。外部部件使用来源插件文件名与其本地表单 ID。动态引用跨存档不可复用。

事件在工作台取得暂停、绘制成功并完成相应的角色处理后由游戏线程分发。重复帧不会重复发送。关闭事件携带最后一次通知的角色，不能假设其仍已加载。主菜单、直接读档或异常中断可以取消会话而不发送关闭通知，扩展也要处理 SKSE 的读档消息，清除旧 session 和缓存。中途注册只接收后续变化。EnableStudioExtensions=false 时，注册的按钮与订阅处于休眠状态，角色请求返回 MHS_NOT_READY。回调内可提交异步请求，不要阻塞、切菜单、改变存档或抛出异常。订阅按事件掩码过滤，同一函数与上下文只能注册一次，最多 64 个订阅。按钮另有 64 个名额。按钮 ID 使用带作者前缀的小写英文、数字、点、横线或下划线。插件需要释放上下文时，先注销对应令牌，若返回 MHS_BUSY 则等回调退出再重试，并等待所有已接收请求完成。已抛出 C++ 异常的按钮或订阅在本次注册中停用。进程内原生插件能访问游戏内存，框架不能隔离越界写或访问冲突。仅安装可信插件。

示例见 examples/sdk/studio_inspector.cpp。单独编译 MetaHeadStudioInspector 目标。它会在打开和切换角色时向游戏控制台输出查询结果。设置页有查看、借用示例发型、恢复、刷新皮肤和匹配外部发型等按钮。后四个按钮会作用于选中的角色，请只在测试档使用。只有借用发型需要默认男头包提供的示例发型。卸载示例不会自动撤销主动做过的外观修改。普通玩家不需要安装示例。

## 头包与存档

新头包使用 metahead-pack/7，已发布的 /6 仍走兼容路径。每个作品用唯一、稳定、与目录一致的 pack_id。不要复用已发布部件的 ID 表示不同作品。作者发布检查使用 tools/schemas/metahead-pack-7.schema.json 与 creator/protocol.py，实际装配还要验证引用、资源文件、装配槽和真实接颈。单个 pack.json 至多 4 MiB，UTF-8，可带 BOM。最多 64 层、1048576 个值。不接受重复键、非法字符编码和包含零字符的字符串。

可选扩展元数据放在顶层的作者命名空间中。真正的硬依赖写在 requires 下，当前只有 framework 与 features 这两项。framework 使用技术版本，不要填产品版本。未知的必要条件会使该包被单独拒绝。以后新增硬条件时也应提高最低框架版本，避免老版本忽略条件。无依赖时可省略整个 requires。

```json
{
  "requires": {
    "framework": "3.5.50",
    "features": ["resource-parts", "static-hair-fallback"]
  },
  "example_author": { "collection": "portrait" }
}
```

这段是清单片段。只为实际需要的能力设置最低要求。框架沿用 ACT9 写入和 ACT6 至 ACT9 读取，V4 事件不会往存档添加数据。独立扩展如需保存状态，请分配自己的 SKSE 序列化 ID、记录版本和迁移逻辑，读档后重新解析引用。插件禁用、头包缺失及回退都要保留用户恢复选项。

## 作者回归

[验证清单、模型与物理 XML / Pack validation](Validation.md) · [可复现的公开检查 / Public checks](../CONTRIBUTING.md)

先验证单包，再混装男女头包、第三方包、坏包和可选依赖缺失的组合。至少检查事件回调重复注册、取消、运行中注销、切档、隐藏 HUD、切换角色、无对应部件、相机被接管和退出恢复。开发测试代码包括 tests/extension_abi.py、tests/studio_stability.h 和 tests/studio_draw_replay.h。发布前在实际游戏中单独验证扩展按钮、保存和回读。在 D3D11 后端中，若索引缓冲区映射失败，需要释放同一轮已映射的顶点缓冲区。旧版 SDK 的最小改动见 docs/imgui-dx11-map-release.patch。

## Native extensions in brief

Retrieve the versioned table from MetaHeadStudio_GetAPI after SKSE PostLoad. Check version, size, function pointers and capability bits. V4 appends subscriptions after the V3 table. The game thread delivers opened, target-changed and closed events outside Studio locks. No engine object crosses the interface. Clear cached IDs at load boundaries, including interrupted sessions with no close event. Submit asynchronous requests from callbacks. A disabled integration returns MHS_NOT_READY for native requests. Never block or unload code while requests are outstanding. Retry unregister after MHS_BUSY. See the example and the C header for lifetime rules. The inspector is optional and its buttons can change the selected actor.
