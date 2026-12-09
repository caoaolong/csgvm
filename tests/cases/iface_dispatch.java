public class IfaceDemo {
    public static void main(String[] args) {
        IShape s = new IRect(2, 3);
        IShape c = new ICircle(2);
        System.out.println(s.name());
        System.out.println(s.area());
        System.out.println(c.name());
        System.out.println(c.area());
        INamed n = new IRect(1, 1);
        System.out.println(n.describe());
        INamed p = new IPoint();
        System.out.println(p.describe());
    }
}

interface INamed {
    String name();
    default String describe() { return "named " + name(); }
}

interface IShape extends INamed {
    int area();
}

abstract class IBaseShape implements IShape {
    public String describe() { return "shape " + name(); }
}

class IRect extends IBaseShape {
    int w;
    int h;
    IRect(int w, int h) { this.w = w; this.h = h; }
    public String name() { return "rect"; }
    public int area() { return w * h; }
}

class ICircle extends IBaseShape {
    int r;
    ICircle(int r) { this.r = r; }
    public String name() { return "circle"; }
    public int area() { return 3 * r * r; }
}

class IPoint implements INamed {
    public String name() { return "point"; }
}
