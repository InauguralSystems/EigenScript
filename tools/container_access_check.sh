#!/usr/bin/env bash
# container_access_check.sh: keep runtime Value LIST/DICT element storage behind
# src/container.h (#1665 arm D step 1). Step 2 changes the storage behind that
# API in one place, so a raw `data.list.items` / `data.dict.vals` access anywhere
# else is a site step 2 would silently miss. Prints one verdict line:
#   container-access: examined=<hits> allowed=<n> violations=<n>
# examined counts every raw hit outside container.h, so a vacuous run (zero
# hits because the scan found no files) is distinguishable from a clean one.
set -euo pipefail
cd "$(dirname "$0")/.."
examined=0 allowed=0 violations=0
while IFS= read -r hit; do
    [[ -z $hit ]] && continue
    examined=$((examined + 1))
    file=${hit%%:*}; rest=${hit#*:}; line=${rest%%:*}; text=${rest#*:}
    case "$file" in
        src/parser.c|src/compiler.c|src/lint.c|src/eigenlsp.c|src/lint_host.c)
            # ASTNode owns its own data.dict.vals array; not a Value container.
            allowed=$((allowed + 1)); continue ;;
    esac
    case "$file:$text" in
        src/jit.c:*'offsetof(Value, data.dict.vals)'*)
            # Emitted machine code needs the representation offset: the inline
            # dict-cache probe loads EigsSlot bits from vals[] (B10 flip).
            allowed=$((allowed + 1)); continue ;;
    esac
    printf 'raw Value container access: %s:%s:%s\n' "$file" "$line" "$text" >&2
    violations=$((violations + 1))
done < <(LC_ALL=C grep -n -E 'data\.list\.items|data\.dict\.vals' src/*.c src/*.h \
         | grep -v '^src/container\.h:' || true)
echo "container-access: examined=$examined allowed=$allowed violations=$violations"
if (( violations )); then
    echo 'Use the accessor API in src/container.h.' >&2
    exit 1
fi
(( examined > 0 )) || { echo 'container-access: scan found nothing (vacuous)' >&2; exit 1; }

# #1711: a borrowed view's storage is a named EIGS_VIEW, whose cleanup aborts
# at scope exit when a numeric facade was retained or released. An unnamed
# compound literal `&(EigsView){{0}}` has no such check, and it dies at the end
# of the enclosing block while the returned pointer can outlive it. Files
# listed below still use the unnamed form; each is pinned to its exact count,
# so a new use anywhere (or one more in a listed file) is a violation.
# examined counts every view-producing call, so an empty scan is not clean.
view_examined=0 view_violations=0
view_files=${EIGS_VIEW_SCAN_FILES:-$(ls src/*.c src/*.h)}
for file in $view_files; do
    calls=$(LC_ALL=C grep -c -E '(list_get_view|dict_value_get_view|dict_get_view|slot_view|store_dict_get_view)[[:space:]]*[(]' "$file" || true)
    view_examined=$((view_examined + calls))
    unnamed=$(LC_ALL=C grep -c -F '(EigsView)' "$file" || true)
    case "$file" in   # no associative arrays: macOS runs bash 3.2
        src/ext_http.c) allowed_unnamed=22 ;;
        src/ext_store.c) allowed_unnamed=51 ;;
        *) allowed_unnamed=0 ;;
    esac
    if (( unnamed != allowed_unnamed )); then
        LC_ALL=C grep -n -F '(EigsView)' "$file" | sed "s|^|unnamed view storage ($unnamed, pinned $allowed_unnamed): $file:|" >&2
        (( unnamed == 0 )) && echo "unnamed view pin is stale: $file has 0, pinned $allowed_unnamed" >&2
        view_violations=$((view_violations + 1))
    fi
done
echo "view-storage: examined=$view_examined violations=$view_violations"
if (( view_violations )); then
    echo 'Declare the view with EIGS_VIEW(name) and pass &name (src/container.h).' >&2
    # A planted violation is the expected outcome of the suite's plant row;
    # it exits 0 here so the child-exit ledger (#988) sees a clean child.
    if [[ ${EIGS_VIEW_EXPECT_VIOLATION:-0} == 1 ]]; then
        echo "view-storage-plant: PASS"
        exit 0
    fi
    exit 1
fi
(( view_examined > 0 )) || { echo 'view-storage: scan found nothing (vacuous)' >&2; exit 1; }

# Files declared migrated may use only the slot API.  Count forbidden calls
# independently so an empty B0 list is an explicit, non-vacuous population.
migrated_files=0
migrated_hits=0
migrated_violations=0
while IFS= read -r file; do
    case "$file" in ''|'#'*) continue ;; esac
    migrated_files=$((migrated_files + 1))
    if [[ ! -f $file ]]; then
        echo "container-migrated: missing listed file: $file" >&2
        migrated_violations=$((migrated_violations + 1))
        continue
    fi
    while IFS= read -r hit; do
        [[ -z $hit ]] && continue
        migrated_hits=$((migrated_hits + 1))
        echo "forbidden migrated container access: $file:$hit" >&2
        migrated_violations=$((migrated_violations + 1))
    # Raw slot-array helpers are allowed only on bulk alloc / grow / free
    # lines (the container.h contract); element-level reads, writes and
    # aliases through them bypass num_guard and refcounting (#1665 B10 review).
    done < <(grep -n -E 'list_get_borrow[[:space:]]*[(]|dict_value_get_borrow[[:space:]]*[(]|(^|[^[:alnum:]_])dict_get(_hashed|_cached)?[[:space:]]*[(]|(list|dict)_values_storage(_ref)?[[:space:]]*[(]' "$file" \
             | grep -v -E 'x(c|re)alloc(_array)?[[:space:]]*[(]|(^|[^[:alnum:]_])free[[:space:]]*[(]|sizeof[[:space:]]*[*][*]' || true)
done < "${EIGS_CONTAINER_MIGRATED_LIST:-tools/container_migrated_files.txt}"
echo "container-migrated: files=$migrated_files examined=$migrated_hits violations=$migrated_violations"
if (( migrated_violations != 0 )); then
    if [[ ${EIGS_CONTAINER_EXPECT_VIOLATION:-0} == 1 ]]; then
        echo "container-migrated-plant: PASS"
    else
        exit 1
    fi
fi
