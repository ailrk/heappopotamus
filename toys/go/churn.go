// Four goroutines that allocate without a pause, so that it collects some hundred times a second, and keep one in sixteen,
// in the place of an older one: tests/moment.py.
// All that is in one says its number, and its type; the three are laid out alike.
package main

import (
	"os"
	"strconv"
)

type Session struct {
	num  int
	name string
	half float64
}
type Slotted struct {
	num  int
	name string
	half float64
}
type Loose struct {
	num  *int
	name string
	half float64
}

var sessions [4][]*Session
var slotted [4][]*Slotted
var loose [4][]*Loose
var spare [4]*Session

func churn(me, size int) {
	sessions[me], slotted[me], loose[me] = make([]*Session, size), make([]*Slotted, size), make([]*Loose, size)
	for n := (me + 1) * 100000000; ; n += 3 {
		if n/3%16 != 0 {
			spare[me] = &Session{n, "s" + strconv.Itoa(n), float64(n) + 0.5}
			continue
		}
		i := n / 48 % size
		sessions[me][i] = &Session{n, "s" + strconv.Itoa(n), float64(n) + 0.5}
		slotted[me][i] = &Slotted{n + 1, "l" + strconv.Itoa(n+1), float64(n+1) + 0.5}
		m := n + 2
		loose[me][i] = &Loose{&m, "o" + strconv.Itoa(m), float64(m) + 0.5}
	}
}

func main() {
	size := 5000
	if len(os.Args) > 1 {
		size, _ = strconv.Atoi(os.Args[1])
	}
	for me := 0; me < 4; me++ {
		go churn(me, size)
	}
	select {}
}
