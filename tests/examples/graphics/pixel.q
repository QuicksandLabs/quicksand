// TARGETS: x86-64
// EXPECT: pack: inlined into pixel
// EXPECT: pixel: effects(none), no alloc
// CHECK-FN: pixel
// CHECK-NOT: call
inline int pack(int red, int green, int blue) {
    return (red << 16) | (green << 8) | blue
}

int pixel(int r, int g, int b) {
    return pack(r & 255, g & 255, b & 255)
}
print(pixel(255, 127, 0), pixel(32, 96, 128))
