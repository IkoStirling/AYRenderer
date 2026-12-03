# 阴影精度与稳定性修复（2026-12-02）

本轮对应已封存审核 #169、#450、#586、#605、#689。游戏侧仍使用原有灯光组件和阴影设置；
没有新增阴影游戏 API。以下先记录实现边界，实际设备结果在验收完成后补入。

## 深度存储与接收

ShadowMapResources 明确申请 R32F 颜色深度附件及同格式的可选 resolve，硬件深度附件仍用于
遮挡物的 Z test。Adapter 对这一路关闭颜色格式回退；设备不接纳 R32F 时本帧没有可用阴影，
接收端回到既有全亮路径，不静默退化到 RGBA8/16F。普通场景颜色目标保持原有回退策略。

深度仍为既有 `(clip.z / clip.w) * .5 + .5`，未改光空间矩阵或偏置单位。R32F 精确保留清空值
1.0；有效小于 1.0 的深度不再通过旧的 0.999 阈值被当作空白。主 Deferred、Forward PBR、
简单阴影材质、性能灯与体积接收端的普通 hard/PCF 路径，以及本模块的示例材质采用相同规则。PCF 仍逐点比较深度
后平均可见性，不对深度作线性混合。自定义接收 shader 应遵守 ShadowReceiverContract。

性能灯/体积的 Area/PCSS 分支原另有六处 .999999 判断。恢复工作后，
AYRenderer_ShadowAreaGpu 在 D3D11/D3D12 均复现：作者深度 .9999995 的有效远段遮挡物
在全图、仅中心、仅环采样三种布局中都被错误视为空白。无遮挡控制正确，surface 红通道
.494017、volume 红通道 .0761301；三种遮挡布局应为零，却均保持上述亮值。
两个源各三处现已改为精确 1.0，并同步 surface v12 / transparent v5 / volumetric v18
缓存标识。修复后 D3D11/D3D12 各通过1用例/1317断言，0跳过、无超时；
证据在 `resume-combined-area-d3d11/`、`resume-combined-area-d3d12/`，固定exe SHA256为
`EEBEEAAC27E1624D76CFC3C3A76E86CCE1411E10EFE57FFAB70FAA1680E186CB`。
该回归不单独验收透明物体像素，后续完整集成/离线包门禁仍需执行。

原失败报告保留在 `F:/AliyatVerification/Renderer-12h-20261202/evidence/`
的 `resume-batch2-effects-area-d3d11/` 与 `resume-batch2-effects-area-d3d12/`。
离线包需要重新构建 `performance_surface`、`performance_transparent` 和 `volumetric` job；
源码 hash 与运行期 cache key 更新不等于旧离线生产包已经更新。

此修改保护可用精度，不自动选择物理偏置。较大的固定 NDC 偏置仍可能消除远距离 Spot 阴影；
独立审核 #586 同时修正逐灯选择：所有正的作者偏置均保留，仅零继承全局值，不再以 1e-4
作为是否启用覆盖的阈值。实机测试用 1e-4 隔离格式问题，再以 1e-5 local / .003 global
验证覆盖，并单列 .003 默认偏置对照，避免混淆两种根因。

## 尺寸与级联

- Resolve 单独保存成功分配的尺寸和构建代际。主 FBO 改变尺寸后不再用新 FBO 尺寸误判旧
  resolve 已经匹配；resolve 创建失败可在后续 ensure 重试，不影响直接采样主颜色附件。
- 级联以固定世界原点对齐光空间纹素网格。旧实现对被 light view 移到零点的切片中心取整，
  无法抵消相机平移。投影偏移明确位于平移列，保持正交 `w=1`。
- LH 透视矩阵的 `m22` 接近 1 不再被 1e-6 阈值拒绝。舍入到精确 1 时视为无穷远，实际
  级联仍由 maxDistance 和 sliceFar 限制；这不扩大阴影绘制距离。

不宣称任意大世界坐标下的浮点精度或全场景时域稳定性。现有场景拟合远级联、动态 bounds、
相机旋转导致的覆盖变化和阴影偏置各有独立边界。

## 回归入口

CPU：AYRenderer_ContractsTests 的 AYShadowMatrixBuilder / AYShadowDepthCodec 套件。
原版独立 CPU 探针已复现：512→1024 的 resolve 仍为 512；相机横移 .002 导致固定点从
512 移到 511.890778 纹素；near=.01/far=20000 的级联数为零。
复编修改后，尺寸匹配、固定点局部稳定和远裁面级联重新成立。

真实设备新增 AYRenderer_GpuTests 的 AYRenderer_ShadowHardeningGpu 套件，显式设置
`AY_TAA_GPU_TEST=d3d11` 或 `d3d12` 后独立运行。它使用隐藏窗口，并检查：

- R32F resolve 增大和缩小后的右下角清空值。
- 距离 6、13、16、18 的 Spot 遮挡深度与独立投影参考。
- 正式 GBuffer / Lighting 接收画面的遮挡、透光和 PCF 边缘。

首轮当前源码 D3D11/D3D12 均实际运行，未跳过，结果均为 2147/2151，通过之外的四项是
夹具把内置立方体误认为顶点在 +/-0.5，导致几何深度参考错误；该辅助网格的真实顶点为
`RenderResourceManager.cpp` 中的 +/-1。Z 缩放 .2 后，前表面应为 `distance-.2`。
独立 double 透视公式给出 .9876349704 / .9971590909 / .9986574607 / .9993757803，
与两后端实测一致。已经修正几何参考及接收面位置，保持原 2e-6 深度容差，同时补齐 half
解码的符号/Inf/NaN 与像素有限性检查。

首轮两后端都观察到距离 6/13/16/18 的 PCF 边缘像素分别为 2/2/4/2，距离18的无阴影
HDR 红通道为 .0394897、受阴影通道为 .0299988；1e-5 local / .003 global 仍产生阴影，
.003 默认偏置按原语义返回无阴影值。R32F resize 右下角清空、透光与上述偏置对照均通过。
这些是首轮部分证据，不把失败测试整体改记成通过。

原报告保留在 `F:/AliyatVerification/Renderer-12h-20261202/evidence/shadow-first-d3d11/`
与 `shadow-first-d3d12/`。对应 executable SHA256 为
`37B6AB98A18A368DD6BB0806A02C1D92B59B7A28465294D10393464D8C627229`。

恢复后的固定 batch2 executable 在 D3D11/D3D12 各通过该套件全部 10353 断言，
均为1用例、0失败、0跳过、无超时。证据为上述 evidence 根目录中的
`resume-batch2-core-shadow-d3d11/`、`resume-batch2-core-shadow-d3d12/`；exe SHA256为
`0F79183D8D3071786D3CBF4AC6110A86CD6404F6590CD74B22FE46FA92BCD3FB`。
这项结果对应修正后的阴影夹具和该固定二进制，不代表后续SSR/Area/GBuffer修改也已经验收。
