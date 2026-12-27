// A made-up shop that stands still once it is built, with known numbers of everything, for heappopotamus's map by type: 300
// customers, 1,200 orders of 3 items each, a receipt of a library's for every order, a lambda for each hundredth customer.
package com.example.shop;
import java.lang.ref.WeakReference;
import java.util.*;
import java.util.function.Supplier;
import org.tills.Till;

public class Shop {
    enum Level { NEW, KNOWN, GOLD }
    static class Person { String name; int age; Person(String name, int age) { this.name = name; this.age = age; } }
    static class Customer extends Person {
        final List<Order> orders = new ArrayList<>(); Level level; double paid; Integer points; char initial; boolean loud; long id; short door; byte flags; float rate;
        Customer(int i) {
            super("customer-" + i, 20 + i % 60);
            level = Level.values()[i % 3]; paid = i + 0.5; points = 1000 + i; initial = (char) ('a' + i % 26); loud = i % 2 == 0; id = 1L << 40 | i;
            door = (short) -i; flags = (byte) (i % 100); rate = 0.25f;
        }
    }
    record Item(String what, int cents) {}
    static class Order {
        final Customer by; final Item[] items; final int[] counts = { 1, 2, 3 }; final Map<String, Integer> notes = new HashMap<>(); final WeakReference<Customer> weak; Object nothing;
        Order(Customer by, int n) {
            this.by = by; weak = new WeakReference<>(by); items = new Item[3];
            for (int k = 0; k < 3; k++) items[k] = new Item("item " + (n * 3 + k), 100 + k);
            notes.put("nr", n); notes.put("floor", n % 5);
        }
    }
    static final List<Customer> customers = new ArrayList<>();
    static final List<Supplier<String>> later = new ArrayList<>();
    static final Till till = new Till();
    public static void main(String[] args) throws Exception {
        for (int i = 0; i < 300; i++) customers.add(new Customer(i));
        for (int n = 0; n < 1200; n++) {
            Customer c = customers.get(n % 300);
            Order o = new Order(c, n);
            c.orders.add(o); till.sell(o, 306);
        }
        for (int i = 0; i < 300; i += 100) { Customer c = customers.get(i); later.add(() -> "for " + c.name); }
        if (args.length > 0) System.gc();
        System.out.println("open");
        Thread.sleep(Long.MAX_VALUE);
    }
}
