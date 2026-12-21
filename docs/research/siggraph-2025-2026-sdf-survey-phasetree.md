# 近两年 SIGGRAPH（2025–2026）面向 SDF 游戏场景的前沿论文调研与《The PhaseTree》复现报告

> **记录日期**：2026-12-20  
> **所属科研主轴**：`sparse-sdf-scene`（北极星 1） & `ai-anim-battlesim-rl`（前沿论文复现）  
> **复现目标论文**：Eric Galin et al., **"The PhaseTree: Multiphase Signed Distance Fields"**, *ACM TOG (SIGGRAPH 2026)*, 45(4), Article 55. (`https://github.com/Arches-Team/PhaseTree`, MIT)  
> **测试硬件与底座**：NVIDIA GeForce RTX 5070 Ti 16GB · RoboCute `hf_dev` · LuisaCompute `next` / Strict-XIR / Vulkan 1.4.351

---

## 1. 近两年 SIGGRAPH（2025–2026）五大方向论文筛选摘要

围绕《帽子工厂（HatFactory）》纯代码全局稀疏体素 SDF 场景的性能与表现力上限，从 SIGGRAPH 2025 / SIGGRAPH Asia 2025 / SIGGRAPH 2026 / SIGGRAPH Asia 2026 筛选出 16 篇核心论文：

1. **建模 / SDF 表达**：
   - **The PhaseTree: Multiphase Signed Distance Fields** *(SIGGRAPH 2026, MIT)* —— **【本次选定复现】** 1-Lipschitz 多相向量 SDF，彻底统一多材质组合、厚壳涂覆（`Layered`/`SmoothLayered`）、按相裁切（`PhaseDifference`）、局部相变（`Change`）、非流形界面提取（`Interface`）与多相折射步进。
   - **Dynamic GPU Voxel Grids and Voxel-sequential Processing in NanoVDB** *(SIGGRAPH Asia 2026 Best Paper)* —— GPU 位并行动态稀疏拓扑重建与无树遍历顺序访问。
   - **Sphere Carving: Bounding Volumes for Signed Distance Fields** *(SIGGRAPH 2025, MIT)* —— 自动空球雕刻程序化 SDF 紧致外包体。
   - **Dual Contouring of Signed Distance Data (DCSDD)** *(SIGGRAPH 2026)* & **SuperSDF** *(SIGGRAPH 2026)* —— 离散 SDF 锐边提取与稀疏神经超分。
2. **渲染 / 材质 / Splatting**：
   - **Practical Gaussian Process Implicit Surfaces with Sparse Convolutions** *(SIGGRAPH Asia 2025, BSD-3)* & **Bounding Stratified Bernoulli Impulses for Ray Marching GPIS** *(SIGGRAPH 2026)* —— 稀疏卷积随机微几何与物理一致 NDF LOD。
   - **SDFRaster** *(SIGGRAPH 2026)* —— Delaunay 四面体连续 SDF 光栅化。
   - **Practical Stylized Nonlinear Monte Carlo Rendering** *(SIGGRAPH 2025, LuisaGroup)* —— 风格化多反弹非线性全局光照（NL-PF / NL-NRC）。
   - **ReSTCV** *(SIGGRAPH 2026)* & **Reservoir Splatting** *(SIGGRAPH 2025)* —— 实时光追低 SPP 降噪。
3. **物理仿真**：
   - **Offset Geometric Contact (OGC)** *(SIGGRAPH 2025)* & **Divide and Truncate (DAT)** *(SIGGRAPH 2026, NVIDIA Newton)* —— 免全局 CCD 的 GPU 毫秒级无穿透接触。
   - **VR-Doh (Elastoplasticity MPM)** & **Neural Stress Fields** *(SIGGRAPH 2025)* —— 实时黏土弹塑性形变与降阶断裂。
4. **动画与强化学习 AI**：
   - **Self-Supervised Motion Fields (SMF)** *(SIGGRAPH Asia 2025)* & **Shape Space Spectra** *(SIGGRAPH 2025 Best Paper)* —— 无骨骼形变迁移与跨形族特征模态。
   - **SMP** *(SIGGRAPH 2026, MimicKit)* / **PARC** *(SIGGRAPH 2025)* / **InstantMimic** *(SIGGRAPH Asia 2026)* —— 可复用动作先验与物理控制 RL。

---

## 2. 本仓库复现实现与四项优化

