// A Java program with a heap worth looking at, for heappopotamus's JVM support: a HashMap of
// records, some byte buffers; it keeps adding to the map.
import java.util.*;
public class Toy {
    record Person(String name, int age) {}
    public static void main(String[] args) throws Exception {
        Map<Integer, Person> people = new HashMap<>();
        for (int i = 0; i < 20000; i++) people.put(i, new Person("person-" + i, i % 90));
        List<byte[]> buffers = new ArrayList<>();
        for (int i = 0; i < 100; i++) buffers.add(new byte[10000]);
        for (int round = 0; ; round++) {
            Thread.sleep(200);
            people.put(20000 + round, new Person("late-" + round, round));
        }
    }
}
