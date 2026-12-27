// The made-up shop at work, for heappopotamus's map by type: it makes much and throws it away, so that the collector runs all the
// time; it keeps ARG MB of products; and it leaks: a Session for each visit, with a text of its own, that nobody takes out again.
package com.example.shop;
import java.util.*;
import java.util.concurrent.*;

public class Busy {
    static class Product { final long id; final byte[] picture = new byte[1000]; Product(long id) { this.id = id; } }
    static class Session { final String agent; final long since; Session(String agent, long since) { this.agent = agent; this.since = since; } }
    static class Visit { final int[] seen = new int[40]; final StringBuilder page = new StringBuilder("a page"); }
    static class Waiter { final String at; Waiter(String at) { this.at = at; } }
    static final List<Product> products = new ArrayList<>();
    static final Map<Integer, Session> sessions = new ConcurrentHashMap<>();
    static volatile Object last;
    public static void main(String[] args) throws Exception {
        int mb = args.length > 0 ? Integer.parseInt(args[0]) : 1, perRound = args.length > 1 ? Integer.parseInt(args[1]) : 20;
        for (int i = 0; i < mb * 1000; i++) products.add(new Product(i));
        System.out.println("open");
        for (int n = 0; ; n++) {
            for (int i = 0; i < perRound * 100; i++) last = new Visit();
            for (int i = 0; i < perRound; i++) sessions.put(sessions.size(), new Session("agent " + n + "/" + i, n));
            Thread.sleep(10);
        }
    }
}
