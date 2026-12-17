tls=../../src/mbedtls
rt=$root/sdk/runtime
store_opts=('-DPIN_STORE_PROFILE="pc64"' -DKTLS_HOST -Uunix -U__unix -U__unix__ -nostdlibinc -I"$tls/include" -I"$tls/kernel" '-DMBEDTLS_CONFIG_FILE="mbedtls_config_kernel.h"' -I"$rt/libpinsys" -I"$rt/libpinshell")
# Embed the SDK's Mozilla root bundle so additional HTTPS stores work too.
(cd "$rt/libpinhttp/ca" && objcopy -I binary -O elf64-x86-64 -B i386:x86-64 cacert.pem "$OLDPWD/$B/store-ca.o")
for c in "$tls"/library/*.c;do
  obj="$B/tls-$(basename "$c").o"
  "$cc" "${opts[@]}" "${store_opts[@]}" -w -c "$c" -o "$obj"
done
for c in "$net"/{nsock,ktls}.c ../../src/libc/time.c \
         "$rt"/libpinsys/{http,clock,json,pinsys_core,pinsys_stores,pinsys_account,pinsys_bridge,pinsys_engines,pinsys_install}.c \
         "$rt"/libpinshell/{shell_store,shell_work,shell_image}.c "$pc"/{store,settings,transport}.c;do
  "$cc" "${opts[@]}" "${store_opts[@]}" -c "$c" -o "$B/store-$(basename "$c").o"
done
