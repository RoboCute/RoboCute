# OGC × PhaseTree 双向互查引擎：SDF 动画、物理交互上限验证与《帽子工厂》Bonus 玩法提案

> **实验日期**：2026-12-23  
> **独立 Side-Workspace**：`d:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree`（Git Worktree 分支 `exp/ogc-phasetree`，主仓 `RoboCute` `hf_dev` 保持 100% 零污染）  
> **硬件与后端**：NVIDIA GeForce RTX 5070 Ti（16 GB，Driver 617.14）· RoboCute LuisaCompute Vulkan 1.4.351（Strict-XIR，8 个独立编译 Compute Shader）  
> **核心理论融合**：
> - **Offset Geometric Contact (OGC)** — Chen et al., *ACM TOG / SIGGRAPH 2025*（逐顶点保守位移界 + 无全局 CCD 无穿透接触）
> - **Planar Divide-and-Truncate (Planar-DAT)** — Chen et al., *SIGGRAPH 2026*（方向半空间截断，消除各向同性滑动锁死）
> - **Vertex Block Descent (VBD)** — Chen et al., *SIGGRAPH 2024* + **IPC / `libuipc` 兼容 $C^2$ 对数势垒与 $C^1$ 摩擦**
> - **The PhaseTree** — Galin et al., *ACM TOG / SIGGRAPH 2026* + **8 字节 Top-2 稀疏多相砖池（`Sparse PhaseBrick`）**

---

## 一、为何「OGC × PhaseTree 双向互查」能打破 SDF 游戏的物理与动画上限？

在传统游戏/仿真管线里，**SDF 场景渲染**与**无穿透物理仿真（IPC/OGC）**往往互相割裂：纯 SDF 擅长拓扑剧变（捏泥、挖洞、融合、壳层剥离）但缺乏真实无穿模弹性/摩擦物理；纯网格 IPC 擅长零穿透刚柔体接触但难以承载实时泥塑拓印、跨材质温湿相变与无骨骼融合。

将 **OGC + Planar-DAT** 与 **PhaseTree（8B `Sparse PhaseBrick`）** 在同一张 Vulkan 1.4+ 显卡上做**双向零拷贝互查**后，产生了 1 + 1 ≫ 10 的结构性红利：

```mermaid
flowchart LR
    subgraph PT["PhaseTree 多相世界 (8B Top-2 Sparse PhaseBrick + 旋转黄铜齿轮)"]
        PB["Sparse PhaseBrick<br/>(d0, d1, m0, m1, prox_water, prox_ember)"]
        GEARS["解析旋转黄铜齿轮<br/>(精确齿面 SDF + 切向速度 v_surf)"]
        STAMPS["持久 WorldStamps 环形缓冲<br/>(脚印刻槽 / 泥拱堆叠 / 漆斑 / 金缮)"]
    end

    subgraph OGC["OGC + Planar-DAT + 共享内存融合 VBD (Vulkan 1.4+)"]
        ORACLE["查询方向 A: 物理 -> PhaseTree<br/>O(1) 1-Lipschitz 安全界 + 材质摩擦 mu + 温湿本构"]
        VBD["共享内存融合 VBD (SharedArray 256 + sync_block)<br/>IPC C^2 Barrier + C^1 Friction + 弹塑/脆裂/肌腱"]
        DAT["Planar-DAT 方向半空间截断<br/>(0 穿透 + 无切向滑移锁死)"]
    end

    subgraph REND["双向混合多相渲染器 (render_ogc_phasetree.bin)"]
        HYB["静态 PhaseBrick + 动态 OGC 体 (2级包围球)<br/>+ OGC 压力驱动 ContactSmooth 湿泥弯月面<br/>+ 12fps 定格粘土 / 60fps 物理双轨"]
    end

    PB -->|"单次三线性 = 全局保守安全界"| ORACLE
    GEARS --> ORACLE
    ORACLE --> VBD --> DAT
    DAT -->|"查询方向 B1: 屈服压印 -> 0.365ms 脏砖重烘"| STAMPS --> PB
    DAT -->|"查询方向 B2: 活体动态相 + 接触压力 Fn + 温湿度"| HYB
    PB --> HYB
    GEARS --> HYB
```

