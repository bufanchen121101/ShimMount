#!/system/bin/sh
# 12 · pm 真写 + 卸载还原 测试
# 用 com.android.egg（无害）验证：pm disable-user / pm enable 可逆，shell 有权限
PKG=com.android.egg
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "  PASS  $1"; }
bad() { FAIL=$((FAIL+1)); echo "  FAIL  $1"; }
dis() { /system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$PKG"; }

echo "== 0. 基线（确保 egg 为 enabled）=="
if dis; then /system/bin/cmd package enable --user 0 $PKG >/dev/null 2>&1; fi
if dis; then bad "基线仍是 disabled"; else ok "baseline enabled"; fi

echo "== 1. 安装：记录原状态(enabled) → 真 disable =="
if dis; then WAS=disabled; else WAS=enabled; fi
echo "  recorded original = $WAS"
if [ "$WAS" = "enabled" ]; then
  /system/bin/cmd package disable-user --user 0 $PKG >/dev/null 2>&1
fi
if dis; then ok "真 disable 生效（pm list -d 可见）"; else bad "disable 未生效"; fi

echo "== 2. 卸载：按记录原状态 enabled → enable =="
/system/bin/cmd package enable --user 0 $PKG >/dev/null 2>&1
if dis; then bad "卸载后仍 disabled"; else ok "卸载后恢复 enabled"; fi

echo "== 3. 原状态本来就是 disabled =="
/system/bin/cmd package disable-user --user 0 $PKG >/dev/null 2>&1
if dis; then ok "准备：原本 disabled"; else bad "准备失败"; fi
# 安装：模块再 disable（已是 disabled，无变化）；卸载：按记录 was=disabled → 保持 disabled
if dis; then WAS=disabled; else WAS=enabled; fi
[ "$WAS" = "disabled" ] && ok "记录到 原状态=disabled" || bad "记录原状态错误"
/system/bin/cmd package disable-user --user 0 $PKG >/dev/null 2>&1
if dis; then ok "原本 disabled → 卸载后仍 disabled"; else bad "还原 disabled 失败"; fi

echo "== 4. 收尾：恢复 egg=enabled =="
/system/bin/cmd package enable --user 0 $PKG >/dev/null 2>&1
if dis; then bad "收尾失败"; else ok "egg 恢复 enabled"; fi

echo "== RESULT: PASS=$PASS FAIL=$FAIL =="
[ "$FAIL" = "0" ]
