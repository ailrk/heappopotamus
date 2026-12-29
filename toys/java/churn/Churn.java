// Four threads that allocate without a pause, so that it collects some dozen times a second, and keep one in sixteen, in the
// place of an older one: tests/moment.py. All that is in one says its number, and its type; the three are laid out alike.
package churn;

public class Churn {
    static final int SIZE = 5000;
    static final Session[][] sessions = new Session[4][SIZE];
    static final Slotted[][] slotted = new Slotted[4][SIZE];
    static final Loose[][] loose = new Loose[4][SIZE];
    static final Session[] spare = new Session[4];

    static void churn(int me) {
        for (int n = (me + 1) * 100000000;; n += 3) {
            if (n > me * 100000000 + 190000000)
                n = (me + 1) * 100000000;
            if (n / 3 % 16 != 0) {
                spare[me] = new Session(n);
                continue;
            }
            int i = n / 48 % SIZE;
            sessions[me][i] = new Session(n);
            slotted[me][i] = new Slotted(n + 1);
            loose[me][i] = new Loose(n + 2);
        }
    }

    public static void main(String[] args) {
        for (int t = 0; t < 4; t++) {
            int me = t;
            new Thread(() -> churn(me)).start();
        }
    }
}

class Session {
    final int num;
    final String name;
    final double half;
    Session(int n) { num = n; name = "s" + n; half = n + 0.5; }
}

class Slotted {
    final int num;
    final String name;
    final double half;
    Slotted(int n) { num = n; name = "l" + n; half = n + 0.5; }
}

class Loose {
    final Integer num;
    final String name;
    final double half;
    Loose(int n) { num = n; name = "o" + n; half = n + 0.5; }
}
