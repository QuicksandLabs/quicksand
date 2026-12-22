// TARGETS: x86-64
// EXPECT: scratch: no bounds check
generic N
pad(str[N] text) {
    char bytes[N + 1] = text
    return bytes,N,sizeof bytes
}
generic N
scratch(int xs[N]) {
    int values[floordiv(N * 2, 2)] = xs
    values[0] += 1
    return values[0],sizeof values
}
print(pad("xyz"),scratch([9,8,7]))
