public class SuperCall {
    public static void main(String[] args) {
        Dog d = new Dog();
        System.out.println(d.speak());
        System.out.println(d.parent());
        System.out.println(d.describe());
        Animal a = new Dog();
        System.out.println(a.speak());
    }
}

class Animal {
    public String speak() { return "Animal"; }
    public String describe() { return "animal " + speak(); }
}

class Dog extends Animal {
    public String speak() { return "Dog"; }
    public String parent() { return super.speak(); }
}
