# 00 · 修改方案 v3（在已落地的 v2 基础上：只剩 pm 改真写 + 收尾）

日期：2026-12-15
对象：`/storage/emulated/0/项目1/axter_work2/`
前置：v2 的 settings default 列改动**已在源码中**（shimmount 23:42 版），本文只列「还没做的」。

---

## 0. 现状核对（源码已有，不要重复改）

| 项 | 状态 |
|---|---|
| `shimmount` 里 `dline/defval/first_time`、settings put/delete 走 default 列真写、get 哨兵→null、`sm_del` 按 `rules/<id>.keys` 还原 | ✅ 已在（23:42） |
| `syncInstalled` 的 `INSTALLED` 判定（有规则就不再 install） | ✅ 已在（22:53） |
| `sm_add` 的 `keep`（sync/install 不再删影子 binder） | ✅ 已在 |
| 文件类走 VFS 映射（`libaxmmap.so` + `rules/<id>.map` + `sm_auto_rules`） | ✅ 已有，无需改 |
| LinkMount/ShimMount 互斥 + 引擎部署 `cmp -s` | ✅ 已在（23:49 Kotlin） |
| **pm 的 disable-user/disable/enable 仍是影子 `pm_rule`** | ❌ **本次要改** |

**本次只改一个文件**：`manager/src/main/assets/scripts/shimmount`（`sm_bin()` 生成的 cmd 包装器 + `sm_del()`），
另外可同步更新文档/测试断言。

---

## 1. 为什么 pm 可以真写（前面 12 号脚本已实测）

```
pm list packages -d | grep -c com.android.egg   → 0   （原本 enabled）
pm disable-user --user 0 com.android.egg        → new state: disabled-user
pm list packages -d | grep -c com.android.egg   → 1   （真生效，全局可见）
pm enable --user 0 com.android.egg              → new state: enabled
```

- shell（uid 2000）**有权限**真 disable / enable；
- 包的默认状态是已知的 **enabled** → 卸载时 `enable` 即还原，**不需要 default 列/账本**；
- 唯一要记 1 bit：**原状态是不是本来 disabled**（`pm list packages -d` 能查）。

## 2. 改动 A：`sm_bin()` 的 `package|pm` 写分支改为真写

**原代码（`sm_bin` heredoc 里 `if [ -n "$ID" ]` 的 `package|pm` 段）**尾部：

```sh
        if [ -n "$p" ]; then
          case "$sub" in
            enable) pm_rule "$p" enabled ;;
            *)      pm_rule "$p" disabled ;;
          esac
          exit 0
        fi
```

**改成**：

```sh
        if [ -n "$p" ]; then
          kl=$RULES/$ID.keys
          mkdir -p "$RULES" 2>/dev/null
          # ① 记录「原状态」1 bit（只记首次）：pm 行格式 → `pm <pkg> enabled|disabled`
          if ! grep -q "^pm $p " "$kl" 2>/dev/null; then
            if /system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$p"; then
              echo "pm $p disabled" >> "$kl"
            else
              echo "pm $p enabled" >> "$kl"
            fi
          fi
          # ② 真写（全局生效）
          if [ "$sub" = "enable" ]; then
            /system/bin/cmd package enable --user 0 "$p" >/dev/null 2>&1 && exit 0
          else
            /system/bin/cmd package disable-user --user 0 "$p" >/dev/null 2>&1 && exit 0
          fi
          # ③ 真写失败（如厂商保护的系统包）→ 退回影子，保证模块视图仍一致
          case "$sub" in
            enable) pm_rule "$p" enabled ;;
            *)      pm_rule "$p" disabled ;;
          esac
          exit 0
        fi
```

要点：

- `pm <pkg> <state>` 与 settings 的 `ns/key` 存在**同一个** `rules/<id>.keys`（不新建文件）；
- `--user 0` 固定（多用户暂不做）；
- `disable` 统一按 `disable-user --user 0` 处理（语义略窄，够用）；
- 写入成功后**不写** `pm:disabled` 影子规则（真值已经生效）；失败才退回影子。

## 3. 改动 B：`sm_del()` 还原 pm

**在 `sm_del()` 的 keys 循环里加 pm 分支**（现循环只认 `ns/key`）：

```sh
    while IFS= read -r kp; do
      [ -n "$kp" ] || continue
      case "$kp" in
        pm\ *)
          # 格式：pm <pkg> enabled|disabled
          set -- $kp
          if [ "$3" = "disabled" ]; then
            /system/bin/cmd package disable-user --user 0 "$2" >/dev/null 2>&1
          else
            /system/bin/cmd package enable --user 0 "$2" >/dev/null 2>&1
          fi
          continue ;;
        *)
          ns=${kp%%/*}; key=${kp#*/}
          d=$(defval "$ns" "$key")
          case "$d" in
            '')             : ;;
            __AXM_ABSENT__) /system/bin/cmd settings delete "$ns" "$key" >/dev/null 2>&1 ;;
            *)              /system/bin/cmd settings put "$ns" "$key" "$d" >/dev/null 2>&1 ;;
          esac ;;
      esac
    done < "$kl"
```

（`set -- $kp` 只在这个 case 里临时改位置参数，`id` 已先存进变量，不影响后面的 `sm_del` 逻辑。）

## 4. 改动 C：读侧不需要改

- `pm list packages` 的真值已经反映真实状态；现有 wrapper 的「影子合并」逻辑在没有 `pm:disabled` 规则时输出原样。
- `pm enable` / `disable-user` 的返回码、Toasts 均由真实包管理器给出。

## 5. 验证

| 用例 | 命令 | 期望 |
|---|---|---|
| 真 disable | 注入进程 `pm disable-user --user 0 com.android.egg` 后，**普通 shell** 跑 `cmd package list packages -d` | 含 `package:com.android.egg` |
| 记录原状态 | 看 `rules/<id>.keys` | 有 `pm com.android.egg enabled` |
| 卸载还原 | `shimmount.sh del <id>` 后 `cmd package list packages -d` | 不含 egg |
| 原状态 disabled | 先 disable egg 再走安装→卸载 | 卸载后仍 disabled（不误 enable） |
| 失败兜底 | 对厂商保护包 disable | 返回失败 → 写入 `pm:disabled` 影子 |
| 回归 | `12-test-pm.sh` | PASS=7 FAIL=0（已跑） |
| 回归 | `13-test-integration.sh` | 改完后 pm 那条断言要改成「普通 shell 能看到 disabled」（脚本里现在是‘影子’分支） |

## 6. 限制（需在文档里保留）

- `--user` 固定 user 0；其他用户/工作资料未覆盖；
- `pm disable`（全用户）实际按 `disable-user --user 0` 执行；
- 系统关键包可能被厂商拒绝（兜底影子）；
- `pm suspend/hide/grant` 等未做（suspend/unsuspend、hide/unhide 同样是可逆对，可后续照抄）；
- 该真写是**全局生效**的（启动器/权限等都会变），卸载才还原。

## 7. 文件索引（本次内容）

- 参考完整源码：`14-完整源码-axter_work2/`（含 manager/api/reignite…全量）
- 精选源码：`08-参考-源码/`（axm-map、axter-scripts、axter-kotlin，已刷新到最新）
- 测试：`03`（settings default）、`05`（文件快照）、`12`（pm 真写）、`13`（三合一集成）
- 机制/边界：`01` `06` `07` `11`
