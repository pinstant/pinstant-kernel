net=../../src/net
lw=$net/lwip/src
opts+=(-I"$pc" -I"$net" -I"$lw/include")
for c in "$lw"/core/{def,dns,inet_chksum,init,ip,mem,memp,netif,pbuf,stats,sys,tcp,tcp_in,tcp_out,timeouts,udp}.c \
         "$lw"/core/ipv4/{dhcp,etharp,icmp,ip4,ip4_addr}.c "$lw"/netif/ethernet.c; do
  "$cc" "${opts[@]}" -c "$c" -o "$B/lwip-$(basename "$c").o"
done
for c in ../../src/lib/sha256.c "$pc"/{network,deploy}.c;do
  "$cc" "${opts[@]}" -c "$c" -o "$B/$(basename "$c" .c).o"
done
source "$pc/storebuild.sh"
source "$pc/link.sh"
