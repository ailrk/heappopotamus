<?php
// A PHP program with a heap worth looking at: objects of classes of its own (declared and dynamic
// properties), strings, packed and hashed arrays, floats, references, all kept alive.
// `php toys/php/toy.php` (Zend's allocator on, as it is by default).

class Person {
    public string $name;
    public int $age;
    public array $friends = [];
    public ?Person $best = null;
    function __construct(string $name, int $age) { $this->name = $name; $this->age = $age; }
}

class Node {
    public $left = null;
    public $right = null;
    function __construct(public int $key) {}
}

function insert(?Node $t, int $k): Node {
    if ($t === null) return new Node($k);
    if ($k < $t->key) $t->left = insert($t->left, $k); else $t->right = insert($t->right, $k);
    return $t;
}

$people = [];
for ($i = 0; $i < 300; $i++) $people[] = new Person("person-$i", 20 + $i % 50);
foreach ($people as $i => $p) { $p->friends[] = $people[($i * 7) % 300]; $p->best = $people[($i + 1) % 300]; }
$index = [];
foreach ($people as $p) $index[$p->name] = $p;
$root = null;
for ($i = 0; $i < 200; $i++) $root = insert($root, ($i * 7919) % 1000);
$floats = array_map(fn($i) => $i / 7, range(0, 99));
$words = array_map(fn($i) => str_repeat("w", $i % 5 + 1) . "-$i", range(0, 99));
$config = ["host" => "localhost", "port" => 8080, "debug" => true, "ratio" => 0.75];
$alias = &$config["port"];
while (true) sleep(1);
