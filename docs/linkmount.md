# LinkMount（数值账本式挂载）— 1.5.0 / 1.6.0

LinkMount 是 ShimMount 之外的**第二条挂载路线**：不依赖 `LD_PRELOAD`，
用**符号链接替换 + 数值账本**做「类挂载」。两者互斥（App 侧只允许开一个）。

源码：`linkmount`（引擎脚本）、`manager/.../features/linkmount/*.kt`；
运行目录 `$BASE=/data/user_de/0/com.android.shell/axeron/linkmount`：
`mods/<id>`（pack 后的模块目录）、`state/`（账本/状态）、`trash/`。

## 账本（唯一）

`$STATE/<id>.ledger`，每行 4 列 `|` 分隔：

```
<flag>|<kind>|<key>|<value>
flag=1 卸载时恢复；flag=0 卸载时不恢复（只删）
kind=f 文件/目录；s settings；p pm 逆命令
```

| 例子 | 含义 |
|---|---|
| `0|f|/sdcard/ax/测试|` | 原本不存在 → 卸载删 |
| `1|f|/data/.../x|` | 原有文件 → 已备份 `<key>.axmorig` → 卸载搬回 |
| `0|s|secure/__lmt|` | 原值为 null → 卸载 delete |
| `1|s|secure/user_setup_complete|1` | 原值 1 → 卸载写回 1 |

原子写：`<id>.ledger.tmp.$$` → `mv`；`ok>0` 才落账本；`fail>0` 返回 1（App 能看见失败）。
`check` 输出 `PACKED|UNPACKED`、`MOUNTED|IDLE`、`LEDGER`、`HAS_PAYLOAD|NO_PAYLOAD`。

## 命令

```
linkmount.sh init|on|off|pack|unpack|mount|unmount|check|list|status|verify|selfcheck|gc
```

- `pack <id> <pluginDir>`：模块目录 `mv` 到 `mods/<id>`，原位留 symlink，`state/<id>.pkg` 记原路径
- `unpack <id> <pluginDir>`：搬回
- `mount <id>` / `unmount <id>`
- v5 新增 `on|off`：开关标记 `$BASE/enabled`（Igniter 只在它存在时注入 PATH/AXM_ID）

## v5 自动规则（无 manifest 也能挂）

`resolve_payload` 三级来源：

1. `mount/manifest` / `manifest`（`<src>|<dst>|<f|d>`）
2. `settings.list`（`ns/key value`）
3. **自动**：`lm_auto_rules`，同 ShimMount `sm_auto_rules` 的扫描：
   - 扫 `<模块>/*.sh` 的 `/storage/emulated/0/...`、`/sdcard/...`、`/data/media/0/...`
   - `/sdcard`、`/data/media/0` 前缀归一化成 `/storage/emulated/0`
   - 过滤含 `$ \` * ? { } %` 的伪路径；要求 ≥2 段；`sort -u` 去重
   - 结果 `.lm_auto.map` → `$STATE/<id>.auto` 伪 manifest：`overlay<rel>|<dst>|<f|d>|auto`
   - `check` 的 `HAS_PAYLOAD` 也认 auto

### auto 条目 = 只登记，不建链、不备份

`/storage` 是 **FUSE，禁止 symlink**（`ln -s` → EACCES，实测）。auto 路径（模块脚本自己会写的可写区）：

- 不建链接、不预建、不备份；
- 账本行恒 `0|f|<dst>|`；
- 卸载 `rm -rf` 清干净。

manifest 显式条目走原逻辑：能建链 → `ln -s` + `.axmorig` 备份（flag 1）；否则 copy 模式（备份+复制/占位）。

## v5 命令层（settings/pm）

`lm_bin` 生成 `$BASE/bin/cmd` 包装器（与 ShimMount 的 `sm_bin` 同款）：

- `settings put/delete`：先 `settings get` 记录原值到账本 `s` 行（1=有原值 / 0=null），再真写；
- `pm disable-user/enable`：记逆操作（`p` 行）；
- LinkMount 开启时 Igniter 给模块注入 `PATH=$BASE/bin:$PATH`、`AXM_ID`、`AXM_RULES=$BASE/rules`、`AXM_ENGINE=$BASE/linkmount.sh`。

（2026-26 更新：此项是 1.6.0 修复的一部分——1.5.0 去掉 ShimMount 后 settings/pm 层缺失，卸载不还原。）

## 与 ShimMount 的差别

| | ShimMount | LinkMount |
|---|---|---|
| 文件 | LD_PRELOAD VFS → overlay，删规则即恢复，零备份 | symlink 替换 + `.axmorig` 备份（需可建链）；FUSE 上 auto 只登记 |
| settings | 系统 `default` 列存原值（Android 12+） | 自有 ledger 记原值；经 cmd 包装器 |
| 卸载 | 删规则/读 default | 按 ledger flag 1/0 还原/删除 |
| 依赖 | 注入（.so + PATH） | 不依赖 .so |

## 已知限制

- `/storage` FUSE 不能 symlink（auto 只登记、卸载删）；
- auto 路径原本有用户同名文件也会被删（模块脚本声明的可写区）；
- 旧 v3 账本（`state/<id>.settings|.pm|.mounted`、`.orig`、`/sdcard/.axm`）走 `legacy_unmount` 兼容清理；
- `m`（合并）/`c`（复制→runtime）类型已在 v4 移除；
- 别名路径已在 v5 归一化；`-L` skip 是否记账见版本差异。
