# TAA 远场深度与斜率编码

2026-12-03：修复已通过 D3D11/D3D12 远场遮挡回归。Motion 与两张 history 继续使用 RGBA16F，附件数量、采样绑定和推荐公开入口保持原样。

## 已复现问题

实际GBuffer→MotionVector→生产Resolve用例在D3D11/D3D12各执行6196断言，其中1152失败。500深度遮挡面移除、露出1000深度背景时，前帧与预期深度在half中合并，旧固定.0025 NDC阈值也无法区分。旧颜色仍以.919922权重累积，输出.293457而非.2，颜色裁剪量为0。同表面两投影控制及正交揭露均正确。

证据位于 `F:/AliyatVerification/Renderer-12h-20261202/evidence/renderer-taa-far-red-taa-far-{d3d11,d3d12}/`，exe SHA256为 `E3CD2E67F4AA61FFF52E1445BD92D95D16ADBC6747A658D82D002E9BEEF5BAFE`。无跳过或超时。这个red不归因于GBuffer世界位置存储；该附件已经使用RGBA32F。

## 当前私有数据契约

- Motion.z和history.a存E：透视为1-NDC，正交为NDC。TAA从实际sampled D24生成history；Motion从上一帧同一变形表面的clip位置生成期望深度。
- 天空history=-1；缺失有效速度的geometry=2，禁止把该2进行互补后变成天空。历史tap要求geometry深度在[0,1]内。
- Motion.w=0表示无前帧。有效opaque lower code为1+q，reactive额外加2。透明中心仍按原clipW/velocity规则使用低权重历史；reactive lower code2保留速度但标记其深度/斜率不能供opaque使用。中心和8邻点的opaque候选筛选排除该特殊code。
- 投影类型由现有motionParams.w和taaDepthParams.z传入。Motion类型切换先清cache；TAA类型切换明确属于camera cut，原矩阵/旋转/位移判定继续保留。debug重绘继承正式编码和容差参数。

## 斜率与误差预算

G为primitive的NDC fwidth，S=max(abs(E),F)，F=4/(2^24-1)。两份Motion shader都在alpha discard前计算G，并保留opaque G<.05的原极端梯度边界。用g=G/S和q=sqrt(g)/(1+sqrt(g))压缩斜率，q上限.9978使half lower code始终小于1.999。小斜率不再直接加到1后被half吞掉。

消费端对q加2^-8保守码值余量，用单调逆变换恢复G上界。尺度上界包含normal half相对误差和subnormal完整ULP 2^-24；最终斜率上界仍封顶.05。每tap容差为F+2*G上界+(2/1023)*max(abs(H),abs(E))。相对项覆盖两份half存储的完整ULP误差，不假定后端最近舍入；两像素primitive余量保留原同面jitter/速度膨胀支持。F不是任意大世界矩阵消差的全局误差上界。

独立CPU扫描涵盖1210824个深度/斜率/opaque/reactive/最近值与向零舍入组合，未见斜率上界低估；它不是GPU通过证据。既有.47→.5且G=.01的遮挡数值控制仍拒绝，原GPU颜色/几何/速度容差未放宽。

## 验证与缓存

`Test_TAAGpu`的真实透视probe改传实际VP及类型，合成identity用例继续走正交。输入斜率打包与Motion深度码oracle随契约迁移；已有同面、遮挡、缺失速度、raster深度来源及递归颜色断言保留。

固定 `A90C2790F961840F0B4FD866976301A68D9CF536680AB7C3A98F1F64F7573B96` 在两个后端各通过 `AYRenderer_TAAFarDepthGpu` 的 6196 个断言，无跳过。透视与正交揭露输出均为 .199951，期望 .2，历史权重为 0。同面控制输出 .293457，历史权重 .919922。报告位于 evidence 根目录 `renderer-taa-far-green-taa-far-{d3d11,d3d12}/`。

同一二进制在两后端通过 MotionVectorGpu、TAAGpu、TAASupportGpu、TAAEdgeGpu、TAARejectionGpu、TAAResidentGpu 和 PbrReplayGpu，共 18 例、12696 个断言。固定 `2951726249F16B0B2E05671A74FAC3BB7FB1A548BD0B1B3CD4BE0593345E25BC` 的追加边界用例在每个后端通过 84 个断言，覆盖缺失速度的几何历史转天空、特殊 reactive 邻点选择和透明中心的历史权重。报告见 `renderer-boundary-probe-taa-boundary-{d3d11,d3d12}/`。

离线生产包须重建三个job：`motion`、`motion_cutout`、`taa`。缓存key分别为 `motion_vector_phoskia_rgba16f_complement_footprint_v9`、`motion_vector_phoskia_rgba16f_complement_footprint_cutout_v10`、`taa_phoskia_rgba16f_complement_footprint_v12`。BuiltinShaderCatalog继续引用各Pass的生产源，没有另建shader副本。
