// The library of the made-up shop (Shop.java): it goes into a jar of its own, so that its classes are nobody's but a library's.
package org.tills;
public class Till {
    public static class Receipt {
        public final Object sold; public final long cents;
        public Receipt(Object sold, long cents) { this.sold = sold; this.cents = cents; }
    }
    public final java.util.ArrayList<Receipt> receipts = new java.util.ArrayList<>();
    public void sell(Object what, long cents) { receipts.add(new Receipt(what, cents)); }
}
