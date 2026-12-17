public class RecordModel {
    record Point(int x, String name) {
        Point {
            if (x < 0) throw new IllegalArgumentException("neg");
        }
    }
    sealed interface Shape permits Circle, Rect {}
    static final class Circle implements Shape {
        int r;
        Circle(int r) { this.r = r; }
    }
    static final class Rect implements Shape {
        int w, h;
        Rect(int w, int h) { this.w = w; this.h = h; }
    }
    static String describe(Object o) {
        switch (o) {
            case String s -> { return "str:" + s; }
            case Integer n -> { return "int:" + n; }
            case Point(int x, String name) -> { return "pt:" + x + "," + name; }
            case null -> { return "null"; }
            default -> { return "other"; }
        }
    }
    static int area(Shape s) {
        if (s instanceof Circle) {
            Circle c = (Circle) s;
            return 3 * c.r * c.r;
        }
        Rect r = (Rect) s;
        return r.w * r.h;
    }
    public static void main(String[] args) {
        Point a = new Point(3, "hi");
        Point b = new Point(3, "hi");
        Point c = new Point(4, "yo");
        System.out.println(a.x() + "/" + a.name());
        System.out.println(a.equals(b));
        System.out.println(a.equals(c));
        System.out.println(a.toString());
        System.out.println(a.hashCode() == b.hashCode());
        System.out.println(describe("hi"));
        System.out.println(describe(Integer.valueOf(7)));
        System.out.println(describe(a));
        System.out.println(describe(null));
        System.out.println(describe(1.5));
        System.out.println(area(new Circle(2)));
        System.out.println(area(new Rect(3, 5)));
        Shape s = new Circle(2);
        System.out.println(s instanceof Circle);
        boolean bad = false;
        try {
            new Point(-1, "bad");
        } catch (IllegalArgumentException e) {
            bad = true;
        }
        System.out.println(bad);
    }
}