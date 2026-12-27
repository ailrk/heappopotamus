// Virtual threads that wait, each with something in its hands, for heappopotamus's map by type (JDK 21 on): while such a thread
// waits its stack is an object of the heap, as big as it was deep, and what it holds is in use.
package com.example.shop;
public class Waiting {
    static class Held { final int of; Held(int of) { this.of = of; } }
    static class InHand { final int of = 7; } // held by nothing but main's own stack
    static class Kept { final int of = 8; }   // and by nothing but a static field
    static final Kept kept = new Kept();
    static void deep(Held h, int n) throws Exception {
        if (n > 0) { deep(h, n - 1); return; }
        Thread.sleep(Long.MAX_VALUE);
        System.out.println(h.of);
    }
    public static void main(String[] args) throws Exception {
        for (int i = 0; i < 200; i++) { int of = i; Thread.ofVirtual().start(() -> { try { deep(new Held(of), of % 50); } catch (Exception e) { } }); }
        Thread.sleep(300);
        if (args.length > 0) System.gc();
        InHand hand = new InHand();
        System.out.println("open");
        Thread.sleep(Long.MAX_VALUE);
        System.out.println(hand.of);
    }
}
