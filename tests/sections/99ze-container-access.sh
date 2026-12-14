# #1665 arm D: Value LIST/DICT element storage stays behind src/container.h.
echo "[99ze] Container accessor boundary (#1665)"
TOTAL=$((TOTAL + 1))
CA_OUTPUT=$(bash "$TESTS_DIR/../tools/container_access_check.sh" 2>&1); CA_RC=$?
if [ "$CA_RC" -eq 0 ] && \
   grep -qE '^container-access: examined=[1-9][0-9]* allowed=[0-9]+ violations=0$' <<< "$CA_OUTPUT" && \
   grep -qE '^view-storage: examined=[1-9][0-9]* violations=0$' <<< "$CA_OUTPUT" && \
   grep -qE '^container-migrated: files=[0-9]+ examined=[0-9]+ violations=0$' <<< "$CA_OUTPUT"; then
    PASS=$((PASS + 1))
    printf '%s\n' "$CA_OUTPUT" | grep '^container-access:'
    printf '%s\n' "$CA_OUTPUT" | grep '^view-storage:'
    printf '%s\n' "$CA_OUTPUT" | grep '^container-migrated:'
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: container accessor boundary (rc=$CA_RC); output follows"
    printf '%s\n' "$CA_OUTPUT" | sed 's/^/    /'
fi

# Planted fault: enrolling a forbidden legacy borrow must turn the gate red.
TOTAL=$((TOTAL + 1))
plant_dir=$(mktemp -d "${TESTS_DIR}/../.container-plant.XXXXXX")
printf 'void plant(void) { list_get_borrow(0, 0); }\n' > "$plant_dir/plant.c"
printf '%s\n' "${plant_dir#"$TESTS_DIR/../"}/plant.c" > "$plant_dir/list.txt"
# No `set -e` toggling: this file is SOURCED into the runner, and re-arming
# errexit here would kill the runner at the next nonzero command (#1726).
PLANT_RC=0
PLANT_OUTPUT=$(cd "$TESTS_DIR/.." && EIGS_CONTAINER_EXPECT_VIOLATION=1 EIGS_CONTAINER_MIGRATED_LIST="${plant_dir#"$TESTS_DIR/../"}/list.txt" bash tools/container_access_check.sh 2>&1) || PLANT_RC=$?
rm -rf "$plant_dir"
if [ "$PLANT_RC" -eq 0 ] && grep -qE '^container-migrated: files=1 examined=1 violations=1$' <<< "$PLANT_OUTPUT" && \
   grep -q '^container-migrated-plant: PASS$' <<< "$PLANT_OUTPUT"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1)); echo "  FAIL: migrated-access plant rc=$PLANT_RC"; printf '%s\n' "$PLANT_OUTPUT" | tail -20
fi

# Planted fault (#1711): a view stored in an unnamed compound literal, the
# form the removed BUILTIN_*_VIEW macros expanded to, must turn the gate red.
TOTAL=$((TOTAL + 1))
plant_dir=$(mktemp -d "${TESTS_DIR}/../.view-plant.XXXXXX")
printf 'Value *plant(Value *a) { return list_get_view(a, 0, &(EigsView){{0}}); }\n' > "$plant_dir/plant.c"
VIEW_RC=0
VIEW_OUTPUT=$(cd "$TESTS_DIR/.." && EIGS_VIEW_EXPECT_VIOLATION=1 EIGS_VIEW_SCAN_FILES="${plant_dir#"$TESTS_DIR/../"}/plant.c" bash tools/container_access_check.sh 2>&1) || VIEW_RC=$?
rm -rf "$plant_dir"
if [ "$VIEW_RC" -eq 0 ] && grep -qE '^view-storage: examined=1 violations=1$' <<< "$VIEW_OUTPUT" && \
   grep -q '^unnamed view storage (1, pinned 0): ' <<< "$VIEW_OUTPUT" && \
   grep -q '^view-storage-plant: PASS$' <<< "$VIEW_OUTPUT"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1)); echo "  FAIL: unnamed-view plant rc=$VIEW_RC"; printf '%s\n' "$VIEW_OUTPUT" | tail -20
fi
