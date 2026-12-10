public class FloatField {
    public static float s = 100.0f;
    public float x = 20.0f;

    public static void main(String[] args) {
        System.out.println(s);
        s = s + 1.0f;
        System.out.println(s);
        FloatField o = new FloatField();
        System.out.println(o.x);
        o.x = o.x * 2.0f;
        System.out.println(o.x);
    }
}
