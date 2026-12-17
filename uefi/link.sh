# Sourced by build.sh from the compact runtime directory.
link_efi(){
  local name=$1 dest=$2
  shift 2
  ld --gc-sections -nostdlib -znocombreloc -T "$B/boot.lds" -shared -Bsymbolic --no-undefined \
    "$lib/crt0-efi-x86_64.o" "$@" -L"$lib" -lgnuefi -o "$B/$name.so"
  objcopy -j .text -j .data -j .sdata -j .dynamic -j .dynsym -j .rel -j .rela -j .reloc \
    --target=efi-app-x86_64 "$B/$name.so" "$dest"
  objdump -h "$dest" | grep -F ' .reloc ' >/dev/null || {
    echo "Missing PE relocation section" >&2
    exit 1
  }
  sha256sum "$dest"
}
mkdir -p "$target/../PINSTANT"
"$cc" "${opts[@]}" -c "$pc/loader.c" -o "$B/loader.o"
link_efi loader "$target/BOOTX64.EFI" "$B/loader.o" "$B/sha256.o" "$lib/libefi.a"
link_efi pinstant "$target/../PINSTANT/BASE.EFI" "$B/sha256.o" "$B/network.o" "$B/deploy.o" "$B"/lwip-*.o "$B"/app-*.o "$B"/tls-*.o "$B"/store-*.o
