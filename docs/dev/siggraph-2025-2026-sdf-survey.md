# 近两年 SIGGRAPH（2025–2026）面向 SDF 游戏场景的前沿论文调研与《The PhaseTree》复现报告

> **最后更新**：2026-12-21  
> **调研范围**：SIGGRAPH 2025、SIGGRAPH Asia 2025、SIGGRAPH 2026、SIGGRAPH Asia 2026（覆盖建模/SDF、渲染/材质/Splatting、物理仿真、动画、强化学习 AI 五大方向）  
> **适用范围**：RoboCute 全科研主轴复用文档（对应 [Roadmap.md](Roadmap.md) 中的 `sparse-sdf-scene`、`prod-vk-renderer`、`physics-ipc-sim`、`ai-anim-battlesim-rl` 四大研究轨道）  
> **目标反哺对象**：《帽子工厂（HatFactory / HF）》纯代码全局稀疏体素 SDF 场景（泥塑/瓷偶/厚漆剥壳/金缮/玻璃管/水火晴雨交互，PC 独占 RTX 5070 Ti 1440p@120fps / RTX 3060 1080p@60fps）  
> **首篇选定复现论文**：Eric Galin, Pierre Hubert-Brierre, Hugo Schott, Marie-Paule Cani, Adrien Peytavie, Eric Guérin. **"The PhaseTree: Multiphase Signed Distance Fields"**, *ACM Transactions on Graphics (SIGGRAPH 2026)*, 45(4), Article 55.

---

## 一、近两年 SIGGRAPH（2025–2026）前沿论文全景调研与跨轨道复用池

围绕《帽子工厂》及 RoboCute 的核心技术上限痛点（多材质/厚漆壳层/透明界面体素表达、亚体素微几何与风格化光影上限、无穿透接触/泥塑弹塑性物理、无骨骼形变动画、RL 物理控制），共筛选出 **16 篇高价值近两年顶会论文**，作为后续各方向科研冲刺的公共候选池：

### 1.1 五大方向 16 篇核心论文清单

