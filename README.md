# 星球计划 · Project Planet

> 基于 **Pluguin Loader (PL) v0.3** 原生 3D / GUI 扩展架构构建的《钢铁雄心4》宇宙与多星球大战略插件。

## 核心特性

1. **永久 3D 圆形地球（真球面交互、无平面展开）**
   - 不依赖任何外部 `.shader` 覆写模组，通过 PL v0.3 的运行时 `D3DCompile` 内存插桩将原版及任意 Mod 地图渲染为永久 3D 球面地球。
   - 同步接管 `CGraphicalMap::ScreenToWorld`（精确射线-球面求交与解析反投影）及 `CMapIcon::UpdatePosition` / `CMatrix4::ProjectPointToScreen`（2D 兵牌、部队图标与地名完美贴合 3D 球面并自动背面地平线遮挡）。
2. **群星风格太阳系星图视图**
   - **双触发入口**：在地球视图将镜头拉远至轨道高度自动触发，或随时点击右下角宇宙地图模式按钮 / 按 `F10` 切换。
   - 进入太阳系视图自动隐藏地球政治填色、国界与 2D 兵牌，呈现带云层与大气瑞利散射的自然地球、太阳、月球与太阳系 7 大占位行星（水星、金星、火星、木星、带光环土星、天王星、海王星）及轨道线。
   - 单击选中天体查看详情，双击或点击「进入星球地表」平滑飞掠切回地球或进入月球。
3. **跨星球实时星空可见**
   - 在地球 3D 球面视图地平线外可实时看到深空星空、月球、太阳及可见行星。
   - 在月球 3D 地表视图天空中可实时看到带太阳相位变化的自然蓝色地球与其他天体。
4. **可游玩 3D 球面月球（独立方案 A · 100% Mod 兼容）**
   - 6 面归一化立方球（Normalized Cube-Sphere）真实 3D 起伏地貌，零极点拉伸畸变；支持直接放入 NASA LRO CC0 贴图 `assets/moon/moon_albedo.png` 一键覆盖。
   - 280 个有机球面省份、32 个战略大区、6 类地质地形、5 类战略资源（氦-3、钛矿、水冰、稀土、光照）、4 套可替换 3D `.obj` 占位地标模型。
   - **RimWorld 风格规则包随机命名**（`assets/naming/lunar_rulepacks.json`）+ 经典月面占位地名 + 玩家自定义重命名，自动持久化到 `pl_data/project.planet/moon_state.json`。
   - 支持单省涂色、整大区涂色、连续涂色画刷，以及政治 / 地形 / 资源三种地图模式。
5. **自适应右下角小地图**
   - 地球视图保留原版 `mini_map_interface`；太阳系视图自动隐藏；月球视图无缝切换为实时联动 3D 镜头的月球小地图（支持点击/拖拽直接定位镜头）。
6. **标准 Clausewitz 声明式 `.gui` / `.gfx` / `.yml` 架构**
   - 全部界面定义于 `interface/pp_planet_ui.gui` 与 `interface/pp_planet_ui.gfx`，支持保存后 1 秒自动热重载与 Mod 覆写。

## 安装与使用

1. 安装 **Pluguin Loader v0.3+**。
2. 将构建好的 `project_planet/` 文件夹放入 `PluguinLoader/plugins/project_planet/`。
3. 在游戏主菜单「插件管理器」中启用 **星球计划 · Project Planet** 并进入战局。
4. 常用快捷键：
   - `F10`：一键在星球地表与太阳系星图之间切换
   - 鼠标滚轮：缩放（地球/月球拉远至轨道高度自动切入太阳系）
   - 鼠标右键 / 中键拖动或 `WASD`：在太阳系 / 月球中旋转与平移镜头
   - `Esc`：月球退回太阳系 / 太阳系返回地球

## 独立构建

```bash
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

## 面向后续登月系统的脚本桥接 (`pp_*`)

任意 HOI4 Mod 可通过 `set_temp_variable` 直接调用：
- `pp_ping` → 返回 `pp_pong = 1`, `pp_moon_provinces = 280`, `pp_moon_states = 32`
- `pp_get_view_mode` / `pp_set_view_mode` (`0=地球, 1=太阳系, 2=月球`)
- `pp_moon_claim_province` / `pp_moon_claim_state`（配合 `pp_country_id`）
- `pp_moon_reroll_names`（传入随机种子）
- `pp_moon_query_stats`（查询指定国家在月球的省份数、大区数及 5 项资源总产量）
