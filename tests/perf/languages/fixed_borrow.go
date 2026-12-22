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
func inspect(values *[5]int32) int32 {
	var total, count int32
	for _, v := range values {
		total = checkedAdd(total, v)
		if v == values[2] {
			count++
		}
	}
	return checkedAdd(checkedAdd(values[0], total), count)
}

//go:noinline
func sample(index int32) int32 {
	base := index & 255
	values := [5]int32{base, base + 1, base + 2, base + 3, base + 4}
	return inspect(&values)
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