| 方向 | 论文题目 | 会议 / 年份 | 核心突破 | 开源代码 / 生态 | 对应 RoboCute 轨道 | 对 HF / RoboCute 上限价值 |
|---|---|---|---|---|---|---|
| **建模 / 多相 SDF** | **The PhaseTree: Multiphase Signed Distance Fields** *(Galin et al.)* | **SIGGRAPH 2026** | 将单相 SDF 推广为 1-Lipschitz 多相向量场 $\Phi(\mathbf{p}) \in \mathbb{R}^n$，原生支持 `Over` / `Under` / `Layered` / `SmoothLayered` / `ContactSmooth` / `PhaseDifference` / `Change` / `Interface` 与透明多相 Sphere Tracing | MIT ([Arches-Team/PhaseTree](https://github.com/Arches-Team/PhaseTree)) | `sparse-sdf-scene` (`ROBO-2`) | **10/10【本次已复现】**：彻底根治活泥/厚漆壳/金缮/青瓷/玻璃/水火共处的材质渗色、壳层 hack 与折射非流形裂缝，并可跨相距离驱动材质着色 |
| **建模 / 稀疏拓扑** | **Dynamic GPU Voxel Grids and Voxel-sequential Processing in NanoVDB** *(Sifakis, Museth et al.)* | **SIGGRAPH Asia 2026 Best Paper** | 打破 NanoVDB 静态拓扑限制：GPU 位并行动态拓扑重建（膨胀/合并/剪枝）+ 顺序体素流式访问（免树遍历，逼近显存带宽上限） | 合入 OpenVDB/fVDB（CUDA 为主，可转写 Vulkan Compute） | `sparse-sdf-scene` (`ROBO-2`) | **9.5/10**：直接提升大世界 `WorldBrickField` 动态砖拓扑重构、重距离化与水火扩散吞吐上限 |
| **建模 / 紧致包围** | **Sphere Carving: Bounding Volumes for Signed Distance Fields** *(Schott, Paris et al.)* | **SIGGRAPH 2025** | 利用空球查询自动雕刻任意程序化 SDF 的超紧致外包多面体，大幅削减空白空间步进与 Tile 剔除误报 | MIT ([H-Schott/SphereCarvingRelease](https://github.com/H-Schott/SphereCarvingRelease)) | `sparse-sdf-scene` (`ROBO-2`) | **8.5/10**：适合静态/刚体 Tier 2 `HF-DSL` 资产紧密代理（CPU 预处理秒级，偏静态/离线构建） |
| **建模 / 网格提取** | **Dual Contouring of Signed Distance Data (DCSDD)** *(Carrera, Sellán et al.)* | **SIGGRAPH 2026** | 仅凭离散采样 SDF（无需解析梯度与神经网络训练）通过二次规划恢复锐利棱边网格 | 已并入 `gpytoolbox` | `sparse-sdf-scene` / `physics-ipc-sim` | **7.5/10**：适合从离散 SDF 砖池离线/按需提取高精度齿轮与刚体碰撞网格 |
| **建模 / 神经超分** | **SuperSDF: Sparse SDF Super-Resolution** *(Panwar, Desbrun et al.)* | **SIGGRAPH 2026** | 基于 `fVDB` 的窄带稀疏体素神经超分网络，将粗糙 SDF 升维为高细节表面 | [Sagar160/SSU](https://github.com/Sagar160/SSU) | `sparse-sdf-scene` | **7/10**：偏离线高模提取，依赖 PyTorch / fVDB CUDA |
| **渲染 / 随机微几何** | **Practical Gaussian Process Implicit Surfaces with Sparse Convolutions** *(Xu, Bitterli, d'Eon, Jarosz)* | **SIGGRAPH Asia 2025** | 用稀疏卷积噪声将 GPIS 权重空间化，免除线性求解，统一 SDF 宏观几何、微表面 NDF 与体积散射 | BSD-3 ([dartmouth-vcl/sparse-conv-gpis-shadertoy](https://github.com/dartmouth-vcl/sparse-conv-gpis-shadertoy)) | `prod-vk-renderer` (`ROBO-3`) | **9/10**：可直接在泥塑/火山岩/粗陶 SDF 表面叠加物理一致的多尺度随机微孔与 NDF LOD，彻底消除周期噪声味 |
| **渲染 / GPIS 加速** | **Bounding Stratified Bernoulli Impulses for Ray Marching GPIS** *(Chen, Yan, Zhou, Guo)* | **SIGGRAPH 2026** | 稀疏体素树预计算脉冲包络界，大幅削减 GPIS 光线步进噪声评估次数 | 关注论文主页代码释放 | `prod-vk-renderer` (`ROBO-3`) | **8.5/10**：与上篇结合可让随机微几何 GPIS 跨入实时游戏帧率门槛 |
| **渲染 / 四面体光栅** | **SDFRaster: Distance Field Rasterization for End-to-End Mesh Reconstruction** *(Cui, Zhang et al.)* | **SIGGRAPH 2026** | 在 Delaunay 四面体网格上定义连续 SDF 并通过四面体光栅化 Alpha 合成渲染 | [germemoe/sdfraster](https://github.com/germemoe/sdfraster) | `prod-vk-renderer` (`ROBO-3`) | **8.5/10**：与 RoboCute 四面体 Splat (`tet-splat`) 路线高度互补，可借鉴四面体解析可见性与 SDF 混合表达 |
| **渲染 / 风格化 GI** | **Practical Stylized Nonlinear Monte Carlo Rendering** *(Tong, Hachisuka)* | **SIGGRAPH 2025** | 通过非线性路径滤波 (NL-PF) 与非线性神经辐射缓存 (NL-NRC) 解决绘本/卡通多反弹全局光照的指数级分支爆炸 | [LuisaGroup/practical-stylized](https://github.com/LuisaGroup/practical-stylized) | `prod-vk-renderer` (`ROBO-3`) | **9/10**：`LuisaGroup` 原生出品！与 RoboCute 底座天然亲和，极适合泥塑/绘本 NPR + 多反弹光追混合 Look-Dev |
| **渲染 / 实时光追降噪** | **ReSTCV: Spatio-Temporal Control Variates with ReSTIR** / **Reservoir Splatting** | **SIGGRAPH 2026 / 2025** | 时空控制变量与前向重投影 Splatting 显著压低极低 SPP（1–2 SPP）实时路径追踪噪点 | Falcor 开源 | `prod-vk-renderer` (`ROBO-3`) | **8/10**：可直接反哺 `rbc_render_plugin` 实时路径追踪 GI 降噪管线 |
| **物理 / 无穿透接触** | **Offset Geometric Contact (OGC)** & **Divide and Truncate (DAT)** *(Chen, Hsu, Macklin, Yuksel)* | **SIGGRAPH 2025 / 2026** | 用逐顶点局部安全位移界替代全局 CCD 线搜索，实现 GPU 毫秒级、数学保证无穿透的刚柔体/薄壳/布料接触 | [newton-physics/newton](https://github.com/newton-physics/newton) | `physics-ipc-sim` (`ROBO-5`) | **9/10**：相对传统全步长 IPC 线搜索大幅提速，直接赋能齿轮啮合、无穿模软体披帛与剥落漆壳碰撞 |
| **物理 / 泥塑弹塑性** | **VR-Doh: Hands-on 3D Modeling via Elastoplasticity MPM** / **Neural Stress Fields** | **SIGGRAPH 2025** | 实时交互式 MPM 黏土弹塑性捏塑、切割、融合与降阶断裂仿真 | [Simulation-Intelligence/VR-Doh](https://github.com/Simulation-Intelligence/VR-Doh) | `physics-ipc-sim` (`ROBO-5`) | **8.5/10**：为活泥真实弹塑性形变与脆瓷断裂提供高上限参考 |
| **物理 / 连续碰撞** | **Real-Time Triangle-SDF Continuous Collision Detection** *(Andrews et al.)* | **SIGGRAPH Asia 2025** | 将网格-SDF 连续碰撞重构为局部时空优化，消除高速物体穿透 | Poster / 算法复现友好 | `physics-ipc-sim` (`ROBO-5`) | **7.5/10**：可直接衔接 `Sparse PhaseBrick` 的单相 1-Lipschitz 距离查询做刚体-SDF 连续碰撞 |
| **动画 / 无骨骼形变** | **Self-Supervised Motion Fields (SMF)** / **Shape Space Spectra** | **SIGGRAPH Asia 2025 / SIGGRAPH 2025 Best Paper** | 免模板、免骨骼绑定的风格化形变动作迁移 / 跨形族连续特征模态仿真 | 均已公开项目主页/代码 | `ai-anim-battlesim-rl` (`ROBO-6`) | **8.5/10**：高度契合 HF「无 `Skeleton3D`」角色与变形瓷偶的运动文法 |
| **强化学习 / 物理控制** | **SMP: Reusable Score-Matching Motion Priors** / **PARC** / **InstantMimic** | **SIGGRAPH 2025–2026** | 可复用分数匹配动作先验与秒级物理技能强化学习训练 | [xbpeng/MimicKit](https://github.com/xbpeng/MimicKit) | `ai-anim-battlesim-rl` (`ROBO-6`) | **8/10**：面向 `ROBO-6` BattleSim 角色技能/动作先验训练复用 |

---

### 1.2 按 RoboCute 科研主轴拆分的后续复用索引

后续各方向开题时可直接从下表认领候选论文与切入点，无需重复全量调研：

- **`sparse-sdf-scene`（`ROBO-2` 稀疏 SDF 渲染、流送与动态形变）**：
  1. **PhaseTree（SIGGRAPH 2026）**：已完成 Vulkan 1.4+ 全算子复现 + `Sparse PhaseBrick` 8 B/体素落地（见下文第二至四节）。
  2. **Dynamic GPU NanoVDB（SIGGRAPH Asia 2026 Best Paper）**：下一步重点借鉴其 GPU 位并行拓扑膨胀/剪枝与 Voxel-Sequential 线性遍历，升级砖池流送与水火体素扩散吞吐。
  3. **Sphere Carving（SIGGRAPH 2025）**：适合作为静态 Tier 2 程序化部件的紧致代理包围体。
- **`prod-vk-renderer`（`ROBO-3` 产品级渲染器 / 四面体 Splat / NPR + 光追）**：
  1. **Practical Stylized Nonlinear Monte Carlo（SIGGRAPH 2025, LuisaGroup）**：优先调研其 NL-PF 非线性路径滤波，探索低 SPP 泥塑/绘本风格化多反弹 GI。
  2. **Sparse Convolution GPIS（SIGGRAPH Asia 2025）+ Bounding Stratified Bernoulli Impulses（SIGGRAPH 2026）**：用于在活泥/火山岩 SDF 表面提供无周期纹、物理一致的微孔 NDF 与远近 LOD。
  3. **SDFRaster（SIGGRAPH 2026）** & **ReSTCV（SIGGRAPH 2026）**：分别服务四面体 Splat 渲染与实时光追降噪。
- **`physics-ipc-sim`（`ROBO-5` IPC 齿轮物理与 SDF 交互仿真）**：
  1. **OGC（SIGGRAPH 2025）+ DAT（SIGGRAPH 2026, NVIDIA Newton）**：优先对比传统 IPC 与 OGC/DAT 在复杂齿轮啮合与薄壳漆皮无穿透接触上的 GPU 吞吐与稳定性。
  2. **VR-Doh MPM（SIGGRAPH 2025）** & **Triangle-SDF CCD（SIGGRAPH Asia 2025）**：分别用于活泥弹塑性形变探索及刚体与 `Sparse PhaseBrick` 的高速防穿透耦合。
- **`ai-anim-battlesim-rl`（`ROBO-6` 无骨骼动画与 BattleSim RL）**：
  1. **Shape Space Spectra（SIGGRAPH 2025 Best Paper）** & **SMF（SIGGRAPH Asia 2025）**：探索无骨骼瓷偶/泥塑角色的弹性模态动画与形变迁移。
  2. **SMP / MimicKit（SIGGRAPH 2026）**：作为 BattleSim 物理角色可复用动作先验参考。

---

### 1.3 首篇复现选型论证：为何先做《The PhaseTree》（SIGGRAPH 2026）？

> **结论**：首轮选定 **The PhaseTree: Multiphase Signed Distance Fields (SIGGRAPH 2026)** —— 同时满足 **HF SDF 场景天花板拉升力度（10/10）**、**MIT 官方开源可交叉验证性（10/10）**、**与 RoboCute 纯 Vulkan 1.4+ / LuisaCompute 底座零外部依赖契合度（10/10）**，以及**极高的工程与算法二次优化空间（10/10）**。

1. **直击《帽子工厂》最根本的 SDF 架构瓶颈**：单相标量 SDF 配合独立 `mat_id` 与壳层公式 hack（`d_shell = |d_body - t| - w`）在活泥、厚清漆剥壳、金缮金缝、青瓷釉面、透明玻璃抽漆管、浅水池与窑火炭块交汇时，必然面临**非流形界面断裂、跨材质梯度污染、布尔裁切后壳层漏底、以及无法沿精准内部界面执行透明折射**。PhaseTree 通过 1-Lipschitz 多相向量场 $\Phi(\mathbf{p}) = (\phi_1(\mathbf{p}), \dots, \phi_n(\mathbf{p}))$ 与单负相不变量（$\forall \mathbf{p}, \exists!\, k: \phi_k(\mathbf{p}) < 0$）从数学根基上一次性解决以上全部问题。
2. **官方开源代码极简，二次优化空间巨大**：官方仓库 `Arches-Team/PhaseTree` 仅提供硬编码 4 相（`vec4`）Shadertoy GLSL 原型，**缺失**论文中的核心算子（`Layered`、`SmoothLayered`、`PhaseDifference`、`PhaseSmoothOver`、`Interface`）与透明多相折射步进（Fig. 22），且原论文 Section 7.7 / Fig. 20 明确存在两大游戏落地瓶颈：
   - **线性性能退化**：解析求值耗时随相数 $n_\phi$ 与节点数 $\#N$ 线性增长；
   - **硬编码着色器编译**：无法在运行期热重载与局部动态刷写。
3. **直接服务北极星 1（`sparse-sdf-scene`）**：在完整复现论文算子与多相折射的基础上，进一步实现 **4 项原生优化**，特别是 **紧凑 8 字节 Top-2 稀疏多相砖池（`Sparse PhaseBrick`）** 与 **Python-to-GPU 多相字节码 VM**，将解析复杂度从 $O(M \cdot N)$ 打平为 $O(1)$。

---

## 二、《The PhaseTree》RoboCute Vulkan 1.4+ 复现架构与四项优化

全部代码以模块化、零侵入方式新增于 RoboCute 纯 **Vulkan 1.4+ (`rbcxx` Strict-XIR)** 管线中：

```mermaid
flowchart LR
    PyDSL["Python PhaseTree DSL<br/>(phasetree.py · 34 ops = 1KB)"] -->|"零重编编译"| BC["GPU Bytecode SSBO<br/>(render_bytecode.bin)"]
    Scenes["论文基准 & HF 8相场景<br/>(phasetree_scenes.hpp)"] --> Analytic["Analytic Multiphase Tracer<br/>(Naive / Over-Relax / Mono)"]
    Scenes --> Verify["GPU 数学不变量检验器<br/>(verify_invariants.bin · 2.1M点)"]
    Scenes -->|"1-Lipschitz 砖分类"| Classify["brick_classify.bin<br/>(均匀空/固 0 字节 + 脏砖队列)"]
    BC -->|"热重载一键烘焙"| Classify
    Classify --> Bake["brick_bake.bin<br/>(10^3 Halo 砖 · 8B/体素 Top-2)"]
    Bake --> PB["render_phasebrick.bin<br/>(精确 DDA + 多相三线性 + 6跳折射)"]
```

### 2.1 仓内代码资产清单

| 模块 | 文件路径 | 核心职责 |
|---|---|---|
| 核心多相代数 | [phasetree_core.hpp](../../rbc/shader/include/phasetree/phasetree_core.hpp) | 完整实现论文 Sec 3–7.4 & App 9 全套算子（`Phase4` + 8 相 `Phase8` $O(N)$ 树归约 `Under`/`Over`、`ThinShell`、`Layered`、`SmoothLayered`、`ContactSmooth`、`PhaseDifference`、`Change`、`PhaseSmoothOver`、`Interface`）、8 字节 Top-2 定点打包、以及无局部内存溢出的纯寄存器字节码 VM |
| 基准与 HF 场景 | [phasetree_scenes.hpp](../../rbc/shader/include/phasetree/phasetree_scenes.hpp) | 1:1 复现官方 `Hourglass`（含 Monolithic 对照）、`Entremet`（Fig. 13）、`ContactSmooth+Change`（Fig. 11/16）、`Non-Manifold Interface`（Fig. 25）、**《帽子工厂》8 相泥塑/漆壳/金缮/青瓷/玻璃/水/炭/齿轮箱庭**、以及复杂度扩展压测场（Fig. 20） |
| 跨相材质着色 | [phasetree_shading.hpp](../../rbc/shader/include/phasetree/phasetree_shading.hpp) | 落地论文 **Sec 8 Future Work**：直接读取 $\phi_{\text{WATER}}$、$\phi_{\text{EMBER}}$、$\phi_{\text{LACQUER}}$ 零开销驱动毛细湿泥、窑火烤色与漆壳边缘 AO，搭配 GGX+Clearcoat 与 AgX 暖窑色调映射 |
| 6 个 Vulkan Kernel | [render_analytic.cpp](../../rbc/shader/src/phasetree/render_analytic.cpp)、[verify_invariants.cpp](../../rbc/shader/src/phasetree/verify_invariants.cpp)、[brick_classify.cpp](../../rbc/shader/src/phasetree/brick_classify.cpp)、[brick_bake.cpp](../../rbc/shader/src/phasetree/brick_bake.cpp)、[render_phasebrick.cpp](../../rbc/shader/src/phasetree/render_phasebrick.cpp)、[render_bytecode.cpp](../../rbc/shader/src/phasetree/render_bytecode.cpp) | 解析对比渲染、209 万点数学检验、1-Lipschitz 稀疏砖分类、Top-2 8B 砖烘焙、稀疏 PhaseBrick 渲染、数据驱动字节码渲染 |
| Python DSL & 压测 | [phasetree.py](../../src/robocute/phasetree.py)、[phasetree_benchmark.py](../../samples/phasetree_benchmark.py)、[test_phasetree.py](../../test/test_phasetree.py) | `PhaseTreeBuilder` DSL 编译器、`SparsePhaseBrickGrid` 运行时包装、6 项跨 GPU 基准套件（支持 `--res 1080p|1440p`）与回归测试 |

### 2.2 四项工程与算法优化

1. **优化 1 · 多相增强球体步进（Keinert Over-Relaxation + 边界回退保护）**：将 Over-Relaxation（$\omega \in (1, 1.7]$）与视锥自适应 $\epsilon(t)$ 适配至多相界面距离 $\min_i |\phi_i|$，并加入 $t > t_{\max}$ 过冲安全回退保护，消除越界与死循环。
2. **优化 2 · 跨相距离驱动物理着色（论文 Section 8 Future Work 实机落地）**：在击中点 $\mathbf{p}$ 零额外空间查询，直接利用同次求值得到的其他相距离：
   $$w_{\text{wet}}(\mathbf{p}) = \exp\!\left(-\frac{\max(\phi_{\text{WATER}}(\mathbf{p}), 0)}{0.58}\right), \quad h_{\text{kiln}}(\mathbf{p}) = \exp\!\left(-\frac{\max(\phi_{\text{EMBER}}(\mathbf{p}), 0)}{1.15}\right)$$
   自动在活泥上生成水池毛细浸润带、窑火烘烤赤陶色与厚漆剥落切口边缘接触阴影。
3. **优化 3 · 紧凑 8 字节 Top-2 稀疏多相砖池（`Sparse PhaseBrick`）**：
   - **1-Lipschitz 零冗余分配**：对每个 $8^3$ 逻辑砖中心求值 $\Phi(\mathbf{c})$；若 $\min_i |\phi_i(\mathbf{c})| > R_{\text{brick}} + 2 h_{\text{vox}}$，数学保证砖内无外表面及内部相界面，**均匀空砖与均匀实心内砖均分配 0 字节**；同时在 `coarse_sdf` 存储砖心真实有符号距离，用于精确 3D DDA 跳过与**三线性平滑 Cone AO / 软阴影**。
   - **8 字节 Top-2 体素编码（`uint2`）**：每体素仅存 `snorm16(d0)`、`snorm16(d1)`（$[-16, +16]$、0.488mm 均匀精度）、`u8(m0)`、`u8(m1)`（支持 255 种材质）、`u8(prox_water)`、`u8(prox_ember)`，烘焙进带 1 圈 halo 的 $10^3$ 砖池。
   - **双路径多相三线性重建**：体素单元 8 角点同相且远离次相时走 1 次三线性快路径；跨越双相/三相界面时在局部候选相上重建精确 $\phi_m(\mathbf{p})$，**在稀疏体素网格上完整保留亚体素锐利界面、相反法线 $\mathbf{n}_i = -\mathbf{n}_j$ 以及内部多跳折射能力**。
4. **优化 4 · Python-to-GPU 数据驱动多相字节码 VM + 一键砖池烘焙**：30 行 Python DSL 编译为仅 **1,088 字节**扁平字节码 SSBO，支持零 Shader 重编译热预览，并可一键烘焙进 `Sparse PhaseBrick`。

---

## 三、RTX 5070 Ti（Vulkan 1.4.351）六大实机实验与定量结果

以下数据均在 **NVIDIA GeForce RTX 5070 Ti（16GB，Vulkan API 1.4.351）** 上通过 [phasetree_benchmark.py](../../samples/phasetree_benchmark.py) 实测获得（每项 20 次同步 `lc.synchronize()` 中位数 P50 / P95）。

### 实验 1：1,048 万采样点 GPU 数学不变量检验（`128³ = 2,097,152` 点 × 5 场景）

| 测试场景 | 采样点数 | 单负相违规数（$\#\{\phi_i < 0\} > 1$） | 1-Lipschitz 违规数（$\|\nabla \phi\| > 1.05$） | 最大实测 $\|\nabla \phi\|$ | 界面采样点数 | 界面平均 $-\mathbf{n}_i \cdot \mathbf{n}_j$ |
|---|---:|---:|---:|---:|---:|---:|
| `hourglass_cutaway` (Fig. 18) | 2,097,152 | **0** | **0** | 1.0093 | 24,730 | 0.5265* |
| `entremet_smooth_layered` (Fig. 13) | 2,097,152 | **0** | **0** | 1.0008 | 5,112 | **0.8691** |
| `contact_smooth_change` (Fig. 11/16) | 2,097,152 | **0** | **0** | 1.0006 | 3,006 | **0.8301** |
| `non_manifold_interface` (Fig. 25) | 2,097,152 | **0** | **0** | **1.0000** | 2,902 | **0.8583** |
| `hatfactory_8phase_diorama` (8相) | 2,097,152 | **0** | **0** | **1.0000** | 2,719 | **0.8170** |

> \*5 个场景共计 **10,485,760 个三维格点**均达成 **0 单负相违规**与 **0 Lipschitz 违规**。界面平均 $-\mathbf{n}_i \cdot \mathbf{n}_j$ 略低于 1.0 系因有限差分格点落在 $\pm 1.5$ 体素窄带内及 `hourglass` 薄壁跨面所致。

---

### 实验 2：官方论文视觉对齐（Fig. 11/13/18/22/25）与 Table 1 开销复刻

![PhaseTree Paper Parity Gallery](images/phasetree/exp2_paper_parity_gallery.png)

![Fig. 22 Hourglass Multiphase Refraction](images/phasetree/fig22_hourglass_refraction.png)

在同等「主射线 + 四面体法线 + 单方向漫反射」设置下复刻 **论文 Table 1**（Monolithic 单相 SDF vs Multiphase PhaseTree）：

| 分辨率 | 基准场景 | Monolithic P50 (ms) | Multiphase P50 (ms) | 纯多相求值开销 | 现象归因 |
|---|---|---:|---:|---:|---|
| **1080p** | `Hourglass (4-Phase)` | 0.566 | 0.811 | **+43.4%** | 4 相向量求值与 `Under`/`Over` 寄存器占用 |
| **1080p** | `HatFactory (8-Phase)` | 1.033 | 2.134 | **+106.6%** | 8 相向量算子随 $n_\phi$ 近似翻倍，印证论文线性瓶颈 |
| **1440p** | `Hourglass (4-Phase)` | 0.852 | 1.277 | **+49.8%** | 与 1080p 比例高度一致 |
| **1440p** | `HatFactory (8-Phase)` | 1.622 | 3.361 | **+107.2%** | 凸显将解析 PhaseTree 烘焙进 `Sparse PhaseBrick` 的必要性 |

---

### 实验 3：优化 1 消融 —— 多相增强 Over-Relaxation Sphere Tracing（HatFactory 8 相全折射 1440p）

| $\omega$ | 模式 | 1440p P50 (ms) | 1440p FPS | 平均步数 | P95 步数 | PSNR vs 精确 $\omega=1.0$ |
|---:|---|---:|---:|---:|---:|---:|
| 1.00 | Naive Baseline | **10.359** | **96.5** | 13.61 | 41 | ∞ (Ref) |
| **1.20** | Over-Relax + Cone $\epsilon$ | 10.597 | 94.4 | **12.13 (-10.9%)** | **36 (-12.2%)** | **34.41 dB** |
| 1.40 | Over-Relax + Cone $\epsilon$ | 10.952 | 91.3 | 13.57 | 37 | 34.30 dB |
| 1.55 | Over-Relax + Cone $\epsilon$ | 11.126 | 89.9 | 14.25 | 38 | 34.24 dB |
| 1.70 | Over-Relax + Cone $\epsilon$ | 11.222 | 89.1 | 14.71 | 41 | 34.33 dB |

> **工程结论**：在纯不透明多相场景（实验 5）中 Over-Relaxation 可稳定提速 ~5%，但在含 0.085 薄壁玻璃的 6 跳多相折射场景（实验 3）中，薄壁内回退与 Warp 分化抵消了步数减少带来的收益；真正实现数量级提速的是下文的 `Sparse PhaseBrick`。

---

### 实验 4：优化 2 & 3 —— 《帽子工厂》8 相箱庭（跨相距离着色 + Sparse Top-2 PhaseBrick + 实时脏砖笔刷）

#### 4.1 跨相距离驱动着色消融（论文 Section 8 Future Work）

![Distance-Driven Cross-Phase Shading Ablation](images/phasetree/exp4_distance_driven_shading_ablation.png)

#### 4.2 解析 vs Sparse Top-2 PhaseBrick 渲染与实时脏砖笔刷对比

![HatFactory 8-Phase Comparison and Step Heatmaps](images/phasetree/exp4_hatfactory_comparison.png)

| Analytic 8-Phase 原图 | Sparse PhaseBrick 384³ 原图 |
|---|---|
| ![Hero Analytic](images/phasetree/hero_hatfactory_8phase_analytic.png) | ![Hero PhaseBrick 384](images/phasetree/hero_hatfactory_8phase_phasebrick384.png) |

| 方案（8 相全折射 + 软影 + 5 步 Cone AO） | 1080p P50 (ms) | 1440p P50 (ms) | 1440p FPS | 折算 RTX 3060 1080p* | 全量烘焙 (ms) | 脏砖笔刷 (ms) | 活跃砖稀疏率 | 显存占用 (压缩比) | PSNR vs 解析 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **Analytic Naive (Paper Baseline)** | 6.288 | 10.359 | 96.5 | ~14.5 ms | — | — | — | ~0 MB | Ref |
| **Sparse PhaseBrick `256×192×256`** | 3.400 | 4.974 | 201.1 | ~7.8 ms | **0.65** | **0.245** (207砖) | 22.61% | **42.6 MB (9.0×)** | 27.77 dB |
| **Sparse PhaseBrick `384×256×384`** | **3.200** | **4.351** | **229.8** | **~7.4 ms (~135 FPS)** | **0.84** | **0.245** (461砖) | **16.77%** | **94.9 MB (12.1×)** | **28.43 dB** |

> \*RTX 3060 1080p 估算沿用 HF 路线图守门系数（5070 Ti 1080p 实测 × 2.3×）；后续可在 RTX 2060 Super 实机数据补齐后替换/补充实测列。

---

### 实验 5：攻破论文 Fig. 20 线性瓶颈 —— 图元数与相数扩展压测（2560×1440）

| 复杂度配置（1440p） | Analytic Naive (ms) | Analytic Over-Relax (ms) | **Sparse PhaseBrick (ms)** | **PhaseBrick FPS** | **加速比 vs 论文基线** | 烘焙耗时 (ms) |
|---|---:|---:|---:|---:|---:|---:|
| 16 图元 × 4 相 | 2.881 | 2.818 | **1.202** | 832 | **2.4×** | 0.43 |
| 16 图元 × 8 相 | 2.892 | 2.789 | **1.111** | 900 | **2.6×** | 0.43 |
| 48 图元 × 4 相 | 9.407 | 9.098 | **1.375** | 727 | **6.8×** | 1.01 |
| 48 图元 × 8 相 | 9.323 | 9.050 | **1.390** | 719 | **6.7×** | 0.94 |
| 96 图元 × 4 相 | 20.559 | 19.856 | **1.618** | 618 | **12.7×** | 2.03 |
| 96 图元 × 8 相 | 20.479 | 19.805 | **1.590** | 629 | **12.9×** | 2.15 |
| 128 图元 × 4 相 | 29.148 | 27.811 | **1.717** | 582 | **17.0×** | 2.84 |
| **128 图元 × 8 相** | **29.126** | **27.705** | **1.682** | **594** | **17.3×** | **2.91** |

---

### 实验 6：优化 4 —— 数据驱动 Python PhaseTree DSL → GPU 字节码 VM → 一键砖池烘焙

![Scaling and Python Bytecode DSL Comparison](images/phasetree/exp5_exp6_scaling_and_bytecode.png)

| 执行路径（34 指令 / 1,088 字节 SSBO，零 Shader 重编译） | 1440p P50 (ms) | 1440p FPS | 烘焙开销 | 显存占用 | 加速比 | 视觉保真度 |
|---|---:|---:|---:|---:|---:|---:|
| **GPU Bytecode VM 实时直算** | 19.692 | 50.8 | 0 ms（零延迟热重载） | 0.001 MB | 1.0× | Ref |
| **Bytecode → Sparse PhaseBrick (`256³`)** | **1.915** | **522.2** | **14.10 ms**（仅编辑时一次） | **41.11 MB** | **10.3×** | **30.62 dB** |

---

## 四、向《帽子工厂（HF）》引擎反哺与跨轨道组合路线

1. **阶段 A · 升级 `HF-DSL v2`**：在现有标量指令流中引入 PhaseTree 的 **6 个核心多相算子**（`SET_PHASE`、`OVER`/`UNDER`、`SMOOTH_LAYERED`、`PHASE_DIFFERENCE`、`CHANGE`、`CONTACT_SMOOTH`），动态编辑期走字节码 VM 热预览，落地时烘焙进 Object-Local Brick。
2. **阶段 B · 升级 `WorldBrickField` 为 8 字节 Top-2 `PhaseBrick`（`ROBO-2`）**：在现有 6 B/体素基础上仅增 **2 B/体素** 升级为 `(snorm16 d0, snorm16 d1, u8 m0, u8 m1, u8 prox_water, u8 prox_fire)`，即可原生获得 255 材质 $O(1)$ 无渗色融合、真多相内部折射、0.25ms 级动态脏砖 `Change`/`PhaseDifference` 以及跨相距离驱动湿泥/烘烤/边缘着色。
3. **阶段 C · 跨轨道顶会能力叠加（`ROBO-3` / `ROBO-5` / `ROBO-6`）**：
   - `ROBO-3`（外观上限）：叠加 **Sparse Convolution GPIS（SIGGRAPH Asia 2025）** 与 **Stylized Nonlinear MC（SIGGRAPH 2025, LuisaGroup）**；
   - `ROBO-2`（动态拓扑）：借鉴 **Dynamic GPU NanoVDB（SIGGRAPH Asia 2026 Best Paper）** 提升大世界砖池流送与水火扩散吞吐；
   - `ROBO-5`（物理上限）：结合 **OGC / DAT（SIGGRAPH 2025–2026）** 与 PhaseTree 单相 1-Lipschitz 距离查询实现齿轮无穿透啮合与剥落漆壳交互。

---

## 五、一键复现与跨 GPU 评测命令

```powershell
# 1. 编译全部 Vulkan 1.4+ PhaseTree 着色器并打包
.\rbc\shader\vk_compile.cmd
xmake build rbc_render_plugin
uv run pre-pack releasedbg

# 2. 旗舰/高阶显卡（1440p 主分辨率）
uv run python samples/phasetree_benchmark.py --res 1440p --out-dir build/phasetree_results --iters 20

# 3. 中端/底线显卡（如 RTX 2060 Super / RTX 3060，1080p 主分辨率）
uv run python samples/phasetree_benchmark.py --res 1080p --out-dir build/phasetree_2060s --iters 15

# 4. 单元测试与 C++ 回归
uv run pytest -v
xmake run ut_core
```
