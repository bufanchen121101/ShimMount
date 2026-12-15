# 11 · settings default 列的代价/限制 与 pm 指令

日期：2026-12-15（设备实测：vivo V2272A / Android 13 / uid 2000）

## 一、settings default 列方案的限制与代价（坦白清单）

### 能力边界

1. **只有 secure / global 支持 `default`**；`system` 会被忽略（`Ignored makeDefault - doesn't apply to system settings`）→ system 键只能退回影子或不做。
2. **必须靠 `dumpsys settings` 读回 default**：
   - 输出 ~2.6 万行，每次解析有开销（几十 ms 级）；
   - 这是内部调试输出、**非稳定 API**，ROM/版本升级可能改字段格式（`default:.. defaultSystemSet:..`）→ 解析会坏；
   - `dumpsys` 只有 shell 身份能跑（app 进程不行）；
   - 分节：`GLOBAL/SECURE/SYSTEM SETTINGS (user 0)`；**多用户/工作资料**（user 10 等）不在 user 0 节里 → 要多用户得另做。
3. **只支持 user 0 的位置参数**：我们的分支按 `settings put <ns> <key> <val>` 固定 `$3 $4 $5` 解析；
   带 `--user`、带 `[TAG]`、带 `default` 的写命令需要另行识别。
4. **解析脆弱点**：值里若含空格、` default:` 这类子串，`sed 's/.* default:\(.*\) defaultSystemSet:.*/\1/p'` 这种贪婪匹配可能取错；
   `dumpsys` 行格式若变（字段顺序/缺失）也会坏。

### 代价（每次安装/写入多做的事）

5. **额外两次写的开销**：第一次碰某 key 时要 `settings put <原值> default`（会把 value 也写成原值）+ `settings put <新值>`。
6. **占用了系统 `default` 列的语义**：如果该 key 原本有系统默认值（`defaultSystemSet:true`），我们覆盖成原值并标成 `defaultSystemSet:false`（untrusted default）→ **原系统的默认值丢了**；卸载后这列也不会自动恢复。
7. **别人可能清掉它**：`settings reset <ns> <pkg>`（或系统的 untrusted-default 清理）会把 shell 写过的键按 default 重置/清掉
   → 原值记录丢失，**还不了原**。实测 `settings reset secure com.android.shell` 把 `user_setup_complete` 也清成了 null。
8. **`settings delete` 必须改成写哨兵 `__AXM_DEL__`**：真 delete 会把整行（连 default）删掉。
   代价：**未注入的进程读到的不是 null，而是字符串 `__AXM_DEL__`**；`settings list` 也会列出这个键。
9. **并发/竞态**：安装后如果别的程序（或用户）改了同一个 key，卸载时我们会把旧原值写回去 → 覆盖用户的新设置。
10. **两次安装之间用户手工改过值**：下次安装又会把当时的当前值当原值（可接受，但要知道）。
11. **`rules/<id>.keys` 是必要的**（只存 key 名，不存值）：它用来判「本次安装是否已记过 default」。
    丢了 → 会把当前值误当原值；卸载时已删 → 重装会重新记录（可接受）。
12. **原值不存在（null）**：用哨兵 `__AXM_ABSENT__` 占 default 列；若原值恰好是这个字符串会撞（概率极低）。
13. **卸载外的路径**：不走 `sm_del`（比如模块目录被手工删掉、App 卸载没走 Igniter）→ 不会还原。
    目前 App 的 `beforeUninstall` 与 Igniter 都会调 `del`，覆盖了正常路径。
14. **还原只在注入层内对 `settings get` 把哨兵映射成 null**（`ID` 非空才生效）。

## 二、pm 指令呢？——**可以真写 + 卸载还原，不用 default 列**

### 实测（本机 shell）

```
pm list packages -d | grep -c com.android.egg   → 0 （原本 enabled）
pm disable-user --user 0 com.android.egg
    → Package com.android.egg new state: disabled-user
pm list packages -d | grep -c com.android.egg   → 1
pm enable --user 0 com.android.egg
    → Package com.android.egg new state: enabled
pm list packages -d | grep -c com.android.egg   → 0
```

**shell（uid 2000）有权限**：`pm disable-user --user 0` 真生效；`pm enable --user 0` 能还原。

### 为什么 pm 不需要 default 列

- 包的“默认状态”是**已知的：enabled**（`pm list packages -d` 能查原状态）。
- 卸载时直接 `pm enable --user 0 <pkg>` 就回到默认 → 不需要存“原值”。
- 唯一要记的：**这个包原来是不是就是 disabled**（1 bit）。若是，卸载后要再 `disable-user` 回去而不是 `enable`。
  可把这个标记跟着 `rules/<id>.keys` 一起记（一行 `pm <pkg> was-disabled`）。
- （如果原来就是 disabled，模块再 disable 它没有意义——可以直接跳过。）

### 真写方案（改 `cmd` 包装器的 `package|pm` 分支）

```
拦截 pm disable-user|disable <pkg>：
   原状态 = pm list packages -d 里是否含 <pkg>（含 → 已 disabled，无需动作；不含 → 记录 "pm <pkg>" 到 rules/<id>.keys）
   /system/bin/cmd package disable-user --user 0 <pkg>     ← 真写
拦截 pm enable <pkg>：
   记录 "pm-enable <pkg>" ？若原来不是 disabled 则无需记录；真写 cmd package enable --user 0 <pkg>
卸载 sm_del：
   读 keys 里的 pm 行 → enabled 原来 → cmd package enable --user 0 <pkg>
                              was-disabled 原来 → cmd package disable-user --user 0 <pkg>
```

### pm 的限制

- `--user 0` 固定（多用户要按 user 走）；`disable` vs `disable-user` 语义不同（`disable` 影响所有用户，需更高权限，shell 不一定能）。
- 部分系统关键包被厂商保护，`disable-user` 可能被拒 → 此时退回影子（`pm:disabled` 规则）。
- 真 disable 是**全局真正生效**的（启动器、组件、权限都受影响）——这是想要的“真生效”，但也意味着误操作影响大。
- `pm list packages` 的 `-d/-e` 筛选、`pm suspend/unsuspend`、`pm hide`、`pm grant/revoke` 等：suspend/unsuspend、hide/unhide 也是“可逆对”（同样可做真写+逆操作）；grant/revoke 需要原状态记录，较复杂。
- 设备有 Device Owner（`frb.axeron.manager/.owner.DeviceOwnerReceiver`）→ 还可走 `DevicePolicyManager.setApplicationHidden` 等，属另一条路。

## 三、结论表

| 操作 | 机制 | 真生效 | 卸载恢复 | 关键代价 |
|---|---|---|---|---|
| settings secure/global put | default 列 + 真写 | ✅ | 读 default 写回 | dumpsys 解析、覆盖系统 default、reset 会清 |
| settings delete | default 列 + 哨兵 | ✅(哨兵) | 同上 | 外部读到 `__AXM_DEL__` |
| settings system | 不支持 default → 影子 | ❌ | 删规则 | 只能进程内 |
| pm disable-user/enable | 真写 + 卸载 enable | ✅ | enable（原状态判定） | 原状态 1 bit、权限/厂商保护 |
| 文件 创建/改/删 | VFS 映射 overlay | ❌ 注入进程内 | 删规则即恢复 | 无备份成本；外部不可见 |
