// TARGETS: x86-64
// EXPECT: length: no alloc
generic T,N
struct Packet { T items[N] }
generic T,N
struct Envelope { Packet(T,N) content; T key }
generic T,N
length(Envelope(T,N) frame) { return N }
generic T,N
repack(Packet(T,N) packet) { return Packet(packet.items) }
generic T,N
first(Packet(T,N) packet) { return packet.items[0] }
make() { return length(Envelope(Packet([1,2,3]),4)) }
let packet = repack(Packet([true,false]))
print(make(), first(packet), packet.items.len())
