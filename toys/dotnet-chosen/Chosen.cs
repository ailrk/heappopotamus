// as tests/chosen.c, in C#; and it collects all the time, so that its objects are moved (tests/chosen.py)
using System;
using System.Threading;

class Leaf {
    public int id, twice;
    public Leaf(int i) { id = i; twice = 2 * i; }
}

class Hub {
    public int id = 77;
    public Leaf first, again, second, turning;
}

class Owner {
    public int id;
    public Hub hub;
    public Owner(int i, Hub h) { id = i; hub = h; }
}

static class Chosen {
    static object[] leaves, owners; // (object[]: three types show their objects at once, and Leaf[] would be a fourth)

    static void Make() {
        leaves = new object[9];
        for (int i = 0; i < 9; i++) {
            leaves[i] = new Leaf(i);
            GC.KeepAlive(new byte[5000]); // (goes, and what comes after it moves)
        }
        var hub = new Hub { first = (Leaf)leaves[1], again = (Leaf)leaves[1], second = (Leaf)leaves[2], turning = (Leaf)leaves[3] };
        owners = new object[] { new Owner(100, hub), new Owner(101, hub), new Owner(102, null) };
    }

    static void Main() {
        Make();
        for (int n = 0;; n++) {
            ((Owner)owners[0]).hub.turning = (Leaf)leaves[3 + n % 6];
            GC.Collect(2, GCCollectionMode.Forced, true, true);
            Thread.Sleep(1000);
        }
    }
}
