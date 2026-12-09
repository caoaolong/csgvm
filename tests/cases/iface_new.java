public class IfaceNew {
    public static void main(String[] args) {
        NShape s = new NShape();
        System.out.println(s.area());
    }
}

interface NShape {
    int area();
}
