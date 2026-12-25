package main

import (
    "bufio"
    "fmt"
    "os"
)

func checkedAdd(a, b int32) int32 {
    v := int64(a) + int64(b)
    if v < -2147483648 || v > 2147483647 {
        panic("integer overflow")
    }
    return int32(v)
}

//go:noinline
func trim(xs ...int32) []int32 {
    return xs[1:]
}

//go:noinline
func sample(i int32) int32 {
    var result int32
    for _, v := range trim(i, i+1, i+2) {
        result = checkedAdd(result, v)
    }
    return result
}

func main() {
    var n int32
    if _, err := fmt.Fscan(bufio.NewReader(os.Stdin), &n); err != nil || n <= 0 || n > 16000000 {
        panic("invalid count")
    }
    var total int64
    for i := int32(1); i <= n; i++ {
        total += int64(sample(i))
    }
    fmt.Println(total)
}
