public class DoubleField {
    public static double s = 100.0;
    public double x = 20.0;

    public static void main(String[] args) {
        System.out.println(s);
        s = s + 1.0;
        System.out.println(s);
        DoubleField o = new DoubleField();
        System.out.println(o.x);
        o.x = o.x * 2.0;
        System.out.println(o.x);
    }
}
