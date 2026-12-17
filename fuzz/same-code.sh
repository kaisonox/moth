#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Whether this tree's compiler makes the same code as BASE's for every chunk
# it is given: the fuzzer's corpus and the seeds, each compiled the three
# ways fuzz/dump.c compiles it. A refactor must leave every one the same.
#
#   fuzz/same-code.sh [BASE]        BASE a revision, HEAD unless given
#
# BASE's library is built with this tree's fuzz/dump.c and fuzz/host.h, so
# it needs lang_compile, which BASE has from commit 3dd1665 on.
set -eu

base=${1:-HEAD}
build=${BUILD:-build}
cc=${CC:-clang}
dir=$build/same-code
flags="-std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
       -fsanitize=address,undefined -fno-sanitize-recover=all"

rm -rf "$dir"
mkdir -p "$dir/base/fuzz"
git archive "$base" src include | tar -x -C "$dir/base"
cp fuzz/dump.c fuzz/host.h "$dir/base/fuzz/"

# shellcheck disable=SC2086
$cc $flags -I"$dir/base/include" -o "$dir/dump-base" "$dir"/base/src/*.c "$dir/base/fuzz/dump.c"
# shellcheck disable=SC2086
$cc $flags -Iinclude -o "$dir/dump" src/*.c fuzz/dump.c

if [ -d "$build/corpus-lang" ]; then
    find "$build/corpus-lang" fuzz/seed -type f | sort > "$dir/chunks"
else
    find fuzz/seed -type f | sort > "$dir/chunks"
    echo "same-code: no $build/corpus-lang, so the seeds alone: make fuzz-lang grows one" >&2
fi

"$dir/dump-base" < "$dir/chunks" > "$dir/base.txt"
"$dir/dump" < "$dir/chunks" > "$dir/this.txt"

n=$(wc -l < "$dir/chunks")
if cmp -s "$dir/base.txt" "$dir/this.txt"; then
    echo "same-code: the same code as $base for all $n chunks"
    exit 0
fi
diff "$dir/base.txt" "$dir/this.txt" | sed -n 's/^> [0-9a-f]*  //p' > "$dir/differ"
echo "same-code: $(wc -l < "$dir/differ") of $n chunks compile to other code than at $base, among them:"
head -5 "$dir/differ" | sed 's/^/  /'
p=$(head -1 "$dir/differ")
echo "compare one: diff <($dir/dump-base -v $p) <($dir/dump -v $p)"
exit 1
