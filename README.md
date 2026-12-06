# GIBox

![license](https://img.shields.io/badge/license-GPL--3.0-blue)
![android](https://img.shields.io/badge/Android-12%2B-3DDC84)
![abi](https://img.shields.io/badge/ABI-arm64--v8a-informational)
![lsposed](https://img.shields.io/badge/LSPosed-module-orange)

---

GIBox 是一个原神的 xposed 模块

### 使用方法

打开LSPosed管理器(api102+)→模块→启用此模块并勾选原神即可使用

### Vulkan 公共组件

APK 随附锁定版本的 GIMI 公共组件。游戏进程内的原始 INI 和模型包共用公共变量、命令列表与资源引用。公共 `Constants` 在库版本加载时初始化一次，公共 `Present` 的 pre 和 post 分别在 MOD 帧处理前后执行。MOD 自己的变量与绘制参数按 MOD 隔离。

可通过外部 `Libraries` 安装第三方组件。内置组件优先占用其命名空间及 INI 路径。扩展中重叠的段和路径按先加载的定义处理。公共库更新后按新版本加载，持久变量继续读档。

使用已验证 Vulkan Shader 选择器的公共规则，可以独立于 MOD 替换观察绘制和计算调度。观测命令更新公共变量，缺少宿主数据时回退该规则的状态修改。

`store` 在同一次 INI 执行中按 4 字节值索引赋值。可读取转换包中的只读 Buffer、内置组件的内联 Buffer，以及同一 Vulkan 命令缓冲内已记录的常量 Buffer 数据。实时读取使用描述符的有效范围，计入动态偏移。对于专用、CPU 不可映射的 Buffer，`vkCmdUpdateBuffer` 和 `vkCmdFillBuffer` 可提供确定的值。读取范围被未知写入覆盖，或只能在 GPU 上取值时，依赖该值的绘制规则保留原版绘制。

在已跟踪的 Vulkan RenderPass 和 RenderPass2 中，`rt_width` 与 `rt_height` 读取当前 `o0` 图像的实际尺寸。准备绘制时会核对附件、子通道和图像代际，尺寸未知时回退。

对覆盖整个视图的可写颜色或深度附件，`clear` 按 INI 顺序与绘制交错执行。执行前会检查整组命令，附件或后续绘制不满足执行条件时保留游戏绘制。

`ResourceName = ref oN` 和 `ResourceName = ref oD` 保存活动附件的视图引用，`ResourceName === null` 可区分空槽和有效引用。引用仍指向当前附件时可以按名称清理。视图销毁后会校验代际，防止引用转到复用相同句柄的新视图。

对已跟踪的附件和对应资源引用，`->width`、`->height`、`->array` 和 `->mips` 读取原始图像描述。已确认的空槽返回 `-2`。缺少实时描述或属性未实现时会报告原因并保留游戏绘制。

`copy_desc` 可为未指定描述覆盖的资源段按源附件规格分配独立图像。图像初始内容未定义。分配在提交阶段处理并计入显存预算，引用释放后可回收，等待资源时保留游戏绘制。

`copy` 可以把具有 `TRANSFER_SRC` 的单采样游戏附件或受管理的临时附件视图复制到独立图像。单层、单 mip 的视图可选择图像中的任意有效层和 mip。后端在可保留所有附件内容的单子通道 RenderPass 中按 INI 顺序结束通道、传输并用兼容的 LOAD 通道继续绘制。活动查询、无法跟踪的渲染状态和不能保留内容的通道会触发整组回退。

Buffer 的 `copy_desc` 按源视图的大小创建独立资源，`copy` 将源视图范围内的字节复制到该资源。`->size` 返回视图字节数。游戏 Buffer 必须仍绑定在当前绘制中并具有 `TRANSFER_SRC` 用途。原始 INI 可将临时 Buffer 引用换绑到兼容的常量槽，绘制后恢复原描述符。同一次 INI 执行内，`store` 可以使用复制时有 CPU 快照的源数据，包括经多次复制的值。缺少可验证数据时仍按原绘制回退。

离屏临时图像也可用 `clear` 清理所引用的颜色、深度或模板。可以单独清理组合视图的深度或模板，另一平面的内容会保留。同一绘制边界中的连续传输和离屏清理共用一次通道重开，期间遇到活动附件清理时先恢复通道。

`oN = ref ResourceName` 与 `oD = ref ResourceName` 可以切换到规格兼容的临时附件。规则内保存的原引用可用于恢复，且必须在返回游戏绘制流程前恢复所有输出槽位。`BuiltInCommandListUnbindAllRenderTargets` 可以作为换绑的中间步骤，实际绘制时的槽位布局仍需与管线兼容。原始 INI 和 `model.json` 执行路径都支持这一流程。同一个原版绘制命中独立 INI 换绑计划时，该计划负责这次绘制。

原始 INI 的 `CustomShader` 在执行完 pre 和 post 后恢复调用前的颜色及深度附件，嵌套调用逐层恢复。单采样临时颜色或深度附件解除输出绑定后，可供后续 CustomShader 采样。深度采样要求普通二维浮点纹理接口和设备支持线性过滤的格式。组合深度模板格式使用单独的深度视图，并与原图像一同回收。规划时会拒绝同一绘制对同一图像的采样与附件写入，相关资源由命令缓冲持有至录制状态释放。此项支持沿用现有离线 SPIR-V 转换包。

从 HLSL 编译的 CustomShader 顶点阶段使用 D3D 的屏幕坐标约定。Vulkan 绘制时会配对调整视口方向，并在动态视口场景恢复游戏状态。内置组件随 APK 更新。曾转换过且使用自带 HLSL 顶点着色器的 MOD 需重新转换以使用这项修复。作者直接提供的 Vulkan SPIR-V 沿用其原始坐标约定。

打包的 Vulkan 蒙皮模型支持显式 `drawindexedinstanced` 和 `drawindexedinstanced = auto`。转换时按索引和 `baseVertex` 生成紧凑网格。游戏内按每条 INI 命令决定实例数与起始实例，`auto` 从实际调用取实例参数。显式实例范围必须落在已匹配的游戏绘制范围内。保留原版几何和材质绑定时，`draw = from_caller` 可在同一规则中重放游戏调用并使用当时的 CustomShader 状态。旧包若没有保存这些命令对应的实时 INI 记录，需要重新转换该 MOD。

原始 INI 和蒙皮转换包可以在不读取顶点属性的 CustomShader 中执行显式 `draw` 和 `drawinstanced`。例如，全屏合成可以只使用着色器的顶点 ID。`draw = auto` 按 INI 执行到该命令时 VB0 的绑定字节范围和 stride 计算顶点数，从顶点 0 开始绘制一个实例。后端同时校验其余顶点输入，并恢复临时换绑。VB0 显式置空时跳过该条绘制。绑定范围或布局无法确认时保留游戏绘制。依赖流输出计数的 `drawauto` 仍会保留游戏绘制。

蒙皮包只为索引绘制保存打包网格。如果旧包已保留实时 INI 和所需的 SPIR-V，可以直接使用上述命令。

原始 INI 和蒙皮转换包共用 CustomShader 的 `dispatch` 后端。已编译的 CS 可以写入受管理的 Buffer 和格式匹配的临时图像，后续绘制可读取这些数据。后端在可恢复的渲染通道外执行计算并同步写入，再恢复游戏的 Compute 管线、描述符及动态偏移。设备或资源校验失败时会保留原绘制并记录原因。已有实时 INI 和所需 SPIR-V 的转换包可直接使用。

原始 INI 的离屏绘制可以选择不同的颜色槽位、格式和深度附件。后端按实际附件布局准备独立图形管线，校验采样数、混合能力及片元输出类型。相同的离屏布局可以复用管线。入口需要可恢复的单子通道 RenderPass，各附件的采样数须一致，图像视图须覆盖当前 framebuffer。

`bb`、`SwapChain` 和 `RealSwapChain` 可引用当前子通道唯一的活动交换链颜色附件。在单交换链和可跟踪的本地二进制信号量提交中，`[Present]` 的 pre 列表也能引用即将提交的图像，按 INI 顺序清理或复制。复制要求源图像具备 `TRANSFER_SRC`。交换链销毁会使旧引用失效。

`[Present]` 可用 `o0 = set_viewport bb` 绑定当前交换链图像和完整视口。带自备 VS／PS 的 CustomShader 可执行显式非索引绘制，并按每次绘制的 INI 参数和资源快照换绑。绘制与清理、复制按命令顺序提交。资源或管线未就绪时，这组命令回退，交换链照常呈现。描述符、管线和临时附件保留到提交完成。此能力可执行 TexFx 的合成 Shader，公共透明驱动仍待接入。

`[Present]` pre 的图形绘制、计算调度、viewport 修改和 `FakeSwapChain` 目前会触发回退。规划失败时原画面照常提交，当前列表中的变量和资源引用一并回滚。现有转换包可以直接使用已支持的指令。

TexFx 支持已验证管线中的自发光、辉光、HSV、描边、裁切和透明合成。原始 INI 和带实时 INI 的 `model.json` 蒙皮包共用 Vulkan 资源、嵌套 `CustomShader`、适用的 ShaderRegex 和渲染状态恢复。输入输出与游戏管线或离屏布局兼容的 VS、PS 以及已验证资源布局的 CS 可以执行。运行时检查颜色和深度附件、Buffer、公共纹理、IniParams 与额外描述符位，资源准备期间保留游戏绘制。GIMIv8 文字与 Help 通知通过公共接口绘制。Android 专用观测规则和跨 MOD 私有资源仍受下表所列范围限制。

TexFx 可从角色材质的原版颜色图采样和 Alpha 阈值数据流独立识别红通道裁切。后端只在采样覆盖所有正常返回路径且未启用提前片元测试时插入裁切。红通道为 0 时沿用 `$alpha`，材质的有效覆盖值为 1 时裁掉片元。介于 0 和 1 的材质片元保留原绘制，等待完整透明流程接入。此项识别更新无需重新转换 MOD。

透明材质的离屏绘制已能在已识别的反向深度 G-buffer 通道生成 TexFx 覆盖率。原颜色与深度写入各自的临时附件，新增的线性附件记录正面的 G、反面的 R 及覆盖率 A。原始 INI 和蒙皮绘制使用相同的后端，保留原有材质编码。本阶段仍需接通公共透明入口、透明描边和场景合成。

### 进展&未来计划

<details>
<summary>模组替换</summary>
 
 - [x] 自机角色
 - [x] npc
 - [x] 武器
 - [ ] 头像&名片
 - [ ] 天空门
 - [ ] 浪船

</details>

- [x] 随身合成台(不支持传参)
- [x] 关闭角色渐隐

## GIMI / XXMI 兼容矩阵

“手机离屏”使用 Android Vulkan 交换链和实际组件资源。“游戏内验证”指原神进程中的复测，括号标示已有证据对应的版本。

| 功能 | 已打包 | 已解析 | 已执行 | 手机离屏 | 游戏内验证 |
| --- | --- | --- | --- | --- | --- |
| 第三方公共库与游戏内菜单 | 按需安装 | 命名空间、外部调用、只读 Buffer | Present、按键组合、鼠标、NuraThings 热区和显式交互区域 | 原始 NuraThings 换款、菜单外放行、显式热区通过 | 国服 `4c3d3fa` 日志存在无跳帧统计窗口，新版待复测 |
| GIMIv8 文字、Help、通知 | 是 | 原版公开 INI | CPU 排版与 Vulkan 实例化绘制，使用作者的颜色、背景、边框、对齐、锚点和缩放。第三方可调用同一公共接口 | 内置通知与跨 MOD 的旧版 Help 通知显示，超时消失 | 待复测 |
| Mouse 软件光标 | 是 | Color、Mask、PassWindowInfo 和绘制状态 | 调用方提供光标资源。上游彩色与黑白两次绘制的参数、资源和状态快照通过主机测试 | 待测 | 待测 |
| 公共 ShaderOverride / TextureOverride 观测 | 是 | 上游 INI 与明确的 `match_vulkan` | Shader 过滤、索引范围筛选及当前录制 Buffer 的 `store`。主机合成用例通过 | 待测 | 待复测 |
| Tracking、Region、HealthBar | 是 | 公开变量、命令列表、Present、Region 持久化 | 观测后端可执行验证后的规则。默认 Android 识别规则仍缺失 | 合成规则由主机验证 | 无可确认的状态采集样本 |
| Offset | 是 | 公开 INI 及参数 | 顶点 SPIR-V 分析能定位 Position 写入。Android 所需的变换位置与坐标空间仍待取证 | 合成顶点补丁通过 SPIR-V 校验 | 待取证 |
| ORFix / ORFixAPI / NNFix | 是 | 原始资源声明及调用 | 材质引用快照和空引用保护。Shader 家族的额外材质与光照修正仍需验证 | 本轮使用主机回归 | 本轮待复测 |
| TexFx | 是 | 图形、Compute、资源和组件入口 | 自发光、辉光、HSV、描边、裁切、透明与 Component 保留各自的已验证范围及回退 | 本轮使用主机回归 | 本轮待复测 |
| 自定义绘制、动态资源、实时 INI | 随转换包 | 多次绘制、变量与纹理、Buffer、图像引用 | 已覆盖的图形和 Compute、复制、附件、变量保存、动画和热重载 | Present 图形和资源生命周期覆盖 | 本轮待复测 |
| Preset | 随原始 INI | 条件、触发、排斥、过渡、恢复 | 帧内触发去重。按键之后以段名顺序处理，复用按键的恢复机制 | 主机用例通过 | 待复测 |
| Pool | 随原始 INI | Ring、Static、FIFO、Spatial，单索引资源和变量、大小、槽号与池身份 | 支持单元素引用、过期与 Ring 变量存盘。池别名、批量范围和部分资源模板仍有限制 | 主机用例通过 | 待复测 |
| 间接绘制与调度 | 随原始 INI 和参数 Buffer | `drawinstancedindirect`、`drawindexedinstancedindirect`、`dispatchindirect` | Vulkan 直接消费有效的参数 Buffer。需要校验几何范围时使用可确认的参数字节。原生间接、多绘制及计数命令的 `from_caller` 仍有限制 | NuraThings 非索引 GPU 间接绘制通过同步验证。其余路径由主机验证 | 待复测 |
| 无 hash 纹理描述 | 随原始 INI | `Texture2D`、精确宽度、高度、层数、mipmap 和绘制范围 | 按宽度索引候选，hash 规则先执行。D3D 专属格式、用途及其他资源描述条件仍有限制 | 主机匹配顺序用例通过 | 待复测 |
| ShaderRegex | 原文随相应组件或 MOD | 公共顶点和片元 SPIR-V 结构与控制流分析 | 已验证的 TexFx 语义补丁。PC 汇编规则需要各自确认 Vulkan 等价语义 | 片元和合成顶点 SPIR-V 校验通过 | 新版待复测 |

已有转换包可以直接使用更新后的菜单、内置文字、Preset、Pool 和公共观测。旧模型包依赖自带文字或独立参数文件，而包内缺少对应 Buffer、实时 INI、SPIR-V 或绘制范围时，需要重新转换该 MOD。默认组件随新版 App 部署。

第三方菜单可在 `[Present]` 或它调用的列表中用 `ui_input_rect = x, y, width, height` 声明交互范围，四项使用左上角起算的归一化表达式。后端只在同一计划成功录制图形绘制时发布该范围。已有 NuraThings 菜单沿用自动热区。

### 补充 Android 状态与顶点证据

在「设置 → hash 模式」选择「完整诊断」并重启游戏。Offset 和 ORFix 采同一模型在主体、描边、阴影及 LOD 中的绘制，保留成对的顶点和片元 ShaderModule、入口及实际绑定。状态库各采一次可确认的对照，例如满血与受伤、岸上与游泳、晴天与下雨及已知地区。保留对应 Draw 或 Dispatch、ShaderModule、纹理、IB 和绑定的常量 Buffer 字节。抓帧若另外导出 `.jsonl`，同时保留它引用的 ShaderModule 二进制。采完可关闭诊断模式。

国服 Termux 可用以下命令打包最新一组顶点与片元模块及状态日志。

```sh
gibox=/storage/emulated/0/Android/media/com.miHoYo.Yuanshen/GIBox
latest=$(ls -td "$gibox"/shader-regex/*/ 2>/dev/null | head -n 1)
if [ -n "$latest" ]; then
  tar -czf /storage/emulated/0/Download/gibox-vulkan-evidence.tar.gz \
    -C "$gibox" "shader-regex/$(basename "$latest")" 'GIBox Log.txt'
fi
```

帧时间对照用同一场景、画质、MOD 和视角，关闭完整诊断后分别运行基线和新版。每次稳定运行至少 60 秒，保存 `vulkan-perf` 的 CPU、帧时间及显存统计。

```sh
grep 'vulkan-perf' "/storage/emulated/0/Android/media/com.miHoYo.Yuanshen/GIBox/GIBox Log.txt" | tail -n 12
```

## 鸣谢

- [XXMI-Launcher](https://github.com/SpectrumQT/XXMI-Launcher)
- [GI-Model-Importer（GIMI）](https://github.com/SilentNightSound/GI-Model-Importer)
- [3DMigoto](https://github.com/bo3b/3Dmigoto)
- [Dobby](https://github.com/jmpews/Dobby)、[bcdec](https://github.com/iOrange/bcdec)、[COUI-Kit](https://github.com/ItosEO/COUI-Kit)、[LSPosed](https://github.com/LSPosed/LSPosed)
