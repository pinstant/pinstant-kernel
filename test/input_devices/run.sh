#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DHOST -DINPUTDEV_HOST_HOOKS -Isrc/kernel test/input_devices/test_registry.c src/kernel/inputdev.c src/kernel/gamepad.c src/kernel/inputhint.c src/kernel/pin_hints.c -o "$T/registry"
"$T/registry"
${CC:-cc} -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DHOST -Isrc/kernel test/input_devices/test_usb_name.c src/kernel/usb_name.c -o "$T/usb_name"
"$T/usb_name"
${CC:-cc} -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DHOST -Isrc/kernel test/input_devices/test_store.c src/kernel/inputdev.c src/kernel/inputdev_store.c src/lib/json.c -o "$T/store"
INPUT_TEST_CONFIG="$T/config.json" "$T/store" save
INPUT_TEST_CONFIG="$T/config.json" "$T/store" load
printf '%s\n' '{"version":1,"devices":[{"key":"usb:ds4","id":3,"player":2,"kind":3,"source":0},{"key":"bt:ds4","id":4,"player":4,"kind":3,"source":2,"touch_speed":999}]}' > "$T/legacy.json"
INPUT_TEST_CONFIG="$T/legacy.json" "$T/store" legacy
${CC:-cc} -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DHOST -Isrc/kernel test/input_devices/test_bt_hid.c src/kernel/bt/bt_hid.c src/kernel/hidrep.c src/kernel/inputdev.c -o "$T/bthid"
"$T/bthid"
python3 test/input_devices/test_bt_manage.py
python3 test/input_devices/test_xhci_command.py
