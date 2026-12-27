package main

import (
	"fmt"
	"time"
)

type Address struct{ Street string }
type Person struct {
	Name    string
	Age     int
	Home    *Address
	Friends []*Person
}

var people []*Person
var one = Person{Name: "Ada", Age: 36}
var byName = map[string]*Person{}
var adder func(int) int

func makeAdder(by int, who *Person) func(int) int {
	total := 0
	return func(x int) int { total += x * by; who.Age++; return total }
}
func main() {
	for i := 0; i < 300; i++ {
		p := &Person{Name: fmt.Sprint("p", i), Home: &Address{"x"}}
		people = append(people, p)
		byName[p.Name] = p
	}
	adder = makeAdder(5, people[3])
	for {
		adder(1)
		one.Age = 36
		time.Sleep(time.Second)
	}
}
