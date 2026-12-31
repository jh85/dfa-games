#!/bin/bash
# package_bundles.sh BOARD... : bundles/breakthrough-BOARD-wdl ->
#   /hdd/bt_works/breakthrough-BOARD-wdl.tar.zst (+ SHA256SUMS inside and beside)
# Each archive is compared against the source files after it is written.
set -u
src=/data1/bt-work/bundles
dst=/hdd/bt_works
log=/data1/bt-work/package.log
say() { echo "$(date '+%F %T') $*" | tee -a "$log"; }
for b in "$@"; do
  name=breakthrough-$b-wdl
  out=$dst/$name.tar.zst
  [ -d "$src/$name" ] || { say "$name: no such bundle"; exit 1; }
  [ -e "$out" ] && { say "$name: $out already exists, not overwriting"; exit 1; }
  say "$name: checksums"
  # the list is written outside of the bundle, so that it cannot list itself
  rm -f "$src/$name/SHA256SUMS" "$src/$name/SHA256SUMS.tmp"
  ( cd "$src/$name" && find . -type f -printf '%P\0' | sort -z \
      | xargs -0 -P 32 -n 1 sha256sum | sort -k2 > "$src/.$name.sums" && mv "$src/.$name.sums" SHA256SUMS ) \
      || { say "$name: checksum step FAILED"; exit 1; }
  n=$(wc -l < "$src/$name/SHA256SUMS")
  files=$(find "$src/$name" -type f ! -name SHA256SUMS | wc -l)
  if [ "$n" != "$files" ] || grep -q "SHA256SUMS" "$src/$name/SHA256SUMS"; then say "$name: checksum list is wrong ($n lines, $files files)"; exit 1; fi
  say "$name: $n files hashed; compressing"
  tar -C "$src" --sort=name -cf - "$name" | zstd -q -T64 -19 --long=27 -o "$out.part"
  rc=("${PIPESTATUS[@]}")
  [ "${rc[0]}" = 0 ] && [ "${rc[1]}" = 0 ] || { say "$name: tar/zstd FAILED (${rc[*]})"; exit 1; }
  say "$name: comparing archive with source"
  zstd -dc "$out.part" | tar -C "$src" --compare -f - > "$log.$b.diff" 2>&1
  rc=("${PIPESTATUS[@]}")
  if [ "${rc[0]}" != 0 ] || [ "${rc[1]}" != 0 ] || [ -s "$log.$b.diff" ]; then
    say "$name: COMPARE FAILED (${rc[*]}), see $log.$b.diff"; exit 1
  fi
  rm -f "$log.$b.diff"
  mv "$out.part" "$out"
  ( cd "$dst" && sha256sum "$name.tar.zst" >> SHA256SUMS )
  say "$name: OK $(du -h --apparent-size "$out" | cut -f1) (from $(du -sh --apparent-size "$src/$name" | cut -f1))"
done
sync
say "all done: $*"
