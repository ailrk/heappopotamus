class Customer {
  constructor(name, age) { this.name = name; this.age = age; this.best = null; }
}
class Gold extends Customer {
  #points;
  constructor(name, age, points) { super(name, age); this.#points = points; this.level = "gold"; }
}
class Order {
  constructor(by, cents) { this.by = by; this.cents = cents; this.lines = []; }
}
module.exports = { Customer, Order, Gold };
