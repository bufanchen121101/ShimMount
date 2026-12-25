# ShimMount · 项目信息文件

| 字段 | 内容 |
|---|---|
| **项目名** | ShimMount |
| **仓库** | https://github.com/bufanchen121101/ShimMount |
| **作者** | bufanchen121101 |
| **版本** | 0.2.0 (2026-12-26) |
| **状态** | 实验性 / 原型（设备实跑通过，已知多个 bug 待修） |
| **许可证** | GNU General Public License v3.0（GPL-3.0），见 LICENSE |
| **平台** | Android 13 (SDK 33)，arm64-v8a |
| **执行身份** | uid 2000 (shell)，无 root / 无内核 mount / 无 FUSE / 无 userns |
| **验证设备** | vivo V2272A（Android 13, kernel 5.4.281-qgki） |
| **上游集成** | Axter（AxManager 分支）的 ShimMount 引擎 |
| **主要入口** | `shimmount`（引擎脚本）、`linkmount`（v5 数值账本引擎）、`src/axm_map.c`（LD_PRELOAD 注入库源码） |
| **运行时路径** | `/data/user_de/0/com.android.shell/axeron/linkmount/…`（可用 `AXM_BASE` 覆盖） |

## 能力一览（当前源码状态）

| 操作 | 机制 | 全局生效 | 卸载还原 |
|---|---|---|---|
| `settings put`（secure/global） | 原值写进系统自带 `default` 列 + 真写 | ✅ | 读 `default` 写回 |
| `settings delete`（secure/global） | 存 default + 写哨兵 `__AXM_DEL__` | ✅（哨兵替 null） | 读 `default` 写回 |
| `settings get` | 真读；读到 `__AXM_DEL__` 输出 `null` | — | — |
| `settings put/delete`（system） | 退回影子规则（`rules/<id>.binder`） | ❌ 仅注入进程 | 删规则 |
| `pm disable-user/disable/enable` | 真写 + 记录原状态 1 bit | ✅ | 按原状态 `enable`/`disable-user` |
| 文件创建/修改/删除/目录 | `libaxmmap.so` LD_PRELOAD VFS 映射 → `overlay/` | ❌ 仅注入进程 | 删 `.map` 规则 |

## 目录清单

| 路径 | 说明 |
|---|---|
| `README.md` | 总览 + 实现讲解 + 用法 + 限制 |
| `INFO.md` | 本信息文件 |
| `LICENSE` | GPL-3.0 全文 |
| `shimmount` | 引擎脚本（`sm_bin` 生成的 `cmd` 包装器、`sm_add/sm_merge/sm_del` 等） |
| `src/axm_map.c` | `libaxmmap.so` 源码：LD_PRELOAD、`AXM_MAP` 规则、50+ libc hook、多槽缓冲 |
| `integration/functions.sh` | Axter 安装流程里设置注入环境的部分（参考） |
| `linkmount` | LinkMount v5 引擎（数值账本 / 自动规则 / cmd 包装器） |
| `docs/linkmount.md` | LinkMount v4/v5：账本格式、自动规则、命令层、限制 |
| `docs/module-format.md` | 模块包格式、规则来源（manifest/binder/auto）、注入环境 |
| `docs/settings-default-column.md` | settings `default` 列机制 + 实测记录 + 边界 |
| `docs/vfs-mapping.md` | 文件操作的 VFS 映射说明 |
| `docs/file-snapshot.md` | 文件「真写+备份」备选方案（要全局生效时） |
| `docs/settings-limits-and-pm.md` | settings 的限制/代价 + pm 真写方案 |
| `docs/integration-plan.md` | 接入 Axter 的改动方案 v3（pm 真写等） |
| `tests/03-test-default-layer.sh` | settings default 列测试（PASS=7/0） |
| `tests/05-test-file-ops.sh` | 文件快照测试（PASS=6/0） |
| `tests/12-test-pm.sh` | pm 真写可逆测试（PASS=7/0） |
| `tests/13-test-integration.sh` | 三合一集成测试（PASS=14/0） |
| `tests/15-test-pm-orig-disabled.sh` | 原状态 disabled 还原（PASS=4/0） |

## 依赖

- Android shell（uid 2000）可用的命令：`settings`、`dumpsys`、`pm`/`cmd`、`sh`、`awk`、`sed`、`grep`
- 注入：`LD_PRELOAD`（加载 `libaxmmap.so`）+ `PATH` 前置 `$SM/bin`
- App 侧（Axter）：调用引擎的 `add`/`merge`/`del` 并给模块脚本设置注入环境

## 已知限制（详见 README / docs）

- 只处理 user 0；不支持 `--user` / `[TAG]` / `default` 等参数形态
- `dumpsys settings` 文本解析，属非稳定内部输出
- 覆盖系统 `default` 列（`defaultSystemSet` 语义被占用）
- `settings delete` 哨兵值对未注入进程可见
- VFS 映射仅注入进程内可见（非内核挂载）
- pm 仅 disable-user/enable；厂商保护包会退回影子
- 实验性，多个 bug 待修

## 安全提示

- 令牌（GitHub token）已在此前对话中明文出现，请到 GitHub 设置里 **吊销并重新生成**。
- 本仓库不包含任何令牌/凭据。
