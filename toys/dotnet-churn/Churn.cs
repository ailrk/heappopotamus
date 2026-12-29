// Four threads that allocate without a pause, so that it collects some hundred times a second, and keep one in sixteen, in the
// place of an older one: tests/moment.py. All that is in one says its number, and its type; the three are laid out alike.
using System.Threading;

namespace Churn;

public class Session {
    public int num; public string name; public double half;
    public Session(int n) { num = n; name = "s" + n; half = n + 0.5; }
}
public class Slotted {
    public int num; public string name; public double half;
    public Slotted(int n) { num = n; name = "l" + n; half = n + 0.5; }
}
public class Loose {
    public long num; public string name; public double half;
    public Loose(int n) { num = n; name = "o" + n; half = n + 0.5; }
}

public static class Program {
    const int Size = 5000;
    static readonly Session[][] sessions = new Session[4][];
    static readonly Slotted[][] slotted = new Slotted[4][];
    static readonly Loose[][] loose = new Loose[4][];
    static readonly Session[] spare = new Session[4];

    static void Work(int me) {
        for (int n = (me + 1) * 100000000;; n += 3) {
            if (n > me * 100000000 + 190000000)
                n = (me + 1) * 100000000;
            if (n / 3 % 16 != 0) {
                spare[me] = new Session(n);
                continue;
            }
            int i = n / 48 % Size;
            sessions[me][i] = new Session(n);
            slotted[me][i] = new Slotted(n + 1);
            loose[me][i] = new Loose(n + 2);
        }
    }

    public static void Main() {
        for (int t = 0; t < 4; t++) {
            int me = t;
            sessions[me] = new Session[Size]; slotted[me] = new Slotted[Size]; loose[me] = new Loose[Size];
            new Thread(() => Work(me)).Start();
        }
    }
}
