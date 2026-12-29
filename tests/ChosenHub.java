// as tests/chosen.c, in Java
class Leaf {
    int id, twice;

    Leaf(int i) {
        id = i;
        twice = 2 * i;
    }
}

class Hub {
    int id = 77;
    Leaf first, again, second, turning;
}

class Owner {
    int id;
    Hub hub;

    Owner(int i, Hub hub) {
        id = i;
        this.hub = hub;
    }
}

/* (what keeps them is Java's own: three types show their objects at once, and an array Leaf[] would be a fourth) */
class ChosenHub {
    static java.util.List<Leaf> leaves;
    static java.util.List<Owner> owners;

    static void make() {
        Leaf[] all = new Leaf[9];
        for (int i = 0; i < 9; i++)
            all[i] = new Leaf(i);
        leaves = java.util.List.of(all);
        Hub hub = new Hub();
        hub.first = hub.again = all[1];
        hub.second = all[2];
        hub.turning = all[3];
        owners = java.util.List.of(new Owner(100, hub), new Owner(101, hub), new Owner(102, null));
    }

    public static void main(String[] args) throws InterruptedException {
        make();
        System.gc(); // the array they were made in goes
        for (int n = 0;; n++) {
            owners.get(0).hub.turning = leaves.get(3 + n % 6);
            Thread.sleep(1000);
        }
    }
}
