public class VirtualDispatch {
    public static void main(String[] args) {
        Shape a = new Circle();
        Shape b = new Square();
        System.out.println(a.name());
        System.out.println(b.name());
        System.out.println(a.describe());
        System.out.println(b.describe());
    }
}

class Shape {
    public String name() { return "Shape"; }
    public String describe() { return "a " + name(); }
}

class Circle extends Shape {
    public String name() { return "Circle"; }
}

class Square extends Shape {
    public String name() { return "Square"; }
}
