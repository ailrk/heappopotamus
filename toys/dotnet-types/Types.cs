// A .NET heap whose numbers are known: so many of each type, all in use, after a collection of everything (the test
// has the same numbers). Classes, structs inside, generics, arrays of each kind, boxes, a big array, a pinned one; with "leak"
// a list that nobody empties; with "work" garbage all the time.
//
//   Types [leak|work]
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;

namespace Shop {
    public enum Kind { Checking, Savings = 7 }
    public struct Point { public int X; public string Label; public double Y; }
    public class Node { public Node Left; public int Number; public Node Right; }
    public class Account {
        public string Owner; public int Number; public double Balance; public Kind Kind; public Point Place; public object Extra; public bool Open; public char Letter;
        public int? Limit; public static Account Best;
    }
    public class Savings : Account { public decimal Rate; public DateTime Since; }
    public class Pair<A, B> { public A First; public B Second; public class Inner { public A Value; } }
    public class Order { public byte[] Body; public int Id; }
    public class Kept { public object What; }
    public class Box<T> { public T In; }
    [Flags] public enum Marks : byte { None, Old = 1, Tame = 2, Big = 4 }
    [System.Runtime.CompilerServices.InlineArray(4)] public struct Four { public short First; }
    public class Animal { int id = 1; public int Id => id; }
    public class Dog : Animal {
        int id = 2; public new int Id => id; public Point? Somewhere = new Point { X = 9, Label = "there" }; public Point? Nowhere; public Kind? Maybe = Shop.Kind.Savings; public Kind? No;
        public Marks Marks = Marks.Old | Marks.Tame; public Four Paws; public Half Half = (Half)1.5; public char Letter = 'é'; public double Not = double.NaN; public float Much = float.PositiveInfinity;
        public KeyValuePair<string, int> Pair = new("one", 1); public (int, string) Tuple = (3, "three"); public Guid Guid = new("00112233-4455-6677-8899-aabbccddeeff"); public TimeSpan Time = TimeSpan.FromMinutes(90); public string Long = string.Concat(System.Linq.Enumerable.Repeat("a🦛é", 100)) + "\nthe end";
    }
    public static class Registry { public static List<Order> Orders = new List<Order>(); }
}

public static class Types {
    static async System.Threading.Tasks.Task<int> Waits(int n) { await System.Threading.Tasks.Task.Delay(100000000); return n; }

    static Shop.Node Grow(int lo, int hi) {
        if (lo > hi) return null;
        int m = (lo + hi) / 2;
        return new Shop.Node { Left = Grow(lo, m - 1), Number = m, Right = Grow(m + 1, hi) };
    }

    public static void Main(string[] args) {
        var tree = Grow(1, 40000);
        var accounts = new Dictionary<int, Shop.Account>();
        for (int i = 0; i < 3000; i++)
            accounts[i] = new Shop.Account { Owner = "owner-" + i, Number = i, Balance = i / 4.0, Kind = i % 2 == 0 ? Shop.Kind.Checking : Shop.Kind.Savings,
                Place = new Shop.Point { X = i, Label = "place-" + i, Y = 0.5 }, Extra = i, Open = true, Letter = 'x', Limit = i % 2 == 0 ? 5 : null };
        var savings = new List<Shop.Savings>();
        for (int i = 0; i < 500; i++) savings.Add(new Shop.Savings { Owner = "saver", Number = i, Rate = 1.25m, Since = new DateTime(2020, 1, 2) });
        Shop.Account.Best = savings[0];
        var pairs = new Shop.Pair<string, int>[700];
        for (int i = 0; i < 700; i++) pairs[i] = new Shop.Pair<string, int> { First = "one", Second = i };
        var inner = new Shop.Pair<Shop.Node, Shop.Point>.Inner[60];
        for (int i = 0; i < 60; i++) inner[i] = new Shop.Pair<Shop.Node, Shop.Point>.Inner { Value = tree };
        var points = new Shop.Point[1000];
        for (int i = 0; i < 1000; i++) points[i] = new Shop.Point { X = i, Label = "p" + i };
        var grid = new int[30][,];
        for (int i = 0; i < 30; i++) grid[i] = new int[3, 5];
        var big = new long[50000];
        var pinned = GC.AllocateArray<byte>(9000, pinned: true);
        var weak = new WeakReference<Shop.Node>(tree);
        var handle = GCHandle.Alloc(new Shop.Kept { What = points });
        var dog = new Shop.Dog(); for (int i = 0; i < 4; i++) dog.Paws[i] = (short)(i * 10);
        // (what is seen of a generic struct has to have been seen by itself)
        var boxed = new Shop.Box<Shop.Box<string>>[50]; for (int i = 0; i < 50; i++) boxed[i] = new() { In = new() { In = "in-" + i } };
        object[] boxes = { dog, dog.Pair, dog.Tuple, boxed };
        var waiting = new List<System.Threading.Tasks.Task<int>>(); for (int i = 0; i < 25; i++) waiting.Add(Waits(i));
        GC.Collect(); GC.Collect();
        Console.WriteLine("ready");
        int seen = -1;
        string how = args.Length > 0 ? args[0] : "";
        for (long round = 0; ; round++) {
            Thread.Sleep(how == "" ? 200 : 10);
            if (GC.CollectionCount(0) != seen) Console.WriteLine("collections " + (seen = GC.CollectionCount(0)));
            for (int i = 0; how == "leak" && i < 10; i++) Shop.Registry.Orders.Add(new Shop.Order { Body = new byte[100], Id = (int)round });
            for (int i = 0; how != "" && i < 3000; i++) new Shop.Order { Body = new byte[64], Id = i }.ToString();
            if (round < 0) { GC.KeepAlive(tree); GC.KeepAlive(accounts); GC.KeepAlive(savings); GC.KeepAlive(pairs); GC.KeepAlive(inner); GC.KeepAlive(points);
                GC.KeepAlive(grid); GC.KeepAlive(big); GC.KeepAlive(pinned); GC.KeepAlive(weak); GC.KeepAlive(boxes); GC.KeepAlive(waiting); Console.WriteLine(handle.IsAllocated); }
        }
    }
}
