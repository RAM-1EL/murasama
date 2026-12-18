#!/bin/bash
# nand-guard.sh - refuse a homebrew ELF that links functions able to damage the
# console: raw NAND (BIS) access, system save data, content storage, system
# settings writes, calibration data, title installs/deletes, key services.
#
#   nand-guard.sh path/to/app.elf            # exit 0: clean, exit 1: refused
#   NAND_GUARD_ALLOW='fsOpenBisStorage' nand-guard.sh app.elf
#
# NAND_GUARD_ALLOW is a regex of symbols you checked yourself and accept.
# Only symbols actually linked into the ELF count (dead code removed by
# --gc-sections is not there), so a library that merely offers a function
# does not trip it; a program that calls it does.
set -u

ELF="${1:-}"
if [ -z "$ELF" ] || [ ! -f "$ELF" ]; then
    echo "nand-guard: usage: $0 <file.elf>" >&2
    exit 2
fi

NM="${DEVKITPRO:-/opt/devkitpro}/devkitA64/bin/aarch64-none-elf-nm"
[ -x "$NM" ] || { echo "nand-guard: $NM not found" >&2; exit 2; }

# Each line: a regex on the whole symbol name, then why it is dangerous.
RULES=$(cat <<'EOF'
fsOpenBis(FileSystem|Storage) ;; raw NAND partitions (system, PRODINFO, safe, user)
fs(Open|Create|Delete|Extend)[A-Za-z_]*SystemSaveData[A-Za-z_]* ;; system save data
fsOpen_SystemSaveData[A-Za-z_]* ;; system save data
fsCreate_SystemSaveData[A-Za-z_]* ;; system save data
fs(Create|Delete|Extend)SaveDataFileSystem[A-Za-z_]* ;; creates or deletes save data
fsDeleteSaveDataFileSystem[A-Za-z_]* ;; deletes save data
fsOpenSaveDataFileSystem[A-Za-z_]* ;; opens a game's save on the console for writing (the read-only form is allowed)
fsdevMount(SaveData|DeviceSaveData|BcatSaveData|CacheStorage|TemporaryStorage)[A-Za-z_]* ;; mounts a console save for writing
fsExtendSaveData[A-Za-z_]* ;; grows a console save
fsWriteSaveDataFileSystemExtraData[A-Za-z_]* ;; rewrites a console save's metadata
ns(Push|Install|Delete|Withdraw|Cleanup)[A-Za-z_]* ;; installs or removes titles and their records
fsOpenContentStorageFileSystem ;; installed system/game content
fsOpenCustomStorageFileSystem ;; internal custom storage
fsOpenImageDirectoryFileSystem ;; album storage on NAND
fsFormat[A-Za-z_]* ;; formats a storage
fsdevMount(SystemSaveData|BisFileSystem)[A-Za-z_]* ;; mounts NAND / system saves
setsysSet[A-Za-z_]* ;; writes system settings
setcal[A-Za-z_]* ;; calibration data (PRODINFO)
ncm[A-Za-z_]*(Delete|Register|Write|Create|Cleanup)[A-Za-z_]* ;; content database writes
nsDelete[A-Za-z_]* ;; deletes installed titles
es(Import|Delete)[A-Za-z_]* ;; ticket database writes
spl(SetConfig|Crypto|Es|Fs|Ssl|Manu)[A-Za-z_]* ;; security processor / keys
svcWriteDebugProcessMemory ;; writes another process's memory
svcSetProcessMemoryPermission ;; changes another process's memory rights
EOF
)

ALLOW="${NAND_GUARD_ALLOW:-}"
# Defined, linked functions only (T/t/W/w), plain C names.
SYMS=$("$NM" "$ELF" 2>/dev/null | awk '$2 ~ /^[TtWw]$/ {print $3}' | sort -u)
# Fail closed: no symbols means nm failed or the ELF is stripped.
if [ -z "$SYMS" ]; then
    echo "nand-guard: no symbols read from $ELF (stripped?); refusing" >&2
    exit 1
fi

# grep -E exit codes: 0 match, 1 no match, 2 error. An error refuses the build.
match() {   # match <regex> [-v]: lines of stdin that (don't) match the whole name
    local out rc
    out=$(grep ${2:-} -E "^($1)\$"); rc=$?
    if [ $rc -ge 2 ]; then echo "nand-guard: bad regex: $1" >&2; exit 1; fi
    printf '%s' "$out"
}

if [ -n "$ALLOW" ]; then
    echo | grep -E "^(${ALLOW})\$" >/dev/null 2>&1
    if [ $? -ge 2 ]; then echo "nand-guard: bad NAND_GUARD_ALLOW regex: $ALLOW" >&2; exit 1; fi
fi

found=0
while IFS= read -r line; do
    [ -z "$line" ] && continue
    pattern="${line%% ;; *}"
    why="${line#* ;; }"
    hits=$(printf '%s\n' "$SYMS" | match "$pattern") || exit 1
    if [ -n "$ALLOW" ] && [ -n "$hits" ]; then
        hits=$(printf '%s\n' "$hits" | match "$ALLOW" -v) || exit 1
    fi
    [ -z "$hits" ] && continue
    for h in $hits; do
        echo "nand-guard: REFUSED $h  ($why)" >&2
    done
    found=1
done <<< "$RULES"

if [ "$found" -ne 0 ]; then
    echo "nand-guard: $(basename "$ELF") links dangerous functions; no NRO built." >&2
    echo "nand-guard: read the code that calls them, then allow them with NAND_GUARD_ALLOW if they are safe." >&2
    exit 1
fi
echo "nand-guard: $(basename "$ELF") OK, no NAND/system-write functions linked"
