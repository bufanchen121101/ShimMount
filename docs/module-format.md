# 模块包格式（1.4–1.6 版）

> 适用于 Axter 的 shell（adb/Shizuku，uid 2000）模式。root/root-shell 模式另论。

## 目录

```
module.prop          id / name / version / versionCode / description / axeronPlugin
customize.sh         安装脚本（v24 起安装后保留，恢复/重装会重跑）
service.sh           开机/启用后运行（Igniter 启动，带注入环境）
action.sh            「运行」按钮调用
post-fs-data.sh  system.prop  uninstall.sh
mount/manifest       可选显式映射清单：<src>|<dst>|<f|d>
mount/settings.list  可选：<ns>/<key> <value>
mount/binder.txt     可选（ShimMount 命令层规则）
system/ overlay/ ... 普通文件
```

## 规则来源（ShimMount）

1. `mount/manifest` / `manifest`：`<src 相对模块>|<dst>|<type>` → 生成 `rules/<id>.map`
   （一行 `<dst> <模块内 src 绝对路径>`）
2. `binder.txt`：命令层规则（`<ns> <key> <value>` 等），生成 `rules/<id>.binder`
3. **没有 manifest** → `sm_auto_rules()` 自动扫描 `*.sh` 里的
   `/storage/emulated/0/...`、`/sdcard/...`、`/data/media/0/...`
   → 预建 `overlay/` → `.axm_auto.map` → `rules/<id>.map`

过滤规则：去尾 `/`；至少两段路径；含 `$ \` * ? { } %` 的跳过；
新扫为空且旧缓存非空 → 保留旧缓存；新规则为空不覆盖旧 map。

## 规则来源（LinkMount）

manifest / settings.list，**或** `lm_auto_rules` 的自动扫描（同上，路径归一化）；
auto 条目在 `/storage`（FUSE）上只登记进账本（flag 0），不建链不备份。

## 安装期注入（ShimMount）

`functions.sh install_plugin`：

- `sh shimmount.sh add <id> <dir>` + `merge`
- 子进程（跑 customize）环境：
  `LD_PRELOAD=libaxmmap.so` `AXM_MAP=rules/<id>.map` `AXM_BINDER_MAP=rules/<id>.binder`
  `AXM_WRITE=real` `AXM_ID=<id>` `AXM_RULES=rules/` `AXM_ENGINE=shimmount.sh`
  `PATH=$SM/bin:$PATH`
- 安装后：`syncInstalled` / `afterInstall` → `install`（`sm_add keep`）保证 keep 规则
- 卸载：`beforeUninstall` → `shimmount.sh del <id>`；`del` 读 `rules/<id>.keys` 还原 settings/pm

## 运行期注入（Igniter）

模块 `service.sh` / `action.sh` 由 Igniter 带着同一套 ShimMount 环境启动
（`LD_PRELOAD`、`AXM_MAP`、`AXM_WRITE=real`、`AXM_ID`、`AXM_RULES`、`AXM_ENGINE`、`PATH=…/bin`）。
LinkMount 开启时改为注入 LinkMount 的 `PATH=$BASE/bin`、`AXM_ID`、`AXM_RULES`、`AXM_ENGINE=linkmount.sh`。

## 模式开关

- ShimMount：`$SM/enabled`（`shimmount.sh on/off`）
- LinkMount：`$BASE/enabled`（`linkmount.sh on/off`）
- 两者互斥（App 侧检查 + 提示）