- **核心 Shader 库**：`rbc/shader/include/phasetree/{phasetree_core,phasetree_scenes,phasetree_shading}.hpp`
- **6 个 Vulkan 1.4+ Compute Kernel**：`rbc/shader/src/phasetree/{render_analytic,verify_invariants,brick_classify,brick_bake,render_phasebrick,render_bytecode}.cpp`
- **Python DSL 编译器与运行时**：`src/robocute/phasetree.py`
- **自动化基准套件与单测**：`samples/phasetree_benchmark.py`、`test/test_phasetree.py`

在 100% 复现论文全套算子与多相透明折射（含官方 GLSL 仓缺失的 `Layered`、`SmoothLayered`、`PhaseDifference`、`PhaseSmoothOver`、`Interface` 及 Fig. 22 折射步进）的基础上，落地了 4 项面向《帽子工厂》的优化：
1. **多相增强 Over-Relaxation 步进**（含 $t_{\max}$ 过冲安全回退）；
2. **跨相距离驱动物理着色**（论文 Section 8 Future Work：直读 $\phi_{\text{WATER}}$ / $\phi_{\text{EMBER}}$ / $\phi_{\text{LACQUER}}$ 零开销驱动毛细湿泥、窑火烤色与漆壳边缘 AO）；
3. **紧凑 8 字节 Top-2 稀疏多相砖池（`Sparse PhaseBrick`）**（1-Lipschitz 均匀空/固砖零分配 + 三线性 `coarse_sdf` 平滑 AO/软影 + 亚体素多相三线性重建 + 亚毫秒级 GPU 脏砖增量重算）；
4. **Python-to-GPU 数据驱动字节码 VM**（零 Shader 重编译热重载，并可一键烘焙入 `Sparse PhaseBrick`）。

---

## 3. RTX 5070 Ti（Vulkan 1.4.351）核心实测数据摘要

1. **数学不变量检验（`128³ × 5 场景 = 10,485,760` 点）**：单负相违规 **0**，1-Lipschitz 违规 **0**（`max|∇φ| = 1.000–1.009`）。
2. **论文 Table 1 复刻（同口径主射线+漫反射）**：`Hourglass (4相)` 多相开销 `+43.4%` (1080p) / `+49.8%` (1440p)；`HatFactory (8相)` 多相开销 `+106.6%` (1080p) / `+107.2%` (1440p)，验证了原论文解析求值随相数线性增长的瓶颈。
3. **《帽子工厂》8 相箱庭全画质（6 跳玻璃/水折射 + 软影 + 5 步 Cone AO，1440p）**：
   - Analytic Naive：`10.359 ms`（96.5 FPS）
   - **Sparse PhaseBrick `384×256×384`**：**`4.351 ms`（229.8 FPS，2.38× 加速）**，全量烘焙 **`0.84 ms`**，动态金缮/雕刻脏砖笔刷 **`0.245 ms`（461 砖）**，活跃砖稀疏率 **`16.77%`**，显存 **`94.92 MB`（较稠密 8 相压缩 12.1×）**，PSNR **`28.43 dB`**。
4. **复杂度扩展压测（攻破论文 Fig. 20，1440p）**：128 图元 × 8 相时，Analytic Naive 退化至 `29.13 ms`（34 FPS），而 `Sparse PhaseBrick` 保持 **`1.68 ms`（594 FPS，17.3× 加速）**，且 4 相与 8 相渲染耗时完全 $O(1)$ 无差。
5. **Python DSL 字节码工作流（34 指令 / 1,088 B）**：GPU 字节码 VM 直算 `19.69 ms`（51 FPS）→ 一键烘焙进 `Sparse PhaseBrick`（`14.10 ms`）后 **`1.92 ms`（522 FPS，10.3× 加速，PSNR `30.62 dB`）**。

---

## 4. 复现命令

```powershell
.\rbc\shader\vk_compile.cmd
xmake build rbc_render_plugin
uv run pre-pack releasedbg
# 旗舰/高阶显卡（1440p 主分辨率）
uv run python samples/phasetree_benchmark.py --res 1440p --out-dir build/phasetree_results --iters 20
# 中端/底线显卡（如 RTX 2060 Super / RTX 3060，1080p 主分辨率）
uv run python samples/phasetree_benchmark.py --res 1080p --out-dir build/phasetree_2060s --iters 15
uv run pytest -v
```
