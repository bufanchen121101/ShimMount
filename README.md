# ShimMount

> **在 Android 13 / uid 2000 (shell, 无 root) 上做"类挂载"**：用 `LD_PRELOAD` 的 VFS 路径映射、`PATH` 上的 `cmd` 包装器，
> 以及 Android 系统自带字段，让 zip 模块的脚本操作 **真正生效** 并且在模块卸载时 **自动还原**。

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

ShimMount 最初是 [Axter](https://github.com/axeron)（AxManager 的分支）里的一个挂载引擎，用来在没有 root、
没有内核 mount、没有 FUSE、没有 user namespace 的手机上，获得接近「挂载」的体验。本仓库是它的**独立说明 + 参考实现**。

---

## ⚠️ 状态

**实验性 / 原型**，在 vivo V2272A（Android 13, SDK 33, kernel 5.4.281）上实测通过，仍有许多边界与已知 bug（见文末）。
不是内核挂载，不能绕过 Android 权限模型；所有能力都限定在 uid 2000（shell）本身已有的权限范围内。

---

## 🆕 2026-12 更新（v0.2.0，对应 Axter 1.5.0/1.6.0 开发线）

- **引擎部署改 stdin**：`cat > ENGINE.tmp` → `[ -s ]` 校验 → `cmp -s`→`chmod && mv` 原子替换；
  不再经 `getExternalFilesDir()`（Android 11+/14+ 的 shell 读不到 `Android/data`），失败不留 0 字节引擎。
- **settings 回读校验**（25 号修复）：`first_time()` 写 `default` 后**回读**校验，失败不记 keys 且返回非 0 → wrapper 退回影子写；
  `sm_del` 还原后同样回读，失败保留 keys 并打 stderr；`defval()` 改为按字段 awk 取 `default:`（容忍 OEM 缺 `defaultSystemSet`）。
- **自动规则加固**（24 号）：`sm_auto_rules` 递归扫模块所有 `*.sh`（不再只 4 个固定名）；新扫为空且旧缓存非空 → 保留旧缓存；
  新规则为空不覆盖旧 map。
- **保留 customize.sh**、**「恢复」重跑安装脚本**（24·A/C）。
- **安装期自愈**：`functions.sh` 按 sha256 与 APK assets 比对，被 overlay 掏空时自动补写。
- **文件真写模式**（`AXM_WRITE=real`，21 号）：`libaxmmap.so` 真写真实文件 + `files/<id>.list`（A/M/D）+ `backup/<id>/`，
  卸载按清单还原；未设该变量时仍是 overlay 语义。
- **LinkMount（数值账本）**：见 [`docs/linkmount.md`](docs/linkmount.md)；
  v5（1.6.0）把规则来源（自动扫描）与命令层（cmd 包装器）借给 LinkMount：auto 路径在 FUSE 上「只登记」不建链不备份。
- **模块包格式**：见 [`docs/module-format.md`](docs/module-format.md)。

---

## 它解决什么问题

普通 zip 模块的 `customize.sh` / `service.sh` / `action.sh` 会做三类事情：

| 操作 | 普通做法的问题 | ShimMount 的做法 |
|---|---|---|
| `settings put/delete` | 真写以后卸载时不知道原值 → 恢复不了 | **原值写进 Settings 表自带的 `default` 列**，卸载时从 `dumpsys settings` 读回写回 |
| `pm disable-user / enable` | 同样是"怎么恢复"的问题 | shell 有权限 → **真写**；只记 1 bit「原状态是不是 disabled」，卸载时按原状态 `enable` / `disable-user` |
| 写文件 / 改文件 / 删文件 | 真写后无法恢复 | `libaxmmap.so` 做**进程级 VFS 映射**：路径重定向到模块 `overlay/`，真文件从没被改过，**删规则即恢复** |

设计原则：**不建独立账本文件**（原值放系统里、状态放 `rules/<id>.keys` 里、文件原状 = 没被改的真实文件）。

---

## 架构

```
┌──────────────── 模块脚本 (customize.sh / action.sh / service.sh) ────────────────┐
│  环境： LD_PRELOAD=libaxmmap.so  AXM_MAP=rules/<id>.map                          │
│        PATH=$SM/bin:$PATH（cmd 包装器）  AXM_BINDER_MAP=rules/<id>.binder         │
│        AXM_ID=<id>  AXM_RULES=rules/  AXM_ENGINE=shimmount.sh                    │
└──────────────────────────────────────────────────────────────────────────────────┘
        │                                       │
        │ libc 调用                              │ 命令
        ▼                                       ▼
  libaxmmap.so (50+ hook)                  PATH 上的 cmd 包装器
  open/stat/rename/unlink/mkdir/…           ├─ settings put/delete  → default 列 + 真写
  路径前缀改写 → 模块 overlay/              ├─ settings get/list    → 读（哨兵→null）
                                            └─ pm disable-user/enable → 真写 + 记原状态 1 bit
        │
        ▼
  真文件（未被改动）                    卸载： shimmount.sh del <id>
                                              ├─ settings：dumpsys default → 写回 / delete
                                              ├─ pm：按 1 bit 原状态 → enable / disable-user
                                              └─ 删 rules/<id>.map/.binder → 重建合并表
```

引擎脚本 `shimmount` 负责：

```
shimmount.sh on|off                 # 开关：落 enabled 标记、生成 bin/cmd、重建合并表
shimmount.sh add <id> <module-dir>  # 从模块的 manifest / 自动扫描生成 rules/<id>.map
shimmount.sh merge                  # 合并所有 rules/*.map → map.txt；*.binder → binder.txt
shimmount.sh del <id>               # 卸载：还原 settings/pm + 删规则 + 重建合并表
shimmount.sh has <id>               # 是否还有该模块的规则
shimmount.sh install|restore|purge  # App 侧调用的包装
```

注入时各变量含义见 `docs/` 与 `integration/functions.sh`。

---

## 各机制的详细说明

### 1. 文件类：`libaxmmap.so` 的进程内 VFS 映射

- `LD_PRELOAD` 加载；bionic 在 `.so` 里 `environ` 可能为 NULL，所以用 `syscall(openat/read)` 读 `/proc/self/environ` 取 `AXM_MAP`。
- 规则文件 `rules/<id>.map`：每行 `<目标路径前缀> <替换路径>`，前缀匹配要求**下一个字符是 `/` 或结尾**；支持反向映射（readlink 等）。
- 覆盖 50+ libc 函数：`open/open64/openat/creat/stat/lstat/fstatat/statx/access/faccessat/fopen/opendir/realpath/execve/chdir/mkdir/mkdirat/rmdir/unlink/unlinkat/rename/renameat/chmod/fchmodat/chown/truncate/link/symlink/readlink/statfs/chroot/readdir/readdir64/__openat_2/__open_2/...`
  （`__openat_2`/`__open_2` 是 Android fortify 内联后的符号，补上它们是为了覆盖 `toybox` 里的 fortify 调用）
- 多参数同缓冲的坑：`rename(a,b)` 两个参数不能共用一个 `static` 缓冲 → **8 槽轮转缓冲**；路径边界/尾斜杠要单独处理。
- **写操作也走 overlay**：模块"创建/修改/删除"的文件都落在 `$SM/modules/<id>/overlay/...`（或模块目录下 `overlay/`），真实文件保持不变。
- **卸载只需删 `rules/<id>.map`** → 注入端读不到规则 → 自动回到原状。**不需要备份、不需要记账**。
- 自动规则：模块没有 manifest 时，`sm_auto_rules()` 从脚本里扫描 `/storage/emulated/0/...`、`/sdcard/...` 路径建规则，并预建 `overlay/` 目录（否则 `[ -d ]`/`open(O_CREAT)` 会失败）。

> ⚠️ 边界：VFS 映射只对**加载了 `.so` 的进程**（模块脚本及其子进程、注入的 shell）可见。
> `system_server`、普通 App、未注入的 adb shell 看到的是真实文件——这是"进程级挂载"与内核挂载的本质差别。
> 如果要"全局真生效"，只能真写 + 备份原文件（见 `docs/file-snapshot.md`）。

### 2. settings：用系统自带的 `default` 列保存原值

`dumpsys settings` 每一行：

```
_id:17379 name:axm_dlayer_test pkg:com.android.shell value:0 default:1 defaultSystemSet:false
```

- `settings put <ns> <key> <val> default` 会**同时**写 `value` 和 `default`（并标 `defaultSystemSet:false`）；
  之后再 `settings put <ns> <key> <newval>` 只改 `value`。
- **安装时**：`first_time()` 取当前真值（`settings get`），执行 `settings put ns key <原值> default`，
  把 `ns/key` 追加到 `rules/<id>.keys`，然后**真写**新值（全局生效，所有进程可见）。
- **原值不存在**（`get` 返回 `null`）：用哨兵 `__AXM_ABSENT__` 占 default 位；卸载时 `settings delete`。
- **`settings delete`**：真 delete 会把整行（含 default）删掉 → 改成先存 default，再写哨兵值 `__AXM_DEL__`；
  `settings get` 在注入进程里把哨兵翻译成 `null`。
- **卸载时**：`sm_del` 遍历 `keys`，`defval()` 用 `dumpsys settings` 的 `default:` 取回原值 → `settings put` 写回；
  `__AXM_ABSENT__` → `settings delete`。
- 命名空间：**`secure` / `global` 支持 default；`system` 不支持**（系统会打印 `Ignored makeDefault`），走兜底影子写。

关键选择：**为什么不用 `settings reset <ns> <pkg>`** —— 它是按包粒度的，会把 `com.android.shell` 写过的**所有**键都重置
（实测把 `user_setup_complete` 清成 null）。必须逐 key 读 `default` 写回。

### 3. pm：shell 有权限，真写 + 1 bit 原状态还原

实测（Android 13, uid 2000）：

```
pm disable-user --user 0 com.android.egg  → new state: disabled-user
pm enable --user 0 com.android.egg        → new state: enabled
```

- shell 有权限真 disable / enable → **真写**（全局生效）。
- 包的"默认状态"= enabled（已知），所以不需要 default 列。
- 唯一要记 1 bit：**这个包原来是不是 disabled**（用 `pm list packages -d` 查）→ 写入 `rules/<id>.keys`：`pm <pkg> enabled|disabled`。
- 卸载时按记录还原：原来 disabled → `disable-user`，否则 `enable`。
- 真写失败（厂商保护的系统包等）→ 退回影子规则 `pm:disabled <pkg>`（只在注入进程视图里生效）。

### 4. 卸载还原入口

`shimmount.sh del <id>`（App 的 `ShimMount.beforeUninstall` 和 Igniter 卸载流程都会调）：

1. 读 `rules/<id>.keys`：
   - `ns/key` → 从 `dumpsys settings` 取 `default` 写回 / `delete`（哨兵 `__AXM_ABSENT__`）
   - `pm <pkg> <state>` → 按原状态 `enable` / `disable-user`
2. 删 `rules/<id>.keys`、`rules/<id>.map`、`rules/<id>.binder`
3. `sm_merge` 重建合并表 `map.txt` / `binder.txt`（否则注入端读到的仍是旧表）

---

## 用法（沙箱/集成）

引擎所有路径受 `AXM_BASE` 控制（默认 `/data/user_de/0/com.android.shell/axeron/linkmount`）：

```sh
AXM_BASE=/path/base sh shimmount.sh on
# 建模块规则（module-dir 里要有 module.prop；无 manifest 时自动扫描脚本路径）
AXM_BASE=/path/base sh shimmount.sh add <id> <module-dir>
AXM_BASE=/path/base sh shimmount.sh merge
# 以注入环境运行模块脚本
LD_PRELOAD=$AXM_BASE/shimmount/libaxmmap.so \
AXM_MAP=$AXM_BASE/shimmount/rules/<id>.map \
AXM_BINDER_MAP=$AXM_BASE/shimmount/rules/<id>.binder \
AXM_ID=<id> AXM_RULES=$AXM_BASE/shimmount/rules AXM_ENGINE=$AXM_BASE/shimmount.sh \
PATH=$AXM_BASE/shimmount/bin:$PATH /system/bin/sh <module-dir>/customize.sh
# 卸载
AXM_BASE=/path/base sh shimmount.sh del <id>
```

> 在 Axter 里由 `functions.sh` 的安装流程设置这些环境变量（见 `integration/functions.sh`），
> App 侧 `ShimMount.syncInstalled` / `beforeUninstall` 负责调 `add` / `del`。
> 本仓库不包含完整 App，只提供引擎、注入库源码、测试与文档。

---

## 测试（设备实跑，Android 13 / uid 2000）

| 脚本 | 内容 | 结果 |
|---|---|---|
| `tests/03-test-default-layer.sh` | settings default 列：基线/真写/default/还原/哨兵/global | **PASS=7 FAIL=0** |
| `tests/05-test-file-ops.sh` | 文件 创建/修改/删除 快照+还原（纯 shell 版） | **PASS=6 FAIL=0** |
| `tests/12-test-pm.sh` | `pm disable-user` / `enable` 真写可逆（com.android.egg） | **PASS=7 FAIL=0** |
| `tests/13-test-integration.sh` | **三合一**：settings+pm+文件写入（沙箱引擎） | **PASS=14 FAIL=0** |
| `tests/15-test-pm-orig-disabled.sh` | 原状态=disabled 的还原 | **PASS=4 FAIL=0** |

测试里会临时改 `com.android.egg` 与测试 key，跑完自动恢复（脚本自己收尾）。

---

## 已知限制 & bug（仍在修）

- **只处理 user 0**：`dline()`/`defval()` 只解析 `... SETTINGS (user 0)`；带 `--user`、`[TAG]`、`default` 的 `settings` 命令未支持。
- `dumpsys settings` 是**内部非稳定 API**：靠文本 `default:... defaultSystemSet:...` 解析，ROM 升级可能失效；值含空格/` default:` 子串可能解析错。
- 会**覆盖系统 default 列**：原本 `defaultSystemSet:true` 的键被改成 `false`，系统默认值丢失（卸载不自动恢复）。
- `settings delete` 的哨兵 `__AXM_DEL__` 对**未注入进程**可见为字符串而不是 null。
- `settings reset` 未实现真语义（只当影子 `rule_del`）。
- 影子写回退：`system` 命名空间、厂商保护包 → 仅注入进程可见。
- VFS 映射只在**注入进程**内可见；`fortify` 内联/静态链接/direct syscall 调用的路径拦不住。
- `pm`：只覆盖 `disable-user/disable/enable`；`disable` 实际按 `disable-user --user 0` 执行；`suspend/hide/grant` 未做；带 `--user` 其他用户未处理。
- 旧版本遗留的 `pm:disabled` 影子规则不会被新代码清理。
- 测试环境为 vivo V2272A (Android 13)，其它 ROM/版本未验证。
- 不是内核挂载：无 mount、无 FUSE、无 root。

完整清单见 `docs/settings-limits-and-pm.md`。

---

## 目录

```
README.md                          本文件
INFO.md                            项目信息文件（元数据/状态/清单）
LICENSE                            GNU General Public License v3.0
shimmount                          引擎脚本（参考实现，3390 行左右）
src/axm_map.c                      libaxmmap.so 源码（LD_PRELOAD VFS 映射）
integration/functions.sh           Axter 安装流程里设置注入环境的部分（参考）
tests/                             设备实跑的测试脚本
docs/
  settings-default-column.md       settings default 列机制与实测
  vfs-mapping.md                   VFS 映射（文件操作）
  file-snapshot.md                 文件「真写+快照」备选方案
  settings-limits-and-pm.md        settings 的限制/代价 + pm 方案
  integration-plan.md              接入 Axter 的改动方案（v3）
  linkmount.md                     LinkMount 数值账本（v4/v5）实现与限制
  module-format.md                 模块包格式 / 规则来源 / 注入环境
linkmount                          LinkMount 引擎脚本（v5，1.6.0 版）
```

---

## License

GNU General Public License v3.0 — 见 [LICENSE](LICENSE)。

ShimMount 是从 Android / Axter 的实验性修改而来；使用它意味着你接受它的全部限制与风险。
