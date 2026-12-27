// A Go program with a heap worth looking at: small structs (no header: typed by their span's
// size class alone), structs past 512 bytes (a type header each), a big one (a span of its own),
// strings, slices, maps, all kept alive. `go build -o dist/toy-go toys/go/toy.go`.
package main

import (
	"fmt"
	"sync"
	"time"
)

type Person struct {
	Name    string
	Age     int
	Friends []*Person
}

type Record struct {
	ID      int64
	Label   string
	Payload [600]byte // past 512 bytes: Go puts its type before it
	Next    *Record
}

// one that nothing but a goroutine's stack leads to; so big that Go puts its type before it, else nobody could tell
type Guest struct {
	Name string
	Came time.Time
	Now  time.Time
	Goes time.Time
	Room [600]byte
}

// so small that Go puts several into one block of 16 bytes
type Coin struct{ Cents int32 }

type Tree struct {
	Left, Right *Tree
	Key         int
}

var (
	people  []*Person
	records []*Record
	root    *Tree
	index   = map[string]*Person{}
	big     []int64
	words   []string
	later   func() string // a closure: it holds a Person
	coins   []*Coin
	purse   sync.Map // what is in it is kept as `any`, in a tree of its own
)

func insert(t *Tree, k int) *Tree {
	if t == nil {
		return &Tree{Key: k}
	}
	if k < t.Key {
		t.Left = insert(t.Left, k)
	} else {
		t.Right = insert(t.Right, k)
	}
	return t
}

//go:noinline
func invite(name string) *Guest {
	return &Guest{Name: name, Came: time.Date(1969, 7, 20, 20, 17, 40, 250e6, time.UTC), Now: time.Now()}
}

func main() {
	for i := 0; i < 300; i++ {
		p := &Person{Name: fmt.Sprintf("person-%d", i), Age: 20 + i%50}
		people = append(people, p)
		index[p.Name] = p
	}
	for i, p := range people {
		p.Friends = append(p.Friends, people[(i*7)%len(people)])
	}
	for i := 0; i < 50; i++ {
		r := &Record{ID: int64(i), Label: fmt.Sprintf("record-%d", i)}
		copy(r.Payload[:], "payload")
		if i > 0 {
			r.Next = records[i-1]
		}
		records = append(records, r)
	}
	for i := 0; i < 200; i++ {
		root = insert(root, (i*7919)%1000)
	}
	big = make([]int64, 100000) // 800 KB: a span of its own
	for i := range big {
		big[i] = int64(i)
	}
	for i := 0; i < 100; i++ {
		words = append(words, fmt.Sprintf("word-%d", i))
	}
	for i := 0; i < 90; i++ {
		coins = append(coins, &Coin{int32(i)})
	}
	for i := 0; i < 40; i++ {
		purse.Store(fmt.Sprint("coin-", i), &Coin{int32(1000 + i)})
	}
	gone, asleep := make(chan bool), make(chan bool)
	go func() {
		guest := invite("nobody but this stack")
		asleep <- true
		<-gone
		fmt.Println(guest.Name)
	}()
	<-asleep
	oldest := people[49]
	later = func() string { return oldest.Name }
	for {
		time.Sleep(time.Second)
	}
}
