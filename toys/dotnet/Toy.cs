// A C# program with a heap worth looking at, for heappopotamus's .NET support: a Dictionary of
// objects of a class of its own, with strings, a list each, some byte buffers; it keeps adding.
using System;
using System.Collections.Generic;
using System.Threading;

public class Person {
    public string Name;
    public int Age;
    public double Score;
    public List<Person> Friends = new List<Person>();
    public Person(string name, int age) { Name = name; Age = age; Score = age / 3.0; }
}

public static class Toy {
    public static void Main() {
        var people = new Dictionary<int, Person>();
        for (int i = 0; i < 20000; i++) people[i] = new Person("person-" + i, i % 90);
        foreach (var p in people.Values) p.Friends.Add(people[(p.Age * 7) % 20000]);
        var buffers = new List<byte[]>();
        for (int i = 0; i < 100; i++) buffers.Add(new byte[10000]);
        for (int round = 0; ; round++) {
            Thread.Sleep(200);
            people[20000 + round] = new Person("late-" + round, round);
        }
    }
}