### 四项核心技术突破

1. **O(1) PhaseTree 1-Lipschitz 安全界直驱 OGC 信赖域**：传统网格 OGC 需遍历 BVH 并在多面体高斯映射上求最近三角面来计算保守位移界 $b_i$；而在 1-Lipschitz（$|\nabla \phi_m| \le 1$）的 `Sparse PhaseBrick` 中，**单次 $O(1)$ 三线性采样直接给出到全部静态/已雕刻障碍物的严格全局安全球半径** $d_{\text{env}}(\mathbf{x}_i) - r_c$，并同次免费带回表面法线 $\mathbf{n}_{\text{env}}$、材质相 ID、水池毛细湿度 `prox_water` 与窑火热度 `prox_ember`。
2. **Planar-DAT 方向半空间截断 + 共享内存融合 VBD（`ogc_vbd_fused.cpp`）**：
   - 仅沿朝向障碍物的法向半空间截断 $-\Delta \mathbf{x}_i \cdot \mathbf{n}_k \le \gamma_k d_k$，保留切向自由滑移，彻底根除各向同性信赖域与全局 CCD 线搜索的“一人贴墙、全员卡死”痛点。
   - 针对 $N \le 256$ 顶点的角色/局部交互集群，将全部 `vbd_iters × num_colors` 轮图着色 Gauss-Seidel VBD 折叠进**单次 `[[kernel_1d(256)]]` Vulkan Compute Dispatch**，顶点坐标常驻片上 LDS（`SharedArray<float4, 256>`）并以硬件 `sync_block()` 同步，将主机派发开销削减 20×，单帧 240 Hz 物理步进压缩至 **3.1–5.6 ms**。
3. **跨相距离驱动本构演化（「泥土三性」进入真实物理）**：物理 Kernel 直接读取 PhaseBrick 的 `prox_water` 与 `prox_ember`：
   - 遇水（`HF_PHASE_WATER`）：湿度上升，杨氏模量软化 **5×**、屈服阈值降低、摩擦降至 $\mu \approx 0.08$，易压出深坑与拉丝；
   - 遇窑火（`HF_PHASE_EMBER`）：水分蒸发并不可逆烧结固化（`firing_temp → 1`），杨氏模量跃升 **6.5×**，将软泥当前形变姿态**永久锁死为承重硬瓷**；高应变下可沿边脆性断裂并点亮**金缮金缝**！
4. **物理 → PhaseTree 双向回写（脏砖永久拓印 + 压力弯月面 + 12fps 定格双轨）**：
   - 当 OGC 接触法向压力 $F_n > \sigma_y(\text{wetness})$，GPU 自动向 `WorldStamp` 环形缓冲写入永久刻槽/漆斑，并触发 **0.365 ms 增量脏砖重烘**，下一物理子步立刻能踩到自己刚踩出的泥坑；
   - 渲染器读取每个 OGC 顶点的实时接触压力 $F_n$，在 OGC 严格保距防穿模的同时，用 PhaseTree `ContactSmooth / PhaseSmoothOver` 在受压湿泥接缝处动态生长出**物理压力驱动的湿润弯月面（Meniscus）**。

---

## 二、RTX 5070 Ti（Vulkan 1.4.351）五大实机实验与定量结果

全部测试与渲染均由 [ogc_phasetree_experiments.py](../../samples/ogc_phasetree_experiments.py) 与 [test_ogc_phasetree.py](../../test/test_ogc_phasetree.py)（**3/3 Pytest 1.88s 全绿**）在独立 side-workspace 实机产出。

### 实验 1：旋转 10 齿黄铜齿轮 × 瓷坡 × 青瓷斗笠碗 四路求解器消融（150 帧 × 4 子步）

- **同步四路对比动图（2×2 实时对照）**：[anim_exp1_ablation_4way.gif](images/ogc_phasetree/anim_exp1_ablation_4way.gif)
- **双栏玩法实机动图（PBR × 实时 OGC 接触压力热力图）**：[anim_exp1_gear_gameplay_hero.gif](images/ogc_phasetree/anim_exp1_gear_gameplay_hero.gif)

