// One of each that a map by type has to say in words: numbers that are objects, days and times, the collections, fields of one name
// in a line of classes; and who holds how much: two shelves with 100 boxes of 1000 bytes each, one with none.
package com.example.shop;
import java.math.*;
import java.time.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;

public class Odd {
    enum Size { SMALL, BIG }
    static class Animal { private int id = 1; }
    static class Dog extends Animal { private int id = 2; double weight = Double.NaN; float most = Float.POSITIVE_INFINITY; char letter = 'ä'; String said = "wau 🦛 日本"; }
    static class Shelf { final List<byte[]> boxes = new ArrayList<>(); Shelf(int n) { for (int i = 0; i < n; i++) boxes.add(new byte[1000]); } }
    static class Empty { final String name = "empty"; }
    static class All {
        BigInteger power = BigInteger.TWO.pow(140), below = BigInteger.TWO.pow(70).negate(), none = BigInteger.ZERO;
        BigDecimal price = new BigDecimal("-12.50"), small = new BigDecimal("0.00123"), tiny = new BigDecimal("1.5E-9"), round = new BigDecimal("12E+5"),
                   wide = new BigDecimal("12345678901234567890123.45");
        LocalDate day = LocalDate.of(2024, 2, 29);
        LocalTime time = LocalTime.of(7, 5, 9, 500000000);
        LocalDateTime both = LocalDateTime.of(1999, 12, 31, 23, 59);
        Instant leap = Instant.parse("2024-02-29T12:30:15.000001Z"), before = Instant.parse("1969-12-31T23:59:59Z");
        Duration took = Duration.ofMillis(90500);
        UUID uuid = UUID.fromString("00112233-4455-6677-8899-aabbccddeeff");
        AtomicLong count = new AtomicLong(-7);
        AtomicBoolean open = new AtomicBoolean(true);
        TreeMap<String, Integer> tree = new TreeMap<>(Map.of("b", 2, "a", 1, "c", 3));
        TreeSet<Integer> sorted = new TreeSet<>(List.of(3, 1, 2));
        HashSet<String> set = new HashSet<>(List.of("only"));
        ConcurrentHashMap<String, Integer> shared = new ConcurrentHashMap<>(Map.of("k", 5));
        ArrayDeque<Integer> queue = new ArrayDeque<>();
        LinkedList<Integer> linked = new LinkedList<>(List.of(8, 9));
        EnumMap<Size, String> sizes = new EnumMap<>(Map.of(Size.BIG, "b"));
        List<Integer> fixed = List.of(4, 5, 6);
        Map<String, Integer> pairs = Map.of("x", 1, "y", 2);
        CopyOnWriteArrayList<String> copied = new CopyOnWriteArrayList<>(List.of("one"));
        { for (int i = 0; i < 20; i++) queue.add(i); for (int i = 0; i < 17; i++) queue.poll(); for (int i = 20; i < 22; i++) queue.add(i); }
    }
    static Object dog = new Dog(), all = new All(), full = new Shelf[] { new Shelf(100), new Shelf(100) }, empty = new Empty();
    public static void main(String[] args) throws Exception { System.gc(); System.out.println("open"); Thread.sleep(3600_000); }
}
