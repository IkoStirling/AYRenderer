# SSR 有界细化与端点一致性

本次保持公开 SsrSettings、绝对世界坐标输入、屏幕内不透明几何和原有 IBL 合成语义。
修改位于 `include/AYRenderer/SsrShaderSources.h`，缓存标识为
`ssr_v6_bounded_forward_refinement`。当前已保留原实现双后端失败结果，新增回归修复后已通过。

## 实际失败与独立参考

`AYRenderer_SsrAnalyticGpu` 使用生产 shader、64×64 作者输入纹理和数学射线/平面交点，
分别读取 confidence、反射辐射与合成结果。期望值不通过复制生产步进/细化循环取得。
D3D11 与 D3D12 结果一致，均无跳过/超时：

| 输入 | 原实现实际值 | 期望值 |
|---|---|---|
| Z=10.13、厚度 .02 | confidence 0 | 17/24 |
| Z=80.13、厚度 .02 | confidence 0 | 7/12 |
| 最大步长 200/8、厚度 .001 | confidence 0 | 7/8 |
| Z=80.13、厚度 .2 控制 | confidence 7/12 | 7/12 |
| 末次中点列39红、真实交点列40绿 | confidence .875 正确，但辐射为(1.75,0,0) | (0,1.75,0) |
| 列39前景Z=1、列40合法平面Z=2.393 | confidence 0 | .875 |
| 实际空背景或整屏反方向前景 | miss | miss |

证据目录为 `F:/AliyatVerification/Renderer-12h-20261202/evidence/`
下 `resume-batch2-effects-ssr-d3d11/` 和 `resume-batch2-effects-ssr-d3d12/`。
不能把控制用例通过或修复源码写入，当成整个回归已经通过。

## 修复边界

- 细化上限由4次变为16次，区间宽度达到半个 thickness 后停止继续采样。
  SsrSettings 支持的最大 stride=200/8、最小 thickness=.001 下，16次足够达到该界。
  Phoskia 最大嵌套乘积64×16=1024，未突破编译器的边界；实际采样次数由收敛判断限制。
- 粗步高端点和细化中点都要求存在几何，且深度位于射线前向半空间：
  `(sceneZ-origin.z)*direction.z >= 0`。该判断对正负 direction.z 使用同一公式，
  没有除零或仅对正方向有效的绝对Z阈值。空白/反方向几何不会替换已有合法高端点，
  也不作为下一粗步的交叉参考。
- 最终深度验证、法线、辐射与边缘权重统一使用 high 对应的投影UV。
  不再把最后一次中点UV与另一位置的 high 深度组合。
- diffuse bounce 的4×32×4嵌套保持原状；不能把镜面SSR的16次直接套入GI，
  否则静态乘积会变为2048。此次不宣称修复GI远场细化。

前景边界用例的起点Z约1.968799，合法交点Z=2.393；列39的Z=1位于射线后方。
仅增加细化次数仍会把这个反方向前景当作高端点，因此前向有效性与端点一致性是独立要求。
这不是完整层次深度追踪，也不保证所有深度断层、离屏物体、背面或多层透明反射。

## 验证与包

使用同一组作者输入和容差在 D3D11/D3D12 重跑 `AYRenderer_SsrAnalyticGpu`，随后运行
现有 `AYRenderer_PhoskiaGpu` 中 SSR miss/hit/IBL/无环境 Pass 与 indirect 用例，确认未改变
合成及GI路径。离线 `BuiltinShaderCatalog` 的 `ssr` job 直接引用此生产源，必须重建并验证
生产包；旧包不会因 C++ cache key 改名而自动更新。

修复后的固定 executable `EEBEEAAC27E1624D76CFC3C3A76E86CCE1411E10EFE57FFAB70FAA1680E186CB`
在 D3D11/D3D12 各通过4用例/650断言，0跳过、无超时；分别保存在 evidence 根目录的
`resume-combined-ssr-d3d11/` 和 `resume-combined-ssr-d3d12/`。上述现有集成回归及离线包门禁
仍需随最终源码继续验证，不能用这650条新增断言替代。

## 距离衰减

第一轮细化后，镜面反射的距离系数仍按粗步编号计算。同一几何交点在 8/32/64 步得到
0.625/0.6875/0.703125。距离跨过 8 步的单个粗步边界，观测到 0.125 阶跃。
距离 28、上限 30 的合法命中在 8 步时消失。`29517262…` 的两次实机测试各执行 581 个断言，
58 个失败。报告位于 `renderer-boundary-red-ssr-distance-{d3d11,d3d12}/`。

镜面衰减现从经过深度确认的 `high` 计算 `max(1 - high / maxDistance, 0)`。
解析夹具仍使用独立的射线/平面交点，并将现有半厚度细化余量计入单侧误差界。
粗步数量继续控制沿光线检测的密度。镜面采样次数、附件、材质粗糙度和边缘公式保持原样。
运行程序键为 `ssr_v7_continuous_distance_fade`，离线清单仍使用单一 `ssr` job。
固定 `E9CD460A5CD1F7B48ECCF11608345818344089CABF23DD98913E64F40C2B9211`
在 D3D11/D3D12 各通过全部 5 例、1369 个断言。8/32/64 步读回均为 0.715576，
跨原粗步边界为 0.75 → 0.749756，距离 28 的最末粗步命中保留 0.0666503。
报告位于 `renderer-hard-ssr-green-ssr-{d3d11,d3d12}/`。新的 `windows/s_5_0` 规范包通过 79 项
覆盖校验，`ssr/default` 的源、运行时身份和片段阶段与包里的实际文件一致。