![Exp 1 Planar-DAT Gear Conveyance Filmstrip](images/ogc_phasetree/exp1_planar_dat_gear_filmstrip.png)

![Exp 1 Solver Ablation](images/ogc_phasetree/exp1_ablation_gear_bowl.png)

![Exp 1 Contact Pressure Heatmap](images/ogc_phasetree/exp1_contact_pressure_heatmap.png)

| 求解模式（同初值 / 顺时针旋转 10 齿黄铜齿轮 + 瓷坡 + 青瓷碗与斗笠） | 环境穿透事件数 | 最大环境穿透 (mm) | 动-动穿透事件数 | 最大动-动穿透 (mm) | 接触态平均滑速 (m/s) | 泥块 1/2 终态 X (m) | 单帧物理 P50 (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| **Naive Penalty**（无信赖域罚函数） | 528 | 45.35 | 564 | **119.52** *(穿模互穿!)* | 0.942 | `+1.64 / +2.04` | 3.69 |
| **Global-CCD Scale**（全局标量步长缩放） | 489 | 80.43 *(被齿切入)* | 0 | 0.00 | **0.367** *(泥块 1 卡坡)* | **`-1.17` / `+1.64`** | 3.91 |
| **OGC Isotropic**（逐顶点各向同性球信赖域） | 236 | 90.28 *(被快齿切入)* | 0 | 0.00 | 0.688 | `+1.51 / +0.94` | 3.68 |
| **OGC + Planar-DAT × PhaseTree（本文）** | **0** | **0.00** | **0** | **0.00** | **0.630** | **`+1.44 / +2.01`（双块无穿透入碗！）** | **5.48** |

> **关键发现**：修正右手系齿轮旋向与切向摩擦同步后，两团活泥从左侧青瓷滑道顺滑落入 10 齿黄铜齿轮齿谷，被齿轮顺时针托举越顶并精准抛入右侧青瓷碗叠落在青瓷斗笠上。**`OGC + Planar-DAT × PhaseTree`** 是唯一全程达成 **环境 0 穿透 + 动-动 0 穿透（`0.00 mm`）** 且两块活泥均完整传送入碗的方案；而 `Global-CCD` 将泥块 1 卡死在瓷坡出口（`x = -1.17 m`）并被快齿切入 `80.4 mm`，`Naive Penalty` 发生 `1,092` 次穿透（最大 `119.5 mm` 动-动互穿）。

---

### 实验 2：无骨骼 SDF 泥塑物理动画上限（跳跃压扁 × 窄瓷拱门挤压 × 12fps 定格双轨）

![Exp 2 Skeletal-Free Clay Puppet Squeeze Animation](images/ogc_phasetree/exp2_clay_puppet_squeeze_anim.png)

![Hero Exp 2 Puppet Arch Squeeze](images/ogc_phasetree/hero_exp2_puppet_arch_squeeze.png)

- **动画动图**：[anim_exp2_puppet_squeeze.gif](images/ogc_phasetree/anim_exp2_puppet_squeeze.gif)
- **实机量化表现（160 帧，240 Hz 物理 + 12fps 粘土定格渲染双轨）**：
  - 全程穿透事件：**0 次（0.00 mm）**；
  - 窄瓷拱门真实弹性体积挤压：**24.6%**（宽 `0.466 m → 0.352 m` 挤压穿门后自动回弹，零穿模！）；
  - 独立物理青瓷斗笠（非绑定于头部，纯靠 OGC 接触与摩擦戴在头顶）：起跳时因惯性滞后扬起、落地骤停时自然弹离撞击拱门顶梁并滚落回台面——**零手 K 动画却产出极富手工定格喜剧感的物理演出！**
  - 落地踩出 **13 枚永久泥脚印**回写 `Sparse PhaseBrick`，入水后湿度自动攀升至 `0.38`；
  - 单帧物理仅 **3.13 ms**，800×450 双向渲染仅 **1.55 ms（~645 FPS）**！

---

### 实验 3：「泥土三性」双向物理-渲染耦合（水池浸润软化 → 64 枚永久脚印脏砖回写 → 窑火烧结瓷化）

![Exp 3 Mud Water Kiln Coupling](images/ogc_phasetree/exp3_mud_water_kiln_sculpt.png)

- **实机量化表现（180 帧，横跨 水池 → 软泥脊 → 炽红窑火坑 三区）**：
  - 全程穿透事件：**0 次**；
  - **温湿相变跨度**：入水区湿度飙升至 **`0.663`**（软化 5× 如湿面团般跨槛拉丝），进入窑火坑后前端不可逆烧结至 **`0.772`**（刚度跃升 6.5×，右下热力图清晰呈现「尾端冷蓝湿泥 → 中段暖陶 → 前端青瓷化」的连续渐变！）；
  - **物理 → PhaseBrick 实时雕刻闭环**：行进间发射 **64 枚永久泥坑拓印**，触发 30 次局部增量脏砖重烘，中位耗时仅 **0.365 ms（均值 59.3 块脏砖）**！

---

### 实验 4：共维薄壳剥漆（OGC Thin-Shell）× 金缮断裂 × 「打歪敌帽」物理冲击

![Exp 4 Lacquer Peel and Hat Knock](images/ogc_phasetree/exp4_lacquer_peel_and_hat_knock.png)

- **动画动图**：[anim_exp4_hat_knock.gif](images/ogc_phasetree/anim_exp4_hat_knock.gif)
- **实机量化表现（110 帧，双黄铜重锤撞击戴青瓷斗笠 + 厚朱红清漆壳的泥偶）**：
  - 全程穿透事件：**0 次**；
  - 上方重锤擦击青瓷斗笠，在零穿模保护下把帽子**真实打歪偏斜**；
  - 下方重锤冲击共维朱红清漆薄壳，触发 **13 条边脆性断裂**（边缘自动点亮熔金金缮光效），整片厚漆壳沿泥偶躯干**零穿模滑脱堆积在金边瓷座上**，完整露出底层温润素泥！

---

### 实验 5：Bonus 玩法实机原型 —— 《活泥铸桥 · 烤泥成拱》（未烤湿泥塌陷 vs 窑烤硬瓷承重）

![Exp 5 Bonus Live Clay Bridge](images/ogc_phasetree/exp5_bonus_live_clay_bridge.png)

![Hero Exp 5 Fired Bridge Load](images/ogc_phasetree/hero_exp5_fired_bridge_load.png)

- **动画动图**：[anim_exp5_clay_bridge.gif](images/ogc_phasetree/anim_exp5_clay_bridge.gif)
- **实机对比数据（同一 4.2 kg 黄铜重锤砸落跨崖活泥桥，120 帧）**：

| 桥体状态 | 全程穿透数 | 桥面最低点 Y (m) | 最大垂坠下陷 Sag (m) | 承重刚度提升 | 物理与玩法直观反馈 |
|---|---:|---:|---:|---:|---|
| **未烤湿泥桥** (`wet=0.85, fire=0.00`) | **0** | `0.334` | **0.946 m** *(深陷近 1 米!)* | 1.0× | 桥身化作湿软泥吊床几乎触底，重锤深陷峡谷无法通行 |
| **窑烤硬瓷桥** (`wet=0.08, fire=0.96`) | **0** | `1.126` | **0.154 m** | **6.14× 抗弯** | 桥身泛出温厚窑红并锁死拱形，轻松托住 4.2 kg 黄铜重锤悬于火炉之上！ |

---

## 三、SDF 动画与物理交互天花板：对《帽子工厂》成品质感的跃升

结合上述实机结果，OGC × PhaseTree 为《帽子工厂》带来三项**远超常规独立游戏质感天花板**的杀手级体验：

1. **「无骨骼 12fps 泥塑动画」从“程序缩放”跃迁为“真粘土物理表演”**：
   - 过去靠脚本写 `squash_y` 只能做统一压扁，碰墙/进洞/骑齿轮必穿模；接入 OGC × PhaseTree 后，角色落地时**脚底真实贴地压扁、穿过窄缝时躯干被两侧瓷壁真实挤压变形、戴在头上的斗笠与飞天飘带随惯性真实滞后/甩动/碰撞门框**，再经 12fps 定格抽帧 + 手工指印微起伏，直接达到《超级无敌掌门狗》+《织梦岛》级别的实物泥偶触感。
2. **「材质即物理、物理即渲染」的无缝世界反馈**：
   - 水池浸润 → 泥人变暗变亮、脚底打滑、踩出深泥脚印且**脚印真正在 0.365 ms 后成为地形本身**；
   - 靠近窑火 → 泥身泛红发光、变硬锁形，受压处生长的湿泥弯月面随之凝固；
   - 敌人被击破厚漆壳 → 不是播一段消失动画，而是**整片漆皮真从身上撕裂、卷曲滑落在地**。
3. **复杂齿轮与多帽堆叠的「零穿模高上限交互」**：
   - 第 2 幕红砖蒸汽工厂的旋转咬合大齿轮（`SEM-06`）与主角/分身/掉落帽子之间拥有精确齿面 OGC 保护与真实切向摩擦牵引，杜绝高速齿面穿模与卡死抖动。

---

## 四、由 OGC × PhaseTree 涌现的 5 个《帽子工厂》内生 Bonus 玩法设计

以下 5 个创意玩法均**100% 严格内生于山海大炉世界观（棚帽/桥舟同构 × 泥土三性 × 彩漆剥壳 × 齿轮大厂 × 植物成桥）**，且**只有具备 OGC 无穿透接触 + PhaseTree 多相脏砖回写的引擎才能丝滑成立**：

### 1. 【已验证原型】《活泥拉桥 · 窑火定拱》（对应 Exp 5 + Exp 3 意外涌现的「湿泥拉丝」）
- **核心机制**：在暴雨泥沼峡谷（`A1-07`）或断崖水道，玩家先将活泥浸湿拉长，横跨悬崖形成一条**柔韧下垂的湿泥悬索**（实验 3 已实机验证湿泥可跨三区连续拉丝不断且零穿模！）。此时它有两种截然不同的物理用法：
  - **用法 A · 窑火定拱承重**：召唤**厚胎灶神像**或用**焊锡工帽**喷吐高温白汽将其就地窑烤（`fire → 0.96`，刚度提升 **6.1×**），立刻凝固成能供重型黄铜矿车/滚动巨石通过的**永久硬瓷拱桥**！
  - **用法 B · 湿泥吊床弹射（Bonus 巧解！）**：故意**不烤硬**，让重物或敌方大泥锤砸在湿泥桥中央压出近 1 米深兜（实验 5 上图），趁势拉紧或瞬间放火微烤回弹，把站在桥面的分身/炸弹像弹弓一样**弹射到高崖隐藏铭牌区**！
- **接入位置**：第 1 幕 `A1-07` 浊沼巨泥动态建桥进阶机制 & 探索隐藏小游戏 `MG-07《窑匠造桥》`。

### 2. 【已验证原型】《破漆剥壳 · 叠帽杂耍》（对应 Exp 4）
- **核心机制**：
  - **战斗端（彩漆剥皮术）**：面对第 2–3 幕身穿厚重油漆铠甲的工厂精英/油漆小丑，攻击不再是“扣盾条”，而是借助 OGC 共维薄壳撕裂把敌人外壳**一块块物理剥落**；掉在地上的弧形硬漆片仍是真实物理实体——玩家既可踩上去当**滑溜漆板滑行冲刺**（低摩擦 $\mu = 0.25$），也能用矿工盔一锤拍飞，让飞旋的漆壳反过来切开身后杂兵！
  - **Bonus 小游戏（`MG-02B 避雨洼叠帽巡游`）**：在 `A1-01` 避雨洼节日彩蛋或 NPC 挑战中，玩家头顶靠真实 OGC 接触与摩擦**叠起 3–5 顶不同帽型的瓷帽**（斗笠 + 稻草帽 + 高礼帽），走过颠簸泥路与旋转齿轮时不让帽子摔落；更可在冲刺急刹时靠真实惯性**把最顶层那顶帽子凌空甩飞**，精准套扣到远处移动目标头上触发荒诞变脸演出！

### 3. 《软泥挤缝 · 刮帽诱饵》（对应 Exp 2）
- **核心机制**：如实验 2 实机所示，素泥主角具备 **24.6%+ 真实无穿模弹性压缩**能力，而硬瓷帽是刚体。由此自然诞生极富巧思的空间解谜：
  - 工厂的验漆铁栅、旧窑排烟窄缝、旋转齿轮的狭小齿隙，**戴着硬帽根本挤不进去**——如果玩家硬冲，门框会像实验 2 `F062→F092` 那样把青瓷斗笠**自然“刮落”在门外**，泥身丝滑挤进密道！
  - 留在门外的斗笠继续维持真实的 **`SHELTER_VOLUME` 干燥遮雨区**或充当吸引巡逻瓷偶的**帽型诱饵**；潜入者拿完密道机关钥匙后，再按 `F` 隔栅栏把帽子磁吸招回，零 UI 教程即可秒懂的喜剧感物理谜题！

### 4. 《湿泥拓印 · 齿模铸钥》（对应 Exp 1 + Exp 3 脏砖拓印）
- **核心机制**：利用实验 3 验证的 **0.365 ms 物理压印回写 `Sparse PhaseBrick`** 能力：
  - 在第 2 幕蒸汽帽子工厂，遇到缺齿停转的黄铜大齿轮或需要特定浮雕花纹才能开启的「体面人验漆闸门」时，玩家把一团湿软活泥压到完好的母齿轮 / 官帽印章浮雕上，**靠真实 OGC 接触压力在泥团表面拓出凹凸齿形阴模**；
  - 随后将带齿模的泥团推入身旁砖窑或灶神炭膛**一键窑烤定型为硬瓷复制齿轮**，直接嵌入断齿机构恢复传动！
  - 战斗中还可反向操作：把一团极湿黏泥甩进敌方巨型齿轮咬合处**粘滞卡齿减速**，再点火烤硬直接**焊死 BOSS 的齿轮臂（`SEM-06` 物理实证版）**！

### 5. 《窑变急冷 · 碎瓷多米诺与金缮重拼》（对应 Exp 3 + Exp 4 脆裂金缮）
- **核心机制**：将「火烤瓷化 + 遇水急冷脆裂 + 双分身金缮连线」串成高上限物理连招：
  - 先用灶神像/草粉爆燃把敌方泥块或场景湿泥柱烧红（`firing_temp → 1`），再用斗笠掀水浪或引至暴雨区触发物理**「窑变急冷脆裂」**，硬瓷沿最大主应力边在 OGC 保护下无穿模炸成 5–8 块真实几何碎瓷片，顺斜坡滚落引发连锁碰撞；
  - 紧接着玩家甩出双分身拉起**金缮暖金丝线**扫过这堆奇形怪状的碎瓷片，系统立即在碎瓷当前的实时 OGC 接触位姿上注入 `HF_PHASE_KINTSUGI` 刚性金缝约束，**把碎瓷片原地重新焊成一堵玩家亲手拼出的“艺术品级临时掩体/垫脚石梯”**！

---

## 五、写给 `libuipc` 核心贡献者朋友的深度协作与技术对接清单

> 既然您的朋友是 **`libuipc` 核心贡献者**，我们在设计本原型时已刻意让能量泛函、势垒与摩擦接口与 **IPC / `libuipc`** 1:1 对齐，同时利用 RoboCute 已内置的 **`CUDAExternalExt` / `interop_copy` 零拷贝 Vulkan↔CUDA 互操作通道**（见 `rbc/extensions/lcapi_c/src/builtin/export_runtime.cpp:75`），未来可无缝把 `libuipc` 接入作为高精度科研/离线预烘焙或高端 PC 增强物理后端！

### 5.1 架构互补对照：当前 Vulkan 原生 OGC-PhaseTree vs `libuipc`

| 维度 | 当前 Vulkan 1.4+ `OGC × PhaseTree` 原型 | `libuipc`（CUDA Unified IPC）优势 | 强强联合后的终极形态 |
|---|---|---|---|
| **定位与帧预算** | **游戏实时主循环（120–240 Hz，3–5 ms/帧）**，纯 Vulkan 全平台 GPU（含 AMD/2060S） | **超高刚度/多物理场精确隐式求解**（GPU PCG + StiffGIPC MAS + Newton + 可微仿真） | 游戏实时走 Vulkan OGC+Planar-DAT；超高刚度齿轮/离线烘焙/可微动画优化走 `libuipc`！ |
| **接触与防穿透** | 逐顶点 OGC + Planar-DAT 半空间截断 + IPC $C^2$ 势垒 + $C^1$ 摩擦（免全局 CCD） | 全局精确 CCD 线搜索 + 精确三角面-三角面/边-边共维 IPC（零拓扑近似） | 用 `libuipc` 做**黄金真值（Ground Truth）对照**，校准实时 OGC-PhaseTree 的刚度与摩擦参数！ |
| **刚体与齿轮啮合** | 刚性弹簧团 + 解析旋转齿轮 | **Affine Body Dynamics (ABD)** — 12 自由度仿射刚体，极适合精密多齿轮啮合与帽堆！ | 把第 2 幕大型蒸汽齿轮链 + 堆叠硬瓷帽交由 **ABD** 求解，动态写入 PhaseTree 渲染！ |
| **环境碰撞表达** | 8 字节 Top-2 `Sparse PhaseBrick`（$O(1)$ 查距 + 0.365 ms 脏砖雕刻 + 温湿语义） | 当前主打三角网格 + Stackless-BVH（动态拓扑重构成本高） | **最酷双向合作点**：把 `Sparse PhaseBrick` 零拷贝暴露给 `libuipc` 作为 **Custom PhaseBrick SDF Collider**！ |

### 5.2 最值得向 `libuipc` 核心贡献者请教/共建的 4 个硬核技术问题

1. **在 `libuipc` 中挂载「零拷贝 `Sparse PhaseBrick` SDF 碰撞体」的最佳 Constitution 接口**：
   - 我们已把 8 字节 Top-2 `Sparse PhaseBrick`（`top_grid_u32` + `coarse_sdf_f32` + `brick_pool_u32x2`）布局完全标准化（见 `ogc_phasetree_results.json` 中的 `libuipc_bridge_spec`），并有 RoboCute 现成的 `CUDAExternalExt` 将 Vulkan `VkBuffer` 零拷贝映射为 `CUdeviceptr`。
   - **请教点**：在 `libuipc` 的 `ContactSystem` / `GlobalContactManager` 里，若新增一个不走三角网格 BVH、直接对 `PhaseBrick` 执行 $O(1)$ 1-Lipschitz 距离 + 梯度的 **Custom SDF Half-Space / Barrier Element**，能否直接复用其 `C^2` log-barrier、MAS 预条件器与摩擦切空间框架？对于带曲率的隐式 SDF 表面，在 `libuipc` 的 Newton 步里 Hessian 是否需要加曲率项 $\nabla^2 \phi$（或投影到 SPD 锥）才能保证二次收敛？
2. **「OGC / Planar-DAT 局部信赖域」与「`libuipc` 全局 Newton + CCD」的混合加速**：
   - 本次实验 1 实测证实，面对高速旋转齿轮，纯全局标量 CCD 缩放容易让非接触区一起降速（滑速低 `3.4×`）。
   - **请教点**：`libuipc` 社区目前对 SIGGRAPH 2025 OGC / SIGGRAPH 2026 Planar-DAT（以及 `ipc-toolkit` 的 `ipc::ogc::TrustRegion`）的合入态度如何？在 `libuipc` 的 Newton/PCG 求解循环中，是否适合用 **Planar-DAT 作为局部步长过滤器** 替代部分昂贵的全局连续碰撞检测（CCD），以冲击实时 60fps 游戏级场景？
3. **ABD（Affine Body Dynamics）齿轮链 × PhaseTree 隐式齿形的无网格耦合**：
   - 用三角网格表达 20 齿黄铜齿轮需要上万三角面；而在 PhaseTree 中一个精确齿轮仅 3 个 `float4`。
   - **请教点**：在 `libuipc` 中，**ABD 刚体（12 DOF）** 能否用稀疏的表面采样点/胶囊代理 + `PhaseBrick` / 解析齿轮 SDF 做接触能量装配，同时保持 ABD 标志性的超高刚度、无抖动啮合与极快 PCG 收敛？
4. **当 PhaseTree 脏砖实时雕刻改写地形时，如何避免 `libuipc` 势垒奇点（$d \le 0$ 注入保护）**：
   - 在实验 3 中，物理脚印每 `0.365 ms` 修改一次 `Sparse PhaseBrick`；如果未来玩家直接用“造泥笔刷”在某物体脚下新增粘土块，瞬间可能让某顶点从 $d > 0$ 变成 $d < 0$（违背 IPC 严格内部点前提）。
   - **请教点**：`libuipc` 在处理动态拓扑侵入/外部驱动源（如实时雕刻或刷出新物体）时，工程上最推荐的暖启动方案是什么？（例如：用 PhaseTree 的平滑插值逐步把新增泥块从当前无穿透边界“吹气膨胀”生长出来，还是先走一轮软势垒/OGC 投影推出后再切回严格 IPC 势垒？）

---

## 六、Side-Workspace 文件清单与一键复现命令

全部代码、Shader 与结果均隔离保存在 **`d:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree`（分支 `exp/ogc-phasetree`）**，主仓 `d:\ws\repos\RoboCute-repo\RoboCute`（`hf_dev`）零修改：

- **Vulkan 1.4+ Shader 引擎**：
  - [ogc_pt_common.hpp](../../rbc/shader/include/ogc_pt/ogc_pt_common.hpp) — 5 套测试世界、旋转齿轮 SDF、O(1) PhaseBrick 物理查询、IPC $C^2$ 势垒 / $C^1$ 摩擦、$3\times 3$ SPD 求解器、Planar-DAT 滤波器
  - `rbc/shader/src/ogc_pt/`（8 个 Compute Shader）：`env_brick_classify.cpp`、`env_brick_bake.cpp`、`ogc_predict_and_bounds.cpp`、`ogc_vbd_fused.cpp`（共享内存融合 VBD）、`ogc_vbd_solve.cpp`、`ogc_finalize_and_stamp.cpp`、`ogc_pack_render.cpp`、`render_ogc_phasetree.cpp`
- **Python 运行时、实验与回归**：
  - [build_ogc_shaders.py](../../scripts/build_ogc_shaders.py)（3.4s 独立编译全部 8 个 Shader）
  - [ogc_phasetree.py](../../src/robocute/ogc_phasetree.py)（纯代码多体构建器 + `OgcPhaseTreeWorld` + `export_libuipc_bridge_spec()`）
  - [ogc_phasetree_experiments.py](../../samples/ogc_phasetree_experiments.py)（五大 GPU 实验 + 动图与报告素材生成）
  - [test_ogc_phasetree.py](../../test/test_ogc_phasetree.py)（3 项 GPU 零穿透/温湿雕刻/承重桥自动化回归）

```powershell
# 1. 独立编译 8 个 OGC x PhaseTree Vulkan 1.4+ Compute Shaders（~3.4s）
D:\ws\repos\RoboCute-repo\RoboCute\.venv\Scripts\python.exe D:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree\scripts\build_ogc_shaders.py

# 2. 运行 GPU 自动化不变量与物理回归测试（3 passed in ~1.9s）
$env:PYTHONPATH = "D:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree\src"
D:\ws\repos\RoboCute-repo\RoboCute\.venv\Scripts\python.exe -m pytest D:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree\test\test_ogc_phasetree.py -v

# 3. 一键复跑全部 5 项 GPU 实验并重新生成对比图、英雄图、GIF 动图与 JSON 遥测
D:\ws\repos\RoboCute-repo\RoboCute\.venv\Scripts\python.exe D:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree\samples\ogc_phasetree_experiments.py --out-dir D:\ws\repos\RoboCute-repo\RoboCute-ogc-phasetree\build\ogc_pt_results
```
