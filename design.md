# AYRenderer Design

## 可选颜色阶段接入收敛（2026-10-29）

AA后的五个可选阶段通过PresentationStages.def与PresentationPass接入，结构声明同时供工厂、产品链、
静态合同、图连接、View/计时归属和离线shader清单使用。具体创建、源码和额外读依赖定义在各阶段cpp，
公共装配不包含新效果头或专用资格分支。颜色前驱按顺序推导，Present不枚举全部艺术输出。

附加几何与历史准备保留在对应阶段；成功提交才发布当前颜色，失败保留上游，关闭不产生identity draw。
阶段索引在装配时建立，逐帧贡献容器保留容量但清除旧imports/targets。纯图声明与GPU准备分别归属，
重复/逆序/不兼容输出和颜色import覆盖可诊断。全部固定View的顺序及统计归属进一步集中到RenderViews.def。
公开设置、作品格式、旧数值和实际效果顺序不变；该机制没有自动shader融合、全帧调度或跨视图扩展。
接入、测试范围和后续融合门槛见[阶段指南](docs/presentation-stages.md)。

完整Pass生命周期进一步按实际实例调度`destroyResources()`，不再用具体类型索引只取首个实例。
构造时固定清理阶段：附件借用者→独立私有资源→主附件持有者，同阶段逆提交顺序。
resize/MSAA的主附件边界只处理借用者与持有者，独立历史仍由原有显式失效策略处理。
该阶段仅决定回收顺序，不重新拥有FrameGraph/RT池目标、共享program缓存或宿主UI后端，
不增加逐帧调度或并发析构。类型负责幂等、不抛异常的私有回收，默认空实现只适用于无私有GPU资源的Pass。

## SceneOverlay Sprite nearest sampling (2026-10-28)

The nearest Sprite shader receives the same atlas texel extent as Retro AA.
It clamps UVs half a texel inside the authored source rectangle, rounds to a
texel center and samples the shared texture there. This avoids neighbor-frame
bleed without altering sampler state used by other Sprite or Tilemap draws.
The SceneOverlay Sprite cache keys separate nearest, linear and Retro AA
materials; masked and WorldLit2D materials ignore this Sprite-only mode.

## Camera output readback ownership (2026-10-27)

View 112 executes after the runtime camera range 64..111 and before retained
UI views, so blits cannot race a producer or a layer paint. The UI range
allocator skips 112. A request is accepted only for an output submitted in
the current open camera frame, within three packets, 2048x2048 per output and
32 MiB total staging bytes. A packet retains both the GPU staging texture and
the CPU destination until the bgfx ready frame passes. Polling transfers the
CPU bytes once; discard keeps the destination alive until completion.
Shutdown destroys GPU staging before adapter shutdown and releases host
destinations only after the render thread has drained. CPU rows retain the
backend's declared texture origin. `convertTransparentCameraFrame` validates
the exact bounded RGBA8 extent, flips bottom-left rows to top-left and
unpremultiplies each color with integer rounding; zero alpha forces zero RGB.
It publishes an owned candidate only on success and copies the host's
presentation timestamp. `writeTransparentVideoFramePng` writes normalized
RGBA8 through a same-directory temporary file and refuses an existing target.
PNG sequences are directly usable by compositors; live encoding/transport
remains host-owned.

## Dynamic overlay 2D mesh (2026-10-27)

`Renderer::createDynamicMesh2D` allocates a dynamic bgfx vertex buffer and an
immutable triangle index buffer. The upload packs local XY and final UV into
the existing Position3/TexCoord2 shader layout and rejects a stride mismatch.
`updateDynamicMesh2D` validates the same vertex count and finite, bounded
coordinates before replacing all vertices and CPU local bounds. Rejected
updates leave the previous buffer and bounds intact. Mesh destruction and
backend reset release the dynamic buffer. Only Forward2DOpaquePass accepts
this handle; the 3D passes continue to require a static vertex buffer.

## Explicit transparent 2D output (2026-10-27)

`CameraRenderView::transparent2DOutput` is an opt-in branch of the existing
three-pass independent Forward view. Batch validation requires an offscreen
CameraOutput, zero RGBA clear and only SceneOverlay DrawPayload2D items; it
rejects particle batches, 3D and WorldLit2D before any GPU submission. The
2D pass uses separate source-over blend factors: RGB srcAlpha/invSrcAlpha,
Alpha one/invSrcAlpha. Over transparent black this stores premultiplied RGB
and correct accumulated Alpha. The default branch remains unchanged. This
mode produces a sampleable GPU texture; CPU readback and broadcast/encoder
integration are not implied by its handle.

## 2026-10-24 — 静态云形态族与独立高空薄云

CloudForm保留0=Blended旧逻辑，1..5为Cumulus/Stratocumulus/Stratus/Cirrus/Towering。
显式形态采样额外中尺度噪声：积云保留鼓起云顶，层积云压低高度并连接云片，层云覆盖广且起伏弱，
卷云使用经过域扰动的方向性多尺度场，高耸云随高度收窄覆盖、以三维噪声形成内部起伏。
Form是离散选择，不承担跨天气形态渐变；原cloudType仍是连续参数，Blended路径不变。

可选highClouds为独立高度的薄片近似，以厚度/视线倾角计算光学长度，夹住掠射长度，
按其与主云射线区间的距离选择前后合成。片层必须完全高于主高度层，重叠时跳过高云；
从上方观察时先显示靠近观察者的高云。几何深度/最大距离仍截断片层。
其覆盖不读取主RGBA天气图，世界空间细丝随seed变化但本轮不推进风；不声称第二层体积云。
复用既有Clouds View54、输出和uniform，不增加FG资源；主云与高云均无介质时跳过，
仅高云时允许Clouds提交。调试透射/辐射包含高云片的贡献。
这一步只建立静态形态能力与观察fixture；像素功能测试不能代替云型美术验收。
CloudQuality.samplingPhase只平移积分点序列，缺省0保持历史调用方的稳定采样。
静态观察宿主以黄金比序列推进它并复用既有TAA；云世界相位和数据时间保持0步进，
切换案例显式notifyCameraCut。Clouds本身仍不拥有历史，没有增加运动云的重投影或速度场。

## 2026-10-24 — 连续天气密度与空气透视

Clouds v3使用连续3D噪声/高度剖面，移除每格三个椭球的包络；cloudType、clustering、
edgeSoftness与coverage独立。weatherScale单独控制宏观分布尺度，不随shapeScale改变。
边缘smoothstep从固定阈值向云体内部展开，避免提高softness同时给整片晴空添加低密度云；
连接薄层由云型与聚集控制。shape RGB为体积结构，A预留；detail RGB侵蚀。seed提供周期相位偏置。

legacy map的R乘coverage；spatialWeather显式采用线性RGBA：coverage/type/precipitation/thickness。
worldOrigin/extent和repeat定义二维世界映射；非循环地图的边缘夹到纹素中心，越界清空，
与CPU WeatherField采样一致。A把云层厚度映射为0.25..1倍，B增加雨云光学厚度；
云底至Y=0之间可积分低密度降水介质，雨幕还乘全局precipitation，依旧截断到几何深度。
没有新增FG资源或固定View；读取的地图由Host借用，GPU阶段不求值作者区域/优先级。

atmosphereEnabled在云密度关闭时也可执行Clouds阶段，仅改变天空背景和云辐射的距离衰减。
天空以视线高度在clear与horizonColor间渐变，云辐射按aerialDensity向horizonColor散射，
场景几何仍由早先DepthHaze处理，不再次加雾。层云增加近似漫射补光，雨云底部保留更强遮蔽。
这是轻量天空/空气近似，不是物理Rayleigh/Mie求解、多层天气模拟或逐像素地面云影。
96步/有限光照采样仍有噪点，当前无云专用时域重建。

## 2026-10-23 — main合并不变量

主仓云/艺术后处理的50..54固定view保持编号，点阵五阶段分配55..59；体积240..242保持
依赖顺序，固定执行序列共75个不同view，UI跳过全部保留区后容量132。FrameGraph先保留
0..36的既有资源，再追加体积积分/网格/历史37..40，Count41；没有复用旧枚举值。
阴影/普通照明优先实际Scene的区域灯包，performance模式使用其shadowSources；显式空的
Scene灯包不恢复隐式旧方向光。截图采用主仓唯一请求文件名/FIFO重试，保留异步读回直到
完整文件，合并GPU点阵的设备前后两段清理。资源刷新观察者继续按owner撤销。
标准shader包同时包含云、艺术阶段和灯光演出变体。完整消费方重编后验证组合。

## 2026-10-23 — 单层云光线步进

新增append-only Clouds slot29、CloudColor FG36和blackboard输出，默认Deferred顺序
SSR→DepthHaze→Volumetric→Clouds→Transparent→曝光/后处理。FG与静态契约同时声明依赖，
当前帧CloudColor成功发布后才成为HDR输入；失败回到当前帧早先的生产者，禁用无旧帧复用。
固定View54加入依赖重排与GPU计时归属，UI分配器避开该槽，公开容量变为140。

形状与细节来自带边框的2D切片atlas，经XY硬件双线性+Z双切片插值构成周期3D噪声。
内置32³分层value-noise用局部整数hash、无全局RNG；同seed复用，变seed先分配成功再替换。
独立256²天气场经rank重映射，用coverage选择分布阈值；世界坐标旋转并缩放到shapeScale的6倍，
不跟随短周期phase，云区不会因phase绕回而跳变。相邻四格的随机多瓣椭球体形成不等高的云团包络，
带随机空格、位置/尺寸变化，体积噪声侵蚀包络；coverage的0.75..0.95范围平滑转为连片高度层。
该世界布局静止，phase只平移内部噪声；尚不提供整个天气前沿的风场平流。
32³/64³/128³线性atlas按尺寸推断布局，灰度兼容；更精细外部噪声由Host加载。
有界视线与光照嵌套步进按包络/覆盖/侵蚀计算密度，Beer透射与HG双瓣、衰减补光近似多次散射，
光照采样平方分布，在近处加密；scattering=0保留纯吸收，weatherMap=0对应局部零覆盖。
最多96步分为2×48，光照最多9次（含主样本），Phoskia单循环<=64、嵌套乘积864<=1024。
主密度为零时不取后续光照纹理；两chunk的sampleIndex截断到实际steps，奇数步数不增加积分。
射线使用去掉刚性view平移的逆VP恢复，透视从camera、正交从near位置开始，几何覆盖截断到世界位置；
空天空不受相机far plane截断，接近水平的射线显式处理平行高度层。
逆VP在云阶段以double消元和残差校验得到，上传齐次近/远角点并按UV插值；
在相机相对空间归一化后才加世界平移，避免公里级坐标因float抵消而拒绝合法相机。
独立重投影点与设备像素验证该路径，不依赖通用快速inverse在投影矩阵上的行为。
视线步点按像素错开，噪声坐标做整周期扰动、远距离密度渐隐与颜色混合，缓解采样条纹。
仍是有限步数的无历史积分，近距离水平侧视会有噪点/欠采样；不承诺电影级或成熟大气系统质量。

GPU私有atlas/天气图不借用主附件，resize保留，完整管线销毁统一释放。外部atlas/map经资源表
检查有效性、linear/非cube和atlas尺寸，仍是Host借用，并非GPU租约或资产自动发现。
这是全分辨率参考实现，无历史缓存、降采样或云地面阴影；环境phase和history标记不由Renderer推进。

## 2026-10-23 — 传送门视图与表面

DrawItem、CameraRenderView 与 CameraViewportDesc 的零区域是 legacy 全量路径，
普通 SceneCamera3D 从选中 Entity 相机继承区域；非零视图按区域做 CPU draw list 筛选。
资源依赖校验使用同一筛选，防止共享场景中
父区域的门面材质被子视图误判为自采样。空间图和门变换留在 AYEntity，不在渲染器内复制。

传送门表面用带屏幕 clip 坐标 varying 的专用 Forward 材质，采样已渲染的子视图输出；
UV 的垂直方向由设备原点决定。入口 quad 保持普通深度遮挡，不投射阴影。
子视图先于父视图提交，禁止自反馈或后向依赖；不同输出独立材质与释放顺序由 Host 管理。
目前没有自动可见门递归或镜面反射门，斜近面由 AYEntity Render Integration 提供。

## 2026-10-22 — 已实现效果的GPU计时归属

DebugOverlay继续使用既有bgfx统计样本，不新增设备query或改变执行顺序。
补齐Bloom26–30、AutoExposure31、SSR32、Volumetric33、Decal34–49及Transparent244的名称归属，
与既有11/12、9/253/254共同汇入对应主Pass行；不存在的CPU行不新建。
动态相机64–111、普通UI/预览离屏区及GPU粒子compute不硬塞进相邻主Pass。
旧库独立非零fixture25断言中6项汇总失败，保留同库hash证明；修复门禁另记。
CPU为本次dispatch、GPU为backend已完成样本，View含clear/resolve且可能延迟；
本轮不新增每View/每Pass样本来源一致性、当前管线epoch或纯kernel计时合同。

## 2026-10-22 — UI共享程序与部分初始化回滚

UiGpuContext的raw source acquire会按池缓存去重，两个backend可取得相同flat/SDF token。
旧shutdown及初始化失败路径调用pool.release，移除共享表项，导致另一个已初始化backend的CPU
draw计数仍为2而真实普通/圆角矩形消失。两后端旧库独立测试各58断言中9失败，
包括六条像素和三条原生program计数；Renderer库hash在加入测试前后相同。

2026-12-02起UI与内置Pass通过ShaderProgramOwner显式保留程序版本，shutdown归还该消费者的Owner并清token。
持有事实由Shader池维护，不建立Renderer全局计数表。活Owner版本不被LRU驱逐；池shutdown撤销全部Owner。
Owner析构只释放CPU持有，native对象在设备提交owner的collect/acquire/shutdown边界回收。
借用acquire与retain并非原子操作，worker可能在两者间归还最后Owner。内部acquireProgramOwner
只对非零token的提升失败执行一次collect和真实factory重取，空token的编译/容量错误不额外重试；
临时OwnedProgram或Owner保持到消费者接收，RRM替换直接传递已持有版本，不再重复弱提升。
Test_RenderAssetBridge用确定性worker归还交错验证有界恢复，并确认真实编译错误仅执行一次。
white贴图由context独占，字体图集仍由BgfxFontAtlas、UI目标仍由原目标池拥有。

初始化的bool失败统一进入相同shutdown，清理white并立即置invalid、清空全部bindings/token。
旧缺SDF包探针各15断言中3失败：stale white索引、既有flat token失效和program计数变化；
在检测到旧索引后安全返回，没有主动重复销毁。当前回滚允许外层再次shutdown和同设备重试，
不改变shader源码、生产包语义/缓存身份、UI ABI或设备owner规则；异常与设备丢失恢复未增加。
修复门禁以测试维护记录为准，不将旧失败探针的提前结束路径写成完整重试验收。

## 2026-10-22 — 内置Pass清理与reset边界

主Renderer的管线替换/关闭原来重复列举清理对象，resize/MSAA另维护子集并漏了Decal。
真实两后端以同一Renderer关闭Decal的状态为对照，reset后只推进设备帧、暂不render，
复现各四条断言失败：resize期望纹理/FBO 3/0、实际12/2，MSAA期望5/2、实际14/4。
残留包含借用的原depth，不能简单把差额全部解释为Decal拥有的颜色贴图；连续render能触发后续prepare回收。

内部RenderPipelineLifecycle提供借用方、主附件、完整Pass三层清理。
Transparent的composite/selection、Motion、Decal先释放，再释放Shadow/GBuffer/Lighting；
完整清理覆盖其余Pass的私有GPU状态，两个原完整清理入口共用；resize/MSAA使用共同的主附件边界。
resize仍清TAA，MSAA仍保留原Bloom/曝光额外清理策略。场景FBO在借用方之后销毁，
FrameGraph归还lease后目标池reset，最后设备reset。集中函数只清GPU，不清CPU列表/开关/作者参数；
applyPipelineDesc随后照旧重建Pass并回写Renderer设置，shutdown保留实例用于同Renderer重启，
resize/MSAA保留当前实例。产品默认链和UI借用策略不变。
29种内置工厂类型中26种提供GPU清理；ForwardOpaque/Forward2DOpaque无私有GPU，UIPass只借用backend。
私有自定义Pass仍由其所有者清理，不能据此宣称任意插件自动获得GPU寿命管理。

原仅搜索源码字符串的shutdown测试改为实际Noop行为：未初始化门禁、同名异类Pass、
借用方不销毁producer、完整清理重置资源尺寸、保留对象/enable和UI pointer、重复清理。
GPU的独立reset计数和已有像素/重建验证另行运行；当前门禁状态以测试维护记录为准。

## 2026-10-22 — wrapped文本段落与度量一致性

资源诊断面板的真实截图暴露旧drawText把LF送入shaper并画成控制字符。
私有`UiTextParagraphs.h`以不分配的range visitor识别LF/CRLF/CR/U+2028/U+2029，
CRLF合为一个分隔，空段/尾段保留，UTF代码单元不被改写。非多行路径只访问原始整段一次。
分段在shape/fallback之前，避免把跨行RTL/上下文塑形的结果在glyph阶段强行拆开。

drawText保存每段对应的全局glyph范围，在各段内按shaping cluster计算advance、letterSpacing、
贪心宽度换行，然后按主字体行高/lineSpacing统一定位整个行块。
measureText采用同一分段和既有uiTextWrapToLines，消除原来第二套独立的宽度换行实现，
高度计空行/尾部空行和行间距；无正宽度且未启用style.wrapToBounds保持旧单行域。
单段直接借用输入wstring，多段才复制分段给既有shaper接口；返回glyph仍使用原font/atlas所有权。

度量不扩展到outline/shadow墨迹边界，不把fallback最大字形高度当主字体行高；
独立shapeText接口不改成多行。这里不是完整Unicode断行，软换行不会重新逐行塑形。
旧库独立链接19例中3失败/21失败断言已保存；新实现同19例108断言和两后端独立逐行像素参考通过。
完整冻结门禁另见docs/testing.md；没有增加UI/Renderer对象布局或新的公共游戏API。

## 2026-10-22 — 显式资源驻留观察

`ResourceResidencySnapshot`是submission owner显式请求的owned值快照，Renderer未初始化时不可用。
RRM全表统计与最多512行分开：用有界heap保留最低id，再排序；缓存扫描为选中行记录最多4个
按字典序选择的key，复制最多1024字节并保持合法UTF-8字符边界。未知/遗漏/截断都有显式值。
只有调用时扫描；没有驻留后台线程、隐式加载、GPU读回或自动驱逐。
Mesh总计在成功上传时记录顶点、索引和可选线框缓冲的adapter字节长度，热重载交换
成功版本后随表项更新，销毁后归零。它不估算驱动分配、旧新版本的瞬时共存峰值或程序字节。
按句柄观察在提交 owner 线程直接读取当前表项，返回资源上下文 ID 和当前
逻辑载荷；借用纹理不猜测底层存储，缺失句柄输出归零。此入口不持有 GPU
资源，也不以全表差值推断某个区域的实际分配。

`GpuTexture`保存最后成功创建版本的存储格式、mip、初始上传已知标记和来源负载。
全部owned创建路径填写实际描述：TextureUploadPlan/raw RGBA8/raw format/dynamic/cube；
borrowed未提供的描述保持未知。失败重载不替换表项，因此不会提前发布CPU候选尺寸。
Plan在格式展开前记来源格式/提供层数/像素块负载，最终创建描述与展开/base-only回退一致。

`TextureStorageAccounting`依据bimg格式块表按轴、层和六面计算uint64逻辑字节，逐级检查溢出；
bgfx/bimg格式ABI以count及代表边界编译期核对。它是纯计算，不代替设备接纳校验。
CPU六面副本独立计量；dynamic初始负载0不等于没有设备存储，更新不改初始负载统计。
创建采样默认值与逐draw覆盖分离，路径缓存身份不推断Scene引用关系。

范围仅RRM当前表：排除借用底层存储、Pass/RT池/device helper、退休分配、驱动开销和mesh/program字节。
逻辑估算不是总VRAM，创建负载不是带宽。快照不保活GPU，不是并发访问或plain handle租约方案。
公开入口的上下文、Doxygen及Agent SDK契约与实现同更；验收记录见`docs/testing.md`。

## 2026-10-22 — 分层刷新确认与注册寿命

RRM的`onResourceFileChangedWithReport`为每个实际纹理采样变体分别准备/交换，返回通用Resource消费者值。
Mesh/Material报告对应原稳定id，纹理报告linear/sRGB各自id；无驻留项不触发CPU加载或GPU上传。
旧bool入口仍按是否至少一项Updated返回，不代表整条路径全部成功。
TextureUploadPlan准备一次后交设备创建，诊断区分准备拒绝与设备创建拒绝；Mesh/Material保持原准备后交换路径。
失败CPU placeholder或未加载对象不作为新的成功上传来源。结果容器提前reserve，
普通替换失败保持旧内容；分配异常和设备OOM不因此获得跨变体/跨资源的完整回滚保证。

Renderer注册捕获稳定Impl地址，不捕获可能被移动的外层this；context与注册token都属于Impl。
shutdown在第一项GPU teardown前禁用旧alive token，按token清理slot；后来注册者不被清掉。
move constructor保留Impl地址，move assignment先shutdown原目标再接管Impl。
回调复制及atomic alive flag只保障规定owner线程的失效边界，不支持并发析构或多设备消费者总线。
真实拒绝/修复与旧层级读回已由两后端定向测试通过；完整阶段门禁另记。

## 2026-10-22 — 与GPU版本共同发布的提交快照

RenderAssetBridge先用纯CPU准备器构建MeshSubmissionInfo，再创建临时GPU buffers。
GpuMesh保留shared_ptr<const MeshSubmissionInfo>，成功reload共同swap到原稳定id；
失败不修改旧GpuMesh/快照。L2-only unload不会改变这份L3描述；raw/procedural上传可没有资产快照。
快照保存范围、原始slot、索引均值中心、palette和source vertexOffset，不固定整份IMesh。
vertexOffset仍为描述值，不改变当前全局索引解释。空section保留序号，legacy ordinal-slot策略在Entity层处理。

准备器验证非空数据、float3位置位于stride内、全部索引/分段/palette范围及有限位置。
源顶点+32位索引计费输入≤256MiB；section/slot记录及字符串/palette计费负载≤16MiB；
slot≤65536、单slot字符串≤65536字节，分段中心累计索引访问≤64Mi次。
64位临时运算先检查预算，不以回绕的加法通过输入；源数组可读长度仍遵循IMesh的C++契约。
预算不包含allocator/control-block开销、L2其他驻留、副本/repack/wireframe峰值或驱动分配，亦非全局VRAM上限。

资源上下文id在成功initialize后生成，shutdown后为0；移动保留Impl对应上下文，新实例/重建获得新id。
meshSubmissionInfo查询当前表中的CPU快照；isMaterialResident只查询材质表项，不证明shader可用。
消费者结合上下文与当前快照/驻留检查，才可复用plain handle缓存；单独数值id不区分外来上下文。
提取和GPU变更仍由同一submission owner串行；共享CPU快照不是异步帧的GPU lease。

## 2026-10-22 — Cube 与目标创建的接纳边界

`textureExtentValid`集中检查正尺寸和设备maxTextureSize；`textureRequestValid`在调用bgfx前拒绝
越界/Unknown/UnknownDepth枚举，并按2D/cube验证format/flags。原始cube的字节乘法用UInt64并限制bgfx的UInt32输入。
各FBO/blit入口先检查尺寸；颜色深度helper将无效/深度首选候选跳过，再使用原RGBA8/float候选序列。
外层严格格式入口仍拒绝非法格式；withDepth在创建颜色纹理之前转入专用helper。

RRM raw cube先验证16位尺寸与六面RGBA8总量≤256 MiB，再查cache；Noop直接拒绝。
GPU接纳成功后才保留CPU六面，move入表；CPU留存或缓存登记抛异常时回收此次GPU对象。
未对设备OOM注入，也未给外来句柄或任意update范围新增承诺。
真实GPU检查使用独立六色面与逐级旋转颜色，验证raw cube及mutable cube的六面/三层采样和最终纹理/FBO计数。

## 2026-10-22 — 产品组合与 Pass 工厂归位

当前职责地图以 [docs/architecture.md](docs/architecture.md) 为入口，历史R1–R6切片保留原日期。
`RenderPipelineDesc.cpp` 集中定义产品默认、Editor覆盖槽、contains及纯兼容策略；
`RenderPipelinePolicy.h` 的 resolve 返回独立副本，仅处理空描述与旧描述缺Present的边界。
已经显式存在的错误顺序不重排，仍由静态合约拒绝并保留原有效管线。

`RenderPipelineFactory.cpp` 只把槽位映射为新建Pass，不选择产品、不准备GPU资源；
未知槽返回空。`Renderer::Impl` 在旧管线拆除前验证归一后的描述，再调用工厂装配，
原有资源拆除、feature设置、运行时资格、图计划、黑板和View remap归属不变。
`RenderPipeline` 继续拥有实例与dispatch结果。公开枚举、结构布局、默认槽顺序和shader键不变。

合约回归遍历全部256个字节值，比对工厂与静态合约的接纳范围、实例名称和独立所有权；
另验证兼容归一不改原输入、幂等、保留path以及不掩盖显式错误顺序。
CPU检查不能代替实际两后端的画面/生命周期回归，具体结果在 [testing.md](docs/testing.md)。

## 2026-10-22 — 有界纹理上传与采样

`TextureUploadPlan` 是 implementation-only CPU 准备边界：借用 ITexture，校验每层尺寸/负载，
复制上传字节及采样标志，不修改 L2 对象、不发布缓存、不分配 GPU。
仅接受完整链或单层；合法前缀链回退基础层并诊断，坏尾部仍拒绝。
全链字节≤256 MiB；BGFXAdapter 在分配上传 Memory 前再次核对设备格式和 calcTextureSize。
完整链使用 hasMips=true，所有层在 create 时一并初始化，不留下未初始化的设备层。

RGB8 sRGB 转 RGBA8；BC4/BC5 sRGB 保留 R/RG、缺失颜色0、alpha1；
ITexture桥的实际sRGB为调用请求与资源sampler.sRGB的或，false只表示不额外请求，不能强制linear。
非块对齐压缩尺寸也逐层展开 RGBA8，避免设备的块对齐尺寸改变层级/负载契约。
BC1/3/7 使用完整块 padded 解码后裁切；BC4 继续使用 BC5 red block 配对规避当前 decoder 的单通道问题。
padded 临时图≤256 MiB；此限值与计划总字节分别核对，不是整个进程的内存上限。
Raw 文件路径先做容器/栅格头检查，输入和展开图各≤256 MiB，拒绝数组/cube/volume，
防止先分配巨型图像再由上传器拒绝。2D Host 上传也拒绝16位截断尺寸及非法格式枚举。

sampler 使用纹理创建标志，由 ShaderResource 默认绑定继承；不向共享 program 写入全局采样状态。
Point/None 为最近邻，Bilinear 使用最近 mip，Trilinear 跨 mip 线性；magnification 支持最近邻/线性。
各向异性请求>1启用 sampler flag，并由 reset 的 MAXANISOTROPY 使用设备最大值；
没有逐纹理2x/4x/8x保证。Border回退Clamp，LOD bias回退0，其余不支持/非法值有明确诊断。

RRM 只在创建成功后登记 GpuTexture；诊断保留 sourceMipCount/mipCount/uploadBytes/flags。
显式重载先创建匿名临时项，再交换既有稳定ID的数据并销毁旧项；失败不触碰旧表项。
测试直接在 D3D11/12 读取旧/新各层，验证非法驻留 L2 拒绝、合法前缀只采样基础层，以及释放后的纹理计数。
这不是设备 OOM、纹理流送或独立渲染线程的实现。

## 2026-10-21 — BC4/BC5 sRGB 安全上传

真实导入回归在 BC4 作为颜色贴图时触发 D3D11 breakpoint，保留 Windows 事件/失败日志。
缺口是未经能力校验对 BC4/BC5 提交 sRGB 标志。Adapter 现在先验证格式/标志，失败不分配 GPU 上传内存；
资源桥在颜色请求下展开为 RGBA8 并保留 sRGB 采样语义，数据请求继续原生线性 R/RG。

所用 bimg 版本的 BC4 RGBA/R8 路径未得到原生 red 值，精确 CPU 断言先失败；
BC4 block 可作为 BC5 的 red block，与零 green block 配对后复用已验证的 BC5 decoder。
为避免 partial block 写越界，先解码 padded 4x4 block 矩形，再裁切；检查精确输入大小、
16位 GPU 尺寸和 padded RGBA≤256 MiB。显式写缺失通道0/alpha255，不猜测法线 Z。
两后端在同一真实 Scene 中用独立 RGBA8 资源对照（tolerance2、变化像素0），再恢复 BC1，
不能用占位色或“有变化”替代正确采样。CPU 两例148断言涵盖 odd/1x1、坏长度与大尺寸拒绝。
另对新 decoder 和回归 TU 定向启用 MSVC ASan；依赖库仍未插桩，STL annotation 与其匹配，
不将这项检查描述成整个 Renderer/bgfx/bimg 的完整 ASan 验收。

## 2026-10-21 — 网格/贴图重载的准备与发布

旧实现在上传前销毁 Mesh/Texture GPU 数据，失败后留下失效稳定句柄；新增两条回归先复现。
现先匿名上传新资源，成功后与旧 table 项交换，再按临时 ID 回收旧资源。Mesh 路径键和两种
贴图采样键都保持原公开 ID，失败不删除原缓存。原图解码回退也匿名创建，避免临时路径缓存
提前发布或命中旧对象。线性/sRGB 各自成功或保留，不承诺两个变体的整体原子提交。
GPU owner 同步调用，不建立多线程快照；CPU 发布与 GPU 上传仍是两层独立事务。

