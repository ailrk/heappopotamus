// slices.go: arrays that slices use in part, in every way: from their beginning, from the middle, of all kinds, and one that is
// appended to all the time (tests/go_slices.py)
package main

import (
	"fmt"
	"time"
)

type Seat struct {
	Name string
	Age  int
}
type Point struct{ X, Y float64 }

// (of their own names: Go's own library has slices of plain numbers, too)
type Small uint16
type Half int32
type Mark uint32
type Room struct {
	Seats  []*Seat
	Tail   []Small
	Points []Point
	Empty  []Half
	Wait   chan int64
}

var room Room
var later []Mark

//go:noinline
func seat(i int) *Seat { return &Seat{fmt.Sprintf("seat-%d", i), i} }

func main() {
	room.Seats = append(make([]*Seat, 0, 4), seat(0))
	big := make([]Small, 200)
	for i := range big {
		big[i] = Small(i)
	}
	room.Tail = big[100:150]
	room.Points = []Point{{1, 2}, {3.5, 4}}
	room.Empty = make([]Half, 0, 100)
	room.Wait = make(chan int64, 9)
	room.Wait <- 3
	for later = make([]Mark, 2, 500); ; time.Sleep(50 * time.Millisecond) {
		if len(later) < cap(later) {
			later = append(later, Mark(len(later)))
		}
	}
}
