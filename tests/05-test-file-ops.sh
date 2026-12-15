#!/system/bin/sh
# 文件 创建/修改/删除 → 真写 + 快照 + 卸载还原（纯 shell 验证）
T=/data/local/tmp/axm_filetest
BK=$T/backup
PASS=0; FAIL=0
ok(){ PASS=$((PASS+1)); echo "  PASS  $1"; }
bad(){ FAIL=$((FAIL+1)); echo "  FAIL  $1"; }
rm -rf $T; mkdir -p $T/work $BK

echo "== A. 创建新文件（原本不存在，无需备份）=="
f=$T/work/new.txt
[ -e "$f" ] || echo "$f" >> $T/created.list
echo "hello-new" > "$f"
[ -f "$f" ] && [ "$(cat $f)" = "hello-new" ] && ok "创建→真写可见" || bad "创建"
# 卸载：按 created.list 删除
while read -r p; do rm -f "$p"; done < $T/created.list
[ ! -e "$f" ] && ok "卸载→created.list 里的文件已删" || bad "卸载删除"

echo "== B. 修改已有文件（先备份原文件）=="
f=$T/work/mod.txt
echo "OLD-CONTENT" > "$f"
cp "$f" "$BK/mod.txt"            # 修改前备份
echo "新内容 NEW" > "$f"         # 真写
[ "$(cat $f)" = "新内容 NEW" ] && ok "修改→真写可见" || bad "修改"
cp "$BK/mod.txt" "$f"            # 卸载还原
[ "$(cat $f)" = "OLD-CONTENT" ] && ok "卸载→按备份还原原内容" || bad "修改还原"

echo "== C. 删除已有文件（改为挪进备份）=="
f=$T/work/del.txt
echo "TO-BE-DELETED" > "$f"
mv "$f" "$BK/del.txt"            # 真效果=文件没了；原文件在备份
[ ! -e "$f" ] && ok "删除→真效果（文件不在）" || bad "删除"
mv "$BK/del.txt" "$f"            # 卸载还原
[ "$(cat $f)" = "TO-BE-DELETED" ] && ok "卸载→把备份挪回原位" || bad "删除还原"

echo "== RESULT: PASS=$PASS FAIL=$FAIL =="
rm -rf $T
[ "$FAIL" = "0" ]