## 2026-10-21 — 提交包独立灯光所有权

RenderScene 复用已有私有 CPU backing 容器，首项保留不可变 SceneLights；不增加公开对象布局。
每个 backing 只有一个可空的 owned pointer，避免把完整8灯数组塞进每份 Sprite/骨骼记录。
查询/替换灯光为首项操作，复制包共享 backing；draw backing 继续由原 add 路径管理。

主渲染和 preview 分别优先选择本包/显式 preview 参数，不改 Renderer 全局 Host 灯光。
PassExecContext 仅在同步提交中借用；ShadowPass 的借用指针在范围退出时清空。
present-empty 关闭旧默认灯和旧 shadow projection；absent 继续旧 fallback，保持原调用者行为。
CameraViews / SceneVisibility 过滤创建包时复制灯光元数据，灯光不受 Mesh layer 过滤影响。
GPU 资源仍属于单提交 owner，本改动不建立异步渲染线程或可跨线程 World 访问。

## 2026-10-21 — 作者材质的 shader 多根回退

RenderAssetBridge 先检查材质相邻引用，再按 assetRoots 的挂载顺序逐根查找。
相对的 shaders/name.phoskia 在各根兼容 flat basename；绝对引用本身不参与逐根拼接。
此前只查 assetRoot() 的首根，项目/派生根优先时会漏掉后续 runtime shader 根。
Resource 继续拥有资源根顺序，Renderer 不扫描任意父目录、不把开发源码路径写入材质。
RenderAssetBridgeTests 检查第二根与旧 flat 引用，Editor 的真实两后端测试另验证导入流程。
该内部修复没有 Renderer API/材质文件/GPU ownership 变更。


## 2026-10-20 — PBR 表面语义与隔离预览

`MaterialModel` 追加值 2 为 ToonLit，不重排旧资产的 StandardLit=0/Unlit=1。
RT2.a 继续按 model*2+AO 编码，RT3.a 仍单独记录覆盖。Lighting 对每灯的
N·L 四级量化后缩放对应的 PBR 直接光，环境、间接光和发光不量化；这样保留
现有灯色、阴影与材质参数，同时让模型选择留在每件材质。无新附件或全屏后处理。
Forward、透明及自定义 shader 尚无 ToonLit 光照等价保证。契约与 IR 验证位于
Test_GBufferMaterialContract，持久材质导入见 Test_RenderAssetBridge，
真实 D3D11 像素差异见 Test_PhoskiaGpu；这些夹具不代表全部美术场景的画质。

表面控制是值类型，不增加 IMaterial 虚接口、材质文件版本或 GBuffer 附件。
`PbrSurfaceBinding` 从现有 uniformSlots 读取/有限化每个 draw 的 UV/法线/粗糙度参数，
即使材质 shader 不声明这些语义也保留槽值，供统一 GBuffer、Shadow、Motion 重放使用。
每次 draw 都上传 identity 默认值，避免共享 GPU program 的参数缓存泄漏。
Forward PBR 的法线使用 inverse-transpose，切线按模型线性部分变换后正交化。
PBR Mask 在 Forward shader 先按共同 opacity 足迹 discard；非 Mask draw 显式清空 cutoff。
这些更改不改变 WorldLit2D 的专属采样契约。

`createMaterialFromResource` 是 owner-thread 的具体 Material 快照桥：复用原资源参数/贴图语义，
创建独立 GPU material，不登记源路径缓存；材质由调用者销毁，共享纹理由 Renderer 持有。
它不承诺枚举任意 IMaterial，也不创建第二套资源解析器。

ShaderResource仍是非拥有令牌，重复acquire/compile可返回相同id；2026-12-02新增显式程序Owner，
取代RRM原先扫描局部材质表决定最后使用者的方式。同池其他RRM、Pass、UI与高级Host均受同一持有事实保护。
legacy release对无Owner版本继续全局失效；有Owner时清传入token并返回DeferredByOwner，保留其他使用者。
同一 shader revision 的显式重载保留当前令牌。路径材质先构建新实例再替换稳定 id，失败不主动
销毁原GpuMaterial或路径cache；被持有文件版本失败时保留watch，源revision变化后再重试。
全表被持有时返回Capacity而不逐出活材质；真实回收后可重试同一源revision。
成功换版先取得新Owner，再归还旧Owner并重绑命名Uniform/Texture槽。pool关闭仍撤销全部版本。
矩阵Uniform也进入命名槽：多个名字独立，同名更新，Forward/Transparent一致上传，换版保留值并重绑。
单一提交owner、完整设置后立即submit的绑定前提不变；程序Owner不隔离共享pending绑定状态。
模块回归直接检查共享 program 的有效性与最终回收，真实 Workshop fixture 同帧提交 Scene
和材质创作视图，覆盖连续 revision、预览关闭重开、保存后显式 reload 和 Scene 编辑保存重开。
额外的稀疏旧材质 GPU 用例复现了非生命周期的 uniform 继承：独立句柄仍可能读取上一次 draw
的粗糙度/金属/发光。StandardLit 资源桥现补齐缺省实例槽（metallic0、roughness.5、AO/opacity/
normal-Y1、opacitySource/premultipliedAlpha/emissive0），仅处理源资源中省略的参数，
显式参数与未知参数保留。与既有 GBuffer、Editor 文档默认值对齐，不改变 ShaderResource ABI。

默认 PreviewSceneCamera / 四-view 入口保持布局和行为；新 settings 重载显式请求 HDR 显示。
UI target 附属一份 RGBA16F+depth lease，使用 retained-UI 硬预算与 view allocator，
resize、release、shutdown 回收；预算/相机失败在 beforeDraw 前返回。
曝光/Gamma 复用主后处理 sanitize，PostProcessPass 抽出 executeToTarget，共用 shader/几何，
独立 pass instance 在 shader pool / adapter 关闭前销毁；目标不得与采样 FBO 相同。
预览构造独立 FrameContext、相机、灯光和 draw lists，不借主 FrameGraph、时序历史或设置。
真实多预览与主管线共存检查见 Test_PreviewSceneGpu，内存/view 边界见 Test_PreviewScene。

演示配方/几何由 Native Viewer 与 Editor SampleTool 共享，但不是新公共场景格式。
生成材质仍由 AYResource 编码；SampleTool 使用正式 MeshConverter、EditorSceneDocument、
多实例 camera acquisition 和资产注册表规范后缀。CPU 重开计数之外还检查资源注册加载与
FullClient 工程验证，避免把无法通过运行时查找的网格当作可编辑工程交付。
样例含九组主/研究场景和十七种近景，各四状态；场景清单与 Native 构图共用 MaterialSceneRecipe。
原有材质/纹理保持字节一致，新增场景增量纳入工程而不重写已有 Scene。新增单元噪声按整周期
包裹种子；亚克力只用既有 straight-alpha Blend，不扩展 BRDF、折射或透明排序契约。

## 2026-10-19 — Host色板演示与本地生产shader复用

作者组合配方暴露了原JSON整体double比较误拒短小数的问题。解析仍先严格解码、清洗并核对完整形状；
数值比较改为Float32控件域，未知字段/缺字段、整数和bool类型、非法范围与旧schema枚举门禁保持。
序列化仍输出规范Float32值；短小数首次读入可能规范化文本，但不会隐式丢字段或修改文件。

PalettePerformance为demo私有纯值配方，从固定base计算每帧结果，避免前帧颜色反复插值造成漂移。
原色/暖色/冷色三段smoothstep闭环；仅FixedPalette启用。批量固定几何时间，只推进配色。

ProductionShaders的CMake驱动在独占私有状态锁下计算输入SHA256，覆盖目标/profile、AYShader
链接产物、shaderc、工具源码/脚本和所有已配置include文本；不把无关Renderer链接产物摘要作为失效依据。
命中时`--check`从磁盘读取完整包、验证所有阶段摘要与当前builtinShaderJobs覆盖，不能只信sidecar。
验证后重算输入以拒绝期间发生的输入变化，随后仅更新manifest时间戳满足生成器增量依赖。
不命中则沿用ShaderBuildSession和publishDirectory完整生成/发布，成功后才原子替换私有状态。
状态和锁在运行时包旁而非包内；既有staging/install不会携带它们。显式工具无`--check`仍总是生成。
只保证正常依赖构建下的本地复用，不提供不受信任缓存认证或任意并行源码编辑的一致性快照。
冷构建仍编译整个目录；按job粒度持久缓存应另行设计，避免把私有状态变成新运行时格式。

## 2026-10-19 — 保色分层复用颜色阶段

ValueBands追加mapping enum3，在同一个ColorStylization shader中对最大RGB分量量化，再统一缩放RGB。
零值用安全分母且输出黑色；Bayer仍按虚拟像素，后续纸墨次序不变。关闭posterization时该映射本身为identity。
cache key升级到value_bands_v3，catalog仍70项；没有额外view、FBO或历史。
新枚举用look schema4表示；读1/2/3时显式保留原枚举域，避免旧格式被默默扩展。

## 2026-10-19 — 作者路径与展示几何

RSL读写采用明确UTF-8契约，File::atomicWriteUtf8复用AYIO原子写流程；领域约束与路径包含预检
继续由Editor持有。TextureImageLoader使用native filesystem读取UTF-8输入，并核对RGBA8 payload容量。
原生演示构建有独立normal/tangent/UV流的球、柱、环和屋顶，全部Renderer-owned句柄显式释放。
场景切换通知camera cut，避免把上一组展示内容带入艺术历史；预览不建立新的运行时资产类型。

## 2026-10-19 — 有界CPU色板提取

StylizationPalette只持有值，输入RGBA8/尺寸/请求色数；不引入Renderer状态、纹理或资源路径。
32768个bin存储uint64 alpha权重/RGB和，遍历像素的次序不改变这些整数累积。
根据bin均值的加权方差选择盒/轴，weighted median拆分至目标数量或无可拆分bin；
box均值使用原始RGB和，最终亮度排序，稳定ID处理并列。显示RGB metric与FixedPalette一致。
直方图是近似压缩，同bin的细微色差不会产生独立条目；不是全局最优或bitwise跨平台协议。
工具生成的look不保存源图路径，当前写schema4，无新文件类型或隐藏依赖。

## 2026-10-19 — 独立艺术历史与截图完成队列

TemporalFeedback slot28/view53，FG TemporalColor34/FeedbackHistory35，Count36。
GPU固定顺序为color50 → feedback53 → display52 → Present16；总view remap66，UI单Pass预算141。
history FBO由Pass拥有，FrameGraph仅借用导入。prepare检查当前viewport/camera和程序binding，
execute仅在本帧PresentSource成功生产时读取；submit后交换ping/pong并推进成功帧序号。
无有效history时previous绑定current且historyAvailable=0，不读未初始化内存；失败不发布旧输出。
Blackboard读/写条目携带generation和尺寸，外部失效可在prepare/execute之间生效。
FrameHold按序号模N刷新；TileHold通过共享有界程序噪声分配0..N-1相位，每块每周期恰好更新一次。
全局切镜仍统一失效；AA局部设置/TAAPass失败只清Motion/TAA条目，避免跨效果重置。
颜色/轮廓/反馈/显示的设置与销毁通过visitStylePasses统一枚举，避免生命周期hook漏加。
Look v3追加temporal，完整v1/v2迁移填默认关闭；文件不持久化GPU历史或帧序号。

ScreenshotCaptureQueue为每次请求生成独立callback路径，避免读到同名旧TGA；完整header/像素
payload后才转换，FIFO保护同目标覆盖次序。最多32项、120次endFrame重试，无阻塞等待；
adapter.shutdown完成回调后最终排空。保留公开PNG/TGA文件名，删除成功的私有callback文件。

## 2026-10-19 — Deferred 投影盒保守可见性

`DeferredDecalVisibility` 在主渲染的 FrameGraph 导入之前，按原 descriptor 顺序记录最多16个
可见索引。八个 local [-1,1] 角乘非抖动 VP × localToWorld；只有全部角严格位于同一
clip 半空间外才剔除，不做透视除法。支持 [0,w]/[-w,w] 深度，XY 复用两像素 TAA 边界；
接触边界、近裁面相交、相机在盒内保持可见。还按投影盒世界坐标范围为各平面增加
完整 binary16 ULP 余量，覆盖 GBuffer RGBA16F 世界位置舍入进视锥外投影盒的情况。
非有限中间值和非严格仿射输入保守放行。

Renderer 与 Pass 通过只在同步 dispatch 期间借用的 `PassExecContext::decalVisibility`
共用一次选择结果；独立 Pass 宿主省略该指针时调用同一 helper。没有新公共结构字段、
GPU view、shader 变体或公开玩法入口。`setFrustumCullingEnabled(false)` 恢复原顺序全列表。
图规划的最终 FBO、实际 view34..49 连续编号、ping/pong 及发布目标都按可见数量计算，
不按原索引奇偶决定。任何可见项存在时仍对完整原列表作变换/纹理事务校验，失败不提交。

可见数0时不 prepare 私有颜色组、不添加 Decal 节点、不 acquire 程序或 submit，后续读取
本帧原始 GBuffer。已经创建的私有 MRT 在暂时屏外期间保留，避免视口边缘反复分配；
再入镜时原 prepare 的尺寸、depth 和 generation 校验负责重建。关闭/清空仍释放私有目标。
可见项仍全屏复制；不提供遮挡剔除、scissor、volume draw、tile 或 atlas 扩展。
实际验收与复现见 [docs/testing.md](docs/testing.md)。
## 2026-10-20 单 owner 主呈现

RendererSubSystem 在 renderScenePass 开头优先主呈现 owner，跳过 World、主相机同步、
可见性过滤与多 CameraRenderView 提取；回调填充 OwnedCpu scene 后主 Renderer 只提交一次。
首次提交时 Renderer::Impl 保存呈现值快照，callback 期间拒绝重入 set/clear。
匹配解绑清 scene、失效提取缓存、还原值、重建原 pipeline、重新绑定天空 cube，并恢复宿主视口。
异常路径同样解绑/恢复后继续抛出，shutdown 在设备资源销毁前收回租约。
时域GPU历史不复制，切换明确失效；渲染资源的创建/销毁和未列入呈现快照的业务状态仍归宿主。

文档缓存显式 releaseResources：GPU点阵 state 先释放，由 context 保留排队 readback 目的地；
随后销毁 facade 创建的 mesh/material/texture。保留 packet 或共享 facade 副本须先撤下。
Renderer::destroyTexture 只清同句柄密度绑定，文档释放不会清除已经恢复的宿主密度场。


## 2026-10-17 — 聚光灯数组与批量发光点

PerformanceLighting复制并校验最多256个Spot，独立表面/体积/阴影预算；旧八灯结构保持兼容，
活动包用黑色阴影源保留atlas生产，Lighting阶段按灯scissor叠加GGX，不重复环境光。
统一程序化投影函数用于表面与体积。体积先消光一次，再累计各灯散射，并按锥体保守AABB
裁剪屏幕区域；积分进一步解析相交有限出光口的前向扩张锥体，保留介质入口到弦段起点的透射率。
稳定二次求根含轴向/近线性/未命中分支，不在空AABB区间浪费步数；
无图案光束按弦长和局部半径选择积分步数，通常至少16步，用户上限更低则按上限；
图案光束使用完整上限。
无时域历史、froxel或clustered列表。
两层半径r(z)=apertureRadius+z*tan(halfAngle)，核心至外场smoothstep衰减；
半径为零维持原角度点源轮廓。光源range以连续距离衰减到零，不添加末端盖面。
patternFocus扩展程序化图案阈值过渡宽度，Texture Gobo以五次纹理采样近似柔焦；
贴图以旋转/缩放后的归一化光锥坐标投射，越界裁掉，亮度乘alpha和iris。
Renderer验证贴图句柄仍在自身资源表中；每灯在表面与体积Pass分别绑定同一贴图。
iris在归一化投影坐标中裁剪图案；
它们不改变保守锥体包围与阴影投影，也不实现镜头失焦的物理卷积。
shadowSoftness为可选2x2 atlas PCF半径（0..4像素）；零保持原单点采样，
开启时表面与体积用相同四点过滤，采样限在本灯atlas子区避免串光。
有限口径只近似轮廓/投影尺度；阴影仍由单点光源生成，不是面积光半影或完整镜头焦面。
局部AABB介质在最外侧25%半轴距离以smoothstep淡出密度；消光与散射
使用同一权重，防止局部烟雾边界重新产生空中光束“封口”。
局部介质的全屏消光只用四点积分边缘权重，各灯散射仍保持用户的步数预算。
可选动画密度使用世界位置与绝对节目时间驱动三层平滑正弦变化，并对倍率限幅；
同一介质样本的消光和散射一致。强度零时跳过噪声计算，保持旧静态路径。
动画不模拟烟机流体或体积速度场；全分辨率逐灯采样成本需按设备测量。
EmissivePointCloud复用浮点粒子顶点/共享材质，逐点HDR、视锥筛选和屏幕覆盖能量校正。
超预算可见点按ID散列排名选择，再按原输入顺序提交；帧间ID不变时不会因列表重排而改变集合。
这一质量预算减少上传/填充量。可用硬件实例化时，每个可见点打包四个vec4
（中心与半径、相机右/上轴、HDR辐射色），复用单位四边形，在透明Additive通道
保持深度测试/不写深度；无实例化能力或显式关闭时保留CPU四顶点路径。
两路径共用选择/覆盖校正，RenderScene OwnedCpu复制实例流；瞬态GPU容量不足仍跳过该批。
无GPU裁剪、压缩或间接绘制。D3D11真实离屏读回对照单点两路径颜色，
Contracts覆盖大批拆分、预算及生产Phoskia编译。
生命周期、限制和测试入口见[项目契约](../../AYDocs/LIGHTING-SHOW-SYSTEM.md)。
新增实例点材质进入生产清单（共68变体）；原单光体积入口在无活动包时继续生效。

## 2026-10-14 — 独立相机 Forward 视图

公开 CameraViews recipe 与 renderer-owned CameraOutputHandle；每 batch最多16视图，
GPU view64..111分配三Pass连续区间，原主管线/编辑器/粒子view保持原编号。
批量验证身份、矩阵、输出尺寸/生命周期、WorldLit2D与颜色反馈依赖后才提交。
每视图独立透明排序/视锥/Pass状态，共享Renderer资源句柄；没有共享的时域历史。
颜色/深度由FBO拥有，ResourceManager仅注册借用附件供材质采样，释放不得重复destroy。
RendererSubSystem在每视图自己的相机/aspect下提取OwnedCpu packet后恢复主视口；
主镜头3D mask在presentation副本过滤，原Scene完整保留。该路径明确为Forward，
完整Deferred多视图仍需独立的Pass/FrameGraph/blackboard/历史与view命名空间设计。
UI Layer与四视图预览的分配器同时跳过固定场景和camera区间，合并后最大单Pass预算132；

constexpr容量与公开上限静态交叉检查，防止布局变更后重用同帧GPU view。
范围、使用方式与实际验收见 [相机系统](../../AYDocs/CAMERA-SYSTEM.md)。

## 2026-10-06 Deferred Decal v1

2026-10-22 创建边界补充：`prepare` 在缓存命中和旧目标释放之前，查询 RGBA8/RGBA16F
渲染目标的整数范围、设备尺寸与格式支持。颜色通过 Adapter 的 RT helper 创建，
两组 FBO 通过 `createBorrowedFrameBuffer` 创建；后者检查附件数量、无效/重复句柄、
设备 FBO 组合支持，固定 Write/mip0/layer0/one layer/resolve NONE、destroyTextures=false。
附件来自当前设备且仍然存活是调用者前置条件；helper 不是外来句柄验证或租约。
Pass 仍拥有八张颜色贴图和两个壳，借用原 GBuffer depth；释放先壳再颜色。
非法尺寸/格式不会拆除原目标。分配失败仍清理部分结果并回退原 GBuffer，
没有为 OOM 同时保留两套大目标，也没有改变 shader、排序、parity 或黑板发布契约。

slot24；view34..49 在GBuffer7后、Motion3/SSAO14前。Renderer 有界复制16个
高级Host descriptor，过滤非有限/奇异/镜像/剪切变换和零opacity；正交基正尺度允许非等比。
只在启用且存在可能可见的项时 prepare 原 GBuffer depth，再创建2组4色MRT并借用depth。
MRT不拥有深度，FBO destroyTextures=false，先销毁Decal组再销毁原GBuffer。
FG BaseGBuffer(29) 是原始输入；标准GB颜色ID导入最终parity目标，由Decal节点写入，
深度仍导入原目标。Blackboard只在全部draw成功后发布coherent组；缺纹理/程序失败
保留原GBuffer，本帧不会消费部分或上帧Decal。resize同时核对depth句柄和base generation。
DecalGBuffer契约标记让Lighting/SSAO等拒绝晚到的Decal，不把重复GB写入视为已满足依赖。
view顺序保障ping/pong无反馈；normal neutral保留接收者normal，扰动使用receiver切线基。
关闭/空列表无graph节点、分配、submit；下一次Renderer::render释放旧私有目标。
首版每项全屏RGBA8/RGBA16F复制，约40 B/pixel私有颜色，16项仅硬上限不是性能目标；
无ECS/序列化/透明贴花/投影体裁剪draw或贴花atlas；资源纹理由Renderer资产表拥有。

## 2026-10-06 Volumetric v1

View33 在13之后、9之前；slot23/Fg28 append-only。FG 拥有 RGBA16F 全尺寸
VolumetricColor；Blackboard 仅本帧 submit 成功后发布，下游统一 selector 优先于 Haze/SSR。
依赖 coherent GBuffer、OpaqueLighting、可选 SSR/Haze；关停/密度零/Noop 无目标无draw。
投影逆矩阵重建天空视线（含正交 near origin），几何限定 ray end；局部 AABB 用 slab
裁剪积分区间。确定性中点采样避免另添随机抖动，Beer–Lambert/HG 单次散射。
选灯为原 SceneLights 索引；阴影转到 computeShadowLightOrder 的序号，沿 view-depth
选择三层 CSM，使用 ShadowPass 的安全采样矩形。独立 fog* 矩阵避免 builtin 重名，
矩阵仅上传边界转列主序；loop 仅 explicit LOD0、fragment 单一输出出口。
初版无 froxel/时域降噪，透明后合成尚无体积透射；CPU/GPU探针不替代用户画面验收。

## 2026-10-06 新画面功能：SSR v1

本节记录首版设计。当前镜面分支的 16 次细化上限、半厚度收敛和最终采样点契约见
[SSR 有界细化与端点一致性](docs/ssr-refinement-20261203.md)。

链路：GBuffer/SSAO → Lighting(HDR) → SSRColor(RGBA16F, full) →
DepthHaze → Transparent/2D overlay → Bloom/Exposure → PostProcess/AA/Present。
SSR view32 在 view8 和13之间；slot22、Fg26/27 append-only。
FrameGraph 声明依赖/分配/失效，Blackboard 只在本帧成功 submit 后发布；
失败保留 Lighting，不能采旧 SSR 结果。Forward 不挂载，关闭/零强度无节点/目标/提交。
使用 jittered 投影匹配当前 GBuffer；view-space LH +Z 追踪，天空 coverage 及
finite thickness/self-hit/facing/屏幕边界检查，最多64步与4次二分。
场景矩阵使用 ssrViewMatrix/ssrProjectionMatrix，列主序上传，避免与 Phoskia
内建 viewMatrix/projectionMatrix（全屏 identity view）重名；GPU 回归覆盖平移相机。
追踪循环只用 sampleLod(...,0)，禁止隐式梯度采样造成 D3D 强制展开和巨大程序。
命中以 BRDF LUT/Fresnel/ambientStrength/materialAO/同 Lighting 五 tap SSAO
权重替换已有 IBL specular，不叠加重复能量。IBL 本帧 latch 防止关闭环境后用残留 cube。
材质阶段 return 是输出赋值，新 shader 必须单一出口；不能用 helper 的 early-return 语义。
首版仅不透明 PBR，粗糙度淡出到 IBL；不含 Hi-Z、rough-cone filtering、
独立反射历史、透明或离屏几何。CPU/编译/GPU探针不是用户场景视觉验收。

## 2026-10-05 Phoskia生产稳定性收尾

