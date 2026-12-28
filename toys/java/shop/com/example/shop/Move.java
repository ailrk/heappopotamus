// So many Product, made once and kept, for heappopotamus's map by type. When the file GO is there much is thrown away: the first
// collection moves them to the survivors, the second to the old space, all at once: what is in the middle of it stands there twice
package com.example.shop;

public class Move {
    static class Product { final long id; Product(long id) { this.id = id; } }
    static Product[] products;
    static volatile Object last;
    public static void main(String[] args) throws Exception {
        products = new Product[Integer.parseInt(args[0])];
        for (int i = 0; i < products.length; i++) products[i] = new Product(i);
        java.io.File go = new java.io.File(args[1]);
        while (!go.exists()) Thread.sleep(5);
        for (;;) { for (int i = 0; i < 1000; i++) last = new byte[1000]; Thread.sleep(1); }
    }
}