ShaderProduction装载内置目录复用AYShader validateShaderBuildCoverage：检查显式
name/variant、源码/展开模块/宏/target，不仅数量或runtimeKey集合。包解析/摘要校验
先于覆盖检查，覆盖失败不安装；project额外组合仍由项目显式清单声明。
Test_ShaderProduction反复装卸完整63项目录，测试陈旧句柄失效和零动态编译miss。
Test_PhoskiaGpu迁移immutable包后反复16次install→纹理helper/struct UBO/runtime loop
draw→struct Compute image→RGBA32F回读→资源释放/shutdown，像素容差1e-4，销毁后
program/uniform/buffer/texture计数恢复基线。严格池配置不存在的compiler和空include。
性能JSON的gpuLifecycleRoundTrip包含CPU提交、帧/回读/销毁等待，不等同纯kernel时间。
模块语言/缓存权威集中在[AYShader当前契约](../AYShader/design.md#current-contract)；
以下历史设备/格式记录仅适用于当时版本。最终结果及日志见docs/testing.md。

2026-10-05 Phoskia语言扩展3设备验收：Test_PhoskiaGpu增加带上限runtime int循环。
验证负数/零/超上限、进入时锁定count、修改可见index、同层limit作用域及Compute
readonly计数buffer→image回读；容差保持1e-4，生产Pass仍经Phoskia/BGFX生成。

2026-10-05 Phoskia语言扩展2设备验收：Test_PhoskiaGpu增加flat struct的std140
UBO真实像素、std430 readonly CPU上传→rw整元素与字段写入→RGBA32F image回读。
同名异布局、错payload长度、readonly写权限和别名绑定拒绝。使用隔离后台设备，
不改Renderer生产Pass、不绕过Phoskia。测试定位并促成AYShader拦截BGFX禁止的
CPU初始化compute-write buffer组合；细节及当前语言边界见AYShader/design.md。

## 2026-10-05 — Phoskia语言扩展1设备门禁

Test_PhoskiaGpu新增显式sampler2D转传/隐式与显式LOD、samplerCube读取和vertex显式LOD
经varying回读，使用真实RGBA32F资源及原每通道1e-4容差。无新Pass或绕过Phoskia的提交路径。
D3D11/12整组各24用例/9445断言全过，无skip；新用例271断言。日志out/phoskia-language-1-d3d11/d3d12.log。

## 2026-10-05 — Phoskia 默认生产接入

内部 BuiltinShaderCatalog 汇集实际 Pass 的 63 个源/变体，Lighting 覆盖0..8 shadow slots和hard/PCF，
其余为当前已声明源/实例化变体；新增或改源必须更新清单，启动 coverage 校验拒绝旧 engine 包。
AYProductionShaders 增量依赖 builder（链接实际源）、shaderc 和 include文本
（.sh/.sc/.h/.inc/.glsl/.hlsl）；标准目标默认 staging。
项目代码构建仍走 ay_add_game_executable；独立第三方目标须显式使用 staging helper。

configureShaderPool 先确定活动 backend，再装载 engine/project 并应用严格/开发策略。
包根使用 exe 路径，显式 AY_SHADER_PACKAGE_ROOT 必须存在；非法策略/文件系统异常都报告失败。
Release 和发布 policy 不探测编译器，缺变体不可静默临时编译；开发 Debug 保留 watch 和错误快照。
安装在 bgfx API 线程进行。整体初始化失败由 Renderer shutdown 回收已安装资源，Noop 测试例外保留。
收尾增加ParticleUnlit及Entity rigid fallback，后者与Entity共享实际字节，总清单63项。
标准Editor的build/install显式authoring.policy可覆盖Release默认严格，保持动态预览/DSL编译；
安装作者工具附带shaderc/include-common/include-src，优先exe相对路径。发布游戏只用production.policy，
不携带作者工具。AY_SHADER_RUNTIME_COMPILE显式值最终优先，两种policy同时存在时authoring角色优先。
源码现有遗留 raw 编译统一复用 AYShader，不新增 Pass 绕过 Phoskia。

## 2026-10-04 Phoskia Compute 验证

Test_PhoskiaGpu 真实 dispatch 并回读 compute→graphics、shared/global atomicAdd、
buffer/group barrier 与 RGBA32F image。固定顺序 views 0→1→2；只借用 pool native
资源、不转移所有权。拒绝外池/外线程/过期句柄、不完整或错误类型 binding 与越界 dispatch。
GPU 回读容差保持每通道 1e-4，线程形状不替代上层对元素下标和跨组竞争的证明。

## 2026-10-04 — Phoskia 模块依赖设备闭环

Test_PhoskiaGpu 通过 compileFromFile 使用相对 .phoskia 引用，包含 struct 与 helper。
保持根源码与模块时间戳不变、仅修改函数乘数，回读从 (0.2,0.4,0.6,1) 变为
(0.3,0.6,0.9,1)，source/binary miss 均为 2。没有 raw-SC 替代测试路径。
D3D11/12 完整 9-suite 设备组各 20 cases / 8721 assertions 通过，无 skip；
RGBA32F 每通道 1e-4 不变。日志 out/phoskia-expansion-4-module-d3d11.log / d3d12.log。
模块展开、依赖身份、错误映射与语言预算由 AYShader 管理，不增加 Renderer 的编译实现。

## 2026-10-04 — CPU 变形网格可选线框构建

Renderer::createMesh32 保留五参数 ABI，新增六参数 bool buildWireframe 重载。
RenderResourceManager::uploadMeshInternal 的默认值为 true；既有 create/loadMesh 路径维持线框。
false 跳过 O(triangle) 的特征边提取、去重和线框 index buffer 创建，保留 solid VB/IB 与 bounds。
bindDrawIndexBuffer 在没有线框 buffer 时按现有契约回退 solid。调用仍在提交 owner 线程，
GPU handles 由 Renderer 管理；未引入 dynamic VB、并发提交或借用 CPU payload。
AYAvatar 对每次 CPU 变形上传默认 false，可按 upload 参数显式开启检查。
RenderResourceTests 在 Noop backend 验证默认线框存在、禁用时无 buffer、相同几何数/bounds 及完整销毁。

## 2026-10-27 — 网格上传字节边界

`uploadMeshInternal` 在求局部 bounds 或提取线框前，用 64 位中间值计算顶点、
索引和可选线框索引的最坏上传字节数。任何一项超过 adapter 的 32 位长度上限
都返回无效句柄，不读取由调用者提供的超大数量数据，也不创建部分 GPU 缓冲。
它是单次上传长度校验，不提供全局 GPU 驻留计量或驱动实际显存使用量。
`RenderResourceTests` 用短输入指针及故意超限的计数验证拒绝发生在读取前。

## 2026-10-03 — 编辑器渲染线程迁移：阶段 1 CPU 数据所有权

已实现：`RenderScene` 新增显式 `OwnedCpu` 模式，`RendererSubSystem` 的提取场景默认使用它。
复制发生在 `add()` 内，而不是场景 builder 返回之后；因此 builder 的局部数组也可在返回前
安全捕获。复制完整 `skeletonJointCount`（非零时）而非仅 draw palette，保留 MotionVector
需要的完整骨架；骨骼映射按 `jointCount` 复制。2D 参数、CPU 粒子顶点/索引和排序元数据按值
复制。无指针 draw 不额外分配；有数据 draw 的只读 backing 由 `shared_ptr<const ...>` 持有，
场景复制、移动和源场景 clear 不使其失效。复制赋值使用 copy/swap，避免分配失败发布悬空数据。
可见性过滤使用 OwnedCpu 目标；默认 Borrowed 场景和现有独立宿主的同步契约不变。

尚未实现：独立编辑器提交线程、帧 mailbox、资源租约、完整 UI 资源交接和异步查询结果。
阶段 2 已在 AYUI 提供自包含普通绘制/SVG 快照及 populate/flush 边界；借用纹理和离屏 pass
仍拒绝，见 [UI 帧快照契约](../AYUI/design.md#ui-帧快照与线程边界2026-10-03)。
`ParticleDrawData::gpuStream/submitGpu` 仍是同步借用，`hasBorrowedGpuStreams()` 明确暴露此边界；
此函数返回 false 也不代表 mesh/material handles 被保活。`_scenePacketValid` 只是有效性握手，
不是 Renderer 或 UI backend 的线程安全保证。现有 `DisplayList` 含动态 Widget traversal，不能
直接送往 worker；bgfx 的内部 GPU 线程也不等同于引擎独立 API/Pass 提交线程。

后续实现顺序：

1. UI 完整帧使用自包含值命令，展开动态子树，保留 painter order、字形/路径与资源 lease；
   不让 render worker 调用 `Widget`、ECS 或 `EditorSession`。
2. 单一 executor 负责 bgfx init、资源创建/上传/释放、Pass、UI replay、frame、shutdown。
   resize、子窗口、preview、GPU 粒子 compute/draw 和热重载也必须走同一资源/控制队列。
3. 主线程发布场景+相机+灯光+UI 不可变 packet。最多三个 slot（producer/active/pending），
   可覆盖未启动旧帧；资源/控制命令按序且不可丢。结果包含 requestId 和 scene/window generation，
   stale picking/preview/统计不得回写新场景。已有同步路径保留作为基线，不能用全局锁冒充并行。
4. shutdown 停止接收帧、排空控制命令、join，再销毁 World、Widget、窗口和 backend。
   开启默认并行前覆盖 Edit/Play/Stop、2D/3D/蒙皮/CPU-GPU 粒子、preview、浮动窗口、resize、
   连续 picking 和退出；录帧比较布局、遮挡、轮廓，测量主线程/提交线程与帧积压。

阶段 1 定向证据：`RendererSceneOwnershipTests`（producer scope、复制/移动/clear/扩容、完整
骨架、兼容 overload、GPU 借用边界、可见性过滤和 subsystem 默认模式）。需要重编所有
`RenderScene` ABI 消费者，不能只替换 lib。

2026-10-03 验证：VS 2026 Insider Debug 重编 `AYEditorShell_Demo` 与依赖链；
`AYRenderer_ContractsTests` 117/117、`AYRenderer_GeometryTests` 96/96、
`AYRenderer_SceneMaterialTests` 69/69；`AYEditor_UnitTests` 重跑 353/353。
编辑器全量首次有恢复目录轮转用例失败，定向重跑及全量重跑均通过，未将其宣称为已修复。
computer-use 实际窗口检查了启动、视口选中/Inspector 回填、Play、Pause、Stop、放大/恢复；
这些是现有同步基线的回归，不是独立线程或性能验收。跨线程测试只验证 CPU scene backing。

## 2026-09-23 — 基础画质第四刀：Bloom 金字塔与自动曝光

- Bloom 从单层半分辨率横/纵模糊升级为 1/2 → 1/4 → 1/8 → 1/16 的能量守恒降采样金字塔，再以 tent filter 逐级上采样并与较高分辨率层合并；最终仍发布兼容的 `BloomBlurB`，PostProcess 和外部调用点不需要改写。
- FrameGraph 新增五个金字塔中间资源和 1/8、1/16 extent，完整 Bloom 现在是 Extract + 7 个有序 fullscreen draw。Bloom 关闭时整条分支仍由图存活分析裁剪，目标不会分配，也不会留下 stale producer。
- 自动曝光是独立、默认关闭的 `AutoExposurePass`：从当前 HDR scene 取固定 4×4 对数亮度样本，输出 1×1 RGBA16F 曝光历史，按变亮/变暗速度做帧率无关适应，并在 PostProcess tone-map 前与手动 Exposure 相乘。关闭时不创建历史 FBO、不增加 draw；resize、效果关闭和生命周期重建会使历史安全失效。
- RenderSettings 增加 `Auto Exposure` 开关并持久化；手动 Exposure 保留为曝光补偿。生产 Bloom down/up、AutoExposure 与 PostProcess shader 均通过 Phoskia/shaderc 编译，FrameGraph 完整链、资源契约和编辑器面板均有定向覆盖。
- VS 2026 Insider Debug：`AYRenderer_Test` **5374/5374**，`AYEditor_Shell` **1184/1184**；`AYEditorShell_Demo` 链接通过。选择轮廓仍保持 Post-TAA，下一项画质收尾是对其稳定 mask 做局部覆盖率抗锯齿。

## 2026-09-23 — 基础画质第三刀：IBL v2 split-sum

- 立方体环境资源保留只读 RGBA8 CPU 面数据；资源 id 变化时一次性生成 cosine-weighted diffuse irradiance cube、GGX prefiltered specular mip chain 和 split-sum BRDF LUT。正常帧只采样生成纹理，不运行卷积 Pass，也不增加 FrameGraph 节点。
- Deferred Lighting 与内建 Transparent PBR 共享同一组 IBL 资源：漫反射使用 irradiance，镜面反射按 roughness 选择显式 mip，并用 BRDF LUT 修正 Fresnel/geometry 项。旧 `envCube` ambient 仍作为预计算不可用时的回退，生成失败对同一资源只记录一次，避免逐帧重算卡顿。
- BGFXAdapter 增加 mutable mipmapped cube 创建与 face/mip 更新；AYShader 增加 `texturecube sampleLod` 生产转换。CPU 常色立方体测试固定卷积、mip 和 LUT 输出，Lighting 与 PBR 已通过 Phoskia IR 及 Windows `s_5_0` 生产编译。
- 当前生成纹理使用 RGBA8，预计算发生在环境首次进入 Lighting 的帧；后续可迁移为离线 cook/RGBA16F 以提高 HDR 范围并完全消除首次生成成本。下一刀为 Bloom 多尺度金字塔与自动曝光。

## 2026-09-23 — 基础画质第二刀：Directional CSM 与 Spot 透视阴影

- Shadow atlas 保持八槽兼容布局：先为每盏受支持的投影阴影灯保留一个 base tile，再把剩余槽位分配给第一盏 Directional 的 near/mid cascade；原 scene-fit Directional tile 作为 far fallback。`perLightShadowCount` 与总 projection count 分离，避免旧透明/自定义 receiver 把 cascade 误认成额外光源。
- Directional CSM 使用三段 practical split（lambda=0.65），相机视锥切片用稳定正方形包围，半径量化并将光空间中心对齐到 atlas tile texel。Deferred Lighting 依据相机前向深度选择 near/mid/far；Spot 改用光源位置、外锥角和 range 的真实透视投影。
- Forward、内建透明 PBR 与旧自定义材质继续采每灯 base tile，画面语义不回归，但暂不享受 near/mid cascade 分辨率。Point omni 仍明确不支持。下一阶段为 IBL v2（irradiance、prefiltered specular、BRDF LUT）。
- 私有 `ShadowPass` 新字段改为尾部追加，避免 VS 增量构建混用旧构造代码时移动既有字段偏移；本轮定向重编直接包含该头的 Renderer/Test TU，未清理整个引擎。

## 2026-09-23 — 基础画质第一阶段：TAA velocity dilation 与透明 reactive motion

- MotionVectorPass 继续使用单个全分辨率 RGBA16F 目标，不新增常驻 reactive RT。A 通道的原 `valid + previous-depth footprint` 保留在 `[0,2)`，透明表面追加 `+2` reactive 标志；新出现的透明对象可写 reactive 而保持 velocity 无效，避免误用伪零速度。
- Opaque/Cutout 后按 TransparentPass 相同的稳定远到近顺序重放透明几何；借用 GBuffer depth、关闭 depth write，使不透明前景仍能遮挡透明 motion，而最近可见透明层最终覆盖 velocity。透明重放复用刚体/蒙皮对象历史和材质 albedo/opacity coverage，不为透明路径建立第二套历史缓存。
- TAA 的 3×3 dilation 改为选择“最近且 velocity 有效”的样本， invalid 近邻不再挡住可用运动；velocity、previous depth 与 footprint 始终从同一 texel 读取。当前像素若带 reactive 标志，则使用透明对象 velocity 重投影、跳过不匹配的 opaque depth 层验证，并把 temporal feedback 限制为正常值的 15%，以抑制透明拖影而不完全退化为单帧锯齿。
- Motion debug overlay 将 reactive 像素显示为橙色，B 仍表示解包后的 velocity validity。Phoskia cache key 升级到 Motion v7 / TAA v11 / GBufferDebug v5；D3D11/D3D12 shader 生产编译定向回归通过。

## 2026-09-23 — Selection Outline 稳定化与 R6-6 收口

- 橙色 Selection Outline 不再依赖“jittered 遮罩 + 合成时反向偏移”消除抖动。view 244 以未 jitter 投影、无深度只写 Alpha 稳定轮廓；view 253 以场景同一 jitter 投影和 GBuffer depth 只写 RGB 可见性；view 254 在 Present 后分别按稳定/对齐 UV 读取两个通道并合成。这样固定输出像素上的边界覆盖率不再随 Halton 相位变化，遮挡判定仍与当帧深度一致。selection target 在 texture 或任一 borrowed FBO 失效时整体重建，覆盖 resize/backend generation 边界。
- 后续视觉验收确认稳定轮廓仍有空间锯齿；合成核已从轴向/对角半径不一致的方形 2px 膨胀改为 2.25px 八方向圆形采样。分数像素偏移利用线性采样重建 ring coverage，再以 smoothstep 生成外缘 alpha；采样数保持不变，且仍位于 Present/TAA 之后，不引入 history 抖动。
- RenderDoc 1.46 最终序列得到 24 个彼此独立的 D3D11 capture，覆盖 selection、resize 首帧/稳定帧、camera cut、效果关闭/重开首帧/稳定帧、透明边界静止/小幅移动、10 个 raw resource channel、5 个 TAA diagnostic mode 和双投影阴影 atlas。异步 `TriggerCapture` 请求间隔扩大到五帧，Motion 与 SSAO 不再发生文件名/通道串帧。
- 效果关闭帧中 Motion、SSAO、Haze、Bloom 与 TAA 对应 view 均消失；重开首帧即恢复完整链且未读取 stale target。resize 首帧未混用旧、新尺寸资源；双阴影灯捕获同时出现 view 18/19 和两个 atlas 区域。透明边界最终画面完整，但 `TAA-TRANSPARENCY-01` 仍作为无透明 depth/motion 对应面的已知能力限制保留。
- 新链接的 `AYEditorShell_Demo --renderer d3d12` 连续运行 15 秒未退出，日志记录 renderer type 3 与主链首帧提交。presentation bootstrap 失败路径现会关闭 splash、写入持久日志、显示模态错误并安全 shutdown，不再静默闪退。
- `AYRenderer_Test` 全量 **4698/4698**，`AYEditorShell_Demo` 链接通过。R6-6 完成；完整证据见 [`docs/d3d11-capture-report-2026-09-23.md`](docs/d3d11-capture-report-2026-09-23.md)。

## 2026-09-21 — R6-6 D3D11 基线抓帧（部分门禁通过）

- 使用 RenderDoc 1.46 对 Renderer `dd6599d` / root `9ab3998` 的 `AYEditorShell_Demo --renderer d3d11` 连续捕获 frame 24490、24663、24686。最后一帧窗口为 1536×912、编辑视口为 1083×594、swapchain 为 RGBA8 4×MSAA；捕获可解码并导出结构化 XML，最终缩略图完整。
- GPU 事件顺序为 Shadow atlas clear/caster → Skybox → GBuffer → MotionVector → SSAO → Lighting → DepthHaze → Transparent → selection mask → Bloom extract/H/V → PostProcess → TAA → Present → selection composite/editor overlay/UI。主链未发现 producer/consumer 倒序。
- 实际格式与契约一致：四 MRT 为 RGBA8、RGBA8、RGBA16F、RGBA8，Depth 为 R24G8 typeless/D24S8；Motion RGBA16F、SSAO RGBA8、Lighting/Haze/Bloom RGBA16F、FinalLdr RGBA8、TAA history RGBA16F。
- 三帧直接证明 TAA 双 history 正确 ping-pong：24490 写 3632/读 3636，24663 写 3636/读 3632，24686 写 3632/读 3636；Present 每帧采样刚写完的 history target，没有 history 自读自写。
- 本次只关闭正常主链的顺序、格式、绑定和静态 TAA ping-pong。resize、camera cut、效果关闭/重开、diagnostic channel、raw texture 像素内容和多灯 Shadow 仍需后续 capture，R6-6 总门禁保持开放。证据与逐 Pass 表见 [`docs/d3d11-capture-report-2026-09-21.md`](docs/d3d11-capture-report-2026-09-21.md)。
- bgfx 会把 RenderDoc 热键覆盖为 F11、关闭 in-app overlay，并把输出模板覆盖为工作目录下 `temp/bgfx`；F12 无响应是既定集成行为，不是注入失败。

## 2026-09-21 — R6-6 第二刀：延迟纹理调试入口

- 复用现有 view 250 的 `GBufferDebugPass`，保留 0–5 的 GBuffer 通道数值并 append-only 增加 6 MotionVectors、7 SSAO Occlusion、8 TAA History、9 Shadow Atlas；公开 byte channel API 不变，旧宿主不会发生枚举重排。
- 新通道只绑定一个由 CPU 按当前选择解析的 `auxiliary` 纹理，不为四类诊断长期占用四个 sampler；默认关闭时不提交 draw、不创建 RT，也不改变 Deferred 主链和 Present 顺序。
- MotionVector 与 SSAO 必须来自资源黑板的当帧已产出项；TAA History 必须具有有效 persistent content；Shadow Atlas 必须由 ShadowPass 明确报告可采样。缺少所选资源时 fail-close，不显示旧帧或任意 fallback 内容。
- Motion 以 RG 映射有符号速度、B 显示有效性；SSAO 和 Shadow Atlas 使用灰度；TAA History 显示当前 history-read 颜色。TAA resolve/rejection/weight/clipping/reprojected-history 继续由既有 view 245 diagnostics 提供，避免重复实现第二套 resolve 调试。
- Phoskia cache key 升至 `gbufferdebug_v4_r6_diagnostic_textures`；定向测试 58/58、全量 4694/4694，包含 Windows D3D11 `s_5_0` 生产编译，`AYEditorShell_Demo` 链接通过。Noop 的合法空后处理图保持 declared/live 0/0。真正的 D3D11 帧捕获仍按 [`docs/d3d11-capture-checklist.md`](docs/d3d11-capture-checklist.md) 执行，当前代码与单测不替代画面验收。

## 2026-09-21 — R6-6 第一刀：运行时架构诊断

- 公开 `RenderFrameStats` 以 append-only 方式增加 `graph` 与 `resources` 两组 backend-neutral 摘要；不暴露 bgfx handle 或内部 FrameGraph 类型。现有每 Pass CPU/GPU 时间、draw count 和既有字段顺序保持不变。
- FrameGraph 每帧报告 compile 成败/错误数、declared/live pass、logical resource、当前与进程内峰值 transient target，以及 retained/idle/released target。峰值由 `DebugOverlay::resetStats()` 显式归零，便于一段 capture 会话单独测量。
- 资源黑板每帧报告 declared、available、content-valid、当帧 produced、invalid 与 persistent-history 数量；统计在所有 Pass 和 TAA `finishFrame()` 完成后采样，因此反映最终生产状态，不参与渲染门禁。
- 现有 bgfx debug text overlay 增加 `FG` 与 `BB` 两行，compile failure 使用错误色显示。关闭 overlay 时仍可通过 `Renderer::getFrameStats()` 获取同一摘要，不增加 draw call 或 GPU target。
- 定向测试覆盖黑板计数、峰值保持/重置和 Renderer 实际填充；全量 `AYRenderer_Test` 4677/4677，`AYEditorShell_Demo` 链接通过。
- 下一刀补齐 MotionVector/SSAO/Shadow atlas 独立调试视图并整理 D3D11 capture 清单；本刀没有把单元测试或截图等同于真实 GPU capture 验收。

## 2026-09-21 — R6-4 资源黑板第三刀（logical output 迁移完成）

- LightingColor 与 SkyboxColor 作为 pass-owned `External` 输出发布，带尺寸与 generation。SceneColor routing、Transparent 与 Lighting backdrop 的生产路径不再用具体 Pass 的 `producedThisFrame()` 判断纹理新鲜度。
- BloomExtract 发布 `BloomBright`，BloomBlur 从黑板读取 bright 并发布 `BloomBlurA/B`，PostProcess 从黑板读取最终 blur texture。成功 submit 后同时设置 FrameGraph production latch，使图状态和执行状态不再分裂。
- SkyboxPass 指针仍用于 cube texture 资源 ID，LightingPass 指针仍用于 transparent ambient strength，ShadowPass 指针仍承载 atlas/矩阵/bias 元数据。这些不是可由单一 logical texture 表达的生产者输出，本刀不强行塞入黑板。
- `bloomExtractPass/bloomBlurPass/ssaoPass/depthHazePass` 等旧中部字段不删除，以保护旧 `PassExecContext` brace initializer 映射；生产路径在黑板存在时严格 fail-close，不会悄悄回退到旧 latch。
- 新增场景颜色/Bloom 跨帧失效和 lifecycle invalidation 测试；全量 `AYRenderer_Test` 4663/4663 通过。R6-4 完成，下一阶段是 R6-6 诊断与 D3D11 capture 门禁。

## 2026-09-21 — R6-4 资源黑板第二刀

- 黑板扩展到 GBuffer 五附件、SSAO occlusion 和 DepthHaze color。GBuffer 使用原子资源视图：任一附件未在当帧产出，或 FBO、尺寸、generation 不一致，整组就 fail-close，防止 resize/重建边界混用附件。
- GBufferPass 在成功完成 MRT clear/draw 后发布五附件；SSAOPass 与 DepthHazePass 在成功 submit 后发布 FrameGraph-owned `Transient` 输出，并补齐 FrameGraph 的 current-frame production latch。
- Lighting、MotionVector、TAA、SSAO、DepthHaze、Transparent、SceneColor routing 和 GBufferDebug 的生产路径已优先使用黑板。旧 `gbufferPass/ssaoPass/depthHazePass` 字段暂不从 `PassExecContext` 中删除：它们位于聚合中部，直接删除会改变大量旧 brace initializer 的字段映射；空黑板下仅作直接单测兼容。
- pipeline rebuild、resize 和 backend reset 会失效所有已登记当帧输出；每帧边界自动清除 External/Transient 的内容有效性。新增原子组、混合 generation 拒绝与 transient 跨帧失效测试，全量 4638/4638 通过。
- GPU 句柄所有权仍未迁移：GBufferPass 继续拥有 MRT，FrameGraph 继续拥有 SSAO/Haze target。下一刀候选是 Lighting/Skybox/Bloom logical output；Shadow 的 atlas 和光源矩阵元数据单独处理。

## 2026-09-21 — R6-4 资源黑板第一刀

- 新增 renderer 内部 `RenderResourceBlackboard`，首批覆盖 MotionVector 与 TAA read/write history。黑板为每个资源记录 borrowed framebuffer/texture、尺寸、generation、`External/Transient/PersistentHistory` lifetime、当帧产出状态与内容有效性。
- TAA 生产路径通过黑板读取 history 和 motion，FrameGraph plan 的对应 imported handle 也改由黑板解析。`PassExecContext` 尾部增加可空黑板指针，保留直接 Pass 单测的兼容路径，避免再次引入聚合初始化 ABI 风险。
- resize、camera cut、pipeline rebuild、backend reset、feature disable、资源重建、prepare/producer failure 和 shutdown 均使用显式失效原因；MotionVector 的当帧内容不再跨帧沿用，TAA history 则保留到显式失效。
- 本刀不迁移 GPU 句柄所有权：MotionVectorPass/TAAPass 仍负责创建和销毁，黑板只是状态与诊断的单一入口。后续再扩展 GBuffer/SSAO/DepthHaze 等 logical output，不把对象骨骼历史缓存强行并入。
- 新增黑板生命期/失效原因单测，并覆盖 TAA resolve 失败后以 `ProducerFailure` 联动失效。

## 2026-09-21 — TAA 诊断层纹与透明边缘异常观察（开放风险，暂缓处理）

**跟踪项：TAA-TRANSPARENCY-01。状态：基础 motion/reactive 修复已落地，多层透明与折射仍开放。** 本节保留 2026-09-21 的视觉观察；2026-09-23 已增加可见透明几何的 velocity、reactive 标志和低反馈路径，但这不等同于拥有逐层透明深度或折射专用时域解法。

### 用户观察与复查入口

- 场景包含透明立方体、不透明地面和天空盒。开启 TAA，在 RenderSettings 的 TAA Diagnostics 中检查 Clipping difference，并与相同场景/机位的 Final image 对照。
- **静止时 Clipping difference 全黑**；此前“静止全白”的描述已由用户纠正，不作为问题事实。
- 移动相机时物体稍微变亮、出现轮廓，以及部分较明显的层纹；大幅移动时部分区域更亮。
- 透明立方体边缘出现明显的白色不规则边框，边框在后方地面处呈现被裁断的观感。这里只记录**诊断画面的视觉关系**，尚未确认实际透明几何存在遮挡错误。
- 用户确认 **Final image 干净**；此前 History 调试画面仍有交替闪烁，但最终画面闪烁已几乎不可见。不得把两种诊断现象直接等同于最终画面仍有突变。
- 本条来自用户视觉反馈与代码核对，尚未取得对应机位的逐帧 GPU 捕获、数值读回和精确复现场景；本次观察的后端、窗口尺寸、透明材质参数及移动幅度未单独记录，后续复查须补齐。

### 已知实现事实与尚待验证的解释

- Clipping difference 输出 `clamp(length(historyBeforeClip - historyAfterClip) * 8, 0, 1)`，比较发生在 YCoCg 空间。亮色表示较强裁剪，不是错误标记；黑色既可能是无需裁剪，也可能是历史无效而跳过计算，必须结合 History rejection / History weight 判断。
- 当前颜色在 TAA 前已经合成透明物体，Transparent 的表面绘制仍只读不透明深度且不写深度；MotionVectorPass 现会按相同排序重放可见透明几何，并在 A 通道携带 reactive 标志。TAA 对该像素使用透明对象 velocity、跳过不匹配的 opaque depth 层验证并降低反馈。代码入口见 [TransparentPass](src/detail/TransparentPass.cpp)、[MotionVectorPass](src/detail/MotionVectorPass.cpp)、[TAAPass](src/detail/TAAPass.cpp)。
- 因此，“透明颜色完全只能沿用后方地面的运动”已被基础版修复；仍存在的对应局限是单个 motion texel 只描述最终可见透明层、没有透明自身深度，也没有覆盖折射后背景或多层透明。它们仍可能在复杂透明边界放大裁剪差异，但不再作为普通单层透明的默认解释。
- 普通物体的层纹另行保留待查，不能直接归因于透明、深度精度或阴影 bias；此前通过 shadow bias 消除的自阴影层纹，不足以证明本条层纹来自同一原因。
- 现有不透明/Cutout 与透明基础 motion/reactive 的 shader/契约回归通过；仍未覆盖真实 GPU 下的多层透明深度/运动一致性。未来折射、透明层相对运动、背景对比度或历史反馈策略变化，可能暴露拖影、边缘缺口或闪烁；这些是风险，不是当前已观察到的 Final image 缺陷。

### 后续重启条件与关闭标准

- 当 Final image 出现上述伪影，或开始扩展透明运动、折射、多层透明及其他时域效果时，重新打开专项查证；不因本条记录立即扩展架构。
- 在同机位配对捕获 Final、Clipping difference、History rejection/weight、Motion、当前/历史颜色及 GBuffer depth/coverage；覆盖静止收敛、小幅与大幅相机移动、透明物体独立运动、地面/天空交界，并对照隐藏透明物体及改变透明度的结果。记录每帧实际诊断模式、输入、有效历史贡献和裁剪前后数值，区分输出显示问题、颜色差异与表面匹配问题。
- 保留一个包含真实透明合成的最小回归场景，在 D3D11/D3D12 验证。关闭本条须有可复现的原因解释、必要修复/明确适用边界和最终画面验收；**不以“所有诊断图必须全黑”为标准，也不以降低显示倍率、放宽裁剪/拒绝阈值或仅凭 Final 暂时干净掩盖未解释的风险。**

## 2026-09-21 — 架构审核已暴露问题修复（不扩展架构）

- **可选依赖顺序**：契约校验预扫描挂载输出；可选生产者可以缺席，但已挂载时必须先于消费者执行。错误使用 `optional-producer-after-consumer` 定位资源，保持拒绝错误描述且不拆除原管线。覆盖 Present→FXAA、ColorGrading→SMAA、Lighting→SSAO/Skybox、TAA→Motion 的倒序组合，以及缺席/正确排序的合法配置。
- **Skybox 本帧产出**：与 GBuffer/SSAO 一致，帧头、execute 入口及销毁清除 production latch，仅成功 submit 后置位。Lighting 同时检查 enabled、本帧产出和有效附件；失败时绑定已验证的 RGBA8 fallback 并上传零 skyMix，不再假定未绑定 sampler 为黑色，也不复用旧天空。新增 `AYRenderer_SkyOutputGpu`，实际 Skybox→空场景 GBuffer→Lighting 验证有效、禁用、恢复、inactive source、丢失纹理和销毁；D3D11/D3D12 各 **50/50**。
- **GPU 统计**：先复制 CPU pass counters，再合并最新完成 GPU 帧的计时，避免整体赋值覆盖 GPU 数值；纠正 Present/FXAA/Motion/TAA/ColorGrading/SMAA、阴影 atlas、透明选中绘制和 EditorOverlay 的 View 归属。CPU 当前提交和 GPU 最近完成帧仍不是同一时间点，保留 `gpuFrameNumber` 区分。本轮不实现完整历史帧统计关联。
- **Phoskia**：通用左结合修复落在 AYShader；TAA/Motion 先前的显式括号与分步表达式保留。编译缓存 schema 升至 `aybgfx-v4-left-associative`。真实 GBuffer 验证另暴露 raw-SC 编译入口先默认构造 driver 的异常问题，已在 AYShader 修正为保护内按资源池路径直接构造；没有新增绕开 Phoskia 的生产 shader。
- **验证**：VS 2026 Insider x64 Debug 构建 Renderer/Shader/Editor Demo。Renderer 常规 **4556/4556**，Shader **1466/1466**。D3D11/D3D12 独立 GPU 各 **6255/6255**：Sky 50、TAA 固定网格 178、有效支持权重 682、Motion 772、常驻历史 163、拒绝联合查证 1004、边缘递归 3406。GPU suite 必须独立进程设置 `AY_TAA_GPU_TEST=d3d11` 或 `d3d12` 后执行同名 suite；常规 Noop 总数不算 GPU 验证。
- **用户视觉反馈**：History 调试画面仍在两幅画面间交替闪烁，但最终画面已几乎不可见闪烁。这是此前 TAA 修复的用户反馈，不能表述为调试闪烁完全消除，也不能当作本轮架构问题修复的视觉验收。
- **后续收口**：本节当时延后的 FrameGraph 执行门禁、统一 Pass 结果状态、共享 DrawList 与闲置 RT 回收，已由下节的架构审核 5/6/7 完成；自动 alias 和完整资源黑板仍未实现。

## 2026-09-21 — 架构审核 5/6/7 收口

- 编译后的 FrameGraph liveness 已成为带 slot Pass 的实际 dispatch 门禁；TAA 图依赖补齐 GBuffer、MotionVector 和双 history。它仍保留既有 Pass 注册顺序，不等同于自动调度器。
- FrameGraph owned target 连续 120 帧 inactive 后释放 pool lease，避免关闭效果后永久保留 RT；再次启用时按正常路径重新申请。
- `FrameDrawLists` 每帧单次扫描并生成 opaque、GBuffer、transparent、WorldLit2D、Overlay2D、shadow caster/bounds 与 selection outline 列表。GBuffer、MotionVector、ForwardOpaque、Forward2DOpaque、Transparent、Shadow 均已迁移；透明与 Overlay 保持稳定排序，仍逐对象 submit。
- `RenderPipeline` 内部执行结果明确区分提交成功、正常零绘制、禁用、图裁剪和失败，消除 `execute()==0` 的语义混叠；公开 ABI 未增加字段。
- 本刀不启用 frustum cull：蒙皮、透明描边和阴影参与者需要先有统一可靠 bounds；也未实现 instancing、自动 RT alias 或 R6-4 资源黑板。
- VS 2026 Insider x64 Debug 完整重编后，`AYRenderer_Test` 全量 **4603/4603**；共享 DrawList、Pass outcome、FrameGraph retention/liveness 与阴影矩阵均有定向覆盖。真实 D3D11 画面和 CPU/GPU capture 仍归 R6-6，不以 Noop 单测替代视觉验收。

## 2026-09-21 — TAA v10：按有效历史贡献连续降权

- 已修复前一轮查证的极小历史 tap 放大：四 tap 深度筛选后的权重和保留为 `historyConfidence=clamp(historyWeight,0,1)`，最终历史反馈乘以该可信度。RGB 仍归一化重建颜色，但不再把归一化误当作完整可信度。保留原 `0.00001` 数值安全门限，不引入实验性的 0.5 硬拒绝阈值，不修改深度容差、jitter、静态/运动基础反馈或颜色裁剪。
- 新增 `AYRenderer_TAASupportGpu`：RGBA32F 与生产 RGBA16F 两档，正负亚像素移动、极小剩余贡献、0.5 两侧连续性、完整有效历史下的 2.25px 移动，以及全部深度不匹配的遮挡回退。实际 GPU 像素验证反馈为 `baseFeedback * survivingSupport`；D3D11/D3D12 各 **682/682**。
- `AYRenderer_TAARejectionGpu` 默认改为 127×127，并把已知错误断言改为生产版不再出现 >0.05 的拒绝跳变。保留仅测试的 `AY_TAA_PROBE_LEGACY_FEEDBACK=1` 对照，移除历史可信度乘项即可重新复现旧错误，不保留 0.5 实验逻辑。
- D3D11/D3D12 默认联合查证各 **1004/1004**；实体背景近景立方体的拒绝步长由 **0.425537 降至 0.0273438**，六组场景均无 >0.05 的拒绝跳变。D3D11 另复核 32×32、128×128，均没有明显拒绝跳变；不是专门对奇数尺寸打补丁。
- VS 2026 Insider x64 Debug 构建 Renderer 与 Editor Demo；Renderer 全量 **4486/4486**。两后端原边缘、固定网格、常驻 history、Motion GPU 分别为 **3406/3406、178/178、163/163、772/772**。Shader 继续走 Phoskia，缓存键升级 `taa_phoskia_supported_history_v10`，不复用旧二进制；无新增纹理、draw、采样或公开 ABI，仅增加可信度 clamp/乘法。
- 按用户授权关闭当前验证进程并更新安装包，用户资源/配置保留。真实 Editor 原机位仍由用户视觉验收；测试不宣称所有亚像素波动消失，也不覆盖透明多层运动、全部材质或宿主提交情况。完整原因与复现命令见 [查证记录](docs/taa-history-rejection-investigation.md)。

## 2026-09-21 — TAA 突变查证：极小历史 tap 被放大（尚未修复生产代码）

- 新增仅测试的生产 GBuffer/D24 → 借用深度 Motion → Resolve 联合查证。32×32 未复现明显突变；127×127 和 128×128 均复现，不能归因为“只有奇数分辨率有问题”。所测几何没有 Motion 漏写。
- 已捕获机制：深度筛选后仅剩约 `0.0000152` 的邻居权重，超过 `0.00001` 有效门限；RGB 归一化把它升为完整历史，feedback 仍为 0.92。前景颜色由此扩散到轮廓外，下一相位表面标签变化又拒绝历史，形成点状跳变。不是单纯“拒绝太严格”，不应继续统一放宽深度容差。
- 测试副本仅把有效 support 门限提高到 0.5 作因果对照：127×127 近景立方体/实体背景的拒绝步长在 D3D11/D3D12 均由 **0.425537 降至 0.0273438**；六组场景均无 >0.05 的拒绝跳变，正常积累波动保留。0.5 是实验值，**不是最终方案**。
- 完整证据、运行方法、测试覆盖边界及后续修复约束见 [TAA history rejection investigation](docs/taa-history-rejection-investigation.md)。本轮不改生产算法、缓存键、编辑器配置或安装包，尚须后续修复与用户同机位验收。

## 2026-09-21 — TAA v9 / Motion Vector v6：近景斜面历史深度误拒绝

- 用户确认 Motion/Clipping 静帧已稳定，但 History weight 的间断黑边对应 Final image 中实际可见的点状凸起和闪烁，近景更明显。本轮不将它归为纯诊断现象；不调整 jitter、反馈权重、颜色裁剪或阴影 bias。
- **可复现的缺陷**：3×3 最近表面选择随 jitter 相位取到同一斜面的不同位置；上一帧存储的深度与当前点的 previous-depth 有合理差异，固定 0.0025 阈值却反复拒绝历史。新增 GPU 斜面控制组（每像素 NDC 深度梯度 0.01）在关闭 footprint 补偿时拒绝 **323/640**，最后八帧红通道最大峰峰值 **0.749512**；启用后为 **4/640、0.103027**，与恒定深度控制组一致。此结果是合成输入的生产 Resolve 验证，不等同于已证明用户场景的全部剩余闪烁消失。
- Motion Vector RGBA16F 的 RG/B 语义不变；A 从 0/1 扩展为无效 0、有效 `1 + min(fwidth(previousNdcDepth), 1)`。导数在实际光栅化的同一图元上求得，位于分支及 cutout discard 之前，不从跨前后景的深度纹理估计坡度。TAA 以 `baseTolerance + 2 * footprint` 比较历史 tap；平坦表面维持原阈值。footprint ≥ 0.05 或 previous-depth 不在 [0,1] 时保守拒绝，避免近裁剪异常导数放宽到整个深度范围。它仍是有限容差的启发式，而不是表面身份匹配；非常接近的不同表面仍有混入历史的可能。
- history alpha 改存选中位置的真实 raster depth，避免从 RGBA16F world position 重建深度引入量化差异。两张 history 明确使用 point sampler；RGB 仍由 shader 对四个深度筛选后的 tap 手动双线性重建，不允许 alpha 在硬件过滤时混合天空和几何。保留原有 world-position 绑定和正 W 检查，不扩展公开 ABI、纹理格式或 RT 数量。
- 两个 Motion shader 缓存键同时升级 v6，TAA 升级 v9，全部继续经 Phoskia 编译；不改其全局解析语义。成本为 Motion 片元的深度导数及少量 ALU，没有新增全屏 pass 或纹理采样。
- **验证**：VS 2026 Insider x64 Debug 构建 Renderer 测试与 Editor Demo；Renderer 全量 **4484/4484**。独立 D3D11/D3D12：生产 Motion 光栅化各 **772/772**（增加斜面深度和 footprint 检查）；TAA 递归边缘各 **3406/3406**；GPU 常驻双缓冲各 **163/163**；原固定网格 Resolve 各 **178/178**。斜面用例还检查 0.03 的遮挡深度差、clip-range 外历史、极端 footprint、缺失 motion 的拒绝，以及 history alpha 的 raster-depth 来源。
- **验收边界**：Motion producer 的真实光栅化与 Resolve 的合成斜面测试分别覆盖，两者不是完整 Editor 场景端到端测试；常驻 history 回归也不替代真实宿主提交验收。短序列对照仍有约 0.103 的边缘覆盖波动，未宣称零闪烁。验证包同步更新，最终须在用户原近景机位检查 Final image、静止 History weight 及移动后的拖影/轮廓稳定性。

## 2026-09-21 — Motion Vector v5：去除假运动与 GPU 常驻历史验证

- 验证结果：VS 2026 Insider x64 Debug 构建；Renderer 全量 **4481/4481**、MotionVector 专项 **57/57**；旧 TAA GPU 固定网格/递归边缘测试在 D3D11/D3D12 仍分别为 **178/178**、**2604/2604**。Editor 验证程序已重新链接，生产缓存键 v5 强制重新编译修正后的运动 shader。
- 用户进一步确认静止画面呈固定 A/B 交替；另已通过阴影 bias 消除表面层纹，因此阴影自遮挡与剩余 temporal 闪烁分开记录。本轮不改 shadow bias、TAA jitter、历史权重、裁剪阈值或输出顺序。
- **已复现的错误**：Opaque/Cutout Motion Vector 均使用 `currentUv - previousUv - currentJitter + previousJitter`；Phoskia 的同级算术右结合将它解析成 `currentUv - (previousUv - (currentJitter + previousJitter))`。静止几何因而残留约 `2 * currentJitter` 的假运动。v8 的灰度/彩色 Resolve 测试上传理想零 velocity，无法覆盖生产运动着色器；这是上一轮的验证缺口。
- 两个变体均先分别计算 `unjitteredCurrentUv = currentUv - currentJitter`、`unjitteredPreviousUv = previousUv - previousJitter`，再相减。仍经 Phoskia 生成，缓存键同时升级 v5，不复用旧错误着色器。本轮局部明确表达式语义，**没有全局修复 Phoskia Parser 的结合性错误**，编译器修复仍应独立审计其他既有 shader 的行为变化。
- 新增 `AYRenderer_MotionVectorGpu`：隐藏测试窗口、实际生产 Opaque/Cutout shader 和真实三角形光栅化；透视/正交 × 刚体/骨骼 × 8 个 Halton 相位，分别检查静止零运动及 2px 的刚体/骨骼位移，同时验证上一帧深度和 valid。旧公式 D3D11 **128 个检查失败**，两种材质的静止/移动最大误差均为 **0.4375px**；修复后 D3D11/D3D12 均约 **0.000002861px**，各 **388/388** 通过。运动读回 RT 用 RGBA32F 隔离公式误差，不冒充真实 GBuffer 借用深度及完整场景提交验收。
- 新增 `AYRenderer_TAAResidentGpu`：两张 RGBA16F history 在 GPU 上逐帧交换，40 帧连续提交，每帧仅 blit 到独立捕获纹理，全部提交结束后才读回；历史从不读回 CPU 再上传，不插入逐帧读回等待。bootstrap 灰色 + 固定棋盘格邻域在黑像素应满足 `(191/255) * 0.92^N`，能检查读到 t-2、奇偶历史分裂、目标复用错误及意外重置。D3D11/D3D12 各 **163/163**，最大递推误差 **0.00124061**，低于 RGBA8 输入/RGBA16F 累积门限 0.004。
- 两项 GPU 验证均须独立进程设置 `AY_TAA_GPU_TEST=d3d11` 或 `d3d12` 后指定 suite；常规全量明确跳过。常驻历史测试使用生产 Resolve shader 和实际双缓冲，但不经过 Editor/TAAPass 的整条宿主提交，因此不能单凭通过就宣布用户所见的 A/B 闪烁已全部消失。最后仍需用户在同机位、静止、未选中状态验收 Final image 与 Motion 视图。

## 2026-09-21 — TAA v8：静止彩色轮廓闪烁、递归 GPU 回归与诊断

- 验证结果：VS 2026 Insider x64 Debug 构建；Renderer 全量 **4474/4474**、TAA 专项 **203/203**、Editor Shell **1180/1180**；独立 D3D11/D3D12 固定网格 GPU 读回各 **178/178**，新增递归彩色/硬边/运动/诊断 GPU 用例各 **2604/2604**。可执行程序与内置 UI 同步打包，视觉验收仍交由用户。
- 用户确认「相机静止且未选中仍闪烁」，因此本轮针对场景 Resolve，不归因于选中描边，也不以降低 jitter 或增大历史权重掩盖问题。静态/运动权重仍为 0.92/0.65，jitter spread 仍为 0.5。
- **确定的颜色错误**：实际 Phoskia 输出把 `resolved.x - resolved.y - resolved.z` 生成为 `resolved.x - (resolved.y - resolved.z)`，破坏 YCoCg→RGB 的蓝通道。灰度的 Co/Cg 为零，上一轮灰度用例无法发现。本轮显式写成 `(Y-Co)-Cg`，R 同样明确括号；增加生成源码括号断言和饱和彩色递归 GPU 保真检查。没有手写旁路 `.sc`。Phoskia 通用二元运算结合性问题仍需 AYShader 独立审计，本轮不全局改变语言解析语义。
- **统一 temporal surface**：在非 Reverse-Z 的 3×3 point depth 邻域选择最近表面，并从同一 UV 读取 coverage、world position、velocity/previous-depth/validity；同深度保持中心优先。不将前后景运动向量平均。新增 `sceneDepth` 绑定和必需的 GBufferDepth/GBufferSurface 契约；缺失输入继续 fail-close。
- **分离重建与裁剪**：输出颜色仍在固定网格用 `outputUV + currentJitterUV` 重建；裁剪盒改为原始 texel-center 的 3×3 YCoCg 范围，避免双线性过滤范围随相位缩小而截断细线历史。反应性降权依据历史超出裁剪盒的量，不再把盒内的正常覆盖率/色度变化当作突然变化。遮挡深度拒绝、缺失 velocity 拒绝和无历史回退保留。
- **验证方法**：新增独立 `AYRenderer_TAAEdgeGpu`，32×32 的竖边、约 22.5° 斜边、0.8px 细线，运行 96 帧；上一帧 GPU Resolve 输出作为下一帧历史，统计最后 32 帧中央区域 RGB 最大峰峰值。使用 RGBA8 当前颜色/coverage 和 RGBA16F 历史/运动输入；depth 由合成表面上传为浮点纹理，不是假装已覆盖真实 D24/几何光栅化。v7 D3D11 基线依次 **0.9375 / 0.91748 / 0.995605**，v8 D3D11/D3D12 均约 **0.04150 / 0.07422 / 0.08105**，门限 0.10。并检查红蓝覆盖的能量守恒、纯 RGB/混合色连续保真、8px 平移、遮挡消失、重置和全部诊断输出。
- **RenderSettings → TAA Diagnostics**：0 Final image；1 History rejection（红拒绝/绿接受）；2 History weight（灰度实际历史权重）；3 Clipping difference（YCoCg 裁剪距离×8）；4 Motion (pixels)（RG=xy/16+0.5，静止灰）；5 Reprojected history（深度筛选后、裁剪前颜色）。仅会话状态，不写入用户偏好；禁用 TAA 时不绘制。诊断模式不改变正常历史，独立的 view 245 在 Present 后、GBufferDebug/选择框/Gizmo/UI 前覆盖视口；同帧重绑全部输入和 uniform，不能依赖 submit 已丢弃的状态。切回 Final image 不必重置历史，重复设置相同 TAA enable 状态也不再重置。
- **成本与边界**：正常 Resolve 新增 9 次点深度读取和 1 次原始中心颜色读取，无新增历史 RT；调试开启才额外执行一次 Resolve 绘制，默认零额外调试 draw/RT（同一 shader 内保留诊断 uniform 分支）。静态契约同时修正 TaaColor 为 RGBA16F，并标明可选诊断 side effect。当前仍是 LDR TAA；没有声称消除所有亚像素波动、实现天空旋转重投影或透明/WorldLit2D 多层运动。2026-09-23 已补基础透明 velocity/reactive 与有效速度 dilation，WorldLit2D、多层透明和折射仍未覆盖。编辑器真实画面与真实 MotionVector 几何光栅化仍需视觉验收，合成 GPU 测试不能代替。
- 诊断的晚读目前依赖 FrameGraph 已有的 never-share RT 策略及 GBuffer/历史的整帧存活。将来启用瞬态 alias 前，必须把诊断 draw 的晚读范围纳入图的资源生命周期；不能仅按普通 TAA Resolve 的 view 5 作为 FinalLdr 的最后使用点。

## 2026-09-21 — TAA 固定输出网格与历史表面验证修正

- v7 明确区分原始 jitter 输入与固定输出/history 网格：当前颜色及几何输入在 `outputUv + currentJitterUv` 查询，历史在 `outputUv - unjitteredVelocity` 查询；3×3 YCoCg 邻域限制不再被当作当前颜色重建。当前重建以双线性为基线，后续锐利滤波另行验收。
- MotionVector v4 使用 `RGBA16F`：RG 为不含投影 jitter 的 Current−Previous UV，B 为上一帧同一刚体/骨骼表面的 NDC 深度，A 为历史有效标记。清屏、缺失身份、新对象和未覆盖的 draw 均无效，不再把缺失数据解释成静止。代价是速度目标从 4 增至 8 bytes/pixel；仅时间消费者启用时分配。
- 深度仍存放在 history alpha（天空为 −1），但按四个 texel 中心分别验证，再仅对有效 RGB tap 做双线性加权与归一化。禁止先把天空标记和几何深度插值后再比较；动态深度来自 MotionVector 的上一帧变形表面，不再以当前世界位置代替。
- 相机移动时保留 jitter，失效历史返回固定网格重建后的当前颜色；天空在相机运动时仍拒绝历史，尚未实现天空旋转重投影。准备阶段检查 GBuffer/Lighting/PostProcess/Present 均启用，帧末将失败的 TAA 与 Motion 历史成对失效，防止颜色和运动错帧。
- WorldLit2D 及其他未覆盖对象的完整运动重放尚未实现。WorldLit2D 几何缺少有效 velocity 时保守拒绝历史；不再使用对动态对象不可靠的 world-position 相机运动回退。2026-09-23 已补普通透明几何的基础 motion/reactive；透明叠加、折射和 SceneOverlay 的多层运动仍是独立后续工作。
- 新增可选 `AYRenderer_TAAGpu`：在独立进程设置 `AY_TAA_GPU_TEST=d3d11` 或 `d3d12`，创建隐藏测试窗口，实际编译生产 Phoskia Resolve 并读回 GPU 像素。覆盖 8 相位固定网格、动态前后深度、缺失 velocity、天空混合 tap、遮挡拒绝、无历史及越界。普通全量测试明确跳过该硬件用例，不能用普通测试数替代 GPU 验收。
- 本轮不迁移 HDR/Tonemap 顺序、不增加 Catmull–Rom、variance clipping 或速度膨胀；当前仍为 LDR TAA。Shader 缓存键升级，旧 v6/v3 二进制不复用。
- 验收边界：上述合成输入 GPU 测试不替代编辑器整场景视觉、真实几何 MotionVector 光栅化和右键 WASD 回归；编辑器移动闪退不能由 Shader 单测通过宣称已解决。
- 本轮结果：VS 2026 Insider x64 Debug 构建；TAA 190/190、MotionVector 50/50、Renderer 全量 4458/4458；独立 D3D11 与 D3D12 GPU Resolve 读回各 158/158。GPU 用例不依赖编辑器前台操作，不改变用户场景或配置。

> **2026-09-09 — WorldLit2D 第四刀（Shadow caster）**：ShadowCaster
> 不再粗暴跳过所有 `DrawPayload2D`；SceneOverlay 仍完全排除，
> WorldLit Sprite/Tilemap 则使用 alpha-mask caster 写入现有多光源
> shadow atlas。遮罩阶段与 GBuffer 共享 source rect、flip、tint alpha、
> baked-atlas UV 及 Nearest/Linear/4-tap/9-tap 采样语义，避免投出整张
> 卡片或错误图块。GPU mesh 上传时同步保留真实 bind-pose 局部
> bounds，Shadow 场景拟合不再假设所有网格都是单位立方体；
> Overlay 和 `ShadowFlags::None` 也不再污染光源视锥。

> **2026-09-09 — WorldLit2D 第三刀（Perspective visibility）**：Renderer
> 新增只读的未抖动主相机矩阵快照；未设置相机时返回无效，调用侧必须
> fail-open，不能把 identity 当视锥。`RendererSubSystem` 在初始化、FreeCam
> 更新、清除 override、视口比例变化及提交前同步相机，因此 ECS 场景构建阶段
> 可使用与当帧一致的 view/projection。此刀不改变 `RenderScene`/`DrawItem`
> 布局，也不把 TAA jitter 泄漏到 CPU 可见性判断。

> **2026-09-09 — WorldLit2D 第二刀（Tilemap）**：Tilemap chunk 可沿现有
> GBuffer 进入延迟光照，并通过 `UvMapping2D` 明确区分 Sprite 的 source-rect/
> bottom-left UV 与 chunk mesh 已烘焙的 atlas UV。`DrawPayload2D` 同时携带
> sampling quality；WorldLit albedo 保留 Nearest、Linear、4-tap、9-tap，
> normal/roughness/emissive 在中心 texel 采样，alpha cutout 使用过滤后的
> albedo alpha。默认 Overlay 路径与 view 246 行为不变。当前仍未覆盖 Blend、
> 2D 阴影、逐物体 Motion Vector，以及 3D 主相机下的 Tilemap chunk frustum
> streaming；第二刀曾对后者 fail-open，现已由上方第三刀关闭。

> **2026-09-09 — WorldLit2D 第一刀**：没有新增独立 Pass，而是在现有唯一
> GBuffer producer 内加入 Position+UV 专用的 2D geometry substage。新增
> `RenderDomain2D` 与 `Material2DDesc`；默认 `SceneOverlay` 保持原 view 246、
> 无深度 alpha 合成，显式 `WorldLit` 的 opaque/cutout Sprite 改由 3D 主相机
> 写入同一组 albedo/metallic、normal/roughness、world-position/AO/model、
> emissive/coverage MRT，因而复用现有 Lighting、SSAO、DepthHaze 与后处理链。
> 支持 albedo、normal、roughness、emissive、tint/atlas/flip，normal flip 会同步
> 修正切线空间方向；材质贴图区分 sRGB 与 linear 缓存。当前边界：只接
> Sprite，要求 Deferred；Blend、Tilemap WorldLit、2D 阴影投射和逐物体
> Motion Vector 留到后续刀。默认场景零行为变化。

> **2026-09-09 — R6 架构收口启动**：暂停新增独立画质 Pass，当前开工入口切换为 [`docs/render-architecture-r6.md`](docs/render-architecture-r6.md)。R6-1 已把 FrameGraph `compile()` 从“全部 enabled 即 live”升级为结构校验与反向存活分析：拒绝未声明 read/write、owned resource 先读后写、多写者及无生产者 semantic；存在 Present/Consumer 终端时从终端和 semantic 输出反向裁剪，兼容 SSAO 图外 Lighting 消费与 TAA imported history 本帧覆写。失败输出结构化诊断并让 owned 输出 fail-close。R6-2 新增不持有具体 Pass 的 `PostProcessGraphPlan`，集中声明 SSAO/Haze/Bloom/FinalLdr/AA/Grading/Present 资源链；`Renderer::render()` 只负责能力判断和计划输入，既有 `RenderPipeline` 执行顺序、view id 与画面拓扑未改变。R6-3a 已在 `RenderPipeline` 中加入随 `addPass/clear` 维护的 exact-type 索引，生产路径改用 O(1) 类型查找并移除字符串查找后的直接类型转换。R6-3b 已为 21 个 Pass slot 建立静态资源/输出/lifetime/side-effect 契约，管线重建前拒绝缺生产者、错序、重复或未知 slot；后处理 transient RT 由同一契约生成。下一刀 R6-3c 拆分 mounted/enabled/produced 状态。

> **2026-09-08 — 同一 Scene 的 2D / 3D 合成**：`RenderScene` 新增独立
> `OverlayCamera2D`，`OrthoCameraUpdateSystem` 不再覆盖 3D 主相机。
> `Forward2DOpaquePass` 使用专用 view 246，在 Sprite/Tilemap 全部 payload 间按
> `packedSortKey` 全局稳定排序，并于 3D Transparent 后写入当前 HDR scene color。
> Forward 与 Deferred 均挂载该 Pass，GBuffer/Transparent 显式排除 2D payload。
> 深度参与的 World Space 2D 留作独立域，详见
> [`ADR-0008`](../../AYDocs/adr/0008-mixed-2d-3d-scene-composition.md)。

> **2026-09-02 — 后处理 Phoskia 边界收口**：MotionVector 的 rigid/skinned 与 alpha-cutout 程序、TAA resolve 均从 raw bgfx `.sc` 迁回标准 Phoskia `ShaderResourcePool::acquire` 路径，恢复源码缓存与磁盘二进制缓存。为此 Phoskia BGFX 后端补齐真实 `if/else` 输出，并新增 fragment-only `discard`；TAA 改为单一最终输出，未把 material `return` 错当成早退。FXAA 与 SMAA 暂保留为受控 raw `.sc` 兼容例外：前者依赖用户函数与真正早退，后者依赖用户函数、C 风格循环和复杂嵌套分支；两者都有 Windows `s_5_0` 生产编译测试，不再作为新 Pass 绕过 Phoskia 的先例。

> **2026-09-01 — Deferred Motion Vector Pass**：新增 append-only `RenderPassSlot::MotionVector=20` 与 view 3，固定在 `GBuffer(view 7) → MotionVector(view 3) → SSAO(view 14) → Lighting(view 8)`。Pass 不扩展 GBuffer MRT：仅在 TAA 成功准备时分配独立全分辨率 `RG16F` velocity，并通过 non-owning FBO 借用 GBuffer depth，以 `LEQUAL` color-only 重放 opaque/cutout 几何。速度编码为 `currentUV - previousUV`；新对象、断帧或姿态布局变化写 `(2,2)` 哨兵拒绝旧 history。`DrawItem::motionObjectId` 负责稳定对象匹配，AYEntity 为刚体、分段蒙皮和回退路径提供混入 World/handle generation 的标识；Pass 按对象+mesh 保存上一帧 world 与完整骨骼姿态。TAA 优先消费速度，资源或 shader 不可用时保留 RT2 world-position 静态回退；透明物体仍不在本轮覆盖。

> **2026-09-01 — TAA 抖动与选中框隔离（历史实现，已由 2026-09-23 双栅格方案取代）**：Halton jitter spread 收敛到 0.75，静态/运动 history feedback 调整为 0.92/0.65，并让亮度 history rejection 扣除当前 3×3 邻域的正常边缘跨度，降低浅角斜边的覆盖闪烁。当时保留标准 Halton 顺序，view 253 的遮罩与场景深度使用同一 jitter 投影，view 254 在 Present 后反向对齐；后续视觉验收证明反向偏移不能消除光栅 coverage 变化，因此当前实现已改为 view 244 未 jitter Alpha silhouette 与 view 253 jittered/depth-tested RGB visibility 分离。选中框始终不进入 Bloom/PostProcess/TAA history，方向轴与 Gizmo 继续使用稳定覆盖层路径。

> **2026-09-01 — Deferred TAA 首版**：新增 append-only `RenderPassSlot::TAA=19`、`FgResourceId::TaaColor=12` 与 view 5，接入 `PostProcess → TAA → FXAA → SMAA → ColorGrading → Present`。TAA 使用 8 样本 Halton jitter、Pass-owned 双 `RGBA16F` history、GBuffer RT2 世界坐标重投影、RT3 coverage、稳定相机下的背景 jitter-delta 重投影、3×3 YCoCg 邻域限幅和运动/亮度自适应反馈；只有 shader、几何和 history 全部就绪才启用 jitter。TAA/FXAA/SMAA 在 Renderer 与 Editor Render Settings 中三选一，配置可持久化；Editor Gizmo 保持未 jitter 投影。首版只覆盖相机运动、静态 opaque 与静止背景轮廓；逐物体/骨骼限制已由上方 MotionVector 记录关闭，透明运动仍待后续契约。

> **2026-09-01 — FXAA/SMAA 色度边缘修复**：Editor 实机复查确认两个 Pass 的 FrameGraph 调度、互斥开关和最终输出链路均正常，视觉近似失效的共同原因是边缘阶段只依赖亮度；验证场景的高饱和橙色与灰绿色表面存在明显的等亮异色边界。SMAA Edge 已切换为官方 color-edge 判定（RGB 最大通道差），FXAA 在保留亮度梯度、方向搜索和克制的 0.50 sub-pixel correction 基础上加入色度范围、色度二阶导数与端点判定。新 cache key 为 `smaa1x_color_edge_v2` 与 `fxaa_chroma_edge_search_v3`；D3D11 Editor A/B、D3D11/D3D12 生产 shader 编译、`AYRenderer_FXAA` 63/63、`AYRenderer_SMAA` 105/105 与全量 3818/3818 均通过。

> **2026-09-01 — SMAA 1x High**：独立三阶段 LDR Pass 按 Edge Detection（view 247）→ Blend Weight（248）→ Neighborhood Blend（249）生产 `SmaaColor`，仅在完整提交后提升 `PresentSource`。Renderer 保持 FXAA 默认开启/SMAA 默认关闭，Editor 默认选择 SMAA，两个开关互斥。视觉复查先修正 linear/clamp 与 0.25 像素交叉边解码，随后升级到 High：16 步正交搜索、8 步 diagonal detection、SearchTex 长度校正和 25% 官方 corner detection。完整 `160×560 RG8` AreaTex 与 `64×16 R8` SearchTex 均按 MIT 参考算法程序化生成，不依赖 loose asset；新增官方 SearchTex 哈希、diagonal Area 抽样、45° 阶梯、shaderc、FrameGraph、view、Noop、teardown 与互斥回归。

> **2026-09-01 — 2D atlas sampling variants**: Forward2D accepts chunk meshes
> with baked atlas UVs. The per-draw payload also carries atlas texel size, and
> material creation selects Nearest, Linear, 4-tap, or 9-tap standard Phoskia
> source. This reuses the existing compiler/material path; it is not a new pass
> or shader file type. Sprites remain Linear by default.

> **文档状态**：2026-09-12 已对齐当前代码与可选高级效果执行策略；R0–R5 主管线已落地。
> **实现状态**：Forward 仍为产品默认，Deferred 通过 `makeDeferred()` 显式启用。Shadow、GBuffer、MotionVector、Lighting、Transparent、Bloom、DepthHaze、SSAO、PostProcess、TAA、FXAA、SMAA、ColorGrading、Present、UI 和 GBufferDebug 已接入 Pass 调度。PostProcess 产出 FrameGraph `FinalLdrColor`，TAA/FXAA/SMAA 与 ColorGrading 作为可选 LDR 节点提升 `PresentSource`，Present 保持唯一 backbuffer 边界；静态审核/修复已完成，等待真实 GPU capture 验收。
> **活动执行计划**：[`docs/execution-plan.md`](docs/execution-plan.md)（P0–P6 队列、§5 segfault 约束、§5.4 隔离实验、附录 B/C/D 索引）。本文件是目标架构，与代码不一致时以代码与 execution-plan 为准。
> **关联文档**：[`docs/gbuffer-current.md`](docs/gbuffer-current.md)（当前 MRT/数据契约）、[`AYShader/design.md` §8.5](../AYShader/design.md)（opaque handle contract）、[`AYShader/README.md`](../AYShader/README.md)。

---

## 1. 概述

AYRenderer 负责：

- bgfx 生命周期（init / frame / shutdown）
- 视口、清屏、渲染状态
- 几何资源（VertexBuffer / IndexBuffer / Texture）创建与绑定
- 每帧收集可绘制对象，按 Pass 调度提交
- **通过 AYShader 的 `ShaderResource` 完成 shader 绑定与 program submit**（不自行调用 shaderc，不持有 `bgfx::ProgramHandle`）

### 1.1 设计原则

| 原则 | 说明 |
|---|---|
| **Shader 与 Renderer 解耦** | 材质侧只认 `ShaderResource` + `BindingId`；编译与 bgfx program 创建在 AYShader 内 |
| **bgfx 只在 Renderer 层** | Renderer TU 可 `#include <bgfx/bgfx.h>`；**禁止**在材质/游戏逻辑代码里 spread program/uniform handle |
| **Forward / Deferred 双路径** | Forward 保持默认与回归基线；Deferred 显式启用并作为主要扩展路径 |
| **单线程优先** | R1 直接调用；Command Queue 仅预留接口 |
| **小步可验证** | 每个 phase 有独立测试或 demo 场景 |

### 1.2 在引擎中的位置

```
┌────────────────────────────────────────────────────────────────────┐
│                         AYEngine / AYGameLoop                       │
├────────────────────────────────────────────────────────────────────┤
│  AYDevice                    AYRenderer                             │
│  (SDL 窗口 / 输入)            │                                    │
│       │ windowHandle          ├── BGFXAdapter (frame / vb / ib)    │
│       └──────────────────────►├── RenderPipeline (Pass 调度)       │
│                               ├── RenderScene (帧期场景快照)        │
│                               └── RenderResourceManager (GPU 资源)  │
│                                        │                            │
│                                        │ acquire / setUniform       │
│                                        ▼                            │
│                               ┌─────────────────┐                  │
│                               │  AYShader       │                  │
│                               │ ShaderResource  │                  │
│                               │ Pool            │                  │
│                               └────────┬────────┘                  │
│                                        │ pimpl → bgfx program       │
│                                        ▼                            │
│                               ┌─────────────────┐                  │
│                               │  bgfx           │                  │
│                               └─────────────────┘                  │
└────────────────────────────────────────────────────────────────────┘
```

---

## 2. 与 AYShader 的集成 Contract（必读）

本节是 Renderer 设计的 **spine**；与 [`AYShader/design.md` §8.5](../AYShader/design.md) 一致。

### 2.1 Frontend 应使用的类型

```cpp
namespace ayt::shader {

using BindingId = uint32_t;
constexpr BindingId InvalidBinding = 0;

struct TextureHandle {
    uint64_t id = 0;   // 见 §2.4
    bool isValid() const noexcept { return id != 0; }
};

struct DrawCallContext {
    uint8_t  viewId = 0;
    uint64_t state  = 0;   // bgfx 渲染状态位；0 = 不在 submit 内改 state
};

class ShaderResource;      // opaque；绑定 + submit
class ShaderResourcePool;  // 工厂 + cache + hot-reload + shutdown 回收

} // namespace ayt::shader
```

### 2.2 Frontend 不应使用的类型（材质 / 绑定路径）

| 禁止出现在 RenderMaterial / 游戏层 | 原因 |
|---|---|
| `bgfx::ProgramHandle` | 由 `ShaderResource` pimpl 持有 |
| `bgfx::UniformHandle` | 用 `BindingId` 间接操作 |
| `ShaderProgram`（legacy） | 已迁入 `detail/`；新代码禁用 |
| `BGFXConvertResult` / `.sc` 字符串 | 调试走 `CompileOptions::keepSources` |

Renderer **可以**在资源层使用 `bgfx::VertexBufferHandle` / `bgfx::TextureHandle` 等 **几何与图像** handle；与 shader 路径分离。

### 2.3 编译与获取 ShaderResource

```cpp
#include "AYShader.h"
#include "AYShader/Phoskia.h"

using namespace ayt::shader;
using namespace ayt::shader::phoskia;

// 引擎启动：构造 pool，配置 shaderc / platform（一次）
ShaderResourcePool pool;
pool.setShadercExecutable(".../shaderc.exe");
pool.setPlatform("windows");
pool.setGLSLProfile("430");
pool.setAutoProbeFromRendererType(false);  // 或与 bgfx renderer type 联动
pool.setCacheDirectory(".../shader_cache"); // 可选

// 加载材质：从 Phoskia 源 acquire（带 source + binary 两级 cache）
ShaderResource mat = pool.acquire(phoskiaSource);

// 或经 Compiler 一站式（内部仍进 pool）
Compiler compiler;
ShaderResource mat2 = compiler.compileToShaderResource(phoskiaSource, CompileOptions{}, pool);

// 开发期 hot-reload
pool.setHotReloadEnabled(true);
pool.compileFromFile("shaders/unlit.phoskia");
// 每帧或定时：
pool.pollHotReload();
```

失败时 `ShaderResource::isValid() == false`；Renderer 应跳过 draw 并打日志，不 crash。

### 2.4 TextureHandle 约定（Phase 4  interim）

当前 AYShader 实现将 `TextureHandle.id` 的低 16 位映射为 `bgfx::TextureHandle.idx`：

```cpp
// AYRenderer 侧包装（R1 起放在 RenderTexture 或 BGFXAdapter）
inline shader::TextureHandle toShaderTexture(bgfx::TextureHandle h) {
    shader::TextureHandle out;
    out.id = h.idx;
    return out;
}
```

**后续（R2+）** 可改为 Renderer 维护 `TextureRegistry`，`TextureHandle.id` 为引擎侧 stable id，AYShader 内部再解析——design 预留，R1 沿用 idx 映射即可。

### 2.5 单次 Draw Call 顺序（bgfx 语义）

bgfx 要求 **同一 draw** 的 state / vb / ib / transform / uniform / texture 在 `submit` 之前设置完毕。

```
AYRenderer::drawMesh(...) 推荐顺序：

  1. BGFXAdapter::setViewRect / setViewClear          // 视口级（Pass 入口）
  2. BGFXAdapter::setTransform(worldMatrix)
  3. BGFXAdapter::setVertexBuffer(vb)
  4. BGFXAdapter::setIndexBuffer(ib)                  // 非 indexed 则跳过
  5. ShaderResource::setUniform(...)                  // 可多次
  6. ShaderResource::setUniformBlock(...)             // UBO（可选）
  7. ShaderResource::setTexture(stage, bindingId, tex)
  8. ShaderResource::submit(DrawCallContext{viewId, state})
         └── 内部：flush pending uniform/texture → bgfx::setState → bgfx::submit
```

**职责 split**：

- **BGFXAdapter**：步骤 1–4（几何与 transform）
- **ShaderResource**：步骤 5–8（shader 参数 + program submit）

`DrawCallContext::state` 非 0 时，`submit()` 内会 `bgfx::setState(ctx.state)`。Pass 级 state 与 per-draw state 合并策略在 R1 定为：**以 DrawCallContext 为准**；Adapter 不再单独 `setState` 除非 debug。

### 2.6 Binding 查询示例

Phoskia 声明名与查询名一致（property / uniform / texture / uniformblock 实例名）：

```cpp
ShaderResource& shader = material.shader();

BindingId tintId    = shader.getUniformBinding("tint");
BindingId albedoId  = shader.getTextureBinding("albedoMap");
BindingId cameraId  = shader.getUniformBlockBinding("Camera");

shader.setUniform(tintId, &color, sizeof(color));

shader::TextureHandle th = toShaderTexture(gpuAlbedo);
shader.setTexture(0, albedoId, th);

// UBO：用 getUniformBlockSize / getUniformBlockFieldOffset 填 staging buffer
shader.setUniformBlock(cameraId, cameraBlob, blockSize);

shader.submit({ .viewId = 0, .state = BGFX_STATE_WRITE_RGB | BGFX_STATE_DEPTH_TEST_LESS });
```

---

## 3. 核心架构

### 3.1 R1 最小模块（先实现这些）

```
AYRenderer
├── BGFXAdapter           # bgfx init/frame/view + vb/ib/transform
├── ForwardOpaquePass     # 唯一 Pass：清屏 + 不透明 forward
├── RenderScene           # 帧期 draw 列表（可极简）
├── RenderMesh            # vb/ib + layout
├── RenderMaterial        # ShaderResource + 绑定缓存
└── AYRenderer            # 入口：持有 Pool + Adapter + Pipeline
```

### 3.2 完整模块（R3+ 逐步引入）

```
RenderPipeline
├── PassManager
├── ForwardOpaquePass / TransparentPass   # R3+
├── ShadowPass / GBufferPass / ...        # R5+ 延后
DrawListBuilder                           # R3：按 shader/material 分组
RenderResourceManager                     # R2
CameraManager / LightManager              # R3
```

### 3.3 每帧流程（R1）

```
beginFrame()
  ForwardOpaquePass::execute()
    setViewRect / clear
    for each RenderItem in scene:
      adapter.setTransform(item.world)
      adapter.setVertexBuffer / setIndexBuffer
      bind material uniforms/textures
      material.shader().submit({viewId, state})
endFrame()  → bgfx::frame()
```

R3+ 再扩展为多 Pass 循环。

---

## 4. BGFXAdapter

### 4.1 职责边界

| 负责 | 不负责 |
|---|---|
| `bgfx::init` / `shutdown` / `frame` | shader 编译、program 创建 |
| view rect / clear / debug text | uniform 名解析 |
| `setVertexBuffer` / `setIndexBuffer` | `bgfx::createProgram` |
| `setTransform` | `bgfx::createUniform`（由 AYShader 在 acquire 时完成） |
| 创建/销毁 VB / IB / **GPU Texture** | |

### 4.2 接口（R1）

```cpp
namespace ayt::renderer {

struct BGFXInitParams {
    void*    nativeWindowHandle = nullptr;  // 来自 AYDevice
    uint32_t width  = 1280;
    uint32_t height = 720;
    bgfx::RendererType::Enum backend = bgfx::RendererType::Count;  // Auto
};

class BGFXAdapter {
public:
    bool initialize(const BGFXInitParams& params);
    void shutdown();

    void beginFrame();
    void endFrame();

    void setViewRect(uint8_t viewId, int x, int y, int w, int h);
    void setViewClear(uint8_t viewId, uint16_t flags, uint32_t rgba,
                      float depth = 1.0f, uint8_t stencil = 0);

    void setTransform(const ayt::math::Float4x4& world);
    void setVertexBuffer(bgfx::VertexBufferHandle vb, uint32_t start = 0,
                         uint32_t count = UINT32_MAX);
    void setIndexBuffer(bgfx::IndexBufferHandle ib, uint32_t start = 0,
                        uint32_t count = UINT32_MAX);

    // 资源创建（R1）
    bgfx::VertexBufferHandle createVertexBuffer(const void* data, uint32_t size,
                                                const bgfx::VertexLayout& layout);
    bgfx::IndexBufferHandle  createIndexBuffer(const void* data, uint32_t size);
    bgfx::TextureHandle      createTexture2D(/* ... */);

    void destroy(bgfx::VertexBufferHandle h);
    void destroy(bgfx::IndexBufferHandle h);
    void destroy(bgfx::TextureHandle h);

    // 数学类型 overload 的 setUniform 已删除 — uniform 走 ShaderResource
};

} // namespace ayt::renderer
```

> **与旧 design 的差异**：旧版 BGFXAdapter 含 `setUniform(handle, FVector3)` 与 `createProgram(vs, fs)`；现 **uniform/program 全部交给 AYShader**，Adapter 只处理几何与帧。

### 4.3 初始化与 AYDevice

```cpp
bool AYRenderer::initialize(const RendererSettings& settings) {
    auto* window = device->window();
    BGFXInitParams p;
    p.nativeWindowHandle = window->getNativeHandle();
    p.width  = window->getWidth();
    p.height = window->getHeight();
    p.backend = settings.backend;
    return _adapter.initialize(p);
}
```

窗口所有权在 **AYDevice**；Renderer 不创建 SDL 窗口。

---

## 5. RenderMaterial

### 5.1 职责

- 持有 **`ShaderResource`**（来自 pool.acquire）
- 缓存常用 **`BindingId`**（避免每帧字符串查找）
- 持有 **property 默认值**（与 Phoskia property 对应）
- **不**持有 `bgfx::ProgramHandle`

### 5.2 接口（R2 完整；R1 可极简）

```cpp
class RenderMaterial {
public:
    bool loadFromPhoskiaFile(ShaderResourcePool& pool, const std::string& path);
    bool loadFromPhoskiaSource(ShaderResourcePool& pool, const std::string& src,
                               const std::string& cacheKey = "");

    shader::ShaderResource& shader() { return _shader; }
    const shader::ShaderResource& shader() const { return _shader; }

    // 按 Phoskia 名字设置（内部查 BindingId）
    void setPropertyFloat(const std::string& name, float v);
    void setPropertyVec3(const std::string& name, const ayt::math::FVector3& v);
    void setTexture(const std::string& name, bgfx::TextureHandle tex);

    // 将 property + 外部 override 写入 shader pending buffer
    void flushBindings();

private:
    shader::ShaderResource _shader;
    std::unordered_map<std::string, shader::BindingId> _uniformBindings;
    std::unordered_map<std::string, shader::BindingId> _textureBindings;
    // property 默认值 ...
};
```

### 5.3 与 aymat 资源的关系（R2+）

```
aymat (数据)                    RenderMaterial (运行时)
┌─────────────────────┐        ┌──────────────────────────┐
│ phoskiaPath: "..."  │ ──────►│ pool.acquire(source)     │
│ baseColor, metallic │        │ property → setUniform    │
│ albedoTex: resId    │        │ texture  → setTexture    │
└─────────────────────┘        └──────────────────────────┘
```

**R1**：Phoskia 路径硬编码或 JSON 配置即可。  
**延后**：旧 design 中的 `material_shader_mapping` SQL 与属性→shader 启发式规则；待 aymat 格式稳定后再做。

---

## 6. Draw 路径数据结构

### 6.1 RenderItem（R1）

```cpp
struct RenderItem {
    bgfx::VertexBufferHandle vertexBuffer = BGFX_INVALID_HANDLE;
    bgfx::IndexBufferHandle  indexBuffer  = BGFX_INVALID_HANDLE;
    uint32_t indexCount = 0;

    ayt::math::Float4x4 worldTransform;

    RenderMaterial* material = nullptr;   // 非 owning

    uint64_t stateOverride = 0;           // 0 = Pass 默认
};
```

### 6.2 DrawItem / DrawGroup（R3+）

旧 design 中 `DrawItem` 含 `bgfx::ProgramHandle program` — **已删除**。分组键改为：

```cpp
struct DrawGroupKey {
    uint64_t shaderResourceId;   // ShaderResource::id()
    uint32_t materialInstanceId;
    // ...
};
```

`DrawListBuilder` 在 R3 引入，R1 直接遍历 `RenderScene` 线性提交。

---

## 7. RenderScene

帧期快照；与 ECS **松耦合**（由 RenderSystem 填充，不强制 ECS 类型进 Renderer 头文件）。

```cpp
class RenderScene {
public:
    void clear();

    void addRenderable(/* entity id, transform, mesh ref, material ref */);
    std::span<const RenderItem> items() const;

    // R3+
    void setActiveCamera(/* ... */);
    void addLight(/* ... */);
};
```

R1 可只有一个 `std::vector<RenderItem>`，无 Camera/Light。

---

## 8. RenderPipeline & Pass

### 8.1 RenderPass 基类

```cpp
class RenderPass {
public:
    virtual ~RenderPass() = default;
    virtual std::string_view name() const = 0;
    virtual void execute(RenderContext& ctx, const RenderScene& scene) = 0;
    void setEnabled(bool e) { _enabled = e; }
    bool isEnabled() const { return _enabled; }
protected:
    bool _enabled = true;
};
```

### 8.2 R1：ForwardOpaquePass

```cpp
class ForwardOpaquePass : public RenderPass {
public:
    std::string_view name() const override { return "ForwardOpaque"; }
    void execute(RenderContext& ctx, const RenderScene& scene) override;
};
```

### 8.3 当前 Pass 管线（R5 已落地）

| Pass | 当前状态 |
|---|---|
| ShadowPass | 已接入 Forward/Deferred，支持关键光和每光源 atlas 数据 |
| GBufferPass | 已落地四颜色 MRT + D24S8，契约 v3 已冻结 |
| LightingPass | 已落地全屏 Deferred 光照；shadow atlas、完整多光 BRDF、采样变体与 HDR 链路已完成第二轮收敛 |
| TransparentPass | 已接入双路径；Deferred 借用 LightingOutput 颜色与 GBuffer 深度组成缓存 FBO，共享多光/阴影契约，按 sortKey 与相机距离稳定排序并在输入失效时 fail-close |
| Forward2DOpaquePass | Camera Overlay 2D；独立正交相机、无深度、跨 Sprite/Tilemap 全局稳定排序；Forward/Deferred 都在 3D Transparent 后合成 |
| BloomExtract / BloomBlur | 多尺度 HDR 金字塔：Karis 亮区提取，1/2→1/4→1/8→1/16 能量守恒降采样，tent 逐级上采样合并；完整链门控与当前帧产出契约保持 fail-close |
| AutoExposure | 独立 1×1 RGBA16F 历史 Pass，4×4 对数亮度估计与非对称时间适应；默认关闭，关闭时零资源、零 draw，RenderSettings 可切换并持久化 |
| DepthHaze | 已完成第二轮收敛：全分辨率 HDR HazeColor、Coverage 背景语义、逐帧 fail-close、透明 PBR 雾化与显式 view 顺序；SSAO 已在 Lighting 环境光阶段完成，不在 Haze 内重复合成 |
| SSAO | 已完成审核与按序修复：RT3 coverage、TBN 旋转核、view-Z 比较、完整链门控、生命周期闭合，且只影响 Lighting 环境光 |
| PostProcess / FXAA / ColorGrading / Present / UI | PostProcess 写 RGBA8 FinalLdrColor；FXAA 默认开启并可切换；ColorGrading 默认关闭，以 32³ 2D strip LUT 提供 Neutral/Warm/Cool/Cinematic；每个成功节点依次提升 PresentSource，Present 单独写 backbuffer，UI 最后合成 |
| GBufferDebug | Deferred-only，view 250，默认关闭 |

当前 Forward 默认顺序：

```text
Shadow → ForwardOpaque → DepthHaze(no-op) → Transparent
       → Forward2DOpaque → BloomExtract → BloomBlur
       → AutoExposure(optional) → PostProcess(FinalLdrColor) → FXAA(FxaaColor)
       → ColorGrading(ColorGradedColor) → Present → UI
```

当前 Deferred opt-in 顺序：

```text
Shadow → Skybox → GBuffer → MotionVector → SSAO → Lighting → DepthHaze
       → Transparent → Forward2DOpaque → BloomExtract → BloomBlur
       → AutoExposure(optional) → PostProcess(FinalLdrColor) → TAA / FXAA / SMAA
       → ColorGrading(ColorGradedColor) → Present → UI → GBufferDebug
```

### 8.4 UI 合批与绘制顺序

`UIRenderBackend` 先按 AYUI 产生的顺序记录整帧 `UiItem`，随后在 `flush()` 中选择提交顺序。默认的 `BatchMode::OverlapAware` 使用固定 96 项的前视窗口：后续兼容项只有在其与所有跨越项的绘制包围盒均不相交时才可前移。由此得到两个约束：

1. 任意重叠项的相对顺序不变，透明 UI、文字、阴影和边框仍遵守 painter order。
2. 不相交区域允许按纹理、state 或 SDF 参数聚拢，减少 submit 与状态切换。

兼容键如下：

| 类型 | 合批键 |
|---|---|
| Flat | bgfx state + texture |
| SDF | bgfx state + 完整 SDF 参数 |

调度器只生成逻辑索引，不改写原始 item 数组；实际 vertex/index 数据仍按既有路径构建和提交。窗口大小为常数，因此相对 item 数量的渐进复杂度保持线性。非有限包围盒、过大输入或内部校验失败会自动使用原始输入顺序。

Debug 构建还会对调度结果执行独立的不变量校验：结果必须是输入索引的完整排列，且每一对
相交 item 的 painter order 必须保持不变。该检查为 O(N²)，仅用于测试与开发构建；失败时
清空调度结果并回退到保守顺序，不进入 Release 热路径。

`BatchMode::OrderedRuns` 完整保留旧实现：只合并相邻且兼容的 item。该模式作为运行时兜底、排障开关和性能 A/B 基线存在，不需要维护第二套渲染后端。

### 8.5 Production UI Layer 与共享 RenderTargetPool

Renderer 在 adapter 初始化后创建 renderer-wide `RenderTargetPool`，并把同一实例注入 FrameGraph 与
`UIRenderBackend`。这不是“UI 专用缓存池”和“Pass 专用缓存池”两套实现；物理 FBO 的创建、复用、
延迟回收、预算和 reset 生命周期只有一个 owner。shutdown 顺序固定为：消费者释放 lease → pool
shutdown → adapter shutdown；resize/MSAA 切换顺序固定为：FrameGraph 释放 → pool reset → bgfx reset。

池的 key 为 `(width, height, colorFormat, withDepth, sampleCount, pointSampled)`，只做精确匹配。lease 由 slot 与
generation 组成，release 后旧 handle 立即失效；物理目标默认 quarantine 两帧，避免 CPU 已结束但
bgfx 队列仍引用 attachment。256 MiB 预算只淘汰已空闲且越过 quarantine 的 LRU 目标。`acquire(key,
true)` 是 FrameGraph 的 soft/best-effort 路径，允许既有 leased/quarantined 资源令预算暂时超限；
`acquire(key, false)` 是 UI 的 strict 路径，先把 idle LRU 清到 `budget-request`，仍放不下就拒绝分配。
当前明确拒绝 sampleCount != 1。

`UIRenderBackend` 实现完整 RenderTarget create/resize/release/bind/texture/blit 和 Layer
create/update/release/paint/composite/invalidate。Layer 使用 RGBA8 + depth/stencil backing target；
createLayer 只创建稳定的逻辑 handle，backing 在首次 paint 时按 strict budget 懒申请。申请失败时，
backend 选择最久未 composite、且当前未 paint 的 Layer 撤销 backing；受害 Layer 保持 handle 并标脏，
本帧调用方 immediate fallback，后续帧跨过 quarantine 后可复用 target。由此压力降级不制造第二套
Widget 绘制路线，也不会把 dangling target token 暴露给 AYUI。
逻辑 bounds 的 min/max 分别按 DPI 向外 `floor/ceil` 到物理像素，二者之差决定物理尺寸；完整
backing composite 后裁回 logical bounds。这个约束使小数 origin/extent 的离屏像素中心仍与主
framebuffer 对齐，不能退回只对 logical width/height 做 `ceil`。offscreen paint 当前使用 view 32–242
（244/245 留给 Selection/TAA diagnostics，250 留给 GBufferDebug），主
composite 使用 view 255。
target 切换是 batch barrier：进入离屏前 flush，保存 canvas/clip/path-clip/opacity/blend 状态；结束
paint 后 flush 并恢复。由此 flat、SDF、text、nine-patch、vector fill/stroke 和 nested stencil clip
继续走同一条生产图元路径。

UI RenderTarget 申请 point-sampled backing，保证同物理尺寸 composite 保持 texel identity；FrameGraph
目标默认仍为 linear，并由 pool key 隔离。RenderTarget composite 的 V 方向读取
`bgfx::Caps::originBottomLeft`，OpenGL 不再把 Layer 倒置；point-sampled glyph bitmap 的最终 quad
吸附物理像素网格，pen/kerning advance 仍保持小数精度，保证默认 framebuffer 与 FBO 在 1.0×/1.5×
下使用一致 coverage。Layer paint 对 straight-alpha 输出使用 RGB
`SRC_ALPHA/INV_SRC_ALPHA`、alpha `ONE/INV_SRC_ALPHA`，使目标保存 premultiplied RGB 和正确 coverage；
composite 再使用 premultiplied-over，不能对 alpha 做第二次相乘。局部 damage replay 必须保持原图元
参数空间：纹理按 clip fraction 重映射 UV，四角渐变按原 bounds 双线性重映射颜色。
Color clear 的全量 view clear 与局部覆盖 clear 都先写入 `(rgb*alpha, alpha)`；Additive、Multiply、
Screen 保留各自 RGB 方程，但 alpha 独立使用 `ONE/INV_SRC_ALPHA` coverage source-over。直接使用 bgfx
Multiply/Screen convenience state 会把 RGB factor 复用于 alpha，破坏不透明隔离层，属于错误实现。

文字路径按 Unicode grapheme 做跨 face fallback；一个 cluster 不会被拆到多个字体。常用 emoji、symbol、
CJK family 预热，其他系统字体按首次缺字按需注册并缓存。每个 shaped run 携带自己的 font/atlas key，
测量、cluster source offset、换行和绘制共用同一序列；RTL 会同步反转 font-run 视觉顺序。普通 glyph
以白色 coverage 写 BGRA8 atlas 并由顶点色着色，FreeType color bitmap 先从 premultiplied BGRA 转为
straight alpha，再以白色顶点色提交，匹配 UI pass 的 straight-alpha source-over。

当前字体渲染的产品目标与发布门禁以 Windows 为准。Linux/macOS 的系统字体枚举、fallback 字体集差异、
彩色 Emoji/可变字体和真实后端组合验证进入最低优先队列；跨平台代码路径继续保持可构建、可扩展，
但现阶段不承诺与 Windows 相同的实机覆盖，也不以补齐该矩阵阻塞 Windows 主线。

AYUI 的 root Production Layer 是 opt-in。首次、无范围 dirty、resize/DPI/reset 帧完整绘制主树；
显式 dirty rect 由 sidecar 保留最多 8 个独立 damage region 并逐区 replay；重叠/相邻区域合并，
第 9 个区域退化为 union，累计面积达到 layer 的 70% 时 full repaint。Widget 的 Always/Auto policy
可对复杂子树使用同一 Layer 能力，Auto 由稳定帧、面积、display-command 数和连续 invalidation
决定晋升/降级。Transparent/Color Layer 先用无混合覆盖写清除 damage，
保留区域外像素；Preserve Layer 跳过清除。clean 帧只 composite 一次；overlay 与 drag visual 随后
即时绘制。capability、target 或 paint 失败时 AYUI 同帧回退原始路径。当前每帧最多 224 次
offscreen paint，第 225 次确定失败，下一帧重新从 view 26 分配。该上限只描述 pass 数量，不承诺
UI 独占 224 个共享 framebuffer。`LayerCacheStats` 汇总 layer paint/composite/cache hit/physical
repaint area、allocation failure/degradation，并拼接 pool allocation/reuse/eviction、live/idle、
allocated/budget bytes；reset stats 不销毁资源。池与 UI backend 均限定 renderer thread。Noop 测试
锁定生命周期和 submit 形态；D3D11/D3D12/Vulkan/OpenGL 各运行 36 次独立 capture：原 1.0×/1.5×
复杂控件路径，以及透明 Layer、
group/nested opacity、Additive/Multiply/Screen 隔离组、resize、动态 DPI、device/MSAA reset lease
恢复和 Transparent/Color/Preserve 局部 clear。clean reuse、isolated blend、Preserve 字节精确；
通常最多差 1 LSB，RGBA8 group opacity 因离屏与最终合成两次量化最多差 2 LSB。MSAA 后 Layer 仍是
1× sample，因此生命周期门禁比较 recovered Layer 与 reset 后 fresh Layer，不拿 multisampled immediate
边缘作为错误参考。`RunLayerVisualRegressionMatrix.ps1` 默认串行运行 D3D12/Vulkan/OpenGL 并汇总
失败，单后端脚本仍可用于 D3D11 或诊断。

### 8.6 可选高级效果的配置与执行边界（2026-09-12）

2026-10-19 工具箱：Renderer-owned settings sidecar，不扩展FrameContext/PassExecContext。
颜色/印刷使用slot25/view50、RGBA8 StylizedColor=30；轮廓独立slot26/view51、OutlinedColor=32。
StylizationDepth=31仅为借用依赖，实际Forward scene depth与Deferred原子GBuffer分别提供输入。
独立gate与提交后semantic提升；失败保留上游。AA → Outline → Grading → Color/Print → Present。
Color/Print不引入GBuffer sampler；Outline按设置引入depth/normal，使用相对view-space depth
阈值而非直接比较非线性device depth。GBuffer必须当帧、同尺寸、同generation；缺失几何输入旁路。
默认两个阶段都关闭，无目标、无draw。全量view remap64项，UI排除50/51，单Pass离屏预算142。
离线catalog68个job；颜色与轮廓各一个shader，轻量开关用uniform，不产生布尔组合排列。

颜色：物理块的真实中心texel（偶数向左/上，截短块重算）；Bayer4按虚拟像素排列；RGB量化或
亮度双色或固定2..16色映射，再合成印刷图案。固定色板采用显示RGB加权平方距离，稳定首项平局。
网点面积按目标ink coverage计算；tone gamma只改变图案亮度，端点固定全纸/全墨。Alpha只跟随输入。
样式配置只有值，不持借用指针；版本化serializer使用唯一字段清单，Editor复用同一serializer。
`.rsl`类型/版本、64 KiB、严格字段与原子保存规则见公共Look头与格式登记；没有自动Cook/Pak/Scene接入。

高级效果采用“统一配置入口、按数据依赖分组执行”的设计，不建立包含全部算法的单一
`AdvancedEffectPass`。配置层可以向 Editor 和游戏暴露同一组开关与参数，但配置分组不等于 GPU Pass：
具体执行单元由输入资源、执行时序、分辨率、历史状态和中间结果决定。候选效果本身由
[`AYRendering-Architecture-Roadmap.md` §8.1](../../AYDocs/AYRendering-Architecture-Roadmap.md)
维护，本节只规定 AYRenderer 的工程边界。

建议的配置分组为 `ColorStylization`、`Outline` 与 `TemporalFeedback`。该形态是未来 API 方向，
不要求直接扩展 `FrameContext` POD；结合既有 MSVC stale object/ABI 事故，新增参数优先保存在
Renderer-owned sidecar 或对应 Pass 对象中，经清洗后逐帧上传。

#### 合并与拆分规则

- 输入颜色、输出格式、分辨率和执行位置相同，且不拥有历史/中间资源的逐像素颜色运算可以融合。
  色板量化、黑白/双色映射、posterize、简单 dithering、scanline、grain 与轻量色差属于候选
  `StylizedColor` 组。融合后固定内部处理顺序，避免设置顺序隐式改变画面。
- 读取 GBuffer Depth/Normal/Material 数据的轮廓与蓝图效果独立成 `StylizedOutline` 组；隐藏线若需要
  额外几何或深度层，不能伪装成普通颜色滤镜。边缘 mask 的生成与最终 composite 可以是同一
  C++ Pass 所有的多个 GPU stage。
- 使用持久 history、Motion Vector 或多帧 ring 的冻结、残影、时间回声、Datamosh 与 slit-scan
  独立成 `TemporalFeedback` 组。它们的失效、resize、camera cut 和 scene/pipeline switch 规则
  不得泄漏到无历史颜色效果。
- Kuwahara、水彩扩散、大半径卷积和其它需要多轮邻域采样或降采样链的算法保持独立能力；一个
  C++ Pass 可以拥有多个 stage，不能为了表面上的“单 Pass”强行压成一次 draw。
- Bayer、Blue Noise 与 Spatiotemporal Blue Noise 归入共享 `NoiseSequenceProvider` 能力，而不是
  固定画面 Pass。SSAO、随机透明、dithering 和 temporal hold 可以消费同一确定性 seed/frame
  序列。TAA 继续使用低差异投影 jitter；是否改变其 Halton 序列必须单独验证，不能由风格化
  dithering 设置间接改变。

建议的逻辑顺序为：

```text
PostProcess(FinalLdr) -> TAA/FXAA/SMAA
    -> optional Outline composite -> ColorGrading
    -> optional StylizedColor -> optional TemporalFeedback
    -> Present -> Editor/UI
```

Outline 的 edge mask 可以读取更早产生的 GBuffer，但最终在 AA 前还是 AA 后 composite 由视觉原型
验证决定；选择框、Gizmo、方向轴和 Editor/UI 始终位于高级效果之后，不进入游戏画面 history。
TemporalFeedback 只在最终合成时选择/重投影 current 与 history，绝不能通过跳过 simulation、场景
提交、renderer frame advancement 或 backend present 来制造“掉帧”效果。

#### 开关、Shader variant 与零开销旁路

关闭行为分为三层，必须优先使用最外层裁剪：

1. **FrameGraph gate**：某一效果组全部关闭时，不声明逻辑输出、不申请 transient RT、不添加 live
   节点，`PresentSource` 直接沿用上一生产者；禁止用 identity blit 表示关闭。
2. **Pass gate**：已挂载但 disabled 的 Pass 由 `RenderPipeline::executeAll()` 跳过，不进入
   `execute()`，不产生 draw、dispatch 或 GPU state mutation。
3. **Shader gate**：只有同组内仍有其它操作开启时，才允许使用 uniform strength/flag 跳过轻量
   算法。需要额外 sampler、history、GBuffer 或显著控制流的差异使用少量结构性 variant；不为每个布尔
   组合生成 `2^N` 个排列。

默认从未启用的高级效果不得编译 shader、创建 history/LUT/noise 私有资源或占用 RenderTargetPool
lease。某效果开启过再关闭时，Pass 可以缓存 immutable shader/LUT 以降低二次开启卡顿；history
纹理必须标无效，是否立即释放由显存预算策略决定，但关闭期间 GPU frame cost 仍为零。首次开启
可能触发 shader 编译和目标创建；产品若要求无卡顿切换，应在 loading 阶段预热指定 variant，而不是
让所有可选效果随 Renderer 初始化无条件编译。

在 RGBA8 下，一次最小全屏 source read + target write 的理论流量约为 1080p 每帧 16.6 MB、4K
每帧 66.4 MB；60 FPS 时分别约 1 GB/s 与 4 GB/s，尚未包含多 tap、缓存失效和 HDR 格式。因此
同位置的轻量颜色运算应尽量融合，跨资源/跨时序效果则以正确生命周期优先，不能只为减少 draw
数量破坏契约。

#### 验收不变量

- 全部高级效果关闭时，FrameGraph live set、GPU submit 数与 presentation 字节结果保持基线一致。
- 单组关闭不保留孤立输出或无消费者历史依赖；节点失败时不提升 `PresentSource`。
- 时间类效果使用可重复 seed，并在 resize、camera cut、scene/pipeline switch、backend reset 与
  disabled-to-enabled 时明确初始化 history，不读取旧尺寸或旧场景内容。
- 高级效果默认不影响 Editor/UI；需要影响 UI 的产品特效必须另设显式合成策略。
- 性能验收同时记录 GPU 时间、全屏读写次数、瞬态/持久显存和首次启用耗时，不能只比较 draw count。

---

## 9. AYRenderer 主类

```cpp
namespace ayt::renderer {

struct RendererSettings {
    bgfx::RendererType::Enum backend = bgfx::RendererType::Count;
    bool enableDebugText = false;
    // R5+：enableShadows, enableDeferred, ...
};

class AYRenderer {
public:
    explicit AYRenderer(ayt::device::DeviceManager* device);
    ~AYRenderer();

    bool initialize(const RendererSettings& settings);
    void shutdown();

    void beginFrame();
    void renderFrame(const RenderScene& scene);
    void endFrame();

    BGFXAdapter& adapter() { return _adapter; }
    shader::ShaderResourcePool& shaderPool() { return _shaderPool; }
    RenderPipeline& pipeline() { return *_pipeline; }

    // R4
    void pollShaderHotReload() { _shaderPool.pollHotReload(); }

private:
    ayt::device::DeviceManager* _device = nullptr;
    BGFXAdapter _adapter;
    shader::ShaderResourcePool _shaderPool;
    std::unique_ptr<RenderPipeline> _pipeline;
};

} // namespace ayt::renderer
```

> **与旧 design 的差异**：不再内嵌 `AYShader m_shaderSystem` 或 `ShaderProgram*`；**`ShaderResourcePool` 为唯一 shader 运行时入口**。需要 AST 级编译时用 `phoskia::Compiler`，但 product 路径仍 `pool.acquire`。

---

## 10. 与其他模块

### 10.1 AYShader

| Renderer 调用 | 时机 |
|---|---|
| `pool.setShadercExecutable` / `setPlatform` / `setGLSLProfile` | 初始化 |
| `pool.acquire(path \| src)` | 材质加载 |
| `shader.get*Binding` | 材质 load 后缓存 |
| `shader.setUniform` / `setTexture` / `submit` | 每 draw |
| `pool.pollHotReload` | 每帧或 debounce |
| `pool.shutdown` | `AYRenderer::shutdown` 中、**bgfx::shutdown 之前** |

生命期顺序：

```
AYRenderer::initialize  → bgfx::init
                        → pool 配置
AYRenderer::shutdown    → pool.shutdown()   // 释放 bgfx shader handles
                        → adapter.shutdown() → bgfx::shutdown
```

### 10.2 AYDevice

- 提供 `nativeWindowHandle`、`width`、`height`、resize 事件
- Renderer 订阅 resize → 更新 `bgfx::reset`

### 10.3 AYResource（R2+）

`RenderResourceManager` 从 AYResource 加载 aymesh / aytex，上传 GPU，返回 `RenderMesh` / `bgfx::TextureHandle`。

### 10.4 AYEntity / ECS（Engine 集成，2026-07 落地）

```
EntitySubSystem::update()
  → World::update() → RenderSystem::onStart / onUpdate
RenderSystem::buildRenderScene()
  → query<Transform, MeshComponent>
  → Renderer::loadMesh / loadMaterial
  → RenderScene::add(mesh, material, worldMatrix)

GameLoop::submitRenderCommands()
  → RendererSubSystem::renderFrame()
  → scene builder callback → Renderer::render(scene)
```

| 类 | 职责 |
|---|---|
| `RendererSubSystem` | GameLoop 子系统；持有 `Renderer`；注册 render callback |
| `RenderSystem` | ECS System；填充 `RenderScene` |
| `bootstrapModule()` | 静态库显式注册 Entity 子系统 + RenderSystem + 组件类型 |

**Bootstrap API**（`AYRenderer/RendererSubSystem.h`）：

```cpp
RendererSubSystem::setBootstrapWindow(hwnd, w, h);
RendererSubSystem::setBootstrapShaderDumpDirectory(dir);  // 可选，initialize 后生效
```

**Shutdown 顺序**（避免静态析构崩溃）：

1. `GameLoop::shutdown()` → 逆序 `ISubSystem::shutdown()`
2. `RendererSubSystem::shutdown()`：清空 render callback → `Renderer::shutdown()`
3. `ShaderResourcePool` registry 使用 intentionally-leaked 堆存储，避免进程退出时 static 析构顺序问题

Renderer **不**依赖 ECS 头文件；只消费 `RenderScene`。

---

## 11. 多线程扩展（预留）

R1 不实现。接口预留：

```cpp
class IRenderCommandQueue {
public:
    virtual ~IRenderCommandQueue() = default;
    virtual void flush(BGFXAdapter& adapter, shader::ShaderResourcePool& pool) = 0;
};
```

---

## 12. 目录结构

### 12.1 R0–R1 最小树

```
AYRenderer/
├── README.md
├── design.md
├── CMakeLists.txt
├── include/AYRenderer/
│   ├── AYRenderer.h
│   ├── BGFXAdapter.h
│   ├── RenderPipeline.h
│   ├── RenderPass.h
│   ├── ForwardOpaquePass.h
│   ├── RenderContext.h
│   ├── AYRenderer/RenderScene.h
│   ├── RenderAYResource/AYResource/assetsImpl/Mesh.h
│   ├── RenderAYResource/AYResource/assetsImpl/Material.h
│   └── RendererSettings.h
├── src/
│   ├── AYRenderer.cpp
│   ├── BGFXAdapter.cpp
│   ├── RenderPipeline.cpp
│   ├── ForwardOpaquePass.cpp
│   ├── RenderScene.cpp
│   ├── RenderMesh.cpp
│   └── RenderMaterial.cpp
└── unittest/                    # R1 末
    ├── CMakeLists.txt
    └── Test_ForwardOpaque.cpp   # headless 或 demo window
```

### 12.2 R3+ 扩展

```
include/AYRenderer/
├── Draw/DrawListBuilder.h
├── src/detail/RenderResourceManager.h
├── Entity/CameraManager.h
└── Passes/ShadowPass.h ...
```

---

## 13. 实现路线图

### Phase R0 — 设计对齐

- [x] 修订 `design.md` 对齐 AYShader Phase 4
- [x] 添加 `README.md` 状态表
- [x] `CMakeLists.txt`

### Phase R1 — 最小上屏

- [x] `BGFXAdapter`：init / frame / view / vb / ib / transform
- [x] `ShaderResourcePool` wiring（shaderc 路径、platform 430）
- [x] `RenderMaterial`：`pool.acquire` + texture / property
- [x] `ForwardOpaquePass`：mesh + Phoskia material
- [x] 验证 draw 顺序 §2.5
- [x] 测试 + Demo

**验收**：屏幕出现 lit mesh；公开头文件无 `bgfx::ProgramHandle`。

### Phase R2 — 资源管理

- [x] `RenderResourceManager`：mesh/texture 缓存
- [x] AYResource bridge：aymat / aymesh / aytex
- [x] `SimpleLit` 级 material 跑通

### Phase R3 — 相机与光照

- [x] `setMainCameraLookAtPerspective`：view/proj → uniform
- [x] 方向光 frame uniform
- [x] `TransparentPass`

### Phase R4 — 工具链

- [x] `pollHotReload` / `pollShaderHotReload`
- [x] debug overlay（FPS / draw stats）
- [x] `captureScreenshot`

### Phase Engine — GameLoop + ECS（2026-07）

- [x] `RendererSubSystem` + `REGISTER_SUBSYSTEM`
- [x] `RenderSystem` + `bootstrapModule()` 引导
- [x] `AYEngineIntegration_Demo`：旋转 ECS 立方体 + overlay
- [x] 单线程 render callback（`setRenderThreadEnabled(false)`）
- [x] `UIRenderBackend` overlap-aware 合批 + `OrderedRuns` 兜底
- [x] Production UI Layer + renderer-wide RenderTargetPool（FrameGraph/UI 共享）

### Phase R5+ — Deferred 与高级 Pass

- [x] Shadow / GBuffer / Lighting / Transparent / PostProcess / FXAA / ColorGrading / Present
- [x] Bloom / DepthHaze / SSAO / Skybox / GBufferDebug
- [x] GBuffer v3：帧有效性、资源所有权、逆转置法线、StandardLit/Unlit、AO/Model/Coverage 分离
- [ ] 真实 D3D11/12 GPU capture：MRT 值、Unlit/Cutout/Skinning/非均匀缩放与带宽
- [x] LightingPass 第一轮静态审核：架构、数据流、光照方程、阴影、生命周期与失败契约
- [x] LightingPass 第二轮收敛：每槽独立 Shadow view/VP、有效灯数与有限值、8 灯完整 BRDF、阴影采样变体、tile 安全采样、RGBA16F 中间链路
- [ ] LightingPass 真实 D3D11/12 GPU 验证；Point 全向阴影与 Spot 透视锥体阴影另立能力项
- [x] TransparentPass 第一轮静态审核：双路径目标、排序、深度/混合状态、光照与阴影契约、资源生命周期
- [x] TransparentPass 第二轮收敛：Deferred 借用附件、输入 fail-close、相机距离稳定排序、正确 alpha 语义、共享 8 灯/atlas/IBL 上传与 FBO 缓存失效
- [ ] TransparentPass 真实 D3D11/12 GPU capture：叠层玻璃、straight/premultiplied/additive、多光 atlas、resize/MSAA 缓存失效
- [x] BloomExtract/BloomBlur 第一轮静态审核：链路门控、数据流、HDR/曝光、失败路径、shader 质量与测试有效性
- [x] BloomExtract/BloomBlur 第二轮收敛：完整链零分配门控、逐帧产出 latch、参数清洗、HDR Karis 降采样、5-fetch/axis blur、Final fail-close
- [ ] Bloom 真实 D3D11/12 GPU capture：阈值/knee、曝光一致性、resize、格式 fallback、边缘采样与高亮稳定性
- [x] DepthHaze 第一轮静态审核：资源所有权、深度/背景语义、SSAO/透明/Bloom 顺序、失败路径与测试真实性
- [x] DepthHaze 第二轮收敛：全分辨率 HazeColor、Coverage 背景策略、AO-before-fog、逐帧 latch、透明 PBR 雾化与参数清洗
- [ ] DepthHaze 真实 D3D11/12 GPU capture：天空/地平线、遮挡边缘、透明叠层、additive、resize 与 HDR 格式 fallback
- [ ] 场景渲染 `DrawListBuilder` 合批（UI 合批已独立完成）
- [ ] Command Queue
- [ ] `material_shader_mapping` 数据库
- [ ] 从 AliyatRenderer 迁移 2D/UI/Skybox（**单独评估**；旧栈为 OpenGL，非直接移植）

---

## 14. 测试与生命周期约定（2026-07-20 补）

本节锁定 **测试 / CI 上不可忽略的两条 invariant**。两处都是真实坑,后人不要当偶发神 bug 重新踩。

### 14.1 Sticky Noop 后端 + 进程级 refcount

- `BGFXAdapter` 进程级 ref-count:同进程里首次 `initialize(Backend::Noop)` 锁 Noop,后续任何 `initialize(Backend::* | Auto)` 都返回 invalid(由 `57908fd` 一类修复引入,**未证明修干净**)。
- 一旦 Noop 锁上,**该进程任何后续 Renderer 都走 Noop**,即使显式要 Direct3D11 也无效。
- 这是 sticky 而非可恢复:若想真 GPU 必须 **新开进程**(独立 test exe / 新 fixture child)。
- **CI 落地:** `AYRenderer_Test` 永远 Noop(锁 sticky);真 GPU 跑窗口 Demo(`AYRenderer_Demo` / `AYEngineIntegration_Demo`);不要试图在 Noop 锁定的进程里切到真 backend。

### 14.2 Shaderc + 多 Renderer 实例

- `Test_RenderResources::textured_material_draw_one_frame` 创建 **第二个** Renderer → `createMaterialFromPhoskia` 触发 shaderc 子进程。
- 子进程路径上的 SIGSEGV / exit 139 bisect 多次稳定出现,与 Shadow 改动无强相关(见 `docs/execution-plan.md` §5)。
- 多 Renderer / 多 shaderc 子进程的组合在 Noop + Windows 子进程 pipe 上仍有 flaky 残余。修 ABI / 加 Pass / 切 FrameContext 签名时若撞上,**先跑 §5.4 隔离实验 ≥3 次**确认是否新引入,不要默认归 pre-existing rot 草率合并。

### 14.3 测试锚点

每次 PR 必跑:

- `Test_LightingCamera`(`forward_opaque_draw_one_frame` 类的现网回归锚)
- `Test_RenderResources::textured_material_draw_one_frame`(双 Renderer + shaderc)
- `Test_PostProcess_R5Plus_*`(R5.1 wire + P2 改动)
- `Test_ShadowPass`(cut-1 + 未来 cut-2)
- `Test_UIPass_AI1`(composite + UI view 255 锁)
- `Test_RenderTargetPool`(generation、quarantine、精确键复用、预算淘汰、reset)
- `Test_UILayerRenderTarget`(复杂图元/path clip、多区域 damage、clean 单 composite、strict budget/LRU
  降级、224 次离屏 pass 溢出/跨帧恢复、resize/MSAA reset 重绘)

跑法:同一 commit **连续 3 次**全量 `AYRenderer_Test`,记录 PASS/FAIL;**3 次不全绿**则按 `docs/execution-plan.md` §5 处理,不许合并带赌的 ABI 变更。

2026-08-29 Production UI Layer/RenderTargetPool 阶段的 Windows Debug Noop 全量基线为
`3334 / 3334`。该结果验证 API、生命周期、view/submit、strict budget 和压力降级契约；四后端
36-capture 图像矩阵补充像素正确性，但仍不替代 RenderDoc capture。

### 14.4 MSVC 增量对象与内部 ABI

- 修改 Pass 类布局、显式/隐式构造函数或 `PassExecContext` 尾字段后，如果出现随机 bool、内存断言、重复构造符号或测试进程挂住，先怀疑旧 `.obj` 与新头文件布局混用。
- 本轮 DepthHaze 曾由旧测试对象携带旧的隐式构造函数，导致 `_producedThisFrame` 初值随机；加入显式构造后，链接器进一步报告同一构造函数重复定义，最终通过清理并完整重建 `AYRenderer_Test` 目标消除。
- 此类问题不得靠放宽断言或增加运行时容错掩盖。先终止精确的残留测试进程，再对目标做干净重建；调试测试保持串行，避免多个断言窗口与 exe 文件锁互相干扰。

---

## 14. 与旧版 design 的主要变更摘要

| 旧设计 | 新设计 |
|---|---|
| `AYShader` + `ShaderProgram*` | `ShaderResourcePool` + `ShaderResource` |
| `DrawItem.program = bgfx::ProgramHandle` | 仅 `RenderMaterial::shader()` |
| `BGFXAdapter::createProgram` | 删除；`pool.acquire` |
| `BGFXAdapter::setUniform(bgfx::UniformHandle, ...)` | 删除；`ShaderResource::setUniform(BindingId, ...)` |
| Phase 1 含 GBuffer + Shadow | R1 仅 ForwardOpaque |
| `material_shader_mapping` SQL | R2+ 显式 phoskia 路径；SQL 延后 |
| Renderer 内嵌 `AYShader` 对象 | 持有 `ShaderResourcePool`；`Compiler` 按需局部使用 |

---

## 15. 参考

- [AYShader README](../AYShader/README.md)
- [AYShader design §8.5](../AYShader/design.md)
- [AYDevice design](../AYDevice/design.md)
- [bgfx API](https://bkaradzic.github.io/bgfx/)
- bgfx examples：`01-cubes`（R1 几何参考）

---

## 16. 变更记录

### 2026-09-12 — 可选高级效果执行策略

- 统一 Editor/游戏配置入口，但按颜色、GBuffer 轮廓、时间历史和多阶段邻域处理的数据依赖拆分执行；
  不采用包含全部算法的 mega-pass。
- 明确 FrameGraph gate → Pass gate → Shader gate 的三级旁路；全部效果关闭时不新增 RT、GPU submit
  或 identity blit，首次资源创建保持 lazy，并允许产品 loading 阶段有选择地预热。
- Blue/Spatiotemporal Blue Noise 定位为共享采样能力，TAA Halton 投影 jitter 不随风格化设置隐式改变；
  时间反馈不得通过跳过引擎帧更新实现，Editor/UI 保持在高级效果之后。

### 2026-09-01 — FXAA Quality 修复

- 原 `fxaa_311_luma_v1` 是无低对比度 early-out 的中心/四角方向滤波，视觉上会把高频细节变软，却仍难以处理长斜边阶梯。实现先替换为 `fxaa_quality_edge_search_v2`，随后由本日色度边缘修复升级为 `fxaa_chroma_edge_search_v3`；FrameGraph、view 17、ABI、运行时开关和 `PresentSource` 事务提升契约均保持不变。
- 新 shader 先以中心和 N/E/S/W 五点共同计算亮度与 RGB 最大通道差，使用二者最大范围进行边缘门控；低对比度像素精确返回中心值。确认边缘后读取四角，以亮度/色度二阶导数共同完成水平/垂直分类，再沿切线以 1/2/4/8 像素搜索端点，最终只沿法线做一次双线性偏移采样。
- sub-pixel correction 固定为较克制的 0.50，端点完成阈值为主梯度的 0.25；质量参数通过 `fxaaQuality` 上传，保留后续接入 Render Settings 调参而无需生成 shader 变体的空间。
- FXAA 保留在既有 raw bgfx `.sc` 编译路径，作为受控兼容例外。Phoskia 已能生成 `if/else`，但仍缺少用户函数，且 material `return` 是输出槽赋值而非真正早退；直接迁移会改变非边缘 early-out 与端点搜索语义。该 raw 路径由 shaderc `windows/s_5_0` 同时覆盖 D3D11/D3D12。
- `AYRenderer_FXAA` 更新为 55/55，覆盖对比度门控、边缘方向、1/2/4/8 搜索上界、参数默认值、UV clamp 与 VS/FS 生产编译；完整 `AYRenderer_Test` 为 3661/3661。视觉 A/B 继续使用 Editor 现有 FXAA 勾选框，本刀未触碰存在并行修改的 AYEditor/AYUI。

### 2026-08-31 — Editor Transform Gizmo Overlay

- `EditorOverlayPass` 在原方向轴 view 251 之外启用 view 252，绘制选中实体的程序化 Universal Transform Gizmo；三轴平移箭头、三个平面方片、三轴旋转圆环、三轴缩放方块与中心统一缩放方块同时显示，不依赖贴图或模型资源。
- AYEditor 通过 `Renderer::setEditorTransformGizmoState` 只传输可见性、模式、Local/World、活动 handle、投影退化禁用位掩码、位置和旋转；Renderer 在 pipeline rebuild 后恢复该状态，编辑器交互与 GPU 几何所有权保持分离。
- Gizmo 尺寸按相机距离缩放以保持近似稳定的屏幕占比；Universal World 模式把平移/旋转与局部缩放拆为两个 index range/draw，前者使用单位旋转、后者使用实体旋转，Local 模式可合并为一次 draw。handle hover/drag 使用稳定数值 ID，并将命中部分高亮为黄色。
- Universal 的几何按径向分层：缩放使用约 `0.09–0.38` 的短细杆和内侧小方块，平移只绘制为约 `0.50–0.95` 的长外段细箭头，旋转环位于半径 `1.03` 的最外圈；平面手柄由实心方片改为细边框。X/Y/Z 色相仍统一表示坐标轴，操作类型由方块/箭头/圆环形状及所在层级区分。
- view 252 在 Present 后、UI 前只清 depth、不清 color，Gizmo 始终可操作且内部保持深度遮挡；动态 VB/IB 只在 Gizmo 模式、高亮 handle 或禁用位掩码变化时重建，位置/旋转变化仅更新 model transform。禁用 handle 使用保留原轴色相的 36% RGB 暗色，不依赖 alpha blending。
- CPU 拾取、投影退化判定和 Transform 约束属于 AYEditor 的 `EditorTransformGizmo`，Renderer 只消费同一禁用位掩码并给出视觉反馈，不反向参与输入。`AYRenderer_EditorOverlay` 覆盖公开状态、view 252 和 pipeline rebuild 持久化；Renderer 全量回归为 3648/3648。

### 2026-08-30 — FXAA LDR Pass

- 新增 append-only `RenderPassSlot::FXAA=16`、`FgResourceId::FxaaColor=7` 与 `FXAAPass`。默认、Deferred 和两条 Editor 管线固定为 PostProcess → FXAA → Present；旧 custom descriptor 不会被强制加入 FXAA，但显式包含 FXAA 且缺少 Present 时会把 Present 补在 FXAA 后。
- FXAA 使用稳定 view 17，`RenderViewOrder` 显式将它排在 PostProcess view 15 与 Present view 16 之间，并与 Shadow atlas 18–25、当前 UI Layer 32–242、Selection/TAA diagnostics 244/245、GBufferDebug 250、Editor 251–254 隔离。
- 输入是 display-referred RGBA8 FinalLdrColor；本节记录的初版 shader 使用 FXAA 3.11 风格 luma 方向滤波，已由 2026-09-01 的 Quality 修复取代。输入格式、UV clamp 与按 viewport 上传 inverse texel size 的契约继续保留。
- `PresentSource` 每帧先回退到 FinalLdrColor。FXAA 只有在 geometry/program/binding/FBO/attachment 全部有效并成功 submit 后才标记 FxaaColor 和提升 semantic；任何失败都由 Present 显示原 FinalLdrColor。
- 新增 `Renderer::setFxaaEnabled/fxaaEnabled`，默认开启且跨 pipeline rebuild 保持。关闭时 FrameGraph 不声明 FxaaColor，不分配目标，也不执行 FXAA draw。
- `AYRenderer_FXAA` 37/37 通过，覆盖 ABI、四条产品管线顺序、view order、runtime toggle、custom descriptor 兼容、production latch、Noop 与真实 Phoskia/shaderc 编译反射；全量 `AYRenderer_Test` 3525/3525 通过。

### 2026-08-30 — FinalLdrColor / Present 边界与后处理扩展基线

- PostProcess 从“最终 backbuffer blit”改为 FrameGraph `FinalLdrColor` 生产者：view 15 在 viewport-local RGBA8 目标完成 bloom、exposure、tone-map 与 gamma，并仅在真实 submit 后发布 current-frame production latch。
- 新增 append-only `RenderPassSlot::Present=15`、`FgResourceId::FinalLdrColor=6` 与 `FgSemantic::PresentSource=4`。旧 custom descriptor 若含 PostProcess 但没有 Present，会在配置时补入兼容边界。
- PresentPass 使用 view 16，只负责把本帧有效的 PresentSource 拷贝到默认 backbuffer 的 Game View rect。PostProcess 与 Present 共用 `FullscreenPassGeometry` 实现，资源仍由各 Pass 独立拥有和销毁。
- 默认/Deferred/Editor 管线均固定为 PostProcess → FXAA → Present；EditorOverlay 位于 Present 后、UI 前，view 251 负责方向轴，view 252 后续启用为 Transform Gizmo。选中轮廓在 Transparent 阶段使用 view 244/253/254：244 以未 jitter 投影写稳定 Alpha silhouette，253 以 jitter 投影和场景深度写 RGB visibility，254 在 Present 后按各自栅格取样并重建固定两像素外边界，避免选中框进入 TAA history 或随 jitter 覆盖率抖动。显式 view order 同时避开 FXAA 17、Shadow 18–25、UI Layer 32–242、TAA diagnostics 245 与 GBufferDebug 250。
- FrameGraph 新增通用 `markProduced/producedThisFrame` latch 与 semantic 级查询，`beginFrame` 与 shutdown 清零，防止复用物理 handle 时 Present 读取上一帧目标。测试覆盖 ABI、管线顺序、view 区间、Noop、latch reset 和生产 Present shader 编译。
- MSVC Debug 定向重编后 `AYRenderer_Test` 为 3429/3429；`AYEditorShell_Demo` 完成重新链接。为规避历史 stale `.obj` 问题，本轮只清理了 `AYRenderer_Test` 对象目录，没有执行全引擎 clean。
- 该边界为 FXAA、ColorGrading 等后 tone-map Pass 提供稳定插入点；TAA/MotionBlur/DOF 仍需先完成 motion/history/depth 契约，不在本刀混入。

### 2026-08-29 — Production UI Layer 与共享 RenderTargetPool

- Renderer 新增唯一的 renderer-wide RenderTargetPool；FrameGraph 和 UIRenderBackend 共用，按精确
  descriptor 复用 generation lease，并提供两帧 quarantine、LRU best-effort 预算、reset/shutdown。
- Pool 新增 strict acquire/预算 miss/peak bytes；FrameGraph 保持 soft acquire，UI target 不能新增
  超预算 storage。UI Layer backing 改为懒申请，压力下撤销 LRU backing、保持逻辑 handle 并同帧降级。
- FrameGraph 的 owned target 从直接创建/销毁迁移为 pool lease，standalone 测试仍可使用内部 owned pool。
- UIRenderBackend 完成 RenderTarget 和 Layer 全生命周期、纹理/blit、透明/color/preserve clear；
  当前 offscreen view 为 32–242，主 view 255，并保持 target transition batch barrier 与状态恢复。
- AYUI root 主树可 opt-in retained pixel layer；clean frame 单 composite，overlay/drag visual 即时叠加，
  显式 dirty rect 局部清除/replay，无范围 dirty、resize/device reset 全量重绘，能力或 paint 失败同帧回退。
- AYUI damage 扩展为最多 8 region 与 70% full 阈值，并支持 Always/Auto subtree Layer；backend 暴露
  repaint/cache/pool/pressure 统计和可调 UI budget。
- Noop 回归覆盖复杂 gradients/SDF/nine-patch/vector fill/stroke/nested path clip、pool 回收和
  partial damage、strict budget/LRU 压力、224 次离屏 pass 溢出恢复、resize/MSAA reset；当前 Windows
  Debug 全量 `3334 / 3334`。
- UI 目标的 point/linear sampling 纳入 pool 精确键；保留四参 framebuffer 入口并增加五参重载，
  避免增量对象 ABI 断裂。Layer 改用 coverage-correct alpha 与 premultiplied composite，gradient clip
  按原 bounds 重映射颜色。
- Auto 与显式 D3D11 在 1.0×/1.5× 下完成 10 场景真实纹理矩阵：immediate 30、full Layer 31、
  clean Layer 1、partial Layer 11 draw calls；语义差异最多 1 LSB，clean reuse 字节精确。
- D3D11 图像门禁扩展为 36 次 capture，新增透明 Layer、group/nested opacity、三种高级 blend、
  resize/动态 DPI、device/MSAA reset lease recovery 与 Transparent/Color/Preserve partial clear。
  该矩阵定位并修复小数 Layer origin 像素中心错位、高级 blend alpha 方程错误和半透明 Color clear
  未 premultiply 三项真实 GPU 缺陷。D3D12/Vulkan/OpenGL 随后通过同矩阵；跨后端验证另外定位并
  修复 D3D12 shaderc profile、capture DPI/真实 HWND resize、OpenGL RT V 翻转及 glyph 半像素覆盖。

### 2026-08-28 — GBuffer v3 冻结，进入 LightingPass 审核

- GBuffer 附件和打包索引收敛到 `GBufferLayout`，颜色 MRT 保持 160 bpp。
- 增加 `producedThisFrame()` 消费契约，防止冷启动/缩放/失败帧误读旧附件。
- StandardLit/Unlit 通过 RT2.a 与 AO 打包，RT3.a 独立保留 Geometry Coverage。
- 保留 RT2 WorldPosition；在跨后端 GPU 验证前不启用 Depth 重建。
- 当时暂不新增 Velocity RT。2026-09-01 增加独立、按需的 `MotionVectorPass`，GBuffer MRT 在该阶段保持 160 bpp。
- 2026-12-03 将 RT2 升至 RGBA32F、RT3 升至 RGBA16F，当前颜色 MRT 为 256 bpp。主 GBuffer 与 Decal 目标共用格式表。见 [GBuffer 当前契约](docs/gbuffer-current.md)。

### 2026-08-28 — LightingPass 第一轮审核

- 审核时结构是一个 view 8 的全屏光照 Pass：消费四个 GBuffer 颜色附件、Skybox/环境立方体、`SceneLights` 与 `ShadowPass`，当时输出独立 `RGBA8` LightingOutput；后续第二轮已升级为 `RGBA16F`，2026-08-29 又将 SSAO 调整为 Lighting 的前置 ambient 输入。
- 正向项：`GBufferPass::producedThisFrame()` 输入门禁、Lighting 自身逐帧产出门禁、冷启动/缩放前置 FBO 准备和资源销毁路径已经闭合。
- 阻断项：每光源 shadow atlas 复用同一 bgfx View 修改 view transform/scissor，且上传给 Lighting 的数组保存的是 View 而非 ViewProjection；Spot caster 还读取了 `Light::direction` 而不是 `spotDirection`。
- 高优先级项：多光源 PBR 只有槽 0 计算镜面项；阴影 shader 每像素静态执行 81 次采样；atlas 投影范围与 PCF tile 边界不严；未使用槽位会计算等边界 `smoothstep`；LightingOutput 为 LDR，曝光/tonemap 前已截断高光。
- 验证现状：B5/B5.5/B7 三组 220/220 断言通过，但本次运行未配置 shaderc，测试允许 program acquire 失败，且大多只验证字符串/契约；不能替代 D3D11/12 实机编译与 GPU capture。

### 2026-08-28 — LightingPass 第二轮按序修复

- Shadow atlas 生产端使用 view 1 整图清理、槽位独立 view 18–25 按 tile viewport/scissor 写入，并通过每帧 view order 保证其先于 resolve 与 Lighting；每槽分别保存 View、Projection 和 ViewProjection，Spot caster 使用 `spotDirection`。
- Shadow 只在当前帧实际生产并 resolve 后可采样；现代 `SceneLights` 无受支持 caster 时不回退旧关键光，legacy 单光路径统一发布为槽 0 全图采样契约。
- Lighting 上传精确 `activeLightCount`，未使用灯槽写入有限中性值，输入 light 参数做非有限值和范围清洗；8 个灯槽均执行完整 Cook-Torrance GGX，而非仅槽 0 有镜面项。
- Shader 按 shadow caster 数量与 PCF 开关生成变体：无阴影 0 次 shadow sample，硬阴影每槽 1 次，PCF 每槽 9 次；删除重复 legacy 关键光采样。
- Atlas 投影增加 clip.w、局部 UV 与参考深度门禁，PCF 中心限制在 tile 内侧 1.5 texel，避免跨 tile 污染；采样 texel 使用实际 4096 atlas 尺寸。
- LightingOutput、BloomBright、BloomBlurA/B 与 HazeColor 统一为共享 `RGBA16F` HDR 中间格式，最终 tone map/gamma 仍由 PostProcess 执行。
- 新增 `AYRenderer_LightingAuditRound2` 回归组，覆盖 HDR 格式、view 保留区、采样次数、无阴影公共计算裁剪和四类实际 Phoskia 变体 IR；定向 Lighting/Skybox 旧缓存键断言已同步。
- MSVC Debug 构建通过；`AYRenderer_Test` 全量 2936/2936 通过。该结果仍不替代真实 D3D11/12 shader 编译与 RenderDoc capture。
- 尚未关闭的生产门禁：真实 D3D11/12 shader 编译与 RenderDoc capture；Point 光全向阴影仍不支持，Spot caster 暂用 scene-fit 正交投影而非透视锥体。

### 2026-08-28 — TransparentPass 第二轮按序修复

- Forward 路径继续写入 scene FBO；Deferred 路径在 view 9 借用 LightingOutput 颜色附件和 GBuffer 深度附件组成缓存 FBO，透明对象只读深度、不写深度。GBuffer/Lighting 任一未在当前帧有效生产时直接 fail-close，不再退化到错误目标。
- 排序契约固定为显式 `sortKey` 降序优先、相机距离平方降序次优先、完全相等时保持输入顺序，并使用 `Sequential` view mode 保证 CPU 提交顺序不被重排。
- 抽取共享 `SceneLighting` 打包/上传路径供 Lighting 与 Transparent 使用；内建透明 PBR 支持 8 个 Directional/Point/Spot 灯完整 Cook-Torrance BRDF、caster-first 每光源 shadow atlas、tile 安全采样与环境立方体 IBL。
- 修正混合状态：straight 与 premultiplied alpha 均使用独立 alpha 通道 `ONE / INV_SRC_ALPHA`，additive 通过 `ZERO / ONE` 保留目标 alpha；所有透明模式统一 `LEQUAL` 且禁用深度写入。
- Transparent 借用 FBO 按颜色/深度句柄缓存，并在管线重配、resize、MSAA 修改与 shutdown 前主动销毁，避免持有已失效的生产者附件。
- 内建 PBR 已通过 Phoskia IR、Linux GLSL 430 与 Windows s_5_0 编译检查；新增/更新 Transparent、PBR 与共享灯光测试，相关回归均通过，手动使用当前 Ninja/MSVC 参数链接的 `AYRenderer_Test` 全量为 2987/2987。
- 尚未关闭的生产门禁：真实 D3D11/12 RenderDoc capture；传统 alpha 仍依赖排序，不提供 OIT；透明物体不写 GBuffer，因此 SSAO、轮廓和其它只消费 opaque GBuffer 的效果仍按 opaque 深度语义工作；DepthHaze 对内建透明 PBR 单独按 fragment world position 处理，自定义透明 shader 需要声明可选 haze uniforms；Point 全向阴影和 Spot 透视锥体阴影沿用 LightingPass 的后续能力项。

### 2026-08-28 — BloomExtract/BloomBlur 两轮审核与按序修复

- 架构固定为三个 FrameGraph 半分辨率瞬态目标：`BloomBright`、`BloomBlurA`、`BloomBlurB`。Pass 自身仅持有全屏几何、shader 和临时 attachment handle；A/B 的生命周期重叠，禁止物理 alias。view 顺序为 Extract 10、BlurH 11、BlurV 12，PostProcess 仍在 15。
- 数据流为 `Forward sceneFbo / Deferred LightingOutput → BloomExtract → BloomBright → BlurH → BloomBlurA → BlurV → BloomBlurB → PostProcess`。Forward scene FBO 与 Deferred LightingOutput 均优先申请共享 `RGBA16F` HDR 格式；不支持时由 BGFXAdapter 按候选格式安全降级。
- Extract 在 scene-linear HDR 上执行中心加四角共 5 次采样的 Karis 权重降采样，再以 `threshold` 与 fractional `softKnee` 提取高亮；Blur 使用线性过滤折叠的高斯核，每轴 5 fetch，替代原先每轴 9 fetch。
- Bloom 被视为单一完整能力：strength 必须为有限正数，且 Extract/Blur 均存在并启用，才声明三个 FG 资源；任一阶段缺失或禁用时零分配。strength、threshold、soft-knee 对负数、NaN、Inf 做统一清洗。
- Extract 与 Blur 每帧先清除 `producedThisFrame`，仅在真实 submit 后置位。Final 只有在 Blur 本帧生产且 `BloomSource`/attachment 均有效时才保留非零 strength；fallback sampler 仍绑定合法纹理，但 strength 强制为 0，避免旧帧采样和 `raw + scene * strength` 双亮。
- Bloom 与 scene color 在曝光前保持同一线性空间，Final 主 shader 使用 `(scene + bloom * strength) * exposure` 的等价组合后再 tone map/gamma；独立最小 fallback 只做 sceneColor blit，不依赖 bloom、曝光或 tone-map 语法。
- 测试直接检查生产 shader 字符串，不再维护易漂移的测试镜像；覆盖完整链 truth table、逐帧 fail-close、参数边界、HDR 格式、采样数/offset、binding 与曝光合成。精确生产源已手动通过 Phoskia IR、Linux GLSL 430 和 Windows s_5_0 检查；稳定全量 `AYRenderer_Test` 为 3022/3022。
- 可选后续优化按收益排序：先做真实 D3D11/12 capture 和阈值/曝光标定；需要更宽光晕时升级为多级 downsample/upsample 金字塔；再考虑 quarter-res 质量档、lens dirt、anamorphic streak 或 temporal stabilization。现阶段不引入多级链，避免在没有 GPU 基线前增加 RT、带宽与调参维度。
- 仍未关闭的生产门禁：真实 GPU capture、边缘采样/resize 观测、RGBA16F fallback 后的视觉降级验证；当前为单层半分辨率 Bloom，不具备多尺度光晕。

### 2026-08-28 — DepthHaze 两轮审核与按序修复

- 架构收敛为 FrameGraph 所有的全分辨率 `RGBA16F HazeColor`；DepthHazePass 自身只持有全屏几何、shader/binding 和 `producedThisFrame` latch。原 `HazeHalf` 数值 ID 4 保留为源码兼容别名，新代码统一使用 `HazeColor`。
- Deferred 数据流固定为 `GBuffer → optional SSAOTexture → LightingOutput + RT2 WorldPosition + RT3 GeometryCoverage → HazeColor → Transparent → Bloom → PostProcess`。显式 bgfx view order 保持稳定 ID 的同时强制 `SSAO(14) → Lighting(8) → Haze(13) → Transparent(9) → Bloom(10–12) → PostProcess(15)`。
- RT3.a 明确表示 geometry coverage：有几何像素按相机到 world position 的指数距离雾计算；无几何背景按无穷远策略接收完整请求强度，不再把清屏 world position 误判为近距离表面。
- SSAO 只在本帧实际产出且 semantic/attachment 有效时由 Lighting 消费，并仅衰减 StandardLit 的环境/IBL 项；DepthHaze 与 PostProcess 均不再读取 SSAO，因此 direct、emissive、unlit 与雾散射不会被整屏乘暗。
- PostProcess 删除独立 `hazeTexture` 与二次 haze composite，直接把本帧有效的 HazeColor 提升为主 scene source；Bloom 从同一 HDR source 提取。DepthHaze shader、PostProcess 主/回退 shader 均直接通过 Phoskia 与 Linux GLSL 430 编译验证。
- Transparent 在 opaque haze 后写回同一 HazeColor 并借用 GBuffer depth；内建 PBR 用 fragment world position 计算透明雾。Alpha 路径注入雾色，Additive 路径只按透射率衰减，避免凭空增加能量；ForwardOpaque 每次清零可选 haze uniforms，防止共享 program 状态串帧。
- strength/density/color 统一清洗 NaN、Inf 与负值；Pass/producer/backend/viewport 任一缺失时不声明资源或不提交。GBuffer、Lighting、SSAO、Haze 与 Bloom 的逐帧 latch 在图构建前统一复位，消费者不再把“句柄仍有效”误当成“本帧数据有效”。
- MSVC Debug 干净构建通过；四组 DepthHaze 定向契约 131/131，通过真实 shader 编译与 view-order 检查后，`AYRenderer_Test` 在同一代码上连续三次 3052/3052 全绿，未再出现断言窗或挂起。
- 可选优化顺序：先以 D3D11/12 capture 标定天空、地平线、轮廓边缘和透明叠层；确认带宽成为瓶颈后再评估 half/quarter-res + 双边上采样；待 GBuffer 深度重建方案成熟后可移除 RT2 WorldPosition；只有确有体积光需求时再升级 froxel/temporal volumetric fog。
- 剩余限制：自定义透明 shader 若不声明可选 haze uniforms 将保持未雾化；当前是解析式距离雾，不支持局部体积、光束或时间积累；全分辨率 HazeColor 增加一轮 HDR 读写，仍需真实 GPU capture 定量验收。

### 2026-08-29 — SSAOPass 审核与按序修复

- 架构固定为 Deferred-only 的 `GBuffer → SSAO → Lighting`：SSAO view 14 读取 RT2 world position、RT1 encoded normal 与 RT3.a geometry coverage，写入 FrameGraph 所有的全分辨率 `RGBA8 SSAOTexture`；R 保存遮蔽率，A 保存中心 coverage。Lighting view 8 是唯一消费者。
- 修正 coverage 来源：不再把 RT2.a 的 material AO/model 打包值当作几何有效位；中心与每个 kernel tap 均读取 RT3.a，天空/越界采样 fail-close。
- 8-tap kernel 以 GBuffer normal 构造 TBN，并按像素哈希旋转；样本从近到远分布于法线半球。遮挡比较使用符号无关的 `abs(view-space Z)`，bias 为固定视空间单位，不再比较相机径向距离或按距离放大 bias。
- 参数入口和逐帧广播统一清洗：strength 限制到 `[0,1]`，radius/bias 拒绝负值与 NaN/Inf，逐帧 bias 再限制到 radius。完整 gate 要求 SSAO/GBuffer/Lighting 三个 Pass 均存在且启用、后端与 viewport 有效、strength/radius 非零；否则不声明 SSAOTexture。
- 合成所有权收敛到 Lighting：coverage-aware 五点过滤后，AO 只乘 StandardLit ambient/IBL；direct、emissive 与 Unlit 保持不变。DepthHaze/PostProcess 删除 SSAO sampler、uniform 与重复滤波，避免整屏乘暗和有雾/无雾路径不一致。
- `producedThisFrame` 在每帧和每次 execute 起始清零，仅真实 submit 后置位。管线重配 `pipeline.clear()` 前和 Renderer shutdown/adapter teardown 前都显式销毁 SSAO 全屏 VB/IB 与 program/binding，关闭重启后的 stale handle/ABI 断言窗口。
- D3D11 复核发现关闭 SSAO 时，中央 FrameGraph gate 会正确省略 `SSAOTexture`，但 Deferred 管线仍会调度已挂载的 SSAOPass，旧实现先 resolve 目标再检查完整链状态，从而持续误报 `SSAOTexture resolve invalid`。现由 FrameGraph 与 Pass 共享完整 `selectSsaoStage()`：关闭/零强度/零半径、GBuffer/Lighting 缺失或禁用、零视口均在 resolve 前静默返回；开启后日志已确认 `SSAOPass first dispatch`，目标分配本身正常。
- 测试改为直接消费生产 shader：覆盖参数非有限值、完整链 truth table、RT3 coverage、TBN、view-Z、ambient-only 所有权、Haze/PP 无重复 SSAO、cache key、latch 与 teardown 顺序，并实际执行 Phoskia + Linux GLSL 430 编译；不再用 `CHECK(true)` 或测试内复制 gate 形成假绿。
- 修改 `PostProcessPass` 私有布局后的增量产物曾在 `FinalPPPass_S1c` 触发 `Stack around the variable 'pass' was corrupted`；同一配置完整 clean rebuild 后该套件 46/46 正常退出，确认是新旧 `.obj` 混用导致的 ABI 污染，不是 SSAO shader 越界。随后 SSAO 161/161、Lighting 32/32、DepthHaze 64/64 定向回归通过，最终 MSVC Debug 全量 `AYRenderer_Test` 为 3095/3095，未再出现断言窗或异常退出。
- 暂不实施的可选优化：half-resolution + depth/normal-aware bilateral upsample、`R8` 单通道目标、由 depth 重建 view position、蓝噪声/temporal accumulation 与 GTAO。先用 D3D11/12 capture 测量 SSAO 带宽、边缘 halo、噪声和参数尺度，再按收益选择，避免在无 GPU 基线时同时改变格式、分辨率和算法。

### 2026-08-29 — PostProcessPass 审核与正确性收敛

- 截至该轮，PostProcess 已固定为最终全屏 composite 且不拥有私有 FBO：输入由共享 `SceneColorPipeline` 选择 Forward `sceneFbo`、Deferred `LightingOutput` 或本帧有效的 `HazeColor`。当时输出仍直接写默认 backbuffer；该输出边界已在 2026-08-30 被上方 FinalLdrColor/Present 架构取代。
- `SceneColorPipeline` 成为 Haze、Transparent、Bloom 与 PostProcess 的共同路由所有者；`PostProcessPass::selectSourceFbo` 只保留兼容转发，避免其它 Pass 依赖最终合成类的私有策略。
- Pass 本地生命周期仅包含 fullscreen VB/IB、ShaderResource 与 binding。Renderer 在 `applyPipelineDesc()` 的 `pipeline.clear()` 前以及 shutdown 的 shader pool/adapter teardown 前显式调用 `destroyResources()`，关闭重配和 shutdown→initialize 的 stale numeric handle 路径。
- 主 Shader 删除未消费的 `uTime` ABI。Exposure 在 `[0,64]`、Gamma 在 `[0.1,8]` 内清洗；NaN/Inf 使用中性默认值，并在公开 setter、FrameContext 广播和 Pass 上传三层 fail-safe。
- 原先与主 Shader 几乎同构的 fallback 改为只声明 `sceneColor` 的独立最小 blit；fallback 可见时仍每 120 帧尝试恢复主程序，两者都失败时也不会逐帧调用 shaderc。
- ForwardOpaque 在设置 scene clear 后显式 `touch(viewId)`，保证场景列表非空但没有有效 opaque submit 时仍写入本帧清屏色，PostProcess 不再采样上一帧 scene FBO。
- `PostProcessPass` 构造/析构改为 `.cpp` 唯一定义，避免 Visual Studio 增量构建从旧测试对象选择按历史类尺寸生成的 inline COMDAT；本轮已用链接器符号定位并定点重编相关 AYRenderer 测试对象，没有执行全引擎 clean。ForwardOpaque 的 initialized gate 同时前移到 `setViewMode` 之前，修复未初始化 bgfx 下的旧 R5Plus pipeline 挂起。
- 测试不再维护 PostProcess Shader 的本地镜像或用故意编译失败代替生产编译；主/回退源码直接从运行时代码导出，覆盖 binding、cache key、参数边界、共享路由、bounded retry、teardown 顺序与 Forward touch。
- PostProcess 定向回归全部通过：R51 Smoke 2/2、R51 62/62、FinalPP S1c 54/54、P0 13/13、F5 27/27、R5Plus 19/19、B6 SourceFbo 9/9，并通过相关 Bloom、DepthHaze、SSAO 与 AuditP5 回归。最初 3 个 UI Layer 容量断言把“每帧 224 个 offscreen pass”误写成“同时持有 225 个共享 framebuffer”；改为在同一有效 Layer 上隔离验证 view 分配并锁定 26/249/224 常量后，MSVC Debug 全量为 `3211 / 3211`。
- 暂不加入 dithering、精确 sRGB OETF、HDR swapchain 输出、额外 tone-map 算法或多级 bloom；先完成 D3D11/12 真机 Shader 编译与 RenderDoc capture，再按 banding、色彩管理和性能数据决定。

### 2026-08-30 — LUT ColorGrading Pass

- 新增 append-only `RenderPassSlot::ColorGrading=17` 与 `FgResourceId::ColorGradedColor=8`，固定在 `PostProcess → FXAA → ColorGrading → Present`。复用已释放的 legacy view 4，并通过显式 `RenderViewOrder` 排在 view 17 与 view 16 之间，不侵占 UI 26–255 区间。
- LUT 使用 portable `texture2d`：32³ RGB cube 按 blue slice 横向展开为 `1024×32 RGBA8`，R/G 由硬件双线性过滤，B 在 shader 中对相邻 slice 显式插值。内置 Neutral/Warm/Cool/Cinematic 四种程序化预设；Renderer 默认关闭、Warm、0.75，强度和非法枚举均在公开入口清洗。
- FrameGraph 只在 enabled、非 Neutral 且强度大于零时声明 ColorGradedColor。Pass 读取当前 `PresentSource`，因此 FXAA 关闭/失败会自然回退 FinalLdrColor；仅在 LUT、程序、binding、geometry 与 submit 全部成功后标记本帧产物并提升 semantic。
- LUT 仅在预设变化时重建；fullscreen geometry、LUT texture、program/binding 在管线重建和 shutdown 的 adapter teardown 前显式销毁，shader 获取失败使用 120 帧有界重试。当前未提供外部 `.cube`/图片 LUT 资源导入。
- 视觉验证修复将 Neutral 明确标为 bypass；Editor 从 Neutral 开启时自动提升到 Warm，并迁移历史 `enabled + Neutral` 偏好。Pass 增加首次成功 dispatch 记录，并把 PresentSource 与 ColorGradedColor resolve 失败拆成独立诊断。
- 真实 D3D11 日志曾显示 SSAOTexture 与 ColorGradedColor 同时 resolve 失败。共享 RenderTargetPool 现于底层 framebuffer 创建失败时，只淘汰一个已越过两帧 quarantine 的 LRU 空闲目标并重试一次；不会回收 active lease，也不会破坏 in-flight 安全边界。定向重编 stale `FgResource.cpp.obj` 与 `RenderPipeline.cpp.obj` 后 ColorGradedColor 分配恢复；SSAO 报告随后确认是关闭状态的调度误报，开启时目标可正常分配和 dispatch。
- D3D11 随后暴露出 Linux/GLSL 门禁未覆盖的 shader 错误：Phoskia HLSL emitter 将 `clamp(vec3, vec3, vec3)` 结果错误推断成标量，使 `scaled.z` 在 `s_5_0` 编译失败。LUT 坐标现拆为 `scaledX/Y/Z` 标量，cache key 提升为 `color_grading_lut2d_32_v2`，并新增 Windows `s_5_0` 实编译回归。
- `Test_ColorGrading` 覆盖 ABI、产品管线/view 顺序、参数持久化与清洗、自定义管线兼容、LUT 布局、semantic 成功后提升、Noop/双重销毁、GLSL 与 D3D `s_5_0` 生产 Phoskia 编译及 binding 反射；定向 55/55，MSVC Debug `AYRenderer_Test` 全量 3623/3623。
- 增量构建先后捕获到 `AYRenderer.cpp.obj`、`FgResource.cpp.obj` 与 `RenderPipeline.cpp.obj` 早于对应私有头，旧对象混用还会触发测试栈损坏。最终只清理并重建 `AYRenderer` 库及 `AYRenderer_Test` 对象目录，未清全引擎；全量回归不再出现内存写入断言。新 Demo 运行日志已确认 `[ColorGradingPass] first dispatch ... preset=3 strength=0.74`。

### 2026-07 — 引擎闭环（R4 + Engine）

- `RendererSubSystem`：GameLoop 子系统，单线程 `renderFrame` callback。
- `RenderSystem`（AYEntity）：ECS → `RenderScene` → `ForwardOpaquePass`。
- Demo：`AYEngineIntegration_Demo` 验证全链路。

### Bootstrap / Shutdown

| API | 说明 |
|-----|------|
| `setBootstrapWindow` | Win32 HWND + 分辨率（`initialize` 前） |
| `setBootstrapShaderDumpDirectory` | Phoskia 中间产物 dump（`initialize` 后写入 pool） |
| `RendererSubSystem::shutdown` | 先 `setRenderCallback({})`，再 `Renderer::shutdown()` |
| `GameLoop::shutdown` | Demo 退出前调用，逆序关闭子系统 |

### AYShader 协作修复

- `ShaderResourcePool::Impl` 的全局 pool registry 改为 **intentionally-leaked** 堆 map，
  修复进程退出时 `unregisterPool` 访问已析构 static map 的 AV（C0000005）。

### 依赖模块同步

- **AYEntity**：`bootstrapModule()`、`SparseSet` 指针语义（见 AYEntity `design.md` §15）。
- **AYCore**：`AYCore/CoreSerializer.h` 提升属性宏。
- **AYSerializer**：`SerializerFor<T,void>` 默认 reflect 路由（见 AYSerializer README §变更记录）。

### 下一步

TAA 保持固定输出网格、RGBA16F 运动与历史存储、3×3 速度膨胀、逐 tap 历史验证和失败帧联动失效。
当前 [深度与斜率编码](docs/taa-depth-precision-20261203.md) 使用透视互补深度与正交 NDC，
在容差中同时计入栅格误差、图元覆盖斜率和半精度存储误差。投影类型切换清除历史。
静止收敛、相机运动、动态角色、对象生成/删除、Edit/Play 切换和透明边界仍属于 Editor 集成验证范围。

## Editor diagnostic lines (2026-10-15)

Renderer::setEditorDebugLines owns a finite, bounded world-space ABGR line
batch. Invalid batches preserve prior state; empty clears. The default x-ray
route uses the unjittered main viewport camera in EditorOverlay after Present.
setEditorDebugDepthTest(true) routes the same owned geometry through
TransparentPass while scene color and depth are paired, using the scene's
jittered projection and LEQUAL, with no depth writes. Forward and deferred
pipelines use their existing scene/borrowed color-depth attachments.

Both routes share the cached line geometry/shader implementation, release GPU
resources through renderer teardown and preserve settings across pipeline
rebuilds. The built-in editor uses editor pipelines; generic game pipelines
omit the post-Present x-ray pass. Camera-specific sprite-overlay routing is
not part of this API. Tests: AYRenderer_EditorOverlay and the opt-in real D3D11
AYRenderer_PhysicsDebugGpu pixel fixture (colors, clear, forward/deferred occlusion).

## Debug content extension (2026-10-15)

Opt-in setDebugCaptureEnabled/debugSnapshot copies the last main render: up to1024 draw classifications, mesh bounds, borrowed SceneLights values and produced shadow projection matrices. DrawItem appends optional Entity/World provenance. Visibility comes from the real frame-list classification; shadow casters remain independent. Deformed bounds are labeled bind-pose. This ordinary mesh entry exposes no LOD index; unrelated Avatar LOD policies are not inferred. Turning capture off clears observations; preview/multiview rendering does not overwrite the main snapshot.

Module-local regression sources were updated. Runtime tests and interactive editor acceptance are deferred by the current task request; previous validation reports cover the earlier baseline. These changes remain uncommitted until focused runtime checks are requested and pass.

## Extended diagnostic observations (2026-10-15)

UIRenderBackend::debugClip exposes the actual effective logical rectangular clip and stencil/path depth during an active frame through the optional UI backend observation seam. It returns invalid outside a frame; it does not infer path outlines. Screen diagnostics render through UI while world diagnostics retain the existing renderer debug line path.

Regression sources are included. Runtime tests and interactive editor acceptance are deferred for this content task; untested changes remain uncommitted.


### 主视口背景与 Forward PBR 修正（2026-10-19）

ClearDesc 从两种 begin frame 入口复制清洗到 Impl-owned sceneClear，再在 render 时送入
ForwardOpaquePass/LightingPass sidecar；不增大 FrameContext/PassExecContext POD。
Forward 清场保留 host RGB/alpha，Deferred 用 sceneBackground RGBA 和 skyMix.y 判断有效天空；
背景匹配 BGFXAdapter 的8位清屏量化，避免同色浮点/字节两条路径产生偏差。
LightingOutput alpha 由背景alpha/天空opaque/表面opaque组合；coverage只读 RT3.a，
SSAO、Haze、SSR、TAA 不再需要也不得把 scene alpha 当作几何覆盖率。
Composite view0 恢复 backbuffer，解除前一 Forward FBO 绑定，不让窗口清屏误写入场景附件。

ForwardOpaque 原来只上传 lightDir/lightColor，PBR的 Lights 数组和 activeLightCount 未赋值，
导致实际仅剩0.03基础环境光；现复用 SceneLighting 的 pack/upload 与阴影 atlas。
bindMaterialEnvironment 从 Transparent 抽取到同一内部模块，两种材质 Pass 共用，不复制逻辑。
Deferred 无IBL环境项改为与现有 PBR相同的 albedo*(0.03+cube)*AO；IBLv2物理积分路径不变。
Lighting shader 版本为 lighting_v34_scene_background_pbr_parity，生产catalog仍67项。
画廊以同一内置PBR和完整法线/切线/UV比较。不同自定义shader、SSAO/SSR等路径专属能力
仍可产生有意差异；不将全场景像素逐字节相等作为管线契约。

### AnalogDisplay composition (2026-10-19)

Display simulation is an independent post-color stage, not three repetitions of palette/print mapping
for chromatic samples. Slot27/view52 reads the produced PresentSource and publishes DisplayColor33
only after submit. It shares PresentationStage's resource safety check with color and outline.
The shared helper owns no GPU resource and contains no effect algorithm. Default off/identity has no node/lease/draw.
The shared procedural noise function uses bounded integer-domain float arithmetic rather than sin hashes;
it is seeded grain and is not a blue-noise provider. The view-local physical mask is independent of warped image UV.
Look v2 adds a strict display object; v1 migration fills display disabled. No runtime-history data is serialized.
## 2026-10-18 聚合点阵表面光与变焦光通

`buildEmissivePointLights`（EmissivePointCloud.h）把最多65536个有限HDR点按世界网格合并，
稳定ID决定累加顺序，线性RGB功率相加，亮度加权求中心，范围为配置range加本单元最大偏移
并限于10000。cellSize[.01,10000]、range[.01,1000]、intensityScale[0,100]；
最多64个候选灯使用有界堆，亮单元优先、相同亮度按单元坐标排序；输入排序与视锥预算不改变结果。
已按稳定ID排序的点阵以哈希网格平均O(N)聚合；任意顺序输入先按ID排序，O(N log N)。
点到单元映射与稀疏累加器为O(N)，候选灯临时存储O(maxLights)，没有逐点SceneLight。
超过1e9的单元RGB分量夹取，clampedCells显式报告；非法数据/重复ID不替换输出及统计。

setPerformanceLights现在接收Spot和仅表面Point，仍共享256项/表面预算；Point要求
volumetric=0、Open、无阴影且constantFlux关闭，使用球形范围AABB/scissor和同一GGX通道，
不扩大旧八灯ABI，不产生体积光。EmissivePointCloud本身仍只提交可见发光；聚合需宿主显式接入。
这不是逐点GI，不能表达遮挡或网格跨界的连续变化；预算排名变化也可跳变。

PerformanceLight.constantFlux默认关闭，开启时performanceLightFluxScale按
(2-cos(2°)-cos(3°))/(2-coneCosInner-coneCosOuter)缩放表面和体积强度。
这是smoothstep角度轮廓的解析归一化；Gobo/iris仍损失光通，有限口径近场不是物理光学。

## 2026-10-19 可见灯具发光口

`FixtureEmitters.h`提供显式的`FixtureEmitters::append`，输入与主视图相同的
PerformanceLight灯包、view/projection和viewport。`buildFixtureEmitterBatch`是可离线测试的
准备函数，最多256灯/1024顶点；非法灯包、相机和设置不替换输出/统计。
仅Spot且apertureRadius>0、intensity>0生成圆形平面，随灯具轴朝向，背面不出光。
Point和旧版零口径不自动造灯泡。发光口按iris收缩；核心/外场余弦轮廓和constantFlux与灯束一致，
可选offAxisGlow提供很弱的前半球镜片辉光，不在背面添加屏幕贴片。

近似辐亮度为intensity/出光口面积×radianceScale×角度权重，保留线性HDR颜色；
不对已分辨发光面再施加平方反比。默认.75px最小足迹按面积修正能量，最大RGB默认10000，
允许[1,60000]，超限在介质透射和足迹能量修正前夹取并计入clamped，避免高亮饱和吞掉雾衰减。radianceScale[0,100]、
minimumPixelRadius[0,4]、offAxisGlow[0,1]均为显式呈现参数，尚非标准光度单位标定。

资源复用现有ParticleUnlit生产材质，圆盘纹理64×64，最多一个CPU批次/绘制；
Additive、深度测试、不写深度，服从不透明场景的完整/部分遮挡，再进入现有Bloom/曝光链。
因Transparent在体积之后，发光口自行读取Renderer的VolumetricSettings：均匀介质解析透射，
局部盒/动态密度用最多16次中心视线积分，使用相同噪声时间与边缘淡出。该近似不做逐像素介质积分。
未生成独立屏幕眩光，不添加第二次散射；现有体积HG方向约定保持不变。

Renderer拥有纹理/材质/quad，借用批次活到下一次append/销毁，保留帧使用OwnedCpu；
Renderer重启后重建Facade。prepared仅为CPU候选数，GPU裁剪/深度及瞬态缓冲可减少实际像素。
尚无灯体外壳、Gobo在镜片上的真实像、镜头鬼影、星芒或物理焦面。


## 2026-10-19 光度与IES

PerformanceLight.intensityUnit支持Legacy/Candela/Lumen；Legacy保留历史表现，物理模式以米为世界尺度，
颜色按Rec.709线性亮度归一化（黑色无光），表面/体积/可见灯口共用performanceLightIntensity。
Lumen以smoothstep光锥与峰值归一化IES的有效立体角换算，iris/Gobo是后续吸收；
Candela直接指定峰值方向强度。constantFlux只对Legacy生效。有限口径近场、range截断和RGB色谱仍是近似。
illuminanceLux提供无截断无遮挡的cd×cos/r²诊断，不把显示器像素宣称为测光仪。

IesProfile::parse只接受LM-63-1995/2002/2019、Type C、TILT=NONE、ballast字段均为1；
最多4MiB/262144测量样本，严格递增角度，支持旋转/90°/180°/360°对称，360°接缝需一致。
不支持Type A/B、外部/内嵌TILT或非单位ballast；失败保留旧对象。颜色不由IES指定。
createIesTexture上传257×129线性RGBA8角度图，CPU灯口与GPU表面/体积共享坐标基；
8bit峰值归一化会量化极弱旁瓣。Host配对不可变profile与存活atlas，Renderer检查句柄后复制灯包。
有效立体角以128点余弦空间求积，水平角均值由原始采样分段线性积分；极窄IES尖峰需提高采样质量。


## 2026-10-19 距离焦平面与棱镜

focusDistance>0使用有限出光口/iris作为几何瞳孔，距焦面z处的弥散圆半径为
apertureRadius×iris×abs(1-z/focusDistance)，除以该处光束半径得到投影滤波足迹。
焦面处额外模糊为零，零focusDistance精确保留旧柔焦；图案使用有界五点瞳孔滤波，
不是衍射/像差/连续光学卷积。patternFocus仍是独立的作者柔化参数。

prismCount为1（禁用）或2..8，prismAngle[0,.35]rad，prismRotation为连续弧度。
每束保持原核心/外场发散，绕主轴倾斜并按束数分配强度；表面/烟雾/可见灯口共享方向与IES。
有限瞳孔的分束在出光口附近允许真实几何重叠；不人为挖空中心。
CPU裁剪取所有分束包围盒并集，体积解析各束交段的保守并集，再对实际每束求值。
阴影仍同一出光位置，投影外场扩大覆盖分束；非面积光阴影。
同灯仍一个表面和一个体积draw，shader最多8束，体积保留最多64步；稀疏宽分束可能欠采样，
不保证与单束相同GPU成本。五条固定Star图案射线展开，保留Shader1024迭代乘积安全门。


## 2026-10-19 相机镜头高光效果

Renderer::setLensEffects复制sanitizeLensEffects后的设置，默认关闭，非法浮点归零/合理默认并夹限。
主视图PostProcess在曝光/tonemap之前从本帧BloomBlurB读取HDR高光，产生1..4轴双向星芒、
三组镜面中心鬼影、RGB色散与可选静态程序化脏镜纹理调制。星芒按视口高宽比修正方向，
每轴16次有界采样，鬼影最多9次采样；这是一种屏幕空间艺术模型，不是衍射/镜片光线追踪。
设置开启且有效强度>0会独立启用既有半分辨率高光提取/模糊，即使Bloom贡献为0也有效。
关闭不增加RT或draw，shader跳过镜头采样。输入必须是当前帧已产出的高光；资源缺失时强度归零，
不读历史缓冲。灯口被不透明几何完整遮挡时不能生成鬼影；镜头效果可扩展到图像其他物体上。
曝光仍共享现有固定倍率/自动测光历史，lens不是第二套自动曝光。此阶段无实体镜片/灯壳几何。


## 2026-10-19 灯体与遮光几何

FixtureHousings::append显式追加不透明灯壳、镜片边框、筒形遮光罩与可选四片铰接遮光叶。
bodyLength[.5,10]、hoodLength[0,4]为出光口半径倍数，leafAngle[-.5,.5]rad为铰接角。
单位网格/材质在Renderer中共享，变更设置只改矩阵；不销毁保留场景仍引用的旧网格。
最多256灯/1536部件，灯灭保留实体，Point/零出光口跳过；非法输入保留准备输出/统计。
普通opaque深度、GBuffer与刚体批处理生效，背壳/罩/叶片可遮挡相机所见灯口。
灯壳金属为共享PBR材质，接受既有灯光/阴影；半径与方向跟随演出帧，外壳不随iris收缩。
这些是可见几何，不会重写光度/IES/Gobo或把叶片角自动转换为光束通光率；
光传播遮挡仍服从现有阴影预算/近裁剪精度，近灯口的机械挡光并非完整镜片追迹。


## 2026-10-19 有限出光口半影（PCSS）

PerformanceLight.areaShadow为可选模式，仍需castShadow与atlas槽，默认关闭保留旧硬影/2x2 PCF。
瞳孔半径=apertureRadius×iris；先搜索更近遮挡深度，线性化ShadowCaster存储的
.5+.5*(clipZ/clipW)，再估算世界半影R×(zReceiver-zBlocker)/zBlocker并过滤可见性。
SpotShadowProjection.h是阴影生产矩阵与采样侧near/far/FOV的一致入口；源投影按有限瞳孔/棱镜扩大，
覆盖近处光束口径，最大仍遵循175°FOV。接触处几何半影为零，远处/大瞳孔更柔。
areaShadowBias[0,.1]为独立世界单位偏移（默认.003），旧light.shadowBias仍只用于legacy NDC比较。
表面16、体积8个确定性分层样本，额外中心遮挡采样；搜索和过滤半径最多32个atlas像素，
夹回本灯子图，既有shadowSoftness作为过滤下限。0半径回退旧路径，采样不使用历史或随机帧噪声。
该PCSS是平行平面/平均遮挡深度近似，稀疏采样、atlas分辨率、近裁剪及半径预算会限制质量，
并非多光源面积蒙卡阴影。不会增添新的shadow atlas槽或改变旧八灯Shader ABI。
算法参考：https://download.nvidia.com/developer/SDK/Individual_Samples/MEDIA/docPix/docs/PCSS.pdf


## 2026-10-19 扩展灯透明 PBR 与独立 SSR

主视图 Deferred 透明阶段按原有后到前顺序提交 base，再追加扩展灯直接光。
复用不透明光学核及阴影绑定，包含光度/IES/Gobo/iris/焦面/棱镜/PCSS；仅标准 PBR ABI，
自定义 Unlit/粒子不强行改写。临时材质副本用独立 aypt_ 属性名，避免 bgfx 全局 uniform
默认值污染共享 PBR；源材质不变。RGB One/One、alpha Zero/One，直接光按源 alpha 加权，
非预乘 Additive 保持既有全量语义，深度只读；后层光仍被前层 alpha 遮挡。
PerformanceLightBudget.transparentDraws 默认128、范围0..1024，transparentLightsPerObject
默认8、范围0..32。来源还受surfaceLights约束，保留sortKey显式分层，同层按近到远分配额度，再按后到前合成；
刚性网格用保守AABB求交，无可靠包围盒/变形失败开放。统计区分提交、预算跳过和不支持材质。
0额度不建透明光程序；预算只是受控近似，不保证透明叠层的完整物理传播/折射/彩色透射阴影。

SSR现在可在没有IBL环境立方贴图、环境强度0的舞台工作；延迟建立黑立方和64x64 split-sum
积分LUT，关闭SSR不建立资源。已有IBL时复用其资源，命中替换原IBL镜面；反射的本帧屏幕辐射
已含照明，不再乘环境强度。输入包含不透明扩展灯直接光；保持既有8..64步与失败/未命中回退。
SSR位于体积和透明之前，仅反射可见不透明接收面，不反射透明层、后加发光灯口、离屏对象，
不提供折射、递归反射或全局间接光。生命周期销毁fallback纹理，资源失败不发布结果。


## 2026-10-19 单次屏幕漫反射

ScreenSpaceIndirectSettings 经 Renderer::setScreenSpaceIndirectSettings 复制/有限化，默认关闭。
主Deferred以独立开关复用SSR Pass/瞬态HDR目标，specular SSR可保持关闭；全关闭不增加RT/draw。
本帧LightingColor（含不透明扩展光）为唯一辐射输入，禁止历史/递归反馈。
每个StandardLit非金属接收面最多4条确定性余弦半球射线、每条4..32步、命中4次细化；
核对几何覆盖、厚度、自命中、朝向和屏幕边界，缺失样本贡献0。距离/厚度均为世界单位。
余弦抽样抵消Lambert的1/pi，漫反射权重为clamp(albedo,0,1)×(1-metallic)×.96，
再乘strength[0,1]并平均射线，保留alpha；金属1、黑反射率和零输入不增加漫反射。
关闭项不依赖环境贴图。固定方向避免逐帧随机闪烁，但1..4射线会有离散欠采样；
它不是离屏GI、探针、多次反弹、透明折射或时域累积。共享屏幕命中规则与SSR维护一致。


## 2026-10-19 低分辨率体积积分与深度重建

VolumetricSettings.downsample为每轴除数1/2/4，默认1保持原路径。2/4新增一个FrameGraph瞬态
RGBA16F积分目标，尺寸ceil(viewport/divisor)，存储散射RGB/透射alpha；扩展灯仍一次介质消光、
独立预算下逐灯积分和scissor，保留全部IES/Gobo/焦面/棱镜/PCSS。传统单灯也支持同一重建。
本帧积分完成后用专用视图242重建到既有全分辨率VolumetricColor，再透明/Bloom；
FrameGraph资源ID30追加VolumetricIntegration，旧ID不变，Count31。关闭或除数1不分配此附件。

重建仅采散射，四点双线性权重结合GBuffer视空间深度和天空/几何分类；深度容差max(.05,.02×z)，
4倍容差外拒绝，未覆盖的细前景不借背景散射（零散射回退）。消光仍在全分辨率按实际观察路径
计算，动画密度沿用4点积分，场景RGB与alpha始终来自全分辨率源；不会把背景一起缩小模糊。
增加一个重建draw，volumeDraws仍只数光源。低采样仍可能漏掉很细的光束/前景，不是froxel或历史重投影。

242纳入固定视图保留，离屏UI分配器自动跳过；现有各ID与camera64..111不变。
UIRenderBackend.kMaxOffscreenPaintsPerFrame从145变144，与实际保留容量一致，四视图组仍可留下空隙。


## 2026-10-19 合批与逐视图性能诊断

FixtureHousings::append按Body/Hood/Leaf共享网格分组，保持各部件矩阵与组内顺序，
让既有GBuffer/Shadow刚体实例合批连续生效；buildFixtureHousingDraws的离线输出顺序不变。
16灯/96部件D3D11和D3D12均从102后端draw降到9，instancedObjects96，RGB回读差0。
实例对象数含多Pass/阴影重复，不等于独立实体数量。

setDebugOverlayEnabled(true)现在同时启用BGFX_DEBUG_PROFILER；默认关闭查询。
setDebugOverlaySuppressed(true)隐藏文字但保留采样，getFrameStats为逐帧更新的借用快照。
DebugOverlay归并补全SSR32、体积33/242、Bloom11/12/26..30及曝光31；
独立相机/动态离屏UI不逐项归属，0分项表示未启用/不支持，不应解释为零开销。
GPU完成帧可滞后CPU；Renderer CPU帧内时间不覆盖Host的演出求值/Presenter工作。


2026-10-19 局部雾重建补充：重建消光的4点密度规则同时应用局部盒.75..1柔边权重与动画噪声，
修复局部设置下散射和消光密度不一致。常量全局路径保持原解析式。
真实GPU回归新增局部/全局×静态/动画×1/2/4分辨率对照，两后端各1项1298断言通过。


## 2026-10-19 有界 froxel 系数网格

VolumetricSettings.froxel默认关闭；tile4/8/16、深度16/32/64，cell预算65536..4194304、默认1048576。
XY分辨率同时受纹理轴限与cell预算约束。RGBA32F八列atlas保存RGB入射散射系数和alpha消光系数，
局部柔边/动画密度独立写一次，各灯复用完整光学与阴影核，只加RGB，随后按观察距离对数切片做Beer积分。
默认1920x828、tile8、32切片为240x104x32=798720cell（field约12.2MiB），不分配逐格灯列表。
无RGBA32F framebuffer能力回退原ray路径；网格启用时downsample不参与布局。极细图案可能欠采样。
场景颜色/alpha仍全分辨率，深度感知重建及当前介质消光沿用既有路径；无历史或多重散射。
新增FroxelField资源ID31，原ID不变；view241注入、33积分、242重建，UI单Pass容量143。
RenderFrameStats.volumetric报告实际积分宽高、切片、cell数及启用状态；关闭帧清零。


## 2026-10-20 独立体积系数历史

froxelHistory默认关闭，weight=.85[0,.95]；仅网格路径启用。两份RGBA32F最近采样历史由Pass持有、
FrameGraph按32/33导入（额外32bytes/cell），view240位于241注入和33积分之间；UI容量142。
前帧系数按世界位置重投影，并由当前5点邻域夹紧；零通道/亮度或消光突变拒绝历史，当前alpha不滤波。
尺寸、网格/物理参数、镜头大切换、提交帧间断或noiseTime跳变失效；显式resetVolumetricHistory处理跳播/换场。
失败退回当前场，关闭释放缓存；成功完成全分辨率输出后才交换历史，不依赖TAA/曝光结果。
historyUsed是帧级重投影资格，不是逐格接受数；最近采样、无子格抖动/方差估计，仍可能漏掉细光束。

FrameGraph::resolve对external借用也要求本帧declared：效果关闭未重导入时返回invalid，
避免Owner已释放旧FBO后仍查询其附件；本阶段历史关停真实GPU用例覆盖此路径。


## 2026-10-20 点实例连续写入

实例数据按批次一次resize后写完整64字节记录，避免每点vector::insert与迭代器扩容检查。
沿用相同裁剪、稳定ID预算、半径/覆盖能量及16浮点布局；缩放重用和16383边界有CPU回归。
独立D3D11/D3D12点实例与CPU四边形读回对照通过AY_POINT_GPU_TEST选择后端。
这项CPU准备优化不等同GPU筛选/compaction或点光聚合稳定性。


## 2026-10-20 局部密度场

VolumetricDensityField::create复制各轴1..64的uint8数据，CPU三线性采样；createVolumetricDensityTexture生成
8列线性RGBA8 atlas。setVolumetricDensityField验证配对与活句柄，active时强制local=true，普通数值设置不丢绑定；
destroyTexture/shutdown清除绑定并失效独立体积历史，host纹理需活过渲染。场在盒外0，叠加原.75..1柔边和动画噪声。
ray、froxel密度写入、全分辨率消光与CPU灯口读取同一场；GPU两层Z插值并使用显式LOD0避免动态循环导数展开。
分离消光/灯口最多16采样，legacy单Pass可共用最多64 ray步，froxel每格中心；高频网格仍可能欠采样，非精确体素积分或流体。
网格图案是消光倍数，不新增彩色透射、透明雾积分、多重散射或硬件控制。

### 连续点阵聚合与有界排名过渡

EmissivePointLightingSettings.smoothCells默认false；true把RGB按三线性权重分给8个固定世界网格节点。
预算/钳制前保持RGB和位置一阶矩，±100000世界边界节点截断除外；不再跨硬桶突变，不能保证预算裁剪后能量守恒。
范围扩展sqrt(3)*cellSize并受10000总上限约束；最多524288候选节点，最多64灯，仍独立于可见点数预算。
EmissivePointLightingHistory::update接收time和transitionSeconds[0,1]，只用于smoothCells。
最多maxLights个槽，旧节点先淡出释放，再准入新节点淡入；可能出现短暂能量降低，保持原RGB不改变色相。
同时间不推进，逆时/超过.25秒缺帧/配置变化重置；全黑立即清空。显式seek/编辑调用reset；默认无历史。
Presenter setPointLighting(settings,transitionSeconds=0)保留原路径，可显式resetPointLightingHistory；Studio跳播会重置。
Studio --point-smooth、--point-transition秒，点照明按钮按off/hard/smooth循环；不改变schema8。

Point PerformanceLight可选pointContactDistance[0,10]、pointContactThickness[.001,5]、pointContactBias[0,.5]、pointContactStrength[0,1]。
距离0默认关闭；EmissivePointLightingSettings的contact*复制到聚合灯。共享不透明/标准透明受光绑定执行最多8次采样。
使用当前GBuffer世界位置/覆盖率沿向光方向短距追踪，比较相机空间前向深度以判断可见遮挡；厚度和偏移是世界单位。
只检测当前视图中的不透明遮挡，不能处理离屏、背面、多层透明或完整点光阴影；不占cube/Spot shadow槽。
Studio --point-occlusion距离显式开启。现有Spot必须保持pointContactDistance=0。

连续聚合缓存每个硬格的8邻节点索引（最多65536个邻域），同格点不重复8次哈希；零权重角按需创建，无空能量节点。固定节点不计算未使用的重心。

### GPU点阵筛选、压缩与间接绘制（显式会话选项）

EmissivePointSettings.preferGpuCulling默认false；Windows D3D11/12具有compute/instancing/indirect及RGBA32F image-write时可用。
仅当source.size()<=maxPoints才走GPU；较小显示预算整批回CPU稳定ID排名，preferInstancing=false也保留CPU四边形。
源数据仍在CPU求值/验证，32-byte输入上传；mark、256点分块计数、前缀和、按原顺序压缩4vec4/64-byte实例，最后一个索引间接四边形绘制。
GPU与CPU共享XY/w裁剪、最小像素半径及面积能量公式，不额外加Z裁剪；可见筛选不影响独立的CPU点照明聚合。
Renderer每设备最多8个存活GPU cloud state；缓冲按256..65536的二次幂扩容，不占瞬态实例预算。
4个compute及raw draw vertex/fragment共6阶段在构建时烘焙为s_5_0 DXBC并嵌入，无运行时shaderc路径；78个标准生产变体仍单独覆盖。

cloud.stats()是append刷新的值快照。GPU模式countsExact=false，visible/culled为未知0，不能称为实际0可见；source仍是当前输入数。
gpuDiagnostics默认false，正常GPU绘制不读回、不等待。开启后，gpuSampleValid/source/visible/serial标记较早提交的异步样本，可能跨多个帧。
计算、blit、readTexture请求分开提交，越过返回完成帧后才消费；一个state最多一个在途读回。销毁state会取消尚未排队的请求，
已排队CPU目标由Renderer context保活到完成/设备关闭后，避免销毁cloud时写入已释放内存。
GPU流在OwnedCpu RenderScene中仍借用Cloud状态，必须保持owner到render结束，不能跨下一次append保留GPU帧；设备重建后重建Cloud/Presenter。

固定view55/56/57/58为mark/count/prefix/compact，59为诊断blit，排在主渲染之前；与云和艺术后处理合并后UI离屏单视图上限为132。
RenderFrameStats.pointGpuTimeMs/pointGpuReadbackTimeMs分别统计四个计算视图和blit，GPU帧号/0含义沿用原诊断；后者不含CPU映射或排队延迟。
Studio --point-gpu显式启用，--point-gpu-readback再启用带序号样本；--point-cpu保留CPU四边形。JSON增加gpuPointCulling、pointCountsExact、
gpuPointFallback、gpuPointSampleValid/Serial/Source/Visible及meanPointGpuMs/meanPointGpuReadbackMs。
CameraRenderView即使没有不透明几何也执行请求的颜色/深度清屏，避免纯点阵或空帧保留上一张输出。

### 云体主形/堆叠/边缘解耦（2026-10-24）

CloudStructureSettings是显式有界值配置，blend0保留legacy分支。主RGBA atlas承载独立算法场，
主形在独立2.8倍尺度采样，中尺度按(base+cellular*w1+billow*w2)/(1+w1+w2)组合；
周期sin域扭曲与细节侵蚀单独控制，细节不能在空域添加密度。覆盖率仍来自独立宏观天气场。
原Blended及五种CloudForm的旧实现仍在，混合路径对积云、层积、层云、高耸形态分别组织高度结构。
Cirrus与解析高空片暂未采用新密度组合。旧高云排序/前景深度/alpha保持既有契约。
自遮蔽仍采同一密度函数，补光取exp(-tau)、exp(-.32tau)、exp(-.09tau)三个阶的近似，
不代表物理能量守恒求解。光源、密度、配比来自每帧参数，不解释离线作者规则。
附加主形采样增加GPU成本；采样步数/时域重建/多层体积预算本轮不扩张，没有新的性能等级保证。


## 2026-10-27 — 可选柔和漫反射材质

MaterialModel 是追加持久整数：0 StandardLit、1 Unlit、2 ToonLit、3 SoftDiffuseLit。
RT2.a 继续按 `model*2 + AO` 打包，覆盖率仍单独在 RT3.a；不增加 MRT。
主 Deferred 每灯保留原 Cook-Torrance 直接光，再给 SoftDiffuseLit 加
`diffuseBRDF * lightContribution * (1 - NdotL)`。`lightContribution` 已含
原 NdotL、距离/聚光衰减、灯色与阴影；因此背光不凭空透射，高光仍取原式，
直接漫反射在斜角更柔和。固定系数不由美术逐材质调节；无法代替多层皮肤散射、
厚度或透光贴图。额外八路乘加与原灯槽一致，不增加纹理采样和存储附件。
缺省材质仍选 StandardLit；Forward/透明/自定义着色器未改变。
运行时 shader 缓存版本提升到 v36，以免复用旧光照程序。

## 2026-10-24 — 乌云光照与远景衔接

CloudSettings.light默认沿用场景首个方向光；overrideScene=true可提供遮挡之前的线性radiance与光线传播direction，
由同一密度执行云内自遮蔽，不再把地面阴天衰减误用到云顶。不会修改SceneLights或地表受光。
方向归一化，退化回落向下；radiance有限并限制0..10000。无需新增uniform或FrameGraph资源。
Stratus混合密度的底部由多场浅起伏组成，减弱重复圆碗轮廓；积云/层积形态公式保持。
CPU覆盖光源边界；实机CloudRenderTest比较地面暗光、独立入射、零入射、关闭覆盖四态。


## WorldLit2D cross-producer ordering and material maps

FrameDrawLists stably sorts only WorldLit2D entries by packedSortKey and refills
their existing gbufferOpaque positions. This merges Sprite/Tilemap producer
order without moving 3D entries or changing depth tests. Equal keys preserve
source order. GBuffer accepts Material2D roughnessMap/emissiveMap names as bound
before fallback textures are selected. GBuffer and shadow cutout uploads use
the resident albedo dimensions for nearest texel sampling.
